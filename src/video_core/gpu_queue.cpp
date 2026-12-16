// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <utility>
#ifdef _MSC_VER
#include <intrin.h>
#endif
#ifdef __linux__
#include <sys/syscall.h>
#include <unistd.h>
#endif
#include "common/assert.h"
#include "video_core/gpu_queue.h"

namespace VideoCore {

namespace {

void CpuRelax() {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    _mm_pause();
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    asm volatile("yield");
#endif
}

// How long a thread of this process has waited to run since it started, in nanoseconds, and how
// many times it got to run; false where unknown.
bool RunQueueWait([[maybe_unused]] int tid, [[maybe_unused]] s64& wait, [[maybe_unused]] s64& runs) {
#ifdef __linux__
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/self/task/%d/schedstat", tid);
    FILE* file = std::fopen(path, "r");
    if (!file) {
        return false;
    }
    unsigned long long run_ns = 0, wait_ns = 0, count = 0;
    const bool read = std::fscanf(file, "%llu %llu %llu", &run_ns, &wait_ns, &count) == 3;
    std::fclose(file);
    wait = static_cast<s64>(wait_ns);
    runs = static_cast<s64>(count);
    return read;
#else
    return false;
#endif
}

// Spins up to the given time for a condition before the caller sleeps: waking a sleeping thread
// costs more than the short gaps between items.
template <typename F>
bool SpinFor(std::chrono::microseconds limit, F&& ready) {
    if (limit.count() == 0) {
        return ready();
    }
    const auto until = std::chrono::steady_clock::now() + limit;
    for (;;) {
        for (int i = 0; i < 64; ++i) {
            if (ready()) {
                return true;
            }
            CpuRelax();
        }
        if (std::chrono::steady_clock::now() >= until) {
            return ready();
        }
    }
}

} // Anonymous namespace

GpuQueue::GpuQueue(GpuMode mode_, Runner runner_)
    : mode{mode_}, runner{std::move(runner_)}, host_thread{std::this_thread::get_id()} {
    // The guest's waits on the host are mostly shorter than waking a sleeping thread takes on a
    // phone, so it spins first: with zero frames ahead, sleeping through them cost up to a third of
    // the frame. Where the scheduler then keeps the host waiting for a core each time it wakes, the
    // guest sleeps instead and tries spinning again later. The host spinning for work gained nothing. On
    // virtual machines, where waking is slower still, AZAHAR_GPU_SPIN_US=2000 for both helped.
    if (const char* us = std::getenv("AZAHAR_GPU_SPIN_US")) {
        guest_spin = host_spin = std::chrono::microseconds{std::strtoul(us, nullptr, 10)};
    }
    measure = std::getenv("AZAHAR_GPU_STATS") != nullptr;
}

GpuQueue::~GpuQueue() = default;

u64 GpuQueue::Push(GpuWork&& work) {
    if (before_push && !in_before_push) {
        in_before_push = true;
        before_push();
        in_before_push = false;
    }
    if (mode == GpuMode::Off) {
        const u64 seq = ++queued;
        if (measure) {
            const auto start = std::chrono::steady_clock::now();
            runner(work);
            const u64 busy = std::chrono::duration_cast<std::chrono::microseconds>(
                                 std::chrono::steady_clock::now() - start)
                                 .count();
            stats.host_busy_us += busy;
            stats.kind_us[work.index()] += busy;
        } else {
            runner(work);
        }
        stats.items++;
        completed = seq;
        return seq;
    }
    std::scoped_lock lock{mutex};
    pending.push_back(std::move(work));
    const u64 seq = ++queued;
    pushed.store(seq, std::memory_order_release);
    if (mode == GpuMode::Threaded) {
        changed.notify_all();
    }
    return seq;
}

u64 GpuQueue::RanInPlace() {
    const u64 seq = ++queued;
    stats.items++;
    completed = seq;
    return seq;
}

void GpuQueue::WaitFor(u64 seq) {
    if (mode != GpuMode::Threaded || OnHost()) {
        RunUntil(seq);
        return;
    }
    if (completed.load(std::memory_order_acquire) >= seq) {
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    if (start - window_start >= std::chrono::milliseconds{50}) {
        UpdateSpin(start);
    }
    if (spinning) {
        SpinFor(guest_spin, [&] { return completed.load(std::memory_order_acquire) >= seq; });
    }
    std::unique_lock lock{mutex};
    changed.wait(lock, [&] { return completed >= seq; });
    stats.guest_waits++;
    stats.guest_wait_us += std::chrono::duration_cast<std::chrono::microseconds>(
                               std::chrono::steady_clock::now() - start)
                               .count();
}

void GpuQueue::Drain() {
    WaitFor(Queued());
}

u64 GpuQueue::Queued() const {
    std::scoped_lock lock{mutex};
    return queued;
}

u64 GpuQueue::Completed() const {
    return completed.load(std::memory_order_acquire);
}

bool GpuQueue::OnHost() const {
    std::scoped_lock lock{mutex};
    return host_thread == std::this_thread::get_id();
}

void GpuQueue::RunUntil(u64 seq) {
    std::unique_lock lock{mutex};
    while (completed < seq && !pending.empty()) {
        GpuWork work = std::move(pending.front());
        pending.pop_front();
        lock.unlock();
        const auto start =
            measure ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        runner(work);
        const u64 busy = measure ? std::chrono::duration_cast<std::chrono::microseconds>(
                                       std::chrono::steady_clock::now() - start)
                                       .count()
                                 : 0;
        lock.lock();
        stats.host_busy_us += busy;
        stats.kind_us[work.index()] += busy;
        stats.items++;
        ++completed;
        changed.notify_all();
    }
}

void GpuQueue::RunHost(const std::function<bool()>& done, bool drain) {
    ASSERT(mode == GpuMode::Threaded);
    std::unique_lock lock{mutex};
    host_thread = std::this_thread::get_id();
#ifdef __linux__
    host_tid.store(static_cast<int>(syscall(SYS_gettid)), std::memory_order_relaxed);
#endif
    using Clock = std::chrono::steady_clock;
    const auto us = [](Clock::duration d) {
        return static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(d).count());
    };
    const auto now = [this] { return measure ? Clock::now() : Clock::time_point{}; };
    for (;;) {
        const auto idle_start = now();
        if (pending.empty() && !done()) {
            const u64 taken = completed.load(std::memory_order_relaxed);
            lock.unlock();
            SpinFor(host_spin, [&] { return pushed.load(std::memory_order_acquire) != taken; });
            lock.lock();
        }
        changed.wait(lock, [&] { return !pending.empty() || done(); });
        stats.host_idle_us += us(now() - idle_start);
        if (done() && (!drain || pending.empty())) {
            return;
        }
        GpuWork work = std::move(pending.front());
        pending.pop_front();
        lock.unlock();
        const auto busy_start = now();
        runner(work);
        const auto busy = us(now() - busy_start);
        lock.lock();
        stats.host_busy_us += busy;
        stats.kind_us[work.index()] += busy;
        stats.items++;
        ++completed;
        changed.notify_all();
    }
}

void GpuQueue::UpdateSpin(std::chrono::steady_clock::time_point now) {
    const int tid = host_tid.load(std::memory_order_relaxed);
    s64 wait = 0, runs = 0;
    const bool known = tid && RunQueueWait(tid, wait, runs);
    if (known && tid == window_tid && window_start != std::chrono::steady_clock::time_point{}) {
        if (spinning) {
            const auto waited = std::chrono::nanoseconds{wait - window_wait};
            const s64 woken = std::max<s64>(runs - window_runs, 1);
            if (waited * 100 > (now - window_start) * 2 &&
                waited > std::chrono::microseconds{40} * woken) {
                spinning = false;
                windows_off = backoff;
                backoff = std::min(backoff * 2, 64);
            } else {
                backoff = 4;
            }
        } else if (--windows_off <= 0) {
            spinning = true;
        }
    }
    window_start = now;
    window_wait = wait;
    window_runs = runs;
    window_tid = tid;
}

GpuQueue::Stats GpuQueue::TakeStats() {
    std::scoped_lock lock{mutex};
    return std::exchange(stats, {});
}

void GpuQueue::Wake() {
    std::scoped_lock lock{mutex};
    changed.notify_all();
}

} // namespace VideoCore

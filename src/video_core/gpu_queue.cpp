// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <chrono>
#include <cstdlib>
#include <utility>
#ifdef _MSC_VER
#include <intrin.h>
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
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

std::chrono::nanoseconds ThreadCpuTime() {
#ifdef _WIN32
    FILETIME creation, exit, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user)) {
        return {};
    }
    const auto ns = [](FILETIME t) {
        return ((static_cast<u64>(t.dwHighDateTime) << 32) | t.dwLowDateTime) * 100;
    };
    return std::chrono::nanoseconds{ns(kernel) + ns(user)};
#else
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return std::chrono::seconds{ts.tv_sec} + std::chrono::nanoseconds{ts.tv_nsec};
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
    // the frame. It does not while the host is busy nearly all the time: then the scheduler keeps
    // the host waiting for the core the guest spins on. The host spinning for work gained nothing.
    // On virtual machines, where waking is slower still, AZAHAR_GPU_SPIN_US=2000 for both helped.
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
    if (!host_saturated.load(std::memory_order_relaxed)) {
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
    using Clock = std::chrono::steady_clock;
    const auto us = [](Clock::duration d) {
        return static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(d).count());
    };
    for (;;) {
        const auto idle_start = Clock::now();
        if (pending.empty() && !done()) {
            const u64 taken = completed.load(std::memory_order_relaxed);
            lock.unlock();
            SpinFor(host_spin, [&] { return pushed.load(std::memory_order_acquire) != taken; });
            lock.lock();
        }
        changed.wait(lock, [&] { return !pending.empty() || done(); });
        const auto busy_start = Clock::now();
        stats.host_idle_us += us(busy_start - idle_start);
        if (done() && (!drain || pending.empty())) {
            return;
        }
        GpuWork work = std::move(pending.front());
        pending.pop_front();
        lock.unlock();
        runner(work);
        const auto busy_end = Clock::now();
        NoteHostLoad(busy_end);
        const auto busy = us(busy_end - busy_start);
        lock.lock();
        stats.host_busy_us += busy;
        stats.kind_us[work.index()] += busy;
        stats.items++;
        ++completed;
        changed.notify_all();
    }
}

void GpuQueue::NoteHostLoad(std::chrono::steady_clock::time_point now) {
    if (now - load_since < std::chrono::milliseconds{50}) {
        return;
    }
    const auto cpu = ThreadCpuTime();
    if (load_since != std::chrono::steady_clock::time_point{}) {
        host_saturated.store((cpu - load_cpu) * 100 > (now - load_since) * 85,
                             std::memory_order_relaxed);
    }
    load_since = now;
    load_cpu = cpu;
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

// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include "common/assert.h"
#include "video_core/gpu_queue.h"

namespace VideoCore {

GpuQueue::GpuQueue(GpuMode mode_, Runner runner_)
    : mode{mode_}, runner{std::move(runner_)}, host_thread{std::this_thread::get_id()} {}

GpuQueue::~GpuQueue() = default;

u64 GpuQueue::Push(GpuWork&& work) {
    if (mode == GpuMode::Off) {
        const u64 seq = ++queued;
        runner(work);
        completed = seq;
        return seq;
    }
    std::scoped_lock lock{mutex};
    pending.push_back(std::move(work));
    const u64 seq = ++queued;
    if (mode == GpuMode::Threaded) {
        changed.notify_all();
    }
    return seq;
}

void GpuQueue::WaitFor(u64 seq) {
    if (mode != GpuMode::Threaded || OnHost()) {
        RunUntil(seq);
        return;
    }
    std::unique_lock lock{mutex};
    changed.wait(lock, [&] { return completed >= seq; });
}

void GpuQueue::Drain() {
    WaitFor(Queued());
}

u64 GpuQueue::Queued() const {
    std::scoped_lock lock{mutex};
    return queued;
}

u64 GpuQueue::Completed() const {
    std::scoped_lock lock{mutex};
    return completed;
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
        runner(work);
        lock.lock();
        ++completed;
        changed.notify_all();
    }
}

void GpuQueue::RunHost(const std::function<bool()>& done, bool drain) {
    ASSERT(mode == GpuMode::Threaded);
    std::unique_lock lock{mutex};
    host_thread = std::this_thread::get_id();
    for (;;) {
        changed.wait(lock, [&] { return !pending.empty() || done(); });
        if (done() && (!drain || pending.empty())) {
            return;
        }
        GpuWork work = std::move(pending.front());
        pending.pop_front();
        lock.unlock();
        runner(work);
        lock.lock();
        ++completed;
        changed.notify_all();
    }
}

void GpuQueue::Wake() {
    std::scoped_lock lock{mutex};
    changed.notify_all();
}

} // namespace VideoCore

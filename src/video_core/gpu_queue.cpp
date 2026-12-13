// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include "common/assert.h"
#include "video_core/gpu_queue.h"

namespace VideoCore {

GpuQueue::GpuQueue(GpuMode mode_, Runner runner_) : mode{mode_}, runner{std::move(runner_)} {
    ASSERT_MSG(mode != GpuMode::Threaded, "The threaded GPU mode is not available yet");
}

GpuQueue::~GpuQueue() = default;

u64 GpuQueue::Push(GpuWork&& work) {
    const u64 seq = ++queued;
    if (mode == GpuMode::Off) {
        runner(work);
        completed = seq;
        return seq;
    }
    pending.push_back(std::move(work));
    return seq;
}

void GpuQueue::WaitFor(u64 seq) {
    if (seq > completed) {
        RunUntil(seq);
    }
}

void GpuQueue::RunUntil(u64 seq) {
    while (completed < seq && !pending.empty()) {
        GpuWork work = std::move(pending.front());
        pending.pop_front();
        runner(work);
        ++completed;
    }
}

} // namespace VideoCore

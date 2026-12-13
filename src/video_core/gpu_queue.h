// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <array>
#include <deque>
#include <functional>
#include <variant>
#include <vector>
#include "common/common_types.h"
#include "video_core/pica/front_end.h"
#include "video_core/pica/regs_external.h"
#include "video_core/pica/regs_lcd.h"

namespace VideoCore {

/// Where GPU work runs. Every mode gives the same pictures, audio and guest memory.
enum class GpuMode : u8 {
    Off,      ///< On the guest thread, as soon as it is queued.
    Deferred, ///< On the guest thread, only when the guest needs it done or at a present.
    Threaded, ///< On the host thread, in order, while the guest runs on.
};

/// The work the guest hands to the GPU, run by the host in guest order.
namespace Work {

struct CommandList {
    std::vector<Pica::FrontEnd::Segment> segments;
    bool skip; ///< The right eye disabler drops it; only its interrupt delay is accounted.
    Pica::Footprint footprint; ///< Kept only for the access audit.
};

struct Fill {
    Pica::MemoryFillConfig config;
};

struct Transfer {
    Pica::DisplayTransferConfig config;
    bool allowed; ///< False when the right eye disabler drops a display transfer.
};

struct Present {
    std::array<Pica::FramebufferConfig, 2> framebuffers;
    Pica::RegsLcd lcd;
};

/// Writes back what the GPU holds newer than guest memory, and optionally forgets the range.
struct Flush {
    PAddr addr;
    u32 size;
    bool invalidate;
};

/// The guest changed the range: the GPU's copies of it are stale.
struct Invalidate {
    PAddr addr;
    u32 size;
};

/// Anything else that must run in order with the rest, such as a settings change.
struct Call {
    std::function<void()> function;
};

} // namespace Work

using GpuWork = std::variant<Work::CommandList, Work::Fill, Work::Transfer, Work::Present,
                             Work::Flush, Work::Invalidate, Work::Call>;

/**
 * The ordered queue between the guest and the GPU. The guest numbers each item it pushes; the
 * host runs them strictly in order. The guest waits only for items it needs done.
 */
class GpuQueue {
public:
    using Runner = std::function<void(GpuWork&)>;

    GpuQueue(GpuMode mode, Runner runner);
    ~GpuQueue();

    GpuMode Mode() const {
        return mode;
    }

    /// Queues work and returns its number.
    u64 Push(GpuWork&& work);

    /// Returns once the item numbered seq and all before it are done.
    void WaitFor(u64 seq);

    /// Returns once all queued work is done.
    void Drain() {
        WaitFor(queued);
    }

    u64 Queued() const {
        return queued;
    }

    u64 Completed() const {
        return completed;
    }

private:
    void RunUntil(u64 seq);

    GpuMode mode;
    Runner runner;
    std::deque<GpuWork> pending;
    u64 queued = 0;
    u64 completed = 0;
};

} // namespace VideoCore

// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <variant>
#include <vector>
#include "common/common_types.h"
#include "video_core/pica/front_end.h"
#include "video_core/pica/stream_copy.h"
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
    Pica::StreamCopy streams;  ///< Copied when queued, unless the work runs at once.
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
    /// For a guest read: set to the range around it that then holds all the GPU wrote.
    std::pair<u64, u64>* held = nullptr;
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
 * host runs them strictly in order. The guest waits only for items it needs done. In threaded
 * mode the host thread runs the items in RunHost, and waits made on it run them in place.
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

    /// Runs on the guest at the start of each Push, before the work gets its number.
    void SetBeforePush(std::function<void()> hook) {
        before_push = std::move(hook);
    }

    /// Off mode: numbers work the guest ran in place, without queueing it.
    u64 RanInPlace();

    /// Returns once the item numbered seq and all before it are done.
    void WaitFor(u64 seq);

    /// Returns once all queued work is done.
    void Drain();

    u64 Queued() const;
    u64 Completed() const;

    /**
     * Threaded mode, on the host thread: runs the work as it is queued until done() holds, and
     * with drain, nothing is queued. done() is checked when work is queued or done, and after
     * Wake(). The thread that made the queue is the host until RunHost is called on another.
     */
    void RunHost(const std::function<bool()>& done, bool drain);

    /// Has RunHost check its condition again.
    void Wake();

    /// Time and counts for measuring the threaded mode, in microseconds.
    struct Stats {
        u64 guest_waits = 0;
        u64 guest_wait_us = 0;
        u64 host_busy_us = 0;
        u64 host_idle_us = 0;
        u64 items = 0;
        std::array<u64, std::variant_size_v<GpuWork>> kind_us{};
    };
    /// Returns the counts since the last call.
    Stats TakeStats();

private:
    bool OnHost() const;
    void RunUntil(u64 seq);
    void UpdateSpin(std::chrono::steady_clock::time_point now);

    GpuMode mode;
    Runner runner;
    std::function<void()> before_push;
    bool in_before_push = false;
    std::deque<GpuWork> pending;
    u64 queued = 0;
    std::atomic<u64> completed = 0;
    std::atomic<u64> pushed = 0;
    std::chrono::microseconds guest_spin{1000};
    std::chrono::microseconds host_spin{};
    bool measure = false;
    std::atomic<int> host_tid = 0;
    bool spinning = true;
    int windows_off = 0;
    int backoff = 4;
    int window_tid = 0;
    s64 window_wait = 0;
    s64 window_runs = 0;
    std::chrono::steady_clock::time_point window_start{};

    mutable std::mutex mutex;
    std::condition_variable changed;
    std::thread::id host_thread{};
    Stats stats;
};

} // namespace VideoCore

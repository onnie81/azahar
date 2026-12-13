// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <optional>
#include <utility>
#include <vector>
#include "common/common_types.h"
#include "video_core/pica/front_end.h"

namespace Memory {
class MemorySystem;
}

namespace VideoCore {

class GpuQueue;

/**
 * Which guest pages the GPU holds a copy of, and what the guest must wait for before touching
 * them. A page is Clean when the GPU holds nothing of it, Streamed when queued work still reads
 * it but keeps nothing, Shared when the GPU's copy equals memory, and Dirty when the GPU may hold
 * newer data. Pages that are not Clean trap guest accesses, which come here before they reach
 * memory:
 *
 *   guest read of a Dirty page's written bytes: wait for its last writer, flush it, Shared
 *   guest write of a Streamed page: wait for its last reader, Clean
 *   guest write of a Shared page:   wait for its last reader, invalidate it, Clean
 *   guest write of a Dirty page:    wait for its last reader and writer, flush and invalidate, Clean
 *
 * Streamed pages whose readers are done go back to Clean when more work is queued.
 *
 * So the guest never reads data the GPU has not finished, and queued GPU work never sees data
 * the guest changed after queueing it. It lives on the guest thread; the host never touches it.
 */
class PageTracker {
public:
    PageTracker(Memory::MemorySystem& memory, GpuQueue& queue);
    ~PageTracker();

    /// Marks the pages the work numbered seq reads and writes.
    void Queued(const Pica::Footprint& footprint, u64 seq);

    /// The guest is about to read [addr, addr + size).
    void GuestRead(PAddr addr, u32 size);

    /// The guest is about to write [addr, addr + size).
    void GuestWrite(PAddr addr, u32 size);

    /// Forgets every page, once the GPU has dropped all it held.
    void Clear();

    struct Stats {
        u64 flushes = 0;
        u64 invalidates = 0;
        u64 waits = 0;
        u64 traps = 0;
        u64 trapped_pages = 0;
        u64 guest_reads = 0;
        u64 guest_writes = 0;
        u64 released = 0;
    };
    const Stats& GetStats() const {
        return stats;
    }

    bool trace = false;

private:
    enum class State : u8 {
        Clean,
        Streamed,
        Shared,
        Dirty,
    };

    struct Page {
        State state = State::Clean;
        u64 last_read = 0;
        u64 last_write = 0;
        // The bytes of a Dirty page the GPU may have written, [dirty_begin, dirty_end).
        u16 dirty_begin = 0;
        u16 dirty_end = 0;
    };

    std::optional<u32> Index(PAddr addr) const;
    PAddr Address(u32 index) const;
    /// The bytes of [addr, addr + size) in the page, as offsets in it.
    std::pair<u16, u16> BytesInPage(u32 index, PAddr addr, u32 size) const;
    void SetTrapped(u32 first, u32 last, bool trapped);
    void ReleaseStreams(u64 completed);
    void Wait(u64 seq);
    template <typename F>
    void ForEachPage(PAddr addr, u32 size, F&& f);

    Memory::MemorySystem& memory;
    GpuQueue& queue;
    std::vector<Page> pages;
    std::vector<Pica::MemoryRange> merged;
    std::vector<u32> streamed;
    Stats stats;
};

} // namespace VideoCore

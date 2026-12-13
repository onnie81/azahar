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
class PageCopies;

/**
 * Which guest pages the GPU holds a copy of, and what the guest must wait for before touching
 * them. A page is Clean when the GPU holds nothing of it, Shared when the GPU's copy equals
 * memory, and Dirty when the GPU may hold newer data. Pages that are not Clean trap guest
 * accesses, which come here before they reach memory:
 *
 *   guest read of a Dirty page's written bytes:  wait for its last writer, flush the bytes read
 *   guest write of a Shared page:                wait for its last reader, invalidate it, Clean
 *   guest write of a Dirty page's written bytes: wait for all queued work, invalidate the bytes
 *                                                written before the next work, stays Dirty
 *   guest write beside a Dirty page's written bytes: wait for its last reader, invalidate the
 *                                                bytes written before the next work, stays Dirty
 *
 * The 64-byte blocks a flush or a guest write covers are no longer the GPU's, and a Dirty page
 * left with none is Shared.
 *
 * Vertex and index arrays are not tracked: work that does not run at once reads a copy of them.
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

    /// Whether queued or finished GPU work may hold bytes of [addr, addr + size) newer than memory.
    bool HasDirty(PAddr addr, u32 size);

    /// Forgets every page, once the GPU has dropped all it held.
    void Clear();

    /// With copies, a guest write of pages that queued work still reads copies them and goes on
    /// instead of waiting for that work.
    void SetCopies(PageCopies* copies_) {
        copies = copies_;
    }

    struct Stats {
        u64 flushes = 0;
        u64 invalidates = 0;
        u64 waits = 0;
        u64 traps = 0;
        u64 trapped_pages = 0;
        u64 guest_reads = 0;
        u64 guest_writes = 0;
        u64 copied_pages = 0;
        u64 writes_beside = 0;
    };
    const Stats& GetStats() const {
        return stats;
    }

private:
    enum class State : u8 {
        Clean,
        Shared,
        Dirty,
    };

    struct Page {
        State state = State::Clean;
        u64 last_read = 0;
        u64 last_write = 0;
        // The bytes of a Dirty page the GPU may have written: in [dirty_begin, dirty_end) and in
        // the 64-byte blocks of dirty_blocks, so one page can hold the ends of two buffers.
        u64 dirty_blocks = 0;
        u16 dirty_begin = 0;
        u16 dirty_end = 0;
    };

    std::optional<u32> Index(PAddr addr) const;
    PAddr Address(u32 index) const;
    /// The bytes of [addr, addr + size) in the page, as offsets in it.
    std::pair<u16, u16> BytesInPage(u32 index, PAddr addr, u32 size) const;
    /// Whether the GPU may have written bytes of [addr, addr + size) in the page.
    bool WrittenBytes(u32 index, PAddr addr, u32 size) const;
    void SetTrapped(u32 first, u32 last, bool trapped);
    /// The blocks wholly in [addr, addr + size) of Dirty pages now hold the guest's bytes.
    void Superseded(PAddr addr, u32 size);
    void AddBeside(PAddr addr, u32 size);
    void PushWritesBeside();
    void Wait(u64 seq);
    template <typename F>
    void ForEachPage(PAddr addr, u32 size, F&& f);

    Memory::MemorySystem& memory;
    GpuQueue& queue;
    // Bytes the guest wrote beside the GPU's since the last work was queued.
    std::vector<Pica::MemoryRange> pending_beside;
    std::vector<Page> pages;
    std::vector<Pica::MemoryRange> merged;
    PageCopies* copies = nullptr;
    Stats stats;
};

} // namespace VideoCore

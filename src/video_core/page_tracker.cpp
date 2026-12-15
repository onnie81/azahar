// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <array>
#include "core/memory.h"
#include "video_core/gpu_queue.h"
#include "video_core/page_copies.h"
#include "video_core/page_tracker.h"

namespace VideoCore {

namespace {

constexpr u32 PageSize = Memory::CITRA_PAGE_SIZE;

struct Region {
    PAddr base;
    u32 size;
    u32 first_page;
};

// The guest memory the GPU can reach, its pages numbered one region after the other.
constexpr std::array<Region, 3> regions{{
    {Memory::FCRAM_PADDR, Memory::FCRAM_N3DS_SIZE, 0},
    {Memory::VRAM_PADDR, Memory::VRAM_SIZE, Memory::FCRAM_N3DS_SIZE / PageSize},
    {Memory::N3DS_EXTRA_RAM_PADDR, Memory::N3DS_EXTRA_RAM_SIZE,
     (Memory::FCRAM_N3DS_SIZE + Memory::VRAM_SIZE) / PageSize},
}};

constexpr u32 TotalPages =
    (Memory::FCRAM_N3DS_SIZE + Memory::VRAM_SIZE + Memory::N3DS_EXTRA_RAM_SIZE) / PageSize;

constexpr u32 BlockSize = PageSize / 64;
constexpr std::size_t MaxBeside = 32;

// The 64-byte blocks [begin, end) of a page touches.
u64 Blocks(u16 begin, u16 end) {
    if (begin >= end) {
        return 0;
    }
    const u32 first = begin / BlockSize;
    const u32 last = (end - 1) / BlockSize;
    const u64 upto = last == 63 ? ~u64{0} : (u64{1} << (last + 1)) - 1;
    return upto & ~((u64{1} << first) - 1);
}

/// The blocks wholly inside [begin, end).
u64 FullBlocks(u16 begin, u16 end) {
    const u32 first = (begin + BlockSize - 1) / BlockSize;
    const u32 last = end / BlockSize;
    if (first >= last) {
        return 0;
    }
    const u64 upto = last == 64 ? ~u64{0} : (u64{1} << last) - 1;
    return upto & ~((u64{1} << first) - 1);
}

// A write of [begin, end) into a Dirty page: past the written range it leaves the bytes between
// as the gap, if that is the larger, and in the gap it leaves the larger of the gap's two sides.
template <typename Page>
void MarkGap(Page& page, u16 begin, u16 end) {
    const auto keep = [&page](u16 gap_begin, u16 gap_end) {
        if (gap_end - gap_begin > page.gap_end - page.gap_begin) {
            page.gap_begin = gap_begin;
            page.gap_end = gap_end;
        }
    };
    if (end <= page.dirty_begin) {
        keep(end, page.dirty_begin);
    } else if (begin >= page.dirty_end) {
        keep(page.dirty_end, begin);
    } else if (begin < page.gap_end && page.gap_begin < end) {
        const u16 left_end = std::max(begin, page.gap_begin);
        const u16 right_begin = std::min(end, page.gap_end);
        if (left_end - page.gap_begin >= page.gap_end - right_begin) {
            page.gap_end = left_end;
        } else {
            page.gap_begin = right_begin;
        }
    }
}

// Sorts ranges and joins those that overlap or touch.
void Merge(const std::vector<Pica::MemoryRange>& ranges, std::vector<Pica::MemoryRange>& out) {
    out.assign(ranges.begin(), ranges.end());
    std::sort(out.begin(), out.end(),
              [](const auto& a, const auto& b) { return a.addr < b.addr; });
    std::size_t kept = 0;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (kept > 0) {
            auto& last = out[kept - 1];
            const u64 last_end = static_cast<u64>(last.addr) + last.size;
            if (out[i].addr <= last_end) {
                const u64 end = std::max<u64>(last_end, static_cast<u64>(out[i].addr) + out[i].size);
                last.size = static_cast<u32>(end - last.addr);
                continue;
            }
        }
        out[kept++] = out[i];
    }
    out.resize(kept);
}

} // Anonymous namespace

PageTracker::PageTracker(Memory::MemorySystem& memory_, GpuQueue& queue_)
    : memory{memory_}, queue{queue_}, pages(TotalPages) {
    queue.SetBeforePush([this] { PushWritesBeside(); });
}

PageTracker::~PageTracker() {
    queue.SetBeforePush({});
}

std::optional<u32> PageTracker::Index(PAddr addr) const {
    for (const auto& region : regions) {
        if (addr >= region.base && addr - region.base < region.size) {
            return region.first_page + (addr - region.base) / PageSize;
        }
    }
    return std::nullopt;
}

PAddr PageTracker::Address(u32 index) const {
    for (const auto& region : regions) {
        if (index >= region.first_page && index < region.first_page + region.size / PageSize) {
            return region.base + (index - region.first_page) * PageSize;
        }
    }
    return 0;
}

std::pair<u16, u16> PageTracker::BytesInPage(u32 index, PAddr addr, u32 size) const {
    const u64 page = Address(index);
    const u64 begin = std::max<u64>(addr, page);
    const u64 end = std::min<u64>(static_cast<u64>(addr) + size, page + PageSize);
    return {static_cast<u16>(begin - page), static_cast<u16>(end - page)};
}

bool PageTracker::WrittenBytes(u32 index, PAddr addr, u32 size) const {
    const Page& page = pages[index];
    if (page.state != State::Dirty) {
        return false;
    }
    const auto [begin, end] = BytesInPage(index, addr, size);
    return begin < page.dirty_end && page.dirty_begin < end &&
           !(page.gap_begin <= begin && end <= page.gap_end) &&
           (page.dirty_blocks & Blocks(begin, end)) != 0;
}

bool PageTracker::ReadBytes(u32 index, PAddr addr, u32 size) const {
    const auto [begin, end] = BytesInPage(index, addr, size);
    return (pages[index].read_blocks & Blocks(begin, end)) != 0;
}

template <typename F>
void PageTracker::ForEachPage(PAddr addr, u32 size, F&& f) {
    if (size == 0) {
        return;
    }
    const u64 end = static_cast<u64>(addr) + size;
    for (u64 page = addr & ~static_cast<u64>(PageSize - 1); page < end; page += PageSize) {
        if (const auto index = Index(static_cast<PAddr>(page))) {
            f(*index);
        }
    }
}

// Pages first to last are contiguous in one region: they come from one guest access or range.
void PageTracker::SetTrapped(u32 first, u32 last, bool trapped) {
    stats.traps++;
    stats.trapped_pages += last - first + 1;
    memory.RasterizerMarkRegionCached(Address(first), (last - first + 1) * PageSize, trapped);
}

void PageTracker::Wait(u64 seq) {
    if (seq > queue.Completed()) {
        stats.waits++;
        queue.WaitFor(seq);
    }
}

void PageTracker::Queued(const Pica::Footprint& footprint, u64 seq) {
    const auto mark = [this, seq](const std::vector<Pica::MemoryRange>& ranges, State state) {
        Merge(ranges, merged);
        for (const auto& range : merged) {
            std::optional<u32> run_first;
            u32 run_last = 0;
            ForEachPage(range.addr, range.size, [&](u32 index) {
                Page& page = pages[index];
                const bool newly_trapped = page.state == State::Clean;
                const auto [begin, end] = BytesInPage(index, range.addr, range.size);
                if (state == State::Dirty) {
                    page.last_write = seq;
                    if (page.state != State::Dirty) {
                        page.dirty_blocks = Blocks(begin, end);
                        page.dirty_begin = begin;
                        page.dirty_end = end;
                        page.gap_begin = page.gap_end = 0;
                    } else {
                        MarkGap(page, begin, end);
                        page.dirty_blocks |= Blocks(begin, end);
                        page.dirty_begin = std::min(page.dirty_begin, begin);
                        page.dirty_end = std::max(page.dirty_end, end);
                    }
                } else {
                    page.last_read = std::max(page.last_read, seq);
                    page.read_blocks |= Blocks(begin, end);
                }
                if (page.state < state) {
                    page.state = state;
                }
                if (newly_trapped) {
                    if (run_first && run_last + 1 != index) {
                        SetTrapped(*run_first, run_last, true);
                        run_first.reset();
                    }
                    if (!run_first) {
                        run_first = index;
                    }
                    run_last = index;
                }
            });
            if (run_first) {
                SetTrapped(*run_first, run_last, true);
            }
        }
    };
    mark(footprint.reads, State::Shared);
    mark(footprint.writes, State::Dirty);
    if (!footprint.writes.empty()) {
        writes++;
    }
}

void PageTracker::GuestRead(PAddr addr, u32 size) {
    stats.guest_reads++;
    const u64 end = static_cast<u64>(addr) + size;
    if (held_writes == writes && addr >= held.first && end <= held.second) {
        return;
    }
    std::optional<u32> first;
    u32 last = 0;
    ForEachPage(addr, size, [&](u32 index) {
        if (WrittenBytes(index, addr, size)) {
            if (!first) {
                first = index;
            }
            last = index;
        }
    });
    if (!first) {
        return;
    }
    // The cache writes back what the read needs and returns how far around it memory then holds
    // all the GPU wrote, so that the reads after it, as of a frame the CPU walks, do not wait.
    held = {addr, end};
    stats.flushes++;
    Wait(queue.Push(Work::Flush{addr, size, false, &held}));
    held_writes = writes;
    u32 low = *first;
    u32 high = last;
    while (low > 0 && Address(low - 1) + PageSize == Address(low) &&
           pages[low - 1].state == State::Dirty) {
        low--;
    }
    while (high + 1 < TotalPages && Address(high) + PageSize == Address(high + 1) &&
           pages[high + 1].state == State::Dirty) {
        high++;
    }
    held.first = std::max<u64>(held.first, Address(low));
    held.second = std::min<u64>(held.second, static_cast<u64>(Address(high)) + PageSize);
    Superseded(static_cast<PAddr>(held.first), static_cast<u32>(held.second - held.first), true);
}

void PageTracker::Superseded(PAddr addr, u32 size, bool flushed) {
    ForEachPage(addr, size, [&](u32 index) {
        Page& page = pages[index];
        if (page.state != State::Dirty) {
            return;
        }
        // Bytes outside the written range hold nothing of the GPU's.
        const auto [first, last] = BytesInPage(index, addr, size);
        const u16 begin = first <= page.dirty_begin ? 0 : first;
        const u16 end = last >= page.dirty_end ? static_cast<u16>(PageSize) : last;
        const u64 blocks = page.dirty_blocks & FullBlocks(begin, end);
        page.dirty_blocks &= ~blocks;
        if (flushed) {
            page.read_blocks |= blocks;
        }
        if (page.dirty_blocks != 0) {
            return;
        }
        page.state = State::Shared;
        if (page.read_blocks == 0) {
            Untrap(index);
        }
    });
}

void PageTracker::Untrap(u32 index) {
    pages[index].state = State::Clean;
    SetTrapped(index, index, false);
}

bool PageTracker::HasDirty(PAddr addr, u32 size) {
    bool dirty = false;
    ForEachPage(addr, size, [&](u32 index) { dirty |= WrittenBytes(index, addr, size); });
    return dirty;
}

void PageTracker::GuestWrite(PAddr addr, u32 size) {
    stats.guest_writes++;
    std::optional<u32> first;
    u32 last = 0;
    bool dirty = false;
    bool beside = false;
    u64 last_reader = 0;
    bool trapped = false;
    ForEachPage(addr, size, [&](u32 index) {
        const Page& page = pages[index];
        if (page.state == State::Clean) {
            return;
        }
        trapped = true;
        const bool written = WrittenBytes(index, addr, size);
        if (!written && !ReadBytes(index, addr, size)) {
            return;
        }
        if (!first) {
            first = index;
        }
        last = index;
        dirty |= written;
        beside |= page.state == State::Dirty;
        last_reader = std::max(last_reader, page.last_read);
    });
    if (!first) {
        stats.writes_elsewhere += trapped;
        return;
    }
    if (beside) {
        // The GPU's bytes in these pages are not in memory yet, so only the bytes written change.
        // Writes between two pieces of work share one invalidation, queued before the second.
        stats.writes_beside++;
        if (dirty) {
            // Work queued before the write could still flush the GPU's bytes over the guest's.
            Wait(queue.Queued());
            AddBeside(addr, size);
            Superseded(addr, size, false);
            return;
        }
        if (copies == nullptr || last_reader <= queue.Completed()) {
            Wait(last_reader);
            AddBeside(addr, size);
            return;
        }
        // Queued work still reads these pages: it gets a copy of the bytes as they were.
        if (pending_beside.size() >= MaxBeside) {
            PushWritesBeside();
        }
        const u64 end = static_cast<u64>(addr) + size;
        bool overlaps = false;
        for (const auto& range : pending_beside) {
            const u64 range_end = static_cast<u64>(range.addr) + range.size;
            if (addr >= range.addr && end <= range_end) {
                return;
            }
            overlaps |= addr < range_end && range.addr < end;
        }
        if (overlaps) {
            // Part of it was written since the last work: queued after those writes, their copies
            // of the old bytes win over this one.
            const u64 seq = queue.Push(Work::Invalidate{addr, size});
            copies->Add(addr, {memory.GetPhysicalPointer(addr), size}, seq);
            return;
        }
        copies->Add(addr, {memory.GetPhysicalPointer(addr), size}, queue.Queued() + 1);
        AddBeside(addr, size);
        return;
    }
    // The blocks written are no longer the GPU's. A write as small as the CPU makes takes the
    // whole pages, as the cache drops the surfaces it touches, so the next writes do not trap.
    PAddr start = addr & ~(BlockSize - 1);
    u32 length = static_cast<u32>(
        ((static_cast<u64>(addr) + size + BlockSize - 1) & ~u64{BlockSize - 1}) - start);
    if (size <= 8 && Address(last) == Address(*first) + (last - *first) * PageSize) {
        start = Address(*first);
        length = (last - *first + 1) * PageSize;
    }
    if (copies != nullptr && last_reader > queue.Completed()) {
        stats.invalidates++;
        stats.copied_pages += last - *first + 1;
        const u64 seq = queue.Push(Work::Invalidate{start, length});
        copies->Add(start, {memory.GetPhysicalPointer(start), length}, seq);
    } else {
        Wait(last_reader);
        stats.invalidates++;
        queue.Push(Work::Invalidate{start, length});
    }
    std::optional<u32> run_first;
    u32 run_last = 0;
    for (u32 index = *first; index <= last; ++index) {
        Page& page = pages[index];
        if (page.state == State::Shared) {
            const auto [begin, end] = BytesInPage(index, start, length);
            page.read_blocks &= ~Blocks(begin, end);
        }
        if (page.state != State::Shared || page.read_blocks != 0) {
            if (run_first) {
                SetTrapped(*run_first, run_last, false);
                run_first.reset();
            }
            continue;
        }
        page.state = State::Clean;
        if (!run_first) {
            run_first = index;
        }
        run_last = index;
    }
    if (run_first) {
        SetTrapped(*run_first, run_last, false);
    }
}

void PageTracker::AddBeside(PAddr addr, u32 size) {
    const u64 end = static_cast<u64>(addr) + size;
    const std::size_t count = pending_beside.size();
    for (std::size_t i = count; i > 0 && i + 4 > count; --i) {
        auto& range = pending_beside[i - 1];
        const u64 range_end = static_cast<u64>(range.addr) + range.size;
        if (addr <= range_end && range.addr <= end) {
            const PAddr low = std::min(range.addr, addr);
            range.size = static_cast<u32>(std::max(range_end, end) - low);
            range.addr = low;
            return;
        }
    }
    if (count >= MaxBeside) {
        PushWritesBeside();
    }
    pending_beside.push_back({addr, size});
}

void PageTracker::PushWritesBeside() {
    if (pending_beside.empty()) {
        return;
    }
    std::vector<Pica::MemoryRange> ranges;
    Merge(pending_beside, ranges);
    pending_beside.clear();
    for (const auto& range : ranges) {
        stats.invalidates++;
        queue.Push(Work::Invalidate{range.addr, range.size});
    }
}

void PageTracker::Clear() {
    pending_beside.clear();
    writes++;
    std::optional<u32> run_first;
    u32 run_last = 0;
    for (u32 index = 0; index < TotalPages; ++index) {
        Page& page = pages[index];
        const bool trapped = page.state != State::Clean;
        page = {};
        if (!trapped) {
            continue;
        }
        if (run_first && (run_last + 1 != index || Address(index) != Address(run_last) + PageSize)) {
            SetTrapped(*run_first, run_last, false);
            run_first.reset();
        }
        if (!run_first) {
            run_first = index;
        }
        run_last = index;
    }
    if (run_first) {
        SetTrapped(*run_first, run_last, false);
    }
}

} // namespace VideoCore

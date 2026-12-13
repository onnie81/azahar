// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <array>
#include "common/logging/log.h"
#include "core/memory.h"
#include "video_core/gpu_queue.h"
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
    : memory{memory_}, queue{queue_}, pages(TotalPages) {}

PageTracker::~PageTracker() = default;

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
    const u64 completed = queue.Completed();
    ReleaseStreams(completed);
    const auto mark = [this, seq](const std::vector<Pica::MemoryRange>& ranges, State state) {
        Merge(ranges, merged);
        for (const auto& range : merged) {
            std::optional<u32> run_first;
            u32 run_last = 0;
            ForEachPage(range.addr, range.size, [&](u32 index) {
                Page& page = pages[index];
                const bool newly_trapped = page.state == State::Clean;
                if (state == State::Dirty) {
                    page.last_write = seq;
                    const auto [begin, end] = BytesInPage(index, range.addr, range.size);
                    if (page.state != State::Dirty) {
                        page.dirty_begin = begin;
                        page.dirty_end = end;
                    } else {
                        page.dirty_begin = std::min(page.dirty_begin, begin);
                        page.dirty_end = std::max(page.dirty_end, end);
                    }
                } else {
                    page.last_read = std::max(page.last_read, seq);
                }
                if (page.state < state) {
                    if (newly_trapped && state == State::Streamed) {
                        streamed.push_back(index);
                    }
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
    // Work that already ran reads nothing more of its streams.
    if (seq > completed) {
        mark(footprint.streams, State::Streamed);
    }
    mark(footprint.reads, State::Shared);
    mark(footprint.writes, State::Dirty);
}

void PageTracker::ReleaseStreams(u64 completed) {
    if (streamed.empty()) {
        return;
    }
    std::sort(streamed.begin(), streamed.end());
    streamed.erase(std::unique(streamed.begin(), streamed.end()), streamed.end());
    std::size_t kept = 0;
    std::optional<u32> run_first;
    u32 run_last = 0;
    for (const u32 index : streamed) {
        Page& page = pages[index];
        if (page.state != State::Streamed) {
            continue;
        }
        if (page.last_read > completed) {
            streamed[kept++] = index;
            continue;
        }
        stats.released++;
        page.state = State::Clean;
        if (run_first && run_last + 1 != index) {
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
    streamed.resize(kept);
}

void PageTracker::GuestRead(PAddr addr, u32 size) {
    stats.guest_reads++;
    std::optional<u32> first;
    u32 last = 0;
    ForEachPage(addr, size, [&](u32 index) {
        const Page& page = pages[index];
        if (page.state != State::Dirty) {
            return;
        }
        const auto [begin, end] = BytesInPage(index, addr, size);
        if (begin < page.dirty_end && page.dirty_begin < end) {
            if (!first) {
                first = index;
            }
            last = index;
        }
    });
    if (!first) {
        return;
    }
    // The flush runs after all work queued before it, the page's writers included.
    stats.flushes++;
    if (trace) {
        LOG_INFO(HW_GPU, "trace flush read {:08X}+{:X} page {:08X} writer {} completed {}", addr,
                 size, Address(*first), pages[*first].last_write, queue.Completed());
    }
    Wait(queue.Push(Work::Flush{Address(*first), (last - *first + 1) * PageSize, false}));
    for (u32 index = *first; index <= last; ++index) {
        if (pages[index].state == State::Dirty) {
            pages[index].state = State::Shared;
        }
    }
}

void PageTracker::GuestWrite(PAddr addr, u32 size) {
    stats.guest_writes++;
    std::optional<u32> first;
    u32 last = 0;
    bool dirty = false;
    bool shared = false;
    u64 last_reader = 0;
    ForEachPage(addr, size, [&](u32 index) {
        const Page& page = pages[index];
        if (page.state == State::Clean) {
            return;
        }
        if (!first) {
            first = index;
        }
        last = index;
        dirty |= page.state == State::Dirty;
        shared |= page.state == State::Shared;
        last_reader = std::max(last_reader, page.last_read);
    });
    if (!first) {
        return;
    }
    const PAddr start = Address(*first);
    const u32 length = (last - *first + 1) * PageSize;
    if (dirty) {
        // Keeps the GPU's data around the bytes the guest writes, and covers every queued reader.
        stats.flushes++;
        if (trace) {
            LOG_INFO(HW_GPU, "trace flush write {:08X}+{:X} reader {} completed {}", addr, size,
                     last_reader, queue.Completed());
        }
        Wait(queue.Push(Work::Flush{start, length, true}));
    } else {
        if (trace && last_reader > queue.Completed()) {
            LOG_INFO(HW_GPU, "trace wait write {:08X}+{:X} shared {} reader {} completed {}", addr,
                     size, shared, last_reader, queue.Completed());
        }
        Wait(last_reader);
        if (shared) {
            stats.invalidates++;
            queue.Push(Work::Invalidate{start, length});
        }
    }
    std::optional<u32> run_first;
    u32 run_last = 0;
    for (u32 index = *first; index <= last; ++index) {
        Page& page = pages[index];
        if (page.state == State::Clean) {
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

void PageTracker::Clear() {
    streamed.clear();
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

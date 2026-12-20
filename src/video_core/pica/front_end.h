// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <array>
#include <functional>
#include <optional>
#include <vector>
#include "common/common_types.h"
#include "video_core/pica/pica_core.h"
#include "video_core/pica/regs_internal.h"

namespace Memory {
class MemorySystem;
}

namespace Pica {

/// A range of guest physical memory.
struct MemoryRange {
    PAddr addr;
    u32 size;
};

/// The guest memory a GPU operation reads and writes. Streams are read while the work runs and
/// never kept, like vertex and index arrays; reads may stay in the GPU's caches.
struct Footprint {
    std::vector<MemoryRange> reads;
    std::vector<MemoryRange> streams;
    std::vector<MemoryRange> writes;

    void AddRead(PAddr addr, u32 size);
    void AddStream(PAddr addr, u32 size);
    void AddWrite(PAddr addr, u32 size);
    void Clear() {
        reads.clear();
        streams.clear();
        writes.clear();
    }
};

/**
 * The guest's side of command lists. It walks each list with the same walker as PicaCore, so it
 * holds the same registers and counts the same commands, and finds what the guest can observe
 * without drawing: the P3D interrupts with their delays, the list segments the GPU reads and the
 * guest memory every draw reads and writes.
 */
class FrontEnd {
public:
    /// Called before the front end reads guest memory, so the GPU writes back what it holds.
    using GuestReadHook = std::function<void(PAddr addr, u32 size)>;

    /// The front end walks lists over the guest's register file, regs.
    FrontEnd(Memory::MemorySystem& memory, RegsInternal& regs, GuestReadHook guest_read);

    using Segment = PicaCore::ListSegment;

    struct ListWalk {
        std::vector<Segment> segments;
        Footprint footprint;
        std::vector<u64> interrupt_delays;
        u32 draws = 0;

        void Clear();
    };

    /// Walks the command list at addr, adding what it finds to walk.
    void WalkList(PAddr addr, u32 size, ListWalk& walk);

    /// Takes the pending delay of the back end, as after a state load.
    void Reset(const DelayGenerator& delay);

    /// With the GPU thread off, PicaCore walks the list over the registers the front end reads
    /// and reports here what the front end would find walking it first.
    void BeginInPlace(PAddr addr, u32 size, ListWalk& walk);
    void InterruptInPlace(u64 delay) {
        walk->interrupt_delays.push_back(delay);
    }
    /// A draw, with the DrawMemoryRegs written since the last one.
    void DrawInPlace(u32 stale_regs);
    /// A draw triggered by its register, not by an immediate mode vertex.
    void DrawTriggeredInPlace() {
        if (track_drawn_targets) {
            TrackDrawnTarget();
        }
    }
    void JumpInPlace(u32 index, PicaCore::CommandList& list);

    /// Whether walks find the vertex and index arrays of draws, which work that runs at once
    /// reads in place.
    void SetStreams(bool on) {
        with_streams = on;
    }

    /// A render target used by recent draws (VideoCore::RightEyeDisabler).
    struct DrawnTarget {
        PAddr color_buffer{};
        u32 color_buffer_size{};
        u32 stride{};
        s32 height{};
        PAddr depth_buffer{};
        u32 viewport_height{};
        s32 viewport_y{};
        s32 viewport_rows{};
    };

    /// Draws are only tracked while enabled.
    void SetTrackDrawnTargets(bool enable);

    std::optional<DrawnTarget> FindDrawnTarget(PAddr address) const;

private:
    friend class CommandWalker<FrontEnd>;
    PicaCore::CommandList& List() {
        return cmd_list;
    }
    RegsInternal& RegFile() {
        return regs;
    }
    DelayGenerator& Delay() {
        return delay;
    }
    void MarkDirty(u32 id) {
        MarkDirtyRange(id, 1);
    }
    void MarkDirtyRange(u32 id, u32 count) {
        Stale(DrawMemoryRegs(id, count));
    }
    void Stale(u32 regs_written) {
        framebuffers_added &= (regs_written & 1) == 0;
        textures_added &= (regs_written & 2) == 0;
    }
    bool Debugging() const {
        return false;
    }
    void OnRegWritten(u32, u32) {}
    void OnRegProcessed(u32) {}
    void HandleSpecialReg(u32 id, u32 value, bool& stop_requested);
    void HandleSpecialRegBatch(u32 id, const u32* values, u32 count);

    void Jump(u32 index);
    void SubmitImmediate();
    void AddDraw(bool is_indexed);
    void AddFramebuffers();
    void AddTextures();
    void AddVertexArrays(bool is_indexed);
    void TrackDrawnTarget();

    Memory::MemorySystem& memory;
    RegsInternal& regs;
    GuestReadHook guest_read;
    DelayGenerator delay{};
    PicaCore::CommandList cmd_list{};
    ListWalk* walk = nullptr;
    u32 immediate_words = 0;
    /// Whether the walk has the framebuffers and textures of the current registers.
    bool framebuffers_added = false;
    bool textures_added = false;
    bool with_streams = true;
    std::vector<u32> invalid_list;
    bool track_drawn_targets = false;
    std::array<DrawnTarget, 8> drawn_targets{};
    u32 last_drawn_target = 0;
};

} // namespace Pica

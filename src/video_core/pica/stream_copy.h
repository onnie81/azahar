// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <vector>
#include "common/common_types.h"
#include "video_core/pica/front_end.h"

namespace Memory {
class MemorySystem;
}

namespace Pica {

/**
 * The vertex and index arrays of a command list, copied when the guest queues it. The GPU reads
 * them as they were then, so the guest may write them again before the GPU has drawn.
 */
class StreamCopy {
public:
    StreamCopy() = default;
    ~StreamCopy();
    StreamCopy(StreamCopy&&) noexcept = default;
    StreamCopy& operator=(StreamCopy&&) noexcept = default;
    StreamCopy(const StreamCopy&) = delete;
    StreamCopy& operator=(const StreamCopy&) = delete;

    void Copy(Memory::MemorySystem& memory, const std::vector<MemoryRange>& ranges);

    /// The copy of [addr, addr + size), or nullptr when no copied range holds all of it.
    const u8* Find(PAddr addr, u32 size) const;

    std::size_t Size() const {
        return bytes.size();
    }

private:
    struct Range {
        PAddr addr;
        u32 size;
        std::size_t offset;
    };
    std::vector<Range> ranges;
    std::vector<u8> bytes;
};

/// While it lives, the stream reads of this thread come from the copy.
class StreamCopyScope {
public:
    explicit StreamCopyScope(const StreamCopy* copy);
    ~StreamCopyScope();

    StreamCopyScope(const StreamCopyScope&) = delete;
    StreamCopyScope& operator=(const StreamCopyScope&) = delete;

private:
    const StreamCopy* previous;
};

/// The copy in scope of [addr, addr + size), or nullptr.
const u8* CopiedStream(PAddr addr, u32 size);

/// [addr, addr + size) of a vertex or index array: the copy in scope, else guest memory.
const u8* StreamPointer(Memory::MemorySystem& memory, PAddr addr, u32 size);

} // namespace Pica

// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <mutex>
#include "core/memory.h"
#include "video_core/pica/stream_copy.h"

namespace Pica {

namespace {

thread_local const StreamCopy* current_copy = nullptr;

// Buffers of finished copies, kept so that a new copy writes to memory already mapped.
class BufferPool {
public:
    std::vector<u8> Take() {
        std::scoped_lock lock{mutex};
        if (buffers.empty()) {
            return {};
        }
        std::vector<u8> buffer = std::move(buffers.back());
        buffers.pop_back();
        kept_bytes -= buffer.capacity();
        return buffer;
    }

    void Give(std::vector<u8>&& buffer) {
        constexpr std::size_t MaxKeptBytes = 64 << 20;
        if (buffer.capacity() == 0) {
            return;
        }
        buffer.clear();
        std::scoped_lock lock{mutex};
        if (kept_bytes + buffer.capacity() > MaxKeptBytes) {
            return;
        }
        kept_bytes += buffer.capacity();
        buffers.push_back(std::move(buffer));
    }

private:
    std::mutex mutex;
    std::vector<std::vector<u8>> buffers;
    std::size_t kept_bytes = 0;
};

BufferPool pool;

} // Anonymous namespace

StreamCopy::~StreamCopy() {
    pool.Give(std::move(bytes));
}

void StreamCopy::Copy(Memory::MemorySystem& memory, const std::vector<MemoryRange>& input) {
    std::vector<MemoryRange> merged(input.begin(), input.end());
    std::sort(merged.begin(), merged.end(),
              [](const auto& a, const auto& b) { return a.addr < b.addr; });
    std::size_t kept = 0;
    for (const auto& range : merged) {
        if (kept > 0) {
            auto& last = merged[kept - 1];
            const u64 last_end = static_cast<u64>(last.addr) + last.size;
            if (range.addr <= last_end) {
                const u64 end = std::max<u64>(last_end, static_cast<u64>(range.addr) + range.size);
                last.size = static_cast<u32>(end - last.addr);
                continue;
            }
        }
        merged[kept++] = range;
    }
    merged.resize(kept);

    ranges.clear();
    bytes.clear();
    if (bytes.capacity() == 0) {
        bytes = pool.Take();
    }
    std::size_t total = 0;
    for (const auto& range : merged) {
        total += range.size;
    }
    bytes.reserve(total);
    for (const auto& range : merged) {
        const u8* head = memory.GetPhysicalPointer(range.addr);
        if (range.size == 0 || head == nullptr ||
            memory.GetPhysicalPointer(range.addr + range.size - 1) != head + range.size - 1) {
            continue;
        }
        ranges.push_back({range.addr, range.size, bytes.size()});
        bytes.insert(bytes.end(), head, head + range.size);
    }
}

const u8* StreamCopy::Find(PAddr addr, u32 size) const {
    auto it = std::upper_bound(ranges.begin(), ranges.end(), addr,
                               [](PAddr a, const Range& range) { return a < range.addr; });
    if (it == ranges.begin()) {
        return nullptr;
    }
    --it;
    if (static_cast<u64>(addr) + size > static_cast<u64>(it->addr) + it->size) {
        return nullptr;
    }
    return bytes.data() + it->offset + (addr - it->addr);
}

StreamCopyScope::StreamCopyScope(const StreamCopy* copy) : previous{current_copy} {
    current_copy = copy;
}

StreamCopyScope::~StreamCopyScope() {
    current_copy = previous;
}

const u8* CopiedStream(PAddr addr, u32 size) {
    return current_copy ? current_copy->Find(addr, size) : nullptr;
}

const u8* StreamPointer(Memory::MemorySystem& memory, PAddr addr, u32 size) {
    if (const u8* copied = CopiedStream(addr, size)) {
        return copied;
    }
    return memory.GetPhysicalPointer(addr);
}

} // namespace Pica

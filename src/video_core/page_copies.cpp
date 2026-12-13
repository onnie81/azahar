// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <cstring>
#include "video_core/page_copies.h"

namespace VideoCore {

namespace {

thread_local const PageCopies* current_copies = nullptr;
thread_local u64 current_seq = 0;

} // Anonymous namespace

void PageCopies::Add(PAddr addr, std::span<const u8> bytes, u64 until) {
    std::unique_lock lock{mutex};
    copies.push_back({addr, until, std::vector<u8>(bytes.begin(), bytes.end())});
    count = copies.size();
}

void PageCopies::Retire(u64 seq) {
    if (count == 0) {
        return;
    }
    std::unique_lock lock{mutex};
    std::erase_if(copies, [seq](const Copy& copy) { return copy.until <= seq; });
    count = copies.size();
}

bool PageCopies::Empty() const {
    return count == 0;
}

PageCopies::Read::Read(const PageCopies* copies, u64 seq, PAddr addr, std::span<u8> live)
    : bytes{live} {
    if (copies == nullptr) {
        return;
    }
    lock = std::shared_lock{copies->mutex};
    const u64 end = static_cast<u64>(addr) + live.size();
    // A page written twice has a copy per write: the work sees the oldest one made after it.
    std::vector<const Copy*> applied;
    for (const Copy& copy : copies->copies) {
        const u64 copy_end = static_cast<u64>(copy.addr) + copy.bytes.size();
        if (copy.until <= seq || copy.addr >= end || copy_end <= addr) {
            continue;
        }
        applied.push_back(&copy);
    }
    if (applied.empty()) {
        return;
    }
    std::sort(applied.begin(), applied.end(),
              [](const Copy* a, const Copy* b) { return a->until > b->until; });
    patched.assign(live.begin(), live.end());
    for (const Copy* copy : applied) {
        const u64 from = std::max<u64>(copy->addr, addr);
        const u64 to = std::min<u64>(static_cast<u64>(copy->addr) + copy->bytes.size(), end);
        std::memcpy(patched.data() + (from - addr), copy->bytes.data() + (from - copy->addr),
                    to - from);
    }
    bytes = patched;
}

PageCopiesScope::PageCopiesScope(const PageCopies* copies, u64 seq)
    : previous_copies{current_copies}, previous_seq{current_seq} {
    current_copies = copies;
    current_seq = seq;
}

PageCopiesScope::~PageCopiesScope() {
    current_copies = previous_copies;
    current_seq = previous_seq;
}

PageCopies::Read ReadForUpload(PAddr addr, std::span<u8> live) {
    return PageCopies::Read{current_copies, current_seq, addr, live};
}

} // namespace VideoCore

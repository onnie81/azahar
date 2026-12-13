// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <vector>
#include "common/common_types.h"

namespace VideoCore {

/**
 * Guest pages as they were before the guest wrote them while queued GPU work still read them.
 * The guest copies the pages instead of waiting; the work queued before the write reads the copy
 * when it uploads from those pages, and the copy goes once the work after the write has started.
 */
class PageCopies {
public:
    /// Guest: copies [addr, addr + size) for the work numbered below until. Returns once no upload
    /// reads guest memory, so the guest may write the pages.
    void Add(PAddr addr, std::span<const u8> bytes, u64 until);

    /// Host: drops the copies no work numbered seq or later reads.
    void Retire(u64 seq);

    bool Empty() const;

    /// Host, for the work numbered seq: [addr, addr + live.size()) as that work sees it.
    class Read {
    public:
        Read(const PageCopies* copies, u64 seq, PAddr addr, std::span<u8> live);
        std::span<u8> Bytes() const {
            return bytes;
        }

    private:
        std::shared_lock<std::shared_mutex> lock;
        std::vector<u8> patched;
        std::span<u8> bytes;
    };

private:
    struct Copy {
        PAddr addr;
        u64 until;
        std::vector<u8> bytes;
    };
    mutable std::shared_mutex mutex;
    std::vector<Copy> copies;
    std::atomic<std::size_t> count = 0;
};

/// While it lives, uploads on this thread read guest memory as the work numbered seq sees it.
class PageCopiesScope {
public:
    PageCopiesScope(const PageCopies* copies, u64 seq);
    ~PageCopiesScope();

    PageCopiesScope(const PageCopiesScope&) = delete;
    PageCopiesScope& operator=(const PageCopiesScope&) = delete;

private:
    const PageCopies* previous_copies;
    u64 previous_seq;
};

/// [addr, addr + live.size()) as the work in scope sees it; live when no copy applies.
PageCopies::Read ReadForUpload(PAddr addr, std::span<u8> live);

} // namespace VideoCore

// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <memory>
#include <span>
#include <string_view>
#include "common/common_types.h"
#include "video_core/pica/front_end.h"

namespace Memory {
class MemorySystem;
}

namespace VideoCore {

/**
 * Test aid for the GPU front end, enabled with AZAHAR_GPU_AUDIT on x86-64 Linux: while a GPU
 * operation runs, guest memory outside the footprint the front end found for it is protected,
 * and every access the operation makes there is logged. Pages earlier GPU work wrote stay open,
 * as the rasterizer cache may write back their data at any time.
 */
class GpuAccessAudit {
public:
    explicit GpuAccessAudit(Memory::MemorySystem& memory);
    ~GpuAccessAudit();

    static bool Enabled();

    void Begin(const Pica::Footprint& footprint, std::span<const Pica::MemoryRange> extra_reads);
    void End(std::string_view what);

    /// Called from the fault handler: records an access and opens its page.
    bool Handle(u8* addr, bool write);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace VideoCore

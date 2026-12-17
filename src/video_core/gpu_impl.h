// Copyright 2023-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <atomic>
#include <deque>
#include <optional>

#include "common/archives.h"
#include "common/microprofile.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/hle/service/gsp/gsp_gpu.h"
#include "core/hle/service/plgldr/plgldr.h"
#include "video_core/debug_utils/debug_utils.h"
#include "video_core/gpu.h"
#include "video_core/gpu_access_audit.h"
#include "video_core/gpu_debugger.h"
#include "video_core/gpu_queue.h"
#include "video_core/page_copies.h"
#include "video_core/page_tracker.h"
#include "video_core/pica/front_end.h"
#include "video_core/pica/pica_core.h"
#include "video_core/pica/regs_lcd.h"
#include "video_core/renderer_base.h"
#include "video_core/renderer_software/sw_blitter.h"
#include "video_core/right_eye_disabler.h"
#include "video_core/video_core.h"

namespace VideoCore {
struct GPU::Impl {
    Core::Timing& timing;
    Core::System& system;
    Memory::MemorySystem& memory;
    std::shared_ptr<Pica::DebugContext> debug_context;
    Pica::PicaCore pica;
    GraphicsDebugger gpu_debugger;
    std::unique_ptr<RendererBase> renderer;
    RasterizerInterface* rasterizer;
    std::unique_ptr<SwRenderer::SwBlitter> sw_blitter;
    Core::TimingEventType* vblank_event;
    Service::GSP::InterruptHandler signal_interrupt;

    // The guest's side of the GPU: the registers as the guest sees them and the front end that
    // walks command lists over them. PicaCore keeps its own registers for drawing.
    Pica::PicaCore::Regs regs{};
    Pica::RegsLcd regs_lcd{};
    /// With the GPU thread off PicaCore walks lists in guest memory itself, and the front end
    /// reads PicaCore's registers. The access audit needs the front end's own walk.
    bool in_place;
    Pica::FrontEnd front_end;
    Pica::FrontEnd::ListWalk walk;
    GpuQueue queue;
    PageTracker tracker;
    std::unique_ptr<GpuAccessAudit> audit;
    u64 presents = 0;
    u64 stream_bytes = 0;
    u64 guest_copies = 0;
    PageCopies page_copies;
    u64 walk_us = 0;
    std::atomic<u64> host_presents = 0;
    /// Threaded mode: presents the guest may queue past the host's, when the environment sets it.
    std::optional<u64> frames_ahead_override;
    std::deque<u64> queued_presents; ///< Threaded mode: the queue numbers of those presents.

    explicit Impl(Core::System& system, Frontend::EmuWindow& emu_window,
                  Frontend::EmuWindow* secondary_window, GpuMode mode)
        : timing{system.CoreTiming()}, system{system}, memory{system.Memory()},
          debug_context{Pica::g_debug_context}, pica{memory, debug_context},
          renderer{VideoCore::CreateRenderer(emu_window, secondary_window, pica, system)},
          rasterizer{renderer->Rasterizer()},
          sw_blitter{std::make_unique<SwRenderer::SwBlitter>(memory, rasterizer)},
          regs{pica.regs}, regs_lcd{pica.regs_lcd},
          in_place{mode == GpuMode::Off && !GpuAccessAudit::Enabled()},
          front_end{memory, in_place ? pica.regs.internal : regs.internal,
                    [this](PAddr addr, u32 size) { tracker.GuestRead(addr, size); }},
          queue{mode, [this](GpuWork& work) { Run(work); }}, tracker{memory, queue} {}
    ~Impl() = default;

    /// Runs one item of GPU work, on the host.
    void Run(GpuWork& work);
};
} // namespace VideoCore

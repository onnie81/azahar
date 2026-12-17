// Copyright 2023-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <type_traits>
#include "common/alignment.h"
#include "common/archives.h"
#include "common/hacks/hack_manager.h"
#include "common/microprofile.h"
#include "common/scope_exit.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/hle/service/gsp/gsp_gpu.h"
#include "core/hle/service/plgldr/plgldr.h"
#include "core/loader/loader.h"
#include "video_core/debug_utils/debug_utils.h"
#include "common/overlay_counters.h"
#include "video_core/gpu.h"
#include "video_core/gpu_access_audit.h"
#include "video_core/gpu_debugger.h"
#include "video_core/gpu_impl.h"
#include "video_core/pica/pica_core.h"
#include "video_core/pica/regs_lcd.h"
#include "video_core/renderer_base.h"
#include "video_core/renderer_software/sw_blitter.h"
#include "video_core/right_eye_disabler.h"
#include "video_core/video_core.h"

namespace VideoCore {

constexpr VAddr VADDR_LCD = 0x1ED02000;
constexpr VAddr VADDR_GPU = 0x1EF00000;

class DelayGenerator {
private:
    DelayGenerator() = default;

    // Average transfer speed based on measurements taken from real
    // hardware. 4 different modes have been taken into consideration:
    // RAM -> RAM, RAM -> VRAM, VRAM -> RAM and VRAM -> VRAM.
    // Furthermore, measurements are split into DMA transfers and tex
    // copies. For simplicity, we will assume fills are as fast as
    // texture copies.

    static constexpr double mibps_to_ns_per_byte(double mib_per_sec) {
        return 1'000'000'000.0 / (mib_per_sec * 1024.0 * 1024.0);
    }

    static constexpr std::array<std::array<double, 4>, 2> speed_mibps = {
        {{
             190.0, // DMA RAMTORAM
             310.0, // DMA RAMTOVRAM
             380.0, // DMA VRAMTORAM
             380.0, // DMA VRAMTOVRAM
         },
         {
             450.0,  // TEX RAMTORAM
             3100.0, // TEX RAMTOVRAM
             5400.0, // TEX VRAMTORAM
             5400.0, // TEX VRAMTOVRAM
         }}};

public:
    enum class CopyMode {
        RAMTORAM,
        RAMTOVRAM,
        VRAMTORAM,
        VRAMTOVRAM,
    };

    static CopyMode GetCopyMode(bool input_vram, bool output_vram) {
        if (!input_vram && !output_vram) {
            return CopyMode::RAMTORAM;
        } else if (!input_vram && output_vram) {
            return CopyMode::RAMTOVRAM;
        } else if (input_vram && !output_vram) {
            return CopyMode::VRAMTORAM;
        } else {
            return CopyMode::VRAMTOVRAM;
        }
    }

    static u64 CalculateDelayNanoseconds(CopyMode mode, bool is_textre, size_t size) {
        double base_ns_per_byte =
            mibps_to_ns_per_byte(speed_mibps[is_textre][static_cast<u32>(mode)]);

        return static_cast<u64>(size * base_ns_per_byte);
    }
};

namespace {

Pica::Footprint FillFootprint(const Pica::MemoryFillConfig& config) {
    Pica::Footprint footprint;
    footprint.AddWrite(config.GetStartAddress(), config.GetEndAddress() - config.GetStartAddress());
    return footprint;
}

// The span a texture copy covers on one side: rows of width bytes, each followed by a gap.
u32 TextureCopySpan(u32 size, u32 width, u32 gap) {
    if (gap == 0 || width == 0) {
        return size;
    }
    return (size + width - 1) / width * (width + gap);
}

/// Does a texture copy in guest memory, as the software blitter would, when no GPU work holds
/// newer data of its source or destination; then the guest never waits on GPU work to read what
/// it copied. False leaves the copy to the queue.
bool GuestTextureCopy(Memory::MemorySystem& memory, PageTracker& tracker,
                      const Pica::DisplayTransferConfig& config) {
    const u32 size = Common::AlignDown(config.texture_copy.size, 16);
    const u32 input_gap = config.texture_copy.input_gap * 16;
    const u32 output_gap = config.texture_copy.output_gap * 16;
    const u32 input_width = input_gap == 0 ? size : config.texture_copy.input_width * 16;
    const u32 output_width = output_gap == 0 ? size : config.texture_copy.output_width * 16;
    if (size == 0 || input_width == 0 || output_width == 0) {
        return false;
    }
    const PAddr src = config.GetPhysicalInputAddress();
    const PAddr dst = config.GetPhysicalOutputAddress();
    const u32 src_span = TextureCopySpan(size, input_width, input_gap);
    const u32 dst_span = TextureCopySpan(size, output_width, output_gap);
    u8* const src_pointer = memory.GetPhysicalPointer(src);
    u8* const dst_pointer = memory.GetPhysicalPointer(dst);
    if (src_pointer == nullptr || dst_pointer == nullptr ||
        memory.GetPhysicalPointer(src + src_span - 1) != src_pointer + src_span - 1 ||
        memory.GetPhysicalPointer(dst + dst_span - 1) != dst_pointer + dst_span - 1 ||
        tracker.HasDirty(src, src_span) || tracker.HasDirty(dst, dst_span)) {
        return false;
    }
    tracker.GuestRead(src, src_span);
    tracker.GuestWrite(dst, dst_span);

    const u8* in = src_pointer;
    u8* out = dst_pointer;
    u32 remaining = size;
    u32 remaining_input = input_width;
    u32 remaining_output = output_width;
    while (remaining > 0) {
        const u32 chunk = std::min({remaining_input, remaining_output, remaining});
        std::memmove(out, in, chunk);
        in += chunk;
        out += chunk;
        remaining_input -= chunk;
        remaining_output -= chunk;
        remaining -= chunk;
        if (remaining_input == 0) {
            remaining_input = input_width;
            in += input_gap;
        }
        if (remaining_output == 0) {
            remaining_output = output_width;
            out += output_gap;
        }
    }
    return true;
}

Pica::Footprint TransferFootprint(const Pica::DisplayTransferConfig& config) {
    Pica::Footprint footprint;
    if (config.is_texture_copy) {
        const u32 size = Common::AlignDown(config.texture_copy.size, 16);
        footprint.AddRead(config.GetPhysicalInputAddress(),
                          TextureCopySpan(size, config.texture_copy.input_width * 16,
                                          config.texture_copy.input_gap * 16));
        footprint.AddWrite(config.GetPhysicalOutputAddress(),
                           TextureCopySpan(size, config.texture_copy.output_width * 16,
                                           config.texture_copy.output_gap * 16));
    } else {
        footprint.AddRead(config.GetPhysicalInputAddress(),
                          config.input_width * config.input_height *
                              Pica::BytesPerPixel(config.input_format));
        // A scaled transfer writes a half or a quarter of the output size, and a flipped one with
        // cropped input lines starts further on, as the software blitter writes them.
        const u32 bpp = Pica::BytesPerPixel(config.output_format);
        const u32 width = config.output_width >> (config.scaling != config.NoScale ? 1 : 0);
        const u32 height = config.output_height >> (config.scaling == config.ScaleXY ? 1 : 0);
        const u32 skew = config.flip_vertically && config.crop_input_lines
                             ? (config.input_width - config.output_width) *
                                   (config.output_height - 1) * bpp
                             : 0;
        footprint.AddWrite(config.GetPhysicalOutputAddress(), skew + width * height * bpp);
    }
    return footprint;
}

Pica::Footprint PresentFootprint(const Pica::PicaCore::Regs& regs) {
    Pica::Footprint footprint;
    for (u32 screen = 0; screen < 2; ++screen) {
        const auto& fb = regs.framebuffer_config[screen];
        const u32 size = fb.stride * fb.height;
        footprint.AddRead(fb.active_fb == 0 ? fb.address_left1 : fb.address_left2, size);
        if (screen == 0) {
            footprint.AddRead(fb.active_fb == 0 ? fb.address_right1 : fb.address_right2, size);
        }
    }
    return footprint;
}

// AZAHAR_GPU_MODE (off, deferred or threaded) overrides the setting, for testing.
GpuMode ModeFromSettings() {
    if (const char* mode = std::getenv("AZAHAR_GPU_MODE")) {
        const std::string_view name{mode};
        return name == "deferred"   ? GpuMode::Deferred
               : name == "threaded" ? GpuMode::Threaded
                                    : GpuMode::Off;
    }
    return Settings::values.gpu_thread.GetValue() ? GpuMode::Threaded : GpuMode::Off;
}

// The registers before the internal ones are set by the guest alone.
constexpr std::size_t GuestOnlyRegs = GPU_REG_INDEX(internal);

} // Anonymous namespace

MICROPROFILE_DEFINE(GPU_DisplayTransfer, "GPU", "DisplayTransfer", MP_RGB(100, 100, 255));
MICROPROFILE_DEFINE(GPU_CmdlistProcessing, "GPU", "Cmdlist Processing", MP_RGB(100, 255, 100));

GPU::GPU(Core::System& system, Frontend::EmuWindow& emu_window,
         Frontend::EmuWindow* secondary_window)
    : right_eye_disabler{std::make_unique<RightEyeDisabler>(*this)},
      impl{std::make_unique<Impl>(system, emu_window, secondary_window, ModeFromSettings())} {
    impl->vblank_event = impl->timing.RegisterEvent(
        "GPU::VBlankCallback",
        [this](uintptr_t user_data, s64 cycles_late) { VBlankCallback(user_data, cycles_late); });
    impl->timing.ScheduleEvent(FRAME_TICKS, impl->vblank_event);
    if (impl->queue.Mode() != GpuMode::Off) {
        impl->tracker.SetCopies(&impl->page_copies);
    }
    impl->pica.measure = std::getenv("AZAHAR_GPU_STATS") != nullptr;
    if (const char* ahead = std::getenv("AZAHAR_GPU_FRAMES_AHEAD")) {
        impl->frames_ahead_override = std::strtoul(ahead, nullptr, 10);
    }

    // Bind the rasterizer to the PICA GPU
    impl->pica.BindRasterizer(impl->rasterizer);
    impl->front_end.Reset(impl->pica.PendingDelay());
    if (GpuAccessAudit::Enabled()) {
        impl->audit = std::make_unique<GpuAccessAudit>(impl->memory);
    }
    impl->front_end.SetStreams(impl->queue.Mode() != GpuMode::Off || impl->audit);
}

GPU::~GPU() = default;

void GPU::Impl::Run(GpuWork& work) {
    const u64 seq = queue.Completed() + 1;
    const PageCopiesScope copies_scope{queue.Mode() != GpuMode::Off ? &page_copies : nullptr, seq};
    SCOPE_EXIT({ page_copies.Retire(seq + 1); });
    std::visit(
        [this](auto& item) {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, Work::CommandList>) {
                if (audit) {
                    std::vector<Pica::MemoryRange> lists;
                    for (const auto& segment : item.segments) {
                        lists.push_back(
                            {segment.addr, static_cast<u32>(segment.words.size() * sizeof(u32))});
                    }
                    audit->Begin(item.footprint, lists);
                }
                if (queue.Mode() == GpuMode::Off) {
                    // Vertex arrays are read in place
                    rasterizer->CompleteDownloads();
                }
                const Pica::StreamCopyScope streams{&item.streams};
                pica.ProcessCmdList(item.segments, item.skip);
                if (audit) {
                    audit->End("command list");
                }
            } else if constexpr (std::is_same_v<T, Work::Fill>) {
                if (audit) {
                    audit->Begin(FillFootprint(item.config), {});
                }
                if (!rasterizer->AccelerateFill(item.config)) {
                    rasterizer->CompleteDownloads();
                    sw_blitter->MemoryFill(item.config);
                }
                if (audit) {
                    audit->End("fill");
                }
            } else if constexpr (std::is_same_v<T, Work::Transfer>) {
                const auto& config = item.config;
                if (audit) {
                    audit->Begin(TransferFootprint(config), {});
                }
                if (config.is_texture_copy) {
                    if (!rasterizer->AccelerateTextureCopy(config)) {
                        rasterizer->CompleteDownloads();
                        sw_blitter->TextureCopy(config);
                    }
                } else if (item.allowed) {
                    if (!rasterizer->AccelerateDisplayTransfer(config)) {
                        rasterizer->CompleteDownloads();
                        sw_blitter->DisplayTransfer(config);
                    }
                }
                if (audit) {
                    audit->End(config.is_texture_copy ? "texture copy" : "display transfer");
                }
            } else if constexpr (std::is_same_v<T, Work::Present>) {
                std::copy(item.framebuffers.begin(), item.framebuffers.end(),
                          pica.regs.framebuffer_config);
                pica.regs_lcd = item.lcd;
                if (audit) {
                    audit->Begin(PresentFootprint(pica.regs), {});
                }
                renderer->SwapBuffers();
                host_presents++;
                if (audit) {
                    audit->End("present");
                }
            } else if constexpr (std::is_same_v<T, Work::Flush>) {
                if (item.invalidate) {
                    rasterizer->FlushAndInvalidateRegion(item.addr, item.size);
                } else if (item.held) {
                    *item.held = rasterizer->FlushForRead(item.addr, item.size);
                } else {
                    rasterizer->FlushRegion(item.addr, item.size);
                }
            } else if constexpr (std::is_same_v<T, Work::Invalidate>) {
                rasterizer->InvalidateRegion(item.addr, item.size);
            } else if constexpr (std::is_same_v<T, Work::Call>) {
                item.function();
            }
        },
        work);
}

void GPU::Drain() {
    impl->queue.Drain();
}

GpuMode GPU::Mode() const {
    return impl->queue.Mode();
}

void GPU::RunHost(const std::function<bool()>& done, bool drain) {
    impl->queue.RunHost(done, drain);
}

void GPU::WakeHost() {
    impl->queue.Wake();
}

u64 GPU::Presents() const {
    return impl->presents;
}

u64 GPU::HostPresents() const {
    return impl->host_presents;
}

bool GPU::DiskResourcesLoadCrashed(u64 program_id) {
    impl->queue.Drain();
    return impl->rasterizer->DiskResourcesLoadCrashed(program_id);
}

void GPU::SwitchDiskResources(u64 program_id) {
    impl->queue.Push(
        Work::Call{[this, program_id] { impl->rasterizer->SwitchDiskResources(program_id); }});
}

constexpr Result ResultInvalidGpuBuffer(ErrorDescription::InvalidAddress, ErrorModule::GX,
                                        ErrorSummary::InvalidArgument,
                                        ErrorLevel::Usage); // 0xE0E02BF5
constexpr Result ResultUnknownGxCommand(ErrorDescription::NotImplemented, ErrorModule::GX,
                                        ErrorSummary::NotSupported,
                                        ErrorLevel::Usage); // 0xE0C02BF4

std::optional<PAddr> GPU::VirtualToPhysicalAddress(VAddr addr, u32 size) {
    // Address translation of the GSP module.
    // The linear heaps and the New 3DS extra memory must contain both the start,
    // and the end of the buffer, VRAM only the start. The ends of the
    // ranges are inclusive.
    const VAddr end = addr + size;
    const auto contains = [addr, end](VAddr range_start, VAddr range_end) {
        return addr >= range_start && addr <= range_end && end >= range_start && end <= range_end;
    };

    if (contains(Memory::LINEAR_HEAP_VADDR, Memory::LINEAR_HEAP_VADDR_END)) {
        return addr - Memory::LINEAR_HEAP_VADDR + Memory::FCRAM_PADDR;
    }
    if (contains(Memory::NEW_LINEAR_HEAP_VADDR, Memory::NEW_LINEAR_HEAP_VADDR_END)) {
        return addr - Memory::NEW_LINEAR_HEAP_VADDR + Memory::FCRAM_PADDR;
    }
    if (addr >= Memory::VRAM_VADDR && addr <= Memory::VRAM_VADDR_END) {
        return addr - Memory::VRAM_VADDR + Memory::VRAM_PADDR;
    }
    if (contains(Memory::N3DS_EXTRA_RAM_VADDR, Memory::N3DS_EXTRA_RAM_VADDR_END)) {
        return addr - Memory::N3DS_EXTRA_RAM_VADDR + Memory::N3DS_EXTRA_RAM_PADDR;
    }

    // TODO(PabloMK7): Find a better way to handle this.
    PAddr plg_fb_addr;
    if (contains(Memory::PLUGIN_3GX_FB_VADDR, Memory::PLUGIN_3GX_FB_VADDR_END) &&
        (plg_fb_addr = impl->system.Memory().Plugin3GXFramebufferAddress())) {
        return addr - Memory::PLUGIN_3GX_FB_VADDR + plg_fb_addr;
    }

    LOG_ERROR(HW_GPU, "Invalid GPU buffer address 0x{:08X} (size 0x{:X})", addr, size);
    return std::nullopt;
}

void GPU::SetInterruptHandler(Service::GSP::InterruptHandler handler) {
    impl->signal_interrupt = handler;
}

void GPU::FlushRegion(PAddr addr, u32 size) {
    impl->tracker.GuestRead(addr, size);
}

void GPU::InvalidateRegion(PAddr addr, u32 size) {
    impl->tracker.GuestWrite(addr, size);
}

void GPU::ClearAll(bool flush) {
    impl->queue.WaitFor(
        impl->queue.Push(Work::Call{[this, flush] { impl->rasterizer->ClearAll(flush); }}));
    impl->tracker.Clear();
}

bool GPU::QueueDma(VAddr src, VAddr dst, u32 size) {
    if (size == 0) {
        return false;
    }
    const auto src_addr = VirtualToPhysicalAddress(src, size);
    const auto dst_addr = VirtualToPhysicalAddress(dst, size);
    // A source the GPU did not write is copied at once, with no wait
    if (!src_addr || !dst_addr || !impl->tracker.HasDirty(*src_addr, size)) {
        return false;
    }
    const std::span<u8> from = impl->memory.GetPhysicalSpan(*src_addr);
    const std::span<u8> to = impl->memory.GetPhysicalSpan(*dst_addr);
    if (from.size() < size || to.size() < size) {
        return false;
    }
    Pica::Footprint footprint;
    footprint.AddRead(*src_addr, size);
    footprint.AddWrite(*dst_addr, size);
    if (impl->queue.Mode() == GpuMode::Off) {
        // The GPU downloads the source without waiting; the guest's next access to either range
        // writes them.
        if (!impl->rasterizer->DeferDmaCopy(*src_addr, *dst_addr, size)) {
            return false;
        }
        impl->tracker.Queued(footprint, impl->queue.RanInPlace());
        return true;
    }
    // The copy runs after the work queued before it, as the GPU would see the memory then. The
    // guest waits for it only when it touches the destination.
    const u64 seq =
        impl->queue.Push(Work::Call{[this, src = *src_addr, dst = *dst_addr, from, to, size] {
            if (impl->rasterizer->DeferDmaCopy(src, dst, size)) {
                return;
            }
            impl->rasterizer->FlushRegion(src, size);
            impl->rasterizer->InvalidateRegion(dst, size);
            const auto read = ReadForUpload(src, from.first(size));
            std::memmove(to.data(), read.Bytes().data(), size);
        }});
    impl->tracker.Queued(footprint, seq);
    return true;
}

Result GPU::Execute(const Service::GSP::Command& command) {
    using Service::GSP::CommandId;
    auto& regs = impl->regs;
    Result result = ResultSuccess;

    switch (command.id) {
    case CommandId::RequestDma: {
        if (!QueueDma(command.dma_request.source_address, command.dma_request.dest_address,
                      command.dma_request.size)) {
            impl->system.Memory().RasterizerFlushVirtualRegion(command.dma_request.source_address,
                                                               command.dma_request.size,
                                                               Memory::FlushMode::Flush);
            impl->system.Memory().RasterizerFlushVirtualRegion(command.dma_request.dest_address,
                                                               command.dma_request.size,
                                                               Memory::FlushMode::Invalidate);

            // TODO(Subv): These memory accesses should not go through the application's memory
            // mapping. They should go through the GSP module's memory mapping.
            const auto process = impl->system.Kernel().GetCurrentProcess();
            impl->memory.CopyBlock(*process, command.dma_request.dest_address,
                                   command.dma_request.source_address, command.dma_request.size);
        }

        auto is_vram = [&](u32 addr) {
            return addr >= Memory::VRAM_VADDR && addr <= Memory::VRAM_VADDR_END;
        };

        u64 delay = DelayGenerator::CalculateDelayNanoseconds(
            DelayGenerator::GetCopyMode(is_vram(command.dma_request.source_address),
                                        is_vram(command.dma_request.dest_address)),
            false, command.dma_request.size);

        impl->signal_interrupt(Service::GSP::InterruptId::DMA, delay);
        break;
    }
    case CommandId::SubmitCmdList: {
        auto& params = command.submit_gpu_cmdlist;
        auto& cmdbuffer = regs.internal.pipeline.command_buffer;

        // Write to the command buffer GPU registers.
        // The GSP module uses address 0 when the buffer is not in GPU visible memory.
        const PAddr address = VirtualToPhysicalAddress(params.address, params.size).value_or(0);
        cmdbuffer.addr[0].Assign(address >> 3);
        cmdbuffer.size[0].Assign(params.size >> 3);
        cmdbuffer.trigger[0] = 1;

        // Trigger processing of the command list
        SubmitCmdList(0);
        break;
    }
    case CommandId::MemoryFill: {
        auto& params = command.memory_fill;
        auto& memfill = regs.memory_fill_config;

        const auto translate = [this](u32 start, u32 end) -> std::optional<PAddr> {
            if (start >= end) {
                return std::nullopt;
            }
            return VirtualToPhysicalAddress(start, end - start);
        };

        // Write to the memory fill GPU registers.
        // If both buffers are set GSP dispatches PSC0 only.
        const bool has_both_bufs = params.start1 != 0 && params.start2 != 0;
        if (params.start1 != 0) {
            const auto start = translate(params.start1, params.end1);
            if (!start) {
                result = ResultInvalidGpuBuffer;
                break;
            }
            memfill[0].address_start = *start >> 3;
            memfill[0].address_end = (*start + params.end1 - params.start1) >> 3;
            memfill[0].value_32bit = params.value1;
            memfill[0].control = params.control1;
            MemoryFill(0, has_both_bufs ? std::numeric_limits<u32>::max() : 0);
        }
        if (params.start2 != 0) {
            const auto start = translate(params.start2, params.end2);
            if (!start) {
                result = ResultInvalidGpuBuffer;
                break;
            }
            memfill[1].address_start = *start >> 3;
            memfill[1].address_end = (*start + params.end2 - params.start2) >> 3;
            memfill[1].value_32bit = params.value2;
            memfill[1].control = params.control2;
            MemoryFill(1, has_both_bufs ? 0 : 1);
        }
        break;
    }
    case CommandId::DisplayTransfer: {
        auto& params = command.display_transfer;
        auto& display_transfer = regs.display_transfer_config;

        // Write to the transfer engine GPU registers.
        // The GSP module uses address 0 when the buffer is not in GPU visible memory (only the
        // first byte is checked).
        display_transfer.input_address =
            VirtualToPhysicalAddress(params.in_buffer_address, 1).value_or(0) >> 3;
        display_transfer.output_address =
            VirtualToPhysicalAddress(params.out_buffer_address, 1).value_or(0) >> 3;
        display_transfer.input_size = params.in_buffer_size;
        display_transfer.output_size = params.out_buffer_size;
        display_transfer.flags = params.flags;
        display_transfer.trigger.Assign(1);

        // Trigger the display transfer.
        MemoryTransfer();
        break;
    }
    case CommandId::TextureCopy: {
        auto& params = command.texture_copy;
        auto& texture_copy = regs.display_transfer_config;

        // Write to the transfer engine GPU registers.
        // The GSP module uses address 0 when the buffer is not in GPU visible memory.
        texture_copy.input_address =
            VirtualToPhysicalAddress(params.in_buffer_address, params.size).value_or(0) >> 3;
        texture_copy.output_address =
            VirtualToPhysicalAddress(params.out_buffer_address, params.size).value_or(0) >> 3;
        texture_copy.texture_copy.size = params.size;
        texture_copy.texture_copy.input_size = params.in_width_gap;
        texture_copy.texture_copy.output_size = params.out_width_gap;
        texture_copy.flags = params.flags;
        texture_copy.trigger.Assign(1);

        // Trigger the texture copy.
        MemoryTransfer();
        break;
    }
    case CommandId::CacheFlush: {
        // Rasterizer flushing handled elsewhere in CPU read/write and other GPU handlers
        // Use command.cache_flush.regions to implement this handler
        break;
    }
    default:
        LOG_ERROR(HW_GPU, "Unknown command {:#08X}", command.id.Value());
        result = ResultUnknownGxCommand;
    }

    // Notify debugger that a GSP command was processed.
    if (impl->debug_context) {
        impl->debug_context->OnEvent(Pica::DebugContext::Event::GSPCommandProcessed, &command);
    }
    return result;
}

void GPU::SetBufferSwap(u32 screen_id, const Service::GSP::FrameBufferInfo& info) {
    auto& framebuffer = impl->regs.framebuffer_config[screen_id];
    const u32 mode = info.format & 0x70;

    // With neither the 2D (0x40) nor the 3D (0x20) bit set the screen shows
    // 800 lines of the left framebuffer instead of 400.
    if (screen_id == 0) {
        if (mode == 0x00) {
            framebuffer.height.Assign(800);
        } else if (mode == 0x20 || mode == 0x40) {
            framebuffer.height.Assign(400);
        }
    }

    // The GSP module does not apply a framebuffer outside GPU visible memory. The right address
    // is used only for the top screen in stereoscopic mode and when it is not zero.
    // Otherwise the left address is used for both eyes.
    const auto phys_address_left = VirtualToPhysicalAddress(info.address_left, info.stride);
    if (!phys_address_left) {
        return;
    }

    // Update framebuffer properties.
    if (screen_id == 0) {
        const bool stereoscopic = mode == 0x20;
        const PAddr phys_address_right =
            (!stereoscopic || info.address_right == 0)
                ? *phys_address_left
                : VirtualToPhysicalAddress(info.address_right, info.stride).value_or(0);
        if (info.active_fb == 0) {
            framebuffer.address_right1 = phys_address_right;
        } else {
            framebuffer.address_right2 = phys_address_right;
        }
    }
    if (info.active_fb == 0) {
        framebuffer.address_left1 = *phys_address_left;
    } else {
        framebuffer.address_left2 = *phys_address_left;
    }

    framebuffer.stride = info.stride;
    framebuffer.format = (framebuffer.format & 0xFFFF0000) | (info.format & 0xFFFF);
    framebuffer.active_fb = info.shown_fb & 0xFF;

    // Notify debugger about the buffer swap.
    if (impl->debug_context) {
        impl->debug_context->OnEvent(Pica::DebugContext::Event::BufferSwapped, nullptr);
    }

    if (screen_id == 0) {
        MicroProfileFlip();
        impl->system.perf_stats->EndGameFrame();
        right_eye_disabler->ReportEndFrame();
    }
}

void GPU::SetColorFill(const Pica::ColorFill& fill) {
    impl->regs_lcd.color_fill_top = fill;
    impl->regs_lcd.color_fill_bottom = fill;
}

u32 GPU::ReadReg(VAddr addr) {
    switch (addr & 0xFFFFF000) {
    case VADDR_LCD: {
        const u32 offset = addr - VADDR_LCD;
        const u32 index = offset / sizeof(u32);
        ASSERT(addr % sizeof(u32) == 0);
        ASSERT(index < Pica::RegsLcd::NumIds());
        return impl->regs_lcd[index];
    }
    case VADDR_GPU:
    case VADDR_GPU + 0x1000: {
        const u32 offset = addr - VADDR_GPU;
        const u32 index = offset / sizeof(u32);
        ASSERT(addr % sizeof(u32) == 0);
        ASSERT(index < Pica::PicaCore::Regs::NUM_REGS);
        if (index < GuestOnlyRegs) {
            return impl->regs.reg_array[index];
        }
        // Lists change some internal registers as PicaCore processes them, such as the uniform
        // and LUT write positions: those are read from PicaCore once it has done all the work.
        impl->queue.Drain();
        return impl->pica.regs.reg_array[index];
    }
    default:
        UNREACHABLE_MSG("Read from unknown GPU address {:#08X}", addr);
    }
}

void GPU::WriteReg(VAddr addr, u32 data) {
    switch (addr & 0xFFFFF000) {
    case VADDR_LCD: {
        const u32 offset = addr - VADDR_LCD;
        const u32 index = offset / sizeof(u32);
        ASSERT(addr % sizeof(u32) == 0);
        ASSERT(index < Pica::RegsLcd::NumIds());
        impl->regs_lcd[index] = data;
        break;
    }
    case VADDR_GPU:
    case VADDR_GPU + 0x1000: {
        const u32 offset = addr - VADDR_GPU;
        const u32 index = offset / sizeof(u32);

        ASSERT(addr % sizeof(u32) == 0);
        ASSERT(index < Pica::PicaCore::Regs::NUM_REGS);
        impl->regs.reg_array[index] = data;
        if (index >= GuestOnlyRegs) {
            impl->queue.Push(
                Work::Call{[this, index, data] { impl->pica.regs.reg_array[index] = data; }});
        }

        // Handle registers that trigger GPU actions
        switch (index) {
        case GPU_REG_INDEX(memory_fill_config[0].trigger):
            MemoryFill(0, 0);
            break;
        case GPU_REG_INDEX(memory_fill_config[1].trigger):
            MemoryFill(1, 1);
            break;
        case GPU_REG_INDEX(display_transfer_config.trigger):
            MemoryTransfer();
            break;
        case GPU_REG_INDEX(internal.pipeline.command_buffer.trigger[0]):
            SubmitCmdList(0);
            break;
        case GPU_REG_INDEX(internal.pipeline.command_buffer.trigger[1]):
            SubmitCmdList(1);
            break;
        default:
            break;
        }
        break;
    }
    default:
        UNREACHABLE_MSG("Write to unknown GPU address {:#08X}", addr);
    }
}

VideoCore::RendererBase& GPU::Renderer() {
    return *impl->renderer;
}

Pica::PicaCore& GPU::PicaCore() {
    return impl->pica;
}

const Pica::PicaCore& GPU::PicaCore() const {
    return impl->pica;
}

GraphicsDebugger& GPU::Debugger() {
    return impl->gpu_debugger;
}

#ifdef ENABLE_FREECAM
void GPU::SetFreeCam(const std::array<f32, 16>& matrix, bool skip_2d) {
    impl->queue.Push(
        Work::Call{[this, matrix, skip_2d] { impl->rasterizer->SetFreeCam(matrix, skip_2d); }});
}
#endif

void GPU::ApplyPerProgramSettings(u64 program_ID) {
    auto hack = Common::Hacks::hack_manager.GetHack(
        Common::Hacks::HackType::ACCURATE_MULTIPLICATION, program_ID);
    bool use_accurate_mul = Settings::values.shaders_accurate_mul.GetValue();
    if (hack) {
        switch (hack->mode) {
        case Common::Hacks::HackAllowMode::DISALLOW:
            use_accurate_mul = false;
            break;
        case Common::Hacks::HackAllowMode::FORCE:
            use_accurate_mul = true;
            break;
        case Common::Hacks::HackAllowMode::ALLOW:
        default:
            break;
        }
    }
    const bool accurate_color_truncation =
        Common::Hacks::hack_manager.GetHackAllowMode(
            Common::Hacks::HackType::ACCURATE_COLOR_TRUNCATION, program_ID,
            Common::Hacks::HackAllowMode::DISALLOW) == Common::Hacks::HackAllowMode::FORCE;
    impl->queue.Push(Work::Call{[this, use_accurate_mul, accurate_color_truncation] {
        impl->rasterizer->SetAccurateMul(use_accurate_mul);
        impl->rasterizer->SetAccurateColorTruncation(accurate_color_truncation);
    }});
}

void GPU::SetRequiresShaderFixup(bool requires_shader_fixup) {
    impl->queue.Push(Work::Call{[this, requires_shader_fixup] {
        impl->pica.vs_setup.SetRequiresShaderFixup(requires_shader_fixup);
        impl->pica.gs_setup.SetRequiresShaderFixup(requires_shader_fixup);
    }});
}

void GPU::SubmitCmdList(u32 index) {
    // Check if a command list was triggered.
    auto& config = impl->regs.internal.pipeline.command_buffer;
    if (!config.trigger[index]) {
        return;
    }

    MICROPROFILE_SCOPE(GPU_CmdlistProcessing);
    const bool measure = impl->pica.measure;
    const auto walk_start =
        measure ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};

    const PAddr addr = config.GetPhysicalAddress(index);
    const u32 size = config.GetSize(index);

    // Do not process the list if the memory range is not sane.
    auto& memory = impl->system.Memory();
    const u8* head = memory.GetPhysicalPointer(addr);
    if (!head || (size != 0 && memory.GetPhysicalPointer(addr + size - 1) != head + size - 1)) {
        LOG_ERROR(HW_GPU, "Invalid command list address 0x{:08X} (size 0x{:X})", addr, size);
        impl->signal_interrupt(Service::GSP::InterruptId::P3D, 0);
        config.trigger[index] = 0;
        return;
    }

    auto& walk = impl->walk;
    walk.Clear();
    if (impl->in_place) {
        // PicaCore walks the list in guest memory and the front end takes what it finds. Both
        // read PicaCore's registers, so they get the buffer the GSP set.
        auto& pica_config = impl->pica.regs.internal.pipeline.command_buffer;
        pica_config = config;
        if (right_eye_disabler->ShouldAllowCmdQueueTrigger(addr, size)) {
            impl->rasterizer->CompleteDownloads();
            impl->front_end.BeginInPlace(addr, size, walk);
            impl->pica.ProcessCmdListInPlace(addr, size, impl->front_end);
        } else {
            walk.interrupt_delays.push_back(impl->pica.SkipCmdList());
        }
        config = pica_config;
        for (const u64 delay : walk.interrupt_delays) {
            impl->signal_interrupt(Service::GSP::InterruptId::P3D, delay);
        }
        impl->tracker.Queued(walk.footprint, impl->queue.RanInPlace());
        config.trigger[index] = 0;
        return;
    }

    // The front end finds the list's interrupts and the memory it uses; PicaCore draws it later
    // from the copy the front end made.
    const bool skip = !right_eye_disabler->ShouldAllowCmdQueueTrigger(addr, size);
    if (skip) {
        impl->front_end.SkipList(walk);
    } else {
        impl->front_end.WalkList(addr, size, walk);
    }
    for (const u64 delay : walk.interrupt_delays) {
        impl->signal_interrupt(Service::GSP::InterruptId::P3D, delay);
    }
    Work::CommandList work{std::move(walk.segments), skip, {}, {}};
    if (impl->audit) {
        work.footprint = walk.footprint;
    }
    if (impl->queue.Mode() != GpuMode::Off) {
        for (const auto& range : walk.footprint.streams) {
            impl->tracker.GuestRead(range.addr, range.size);
        }
        work.streams.Copy(impl->memory, walk.footprint.streams);
        impl->stream_bytes += work.streams.Size();
    }
    if (measure) {
        impl->walk_us += std::chrono::duration_cast<std::chrono::microseconds>(
                             std::chrono::steady_clock::now() - walk_start)
                             .count();
    }
    impl->tracker.Queued(walk.footprint, impl->queue.Push(std::move(work)));
    config.trigger[index] = 0;
}

void GPU::MemoryFill(u32 index, u32 intr_index) {
    // Check if a memory fill was triggered.
    auto& config = impl->regs.memory_fill_config[index];
    if (!config.trigger) {
        return;
    }

    impl->tracker.Queued(FillFootprint(config), impl->queue.Push(Work::Fill{config}));

    // Treat fill as texture transfer from VRAM
    u64 delay = DelayGenerator::CalculateDelayNanoseconds(
        DelayGenerator::GetCopyMode(true, config.IsVRAM()), true,
        config.GetEndAddress() - config.GetStartAddress());

    // It seems that it won't signal interrupt if "address_start" is zero.
    // TODO: hwtest this
    if (config.GetStartAddress() != 0) {
        if (intr_index == 0) {
            impl->signal_interrupt(Service::GSP::InterruptId::PSC0, delay);
        } else if (intr_index == 1) {
            impl->signal_interrupt(Service::GSP::InterruptId::PSC1, delay);
        }
    }

    // Reset "trigger" flag and set the "finish" flag
    // This was confirmed to happen on hardware even if "address_start" is zero.
    config.trigger.Assign(0);
    config.finished.Assign(1);
}

void GPU::MemoryTransfer() {
    // Check if a transfer was triggered.
    auto& config = impl->regs.display_transfer_config;
    if (!config.trigger.Value()) {
        return;
    }

    MICROPROFILE_SCOPE(GPU_DisplayTransfer);

    // Notify debugger about the display transfer.
    if (impl->debug_context) {
        impl->debug_context->OnEvent(Pica::DebugContext::Event::IncomingDisplayTransfer, nullptr);
    }

    u64 delay{};
    bool allowed = true;
    if (config.is_texture_copy) {
        delay = DelayGenerator::CalculateDelayNanoseconds(
            DelayGenerator::GetCopyMode(config.IsInputVRAM(), config.IsOutputVRAM()), true,
            config.texture_copy.size);
    } else {
        allowed = right_eye_disabler->ShouldAllowDisplayTransfer(config.GetPhysicalInputAddress(),
                                                                 config.input_height);
        delay = DelayGenerator::CalculateDelayNanoseconds(
            DelayGenerator::GetCopyMode(config.IsInputVRAM(), config.IsOutputVRAM()), true,
            config.input_width * config.input_height * BytesPerPixel(config.input_format));
    }
    if (config.is_texture_copy && impl->queue.Mode() != GpuMode::Off && !impl->debug_context &&
        GuestTextureCopy(impl->memory, impl->tracker, config)) {
        impl->guest_copies++;
    } else {
        const u64 seq = impl->queue.Push(Work::Transfer{config, allowed});
        if (allowed) {
            impl->tracker.Queued(TransferFootprint(config), seq);
        }
    }

    // Complete transfer.
    config.trigger.Assign(0);
    impl->signal_interrupt(Service::GSP::InterruptId::PPF, delay);
}

void GPU::VBlankCallback(std::uintptr_t user_data, s64 cycles_late) {
    // Signal to GSP that GPU interrupt has occurred
    impl->signal_interrupt(Service::GSP::InterruptId::PDC0, 0);
    impl->signal_interrupt(Service::GSP::InterruptId::PDC1, 0);

    // Present renderered frame.
    Work::Present present{{}, impl->regs_lcd};
    std::copy_n(impl->regs.framebuffer_config, 2, present.framebuffers.begin());
    const u64 present_seq = impl->queue.Push(std::move(present));
    impl->tracker.Queued(PresentFootprint(impl->regs), present_seq);
    if (impl->queue.Mode() == GpuMode::Threaded) {
        impl->queued_presents.push_back(present_seq);
        const u64 frames_ahead =
            impl->frames_ahead_override.value_or(Settings::values.gpu_frames_ahead.GetValue());
        while (impl->queued_presents.size() > frames_ahead) {
            const auto ov_start = std::chrono::steady_clock::now();
            impl->queue.WaitFor(impl->queued_presents.front());
            OverlayCounters::ahead_us += OverlayCounters::Since(ov_start);
            impl->queued_presents.pop_front();
        }
    }
    EndGuestFrame(impl->system);
    ++impl->presents;
    static const bool log_stats = std::getenv("AZAHAR_GPU_STATS") != nullptr;
    if (log_stats && impl->presents % 60 == 0) {
        const auto queue = impl->queue.TakeStats();
        const auto& tracker = impl->tracker.GetStats();
        LOG_INFO(HW_GPU,
                 "GPU stats, 60 frames: guest waits {} ({} us), host busy {} us idle {} us, {} "
                 "items, tracker flushes {} invalidates {} waits {} traps {} pages {} reads {} "
                 "writes {} beside {} copied pages {} streams copied {} KiB, guest list walks {} "
                 "us, guest texture copies {}",
                 queue.guest_waits, queue.guest_wait_us, queue.host_busy_us, queue.host_idle_us,
                 queue.items, tracker.flushes, tracker.invalidates, tracker.waits, tracker.traps,
                 tracker.trapped_pages, tracker.guest_reads, tracker.guest_writes,
                 tracker.writes_beside, tracker.copied_pages, impl->stream_bytes >> 10,
                 impl->walk_us, impl->guest_copies);
        impl->guest_copies = 0;
        impl->stream_bytes = 0;
        impl->walk_us = 0;
        LOG_INFO(HW_GPU,
                 "GPU host us: list {} (hardware draws {}, software draws {}, vertices split {} "
                 "in order {}) fill {} transfer {} present {} flush {} invalidate {} call {}",
                 queue.kind_us[0], impl->pica.hw_draw_us.exchange(0),
                 impl->pica.sw_draw_us.exchange(0), impl->pica.split_vertices.exchange(0),
                 impl->pica.ordered_vertices.exchange(0), queue.kind_us[1], queue.kind_us[2],
                 queue.kind_us[3], queue.kind_us[4], queue.kind_us[5], queue.kind_us[6]);
    }
    if (impl->queue.Mode() == GpuMode::Deferred) {
        impl->queue.Drain();
    }

    // Reschedule recurrent event
    impl->timing.ScheduleEvent(FRAME_TICKS - cycles_late, impl->vblank_event);
}

void GPU::RecreateRenderer(Frontend::EmuWindow& emu_window, Frontend::EmuWindow* secondary_window) {
    impl->queue.Drain();

    // Reset the renderer (this will destroy OpenGL resources)
    impl->renderer.reset();

    // Create a new renderer
    impl->renderer =
        VideoCore::CreateRenderer(emu_window, secondary_window, impl->pica, impl->system);
    impl->rasterizer = impl->renderer->Rasterizer();

    // Rebind the rasterizer to the PICA GPU
    impl->pica.BindRasterizer(impl->rasterizer);

    // Update the sw_blitter with the new rasterizer
    impl->sw_blitter = std::make_unique<SwRenderer::SwBlitter>(impl->memory, impl->rasterizer);

    // Re-apply per-game configuration and reload disk shader cache
    u64 program_id{};
    impl->system.GetAppLoader().ReadProgramId(program_id);
    ApplyPerProgramSettings(program_id);
    if (Settings::values.use_disk_shader_cache) {
        impl->renderer->Rasterizer()->LoadDefaultDiskResources(false, nullptr);
    }

    // Mark ALL GPU registers as dirty so current state gets uploaded to new renderer
    impl->pica.dirty_regs.SetAllDirty();

    // Also mark shader setups as dirty so uniforms get re-uploaded and
    // stale pointers to the old rasterizer's JIT cache are cleared.
    impl->pica.vs_setup.uniforms_dirty = true;
    impl->pica.vs_setup.cached_shader = nullptr;
    impl->pica.gs_setup.uniforms_dirty = true;
    impl->pica.gs_setup.cached_shader = nullptr;

    // Mark all cached LUT/table state in pica as dirty
    impl->pica.lighting.lut_dirty = impl->pica.lighting.LutAllDirty;
    impl->pica.fog.lut_dirty = true;
    impl->pica.proctex.table_dirty = impl->pica.proctex.TableAllDirty;
}

void GPU::ReleaseRenderer() {
    impl->queue.Drain();
    // Just reset the renderer to release OpenGL resources
    // Don't null out rasterizer pointer as it will become dangling
    impl->renderer.reset();
    impl->sw_blitter.reset();
    LOG_INFO(HW_GPU, "Renderer released for context destroy");
}

template <class Archive>
void GPU::serialize(Archive& ar, const u32 file_version) {
    impl->queue.Drain();
    if (Archive::is_saving::value) {
        // PicaCore has the internal registers from the lists; the rest the guest sets itself.
        std::copy_n(impl->regs.reg_array.begin(), GuestOnlyRegs, impl->pica.regs.reg_array.begin());
        impl->pica.regs.internal.pipeline.command_buffer = impl->regs.internal.pipeline.command_buffer;
        impl->pica.regs_lcd = impl->regs_lcd;
    }
    ar & impl->pica;
    if (Archive::is_loading::value) {
        impl->regs = impl->pica.regs;
        impl->regs_lcd = impl->pica.regs_lcd;
        impl->front_end.Reset(impl->pica.PendingDelay());
    }
}

SERIALIZE_IMPL(GPU)

} // namespace VideoCore

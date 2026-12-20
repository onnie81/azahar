// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <cstring>
#include <span>
#include <utility>
#include "common/logging/log.h"
#include "common/math_util.h"
#include "core/memory.h"
#include "video_core/pica/command_walker.h"
#include "video_core/pica/front_end.h"
#include "video_core/pica_types.h"
#include "video_core/rasterizer_cache/pixel_format.h"
#include "video_core/rasterizer_cache/surface_params.h"
#include "video_core/rasterizer_cache/utils.h"
#include "video_core/texture/texture_decode.h"

namespace Pica {

namespace {

void AddRange(std::vector<MemoryRange>& ranges, PAddr addr, u32 size) {
    if (addr == 0 || size == 0) {
        return;
    }
    if (!ranges.empty() && ranges.back().addr == addr && ranges.back().size == size) {
        return;
    }
    ranges.push_back({addr, size});
}

} // Anonymous namespace

void Footprint::AddRead(PAddr addr, u32 size) {
    AddRange(reads, addr, size);
}

void Footprint::AddStream(PAddr addr, u32 size) {
    AddRange(streams, addr, size);
}

void Footprint::AddWrite(PAddr addr, u32 size) {
    AddRange(writes, addr, size);
}

void FrontEnd::ListWalk::Clear() {
    segments.clear();
    footprint.Clear();
    interrupt_delays.clear();
    draws = 0;
}

FrontEnd::FrontEnd(Memory::MemorySystem& memory_, RegsInternal& regs_, GuestReadHook guest_read_)
    : memory{memory_}, regs{regs_}, guest_read{std::move(guest_read_)} {}

void FrontEnd::Reset(const DelayGenerator& delay_) {
    delay = delay_;
    immediate_words = 0;
}

void FrontEnd::WalkList(PAddr addr, u32 size, ListWalk& walk_) {
    walk = &walk_;
    framebuffers_added = false;
    textures_added = false;
    auto& segment = walk->segments.emplace_back(Segment{addr, {}});
    segment.words.resize(size / sizeof(u32));
    guest_read(addr, size);
    if (const u8* head = memory.GetPhysicalPointer(addr)) {
        std::memcpy(segment.words.data(), head, segment.words.size() * sizeof(u32));
    }
    cmd_list.Reset(addr, reinterpret_cast<const u8*>(segment.words.data()), size);
    CommandWalker<FrontEnd>::Walk(*this);
    walk = nullptr;
}

void FrontEnd::BeginInPlace(PAddr addr, u32 size, ListWalk& walk_) {
    walk = &walk_;
    framebuffers_added = false;
    textures_added = false;
    guest_read(addr, size);
}

void FrontEnd::DrawInPlace(u32 stale_regs) {
    Stale(stale_regs);
    AddFramebuffers();
    AddTextures();
}

void FrontEnd::JumpInPlace(u32 index, PicaCore::CommandList& list) {
    const PAddr addr = regs.pipeline.command_buffer.GetPhysicalAddress(index);
    const u32 size = regs.pipeline.command_buffer.GetSize(index);
    guest_read(addr, size);
    const u8* head = memory.GetPhysicalPointer(addr);
    if (head == nullptr) {
        LOG_ERROR(HW_GPU, "Command list jumps to invalid address 0x{:08X}", addr);
        invalid_list.assign(size / sizeof(u32), 0);
        head = reinterpret_cast<const u8*>(invalid_list.data());
    }
    list.Reset(addr, head, size);
}

void FrontEnd::HandleSpecialReg(u32 id, u32 value, bool& stop_requested) {
    switch (id) {
    case PICA_REG_INDEX(irq_request):
        if (AnyByteMatch(regs.reg_array[id], regs.irq_compare)) [[likely]] {
            walk->interrupt_delays.push_back(delay.CalculateAndResetDelay());
            if (regs.irq_autostop) [[likely]] {
                stop_requested = true;
            }
        }
        break;
    case PICA_REG_INDEX(pipeline.vs_default_attributes_setup.index):
        immediate_words = 0;
        break;
    case PICA_REG_INDEX(pipeline.vs_default_attributes_setup.set_value[0]):
    case PICA_REG_INDEX(pipeline.vs_default_attributes_setup.set_value[1]):
    case PICA_REG_INDEX(pipeline.vs_default_attributes_setup.set_value[2]):
        SubmitImmediate();
        break;
    case PICA_REG_INDEX(pipeline.command_buffer.trigger[0]):
    case PICA_REG_INDEX(pipeline.command_buffer.trigger[1]):
        Jump(id - PICA_REG_INDEX(pipeline.command_buffer.trigger[0]));
        break;
    case PICA_REG_INDEX(pipeline.trigger_draw):
    case PICA_REG_INDEX(pipeline.trigger_draw_indexed):
        AddDraw(id == PICA_REG_INDEX(pipeline.trigger_draw_indexed));
        break;
    default:
        break;
    }
}

void FrontEnd::HandleSpecialRegBatch(u32 id, const u32* values, u32 count) {
    switch (id) {
    case PICA_REG_INDEX(pipeline.vs_default_attributes_setup.set_value[0]):
    case PICA_REG_INDEX(pipeline.vs_default_attributes_setup.set_value[1]):
    case PICA_REG_INDEX(pipeline.vs_default_attributes_setup.set_value[2]):
        for (u32 i = 0; i < count; ++i) {
            SubmitImmediate();
        }
        break;
    default:
        break;
    }
}

void FrontEnd::Jump(u32 index) {
    const PAddr addr = regs.pipeline.command_buffer.GetPhysicalAddress(index);
    const u32 size = regs.pipeline.command_buffer.GetSize(index);
    auto& segment = walk->segments.emplace_back(Segment{addr, {}});
    segment.words.resize(size / sizeof(u32));
    guest_read(addr, size);
    if (const u8* head = memory.GetPhysicalPointer(addr)) {
        std::memcpy(segment.words.data(), head, segment.words.size() * sizeof(u32));
    } else {
        LOG_ERROR(HW_GPU, "Command list jumps to invalid address 0x{:08X}", addr);
    }
    cmd_list.Reset(addr, reinterpret_cast<const u8*>(segment.words.data()), size);
}

// Mirrors PicaCore::SubmitImmediate: three words make an attribute, which either sets a default
// attribute and moves to the next one, or adds to an immediate mode vertex.
void FrontEnd::SubmitImmediate() {
    if (++immediate_words < 3) {
        return;
    }
    immediate_words = 0;
    constexpr u32 ImmediateModeIndex = 0xF;
    auto& setup = regs.pipeline.vs_default_attributes_setup;
    if (setup.index < ImmediateModeIndex) {
        setup.index++;
    } else if (setup.index == ImmediateModeIndex) {
        AddFramebuffers();
        AddTextures();
    }
}

void FrontEnd::AddDraw(bool is_indexed) {
    if (track_drawn_targets) {
        TrackDrawnTarget();
    }
    delay.AddVertices(regs.pipeline.num_vertices, regs.pipeline.triangle_topology);
    walk->draws++;
    AddFramebuffers();
    AddTextures();
    if (with_streams) {
        AddVertexArrays(is_indexed);
    }
}

void FrontEnd::TrackDrawnTarget() {
    const auto& framebuffer = regs.framebuffer.framebuffer;
    const PAddr color_buffer = framebuffer.GetColorBufferPhysicalAddress();
    const PAddr depth_buffer = framebuffer.GetDepthBufferPhysicalAddress();
    const u32 viewport_height = regs.rasterizer.viewport_size_y.Value();
    const s32 viewport_y = regs.rasterizer.viewport_corner.y.Value();
    const DrawnTarget& last = drawn_targets[last_drawn_target];
    if (color_buffer == last.color_buffer && depth_buffer == last.depth_buffer &&
        viewport_height == last.viewport_height && viewport_y == last.viewport_y) [[likely]] {
        return;
    }
    const auto format = framebuffer.color_format.Value();
    const u32 bytes_per_pixel =
        static_cast<u32>(format) <= static_cast<u32>(FramebufferRegs::ColorFormat::RGBA4)
            ? FramebufferRegs::BytesPerColorPixel(format)
            : 4;
    const u32 stride = framebuffer.GetWidth() * bytes_per_pixel;
    last_drawn_target = (last_drawn_target + 1) % drawn_targets.size();
    drawn_targets[last_drawn_target] = {
        .color_buffer = color_buffer,
        .color_buffer_size = stride * framebuffer.GetHeight(),
        .stride = stride,
        .height = static_cast<s32>(framebuffer.GetHeight()),
        .depth_buffer = depth_buffer,
        .viewport_height = viewport_height,
        .viewport_y = viewport_y,
        .viewport_rows = static_cast<s32>(f24::FromRaw(viewport_height).ToFloat32() * 2),
    };
}

void FrontEnd::SetTrackDrawnTargets(bool enable) {
    track_drawn_targets = enable;
    if (!enable) {
        drawn_targets = {};
        last_drawn_target = 0;
    }
}

std::optional<FrontEnd::DrawnTarget> FrontEnd::FindDrawnTarget(PAddr address) const {
    for (u32 i = 0; i < drawn_targets.size(); i++) {
        const DrawnTarget& target =
            drawn_targets[(last_drawn_target + drawn_targets.size() - i) % drawn_targets.size()];
        if (target.color_buffer != 0 && target.stride != 0 && address >= target.color_buffer &&
            address < target.color_buffer + target.color_buffer_size) {
            return target;
        }
    }
    return std::nullopt;
}

// Conservative versions of the rasterizers' choice of framebuffers: a buffer they may use is
// read and written.
void FrontEnd::AddFramebuffers() {
    if (std::exchange(framebuffers_added, true)) {
        return;
    }
    const auto& fb = regs.framebuffer;
    const auto& config = fb.framebuffer;
    const u32 pixels = config.GetWidth() * config.GetHeight();
    const bool shadow = fb.IsShadowRendering();

    const PAddr color = config.GetColorBufferPhysicalAddress();
    if (color != 0 && (shadow || config.allow_color_write != 0)) {
        const u32 size = pixels * FramebufferRegs::BytesPerColorPixel(config.color_format);
        walk->footprint.AddRead(color, size);
        walk->footprint.AddWrite(color, size);
    }

    const PAddr depth = config.GetDepthBufferPhysicalAddress();
    const bool uses_depth = config.allow_depth_stencil_write != 0 ||
                            fb.output_merger.depth_test_enable != 0 ||
                            fb.output_merger.stencil_test.enable != 0;
    if (!shadow && depth != 0 && uses_depth) {
        const u32 size = pixels * FramebufferRegs::BytesPerDepthPixel(config.depth_format);
        walk->footprint.AddRead(depth, size);
        walk->footprint.AddWrite(depth, size);
    }
}

void FrontEnd::AddTextures() {
    if (std::exchange(textures_added, true)) {
        return;
    }
    using TextureType = TexturingRegs::TextureConfig::TextureType;
    const auto add = [this](PAddr addr, u32 width, u32 height, u32 levels,
                            TexturingRegs::TextureFormat format) {
        VideoCore::SurfaceParams params;
        params.addr = addr;
        params.width = width;
        params.height = height;
        params.levels = levels;
        params.is_tiled = true;
        params.pixel_format = VideoCore::PixelFormatFromTextureFormat(format);
        if (addr == 0 || params.pixel_format == VideoCore::PixelFormat::Invalid) {
            return;
        }
        params.UpdateParams();
        walk->footprint.AddRead(addr, params.end - addr);
    };

    const auto textures = regs.texturing.GetTextures();
    for (std::size_t unit = 0; unit < textures.size(); ++unit) {
        const auto& texture = textures[unit];
        if (!texture.enabled) {
            continue;
        }
        const auto info = Texture::TextureInfo::FromPicaRegister(texture.config, texture.format);
        const u32 levels =
            VideoCore::MipLevels(info.width, info.height, texture.config.lod.max_level);
        const auto type = texture.config.type.Value();
        if (unit == 0 && (type == TextureType::TextureCube || type == TextureType::ShadowCube)) {
            for (u32 face = 0; face < 6; ++face) {
                const auto cube_face = static_cast<TexturingRegs::CubeFace>(face);
                add(regs.texturing.GetCubePhysicalAddress(cube_face), info.width, info.width,
                    levels, info.format);
            }
        } else if (type != TextureType::Disabled) {
            add(info.physical_address, info.width, info.height, levels, info.format);
        }
    }
}

void FrontEnd::AddVertexArrays(bool is_indexed) {
    const auto& pipeline = regs.pipeline;
    const u32 count = pipeline.num_vertices;
    if (count == 0) {
        return;
    }
    const PAddr base = pipeline.vertex_attributes.GetPhysicalBaseAddress();

    u32 vertex_min = pipeline.vertex_offset;
    u32 vertex_max = pipeline.vertex_offset + count - 1;
    if (is_indexed) {
        const auto& index_info = pipeline.index_array;
        const PAddr address = base + index_info.offset;
        const u8* indices = memory.GetPhysicalPointer(address);
        if (indices == nullptr) {
            return;
        }
        guest_read(address, count * (index_info.format != 0 ? 2 : 1));
        if (index_info.format != 0) {
            const auto [min, max] = Common::FindMinMax(
                std::span{reinterpret_cast<const u16*>(indices), static_cast<std::size_t>(count)});
            vertex_min = min;
            vertex_max = max;
            walk->footprint.AddStream(address, count * sizeof(u16));
        } else {
            const auto [min, max] =
                Common::FindMinMax(std::span{indices, static_cast<std::size_t>(count)});
            vertex_min = min;
            vertex_max = max;
            walk->footprint.AddStream(address, count);
        }
    }

    for (const auto& loader : pipeline.vertex_attributes.attribute_loaders) {
        if (loader.component_count == 0 || loader.byte_count == 0) {
            continue;
        }
        walk->footprint.AddStream(base + loader.data_offset + vertex_min * loader.byte_count,
                                  (vertex_max - vertex_min + 1) * loader.byte_count);
    }
}

} // namespace Pica

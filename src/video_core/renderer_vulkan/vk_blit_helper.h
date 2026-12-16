// Copyright 2023-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <array>
#include <memory>
#include <unordered_map>
#include <vector>

#include "common/math_util.h"
#include "video_core/rasterizer_cache/pixel_format.h"
#include "video_core/renderer_vulkan/vk_resource_pool.h"

namespace VideoCore {
struct Extent;
struct TextureBlit;
struct TextureCopy;
struct BufferTextureCopy;
} // namespace VideoCore

namespace Vulkan {

class Instance;
class RenderManager;
class Scheduler;
class Surface;
class DescriptorUpdateQueue;

struct RelayoutInfo {
    u32 mem_offset;
    u32 dst_offset;
    u32 dst_width;
    u32 dst_height;
    u32 dst_kind;
    u32 groups;
    u32 src_count;
    std::array<u32, 3> src_offset;
    std::array<u32, 3> src_width;
    std::array<u32, 3> src_height;
    std::array<u32, 3> src_kind;
    std::array<s32, 3> src_delta;
    std::array<u32, 3> src_begin;
    std::array<u32, 3> src_end;
};

/// A run of guest memory words, and the host rows of each surface they fall in.
struct GuestWordsCopy {
    u32 start;
    u32 end;
    u32 src_first_row;
    u32 src_rows;
    u32 dst_first_row;
    u32 dst_rows;
    u32 dest_offset = 0; ///< Added to a source word's address for its address in dest
};

class BlitHelper {
    friend class TextureRuntime;

public:
    explicit BlitHelper(const Instance& instance, Scheduler& scheduler,
                        RenderManager& renderpass_cache, DescriptorUpdateQueue& update_queue);
    ~BlitHelper();
    bool Filter(Surface& surface, const VideoCore::TextureBlit& blit);

    bool BlitDepthStencil(Surface& source, Surface& dest, const VideoCore::TextureBlit& blit);

    bool ConvertDS24S8ToRGBA8(Surface& source, Surface& dest, const VideoCore::TextureCopy& copy);

    bool ReinterpretColor16(Surface& source, Surface& dest, const VideoCore::TextureCopy& copy);

    bool DepthToBuffer(Surface& source, vk::Buffer buffer,
                       const VideoCore::BufferTextureCopy& copy);

    /// Writes staging data for one surface from the staging data of another (vulkan_relayout.comp)
    void Relayout(vk::Buffer source, vk::Buffer upload, vk::DeviceSize memory_offset,
                  vk::DeviceSize memory_size, vk::DeviceSize dest_offset, vk::DeviceSize dest_size,
                  const RelayoutInfo& info);
    /// Writes the guest words one tiled 32-bit surface holds into another, through staged
    /// copies of their rows at buffer_offset.
    void GuestWords(Surface& source, Surface& dest, vk::Buffer buffer, u32 buffer_offset,
                    const GuestWordsCopy& copy);

    /// The staging the rows of GuestWords take, in bytes.
    static u32 GuestWordsStaging(const GuestWordsCopy& copy, u32 src_width, u32 dst_width);

    void ResolveTexture(Surface& surface);

    /// Writes every sample of the multisampled image of surface from its single sampled image
    void SeedMultisampled(Surface& surface);

private:
    vk::Pipeline MakeComputePipeline(vk::ShaderModule shader, vk::PipelineLayout layout);
    vk::Pipeline MakeDepthStencilBlitPipeline();

    enum class SeedKind : u32 { Color, Depth, DepthStencil, StencilBit };
    vk::RenderPass SeedRenderPass(vk::Format format, u32 samples, bool color, bool clear_stencil);
    vk::Pipeline SeedPipeline(SeedKind kind, vk::Format format, u32 samples,
                              vk::RenderPass render_pass);
    vk::Pipeline MakeFilterPipeline(
        vk::ShaderModule fragment_shader, vk::PipelineLayout layout,
        VideoCore::PixelFormat color_format = VideoCore::PixelFormat::RGBA8);
    vk::Pipeline MakeFilterPipeline(vk::ShaderModule fragment_shader, vk::PipelineLayout layout,
                                    vk::RenderPass renderpass);

    void FilterAnime4K(Surface& surface, const VideoCore::TextureBlit& blit);
    void FilterBicubic(Surface& surface, const VideoCore::TextureBlit& blit);
    void FilterScaleForce(Surface& surface, const VideoCore::TextureBlit& blit);
    void FilterXbrz(Surface& surface, const VideoCore::TextureBlit& blit);
    void FilterMMPX(Surface& surface, const VideoCore::TextureBlit& blit);

    void FilterPass(Surface& surface, vk::Pipeline pipeline, vk::PipelineLayout layout,
                    const VideoCore::TextureBlit& blit);

    /// Draws draw_rect of the framebuffer, sampling the inputs over tex_rect of an image of size
    /// tex_extent.
    void DrawFilter(vk::Pipeline pipeline, vk::PipelineLayout layout,
                    vk::DescriptorSet descriptor_set, vk::Framebuffer framebuffer,
                    vk::RenderPass renderpass, Common::Rectangle<u32> draw_rect,
                    Common::Rectangle<u32> tex_rect, const VideoCore::Extent& tex_extent,
                    float res_scale);

    struct Anime4KImages;

    /// Returns intermediate images of the given size for Anime4K, creating them if needed.
    Anime4KImages& GetAnime4KImages(u32 width, u32 height);

private:
    const Instance& instance;
    Scheduler& scheduler;
    RenderManager& renderpass_cache;
    DescriptorUpdateQueue& update_queue;

    vk::Device device;

    DescriptorHeap compute_provider;
    DescriptorHeap compute_buffer_provider;
    DescriptorHeap two_textures_provider;
    DescriptorHeap single_texture_provider;
    DescriptorHeap three_textures_provider;
    DescriptorHeap relayout_provider;
    vk::PipelineLayout compute_pipeline_layout;
    vk::PipelineLayout compute_buffer_pipeline_layout;
    vk::PipelineLayout two_textures_pipeline_layout;
    vk::PipelineLayout single_texture_pipeline_layout;
    vk::PipelineLayout three_textures_pipeline_layout;
    vk::PipelineLayout relayout_pipeline_layout;

    vk::ShaderModule full_screen_vert;
    vk::ShaderModule d24s8_to_rgba8_comp;
    vk::ShaderModule d24s8_to_rgba8_ms_comp;
    vk::ShaderModule depth_to_buffer_comp;
    vk::ShaderModule relayout_comp;
    vk::ShaderModule blit_depth_stencil_frag;
    vk::ShaderModule bicubic_frag;
    vk::ShaderModule scale_force_frag;
    vk::ShaderModule xbrz_frag;
    vk::ShaderModule mmpx_frag;
    vk::ShaderModule refine_frag;
    vk::ShaderModule x_gradient_frag;
    vk::ShaderModule y_gradient_frag;
    std::array<std::array<vk::ShaderModule, 3>, 3> color16_reinterpret_frag{};

    /// Render passes of the Anime4K intermediate images (R16G16 and R16 float)
    vk::RenderPass xy_renderpass;
    vk::RenderPass lumad_renderpass;
    std::vector<std::unique_ptr<Anime4KImages>> anime4k_images;

    vk::Pipeline d24s8_to_rgba8_pipeline;
    vk::Pipeline d24s8_to_rgba8_ms_pipeline;
    vk::Pipeline depth_to_buffer_pipeline;
    vk::Pipeline relayout_pipeline;
    vk::Pipeline depth_blit_pipeline;
    vk::Sampler linear_sampler;
    vk::Sampler nearest_sampler;

    vk::PipelineLayout guest_words_pipeline_layout;
    vk::ShaderModule guest_words_comp;
    vk::Pipeline guest_words_pipeline;

    /// Cache of texture filter pipelines (keyed by shader+layout+format hash)
    std::unordered_map<std::uint64_t, vk::Pipeline> filter_pipeline_cache;

    std::array<vk::ShaderModule, 4> seed_frags{};
    std::unordered_map<u64, vk::RenderPass> seed_renderpasses;
    std::unordered_map<u64, vk::Pipeline> seed_pipelines;
};

} // namespace Vulkan

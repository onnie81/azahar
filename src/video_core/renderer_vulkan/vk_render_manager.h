// Copyright 2024-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <bit>
#include <mutex>
#include <utility>
#include <boost/container/small_vector.hpp>
#include <boost/container/static_vector.hpp>

#include "common/math_util.h"
#include "video_core/rasterizer_cache/pixel_format.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace VideoCore {
enum class PixelFormat : u32;
struct TextureClear;
} // namespace VideoCore

namespace Vulkan {

class Instance;
class Scheduler;
class Framebuffer;
class Surface;

struct RenderPass {
    vk::Framebuffer framebuffer;
    vk::RenderPass render_pass;
    vk::Rect2D render_area;
    std::array<vk::ClearValue, 2> clears;
    u32 do_clear;

    bool operator==(const RenderPass& other) const noexcept {
        return std::tie(framebuffer, render_pass, render_area, do_clear) ==
                   std::tie(other.framebuffer, other.render_pass, other.render_area,
                            other.do_clear) &&
               std::memcmp(&clears, &other.clears, sizeof(clears)) == 0;
    }
};

class RenderManager {
    static constexpr u32 NumColorFormats = static_cast<u32>(VideoCore::PixelFormat::NumColorFormat);
    static constexpr u32 NumDepthFormats = static_cast<u32>(VideoCore::PixelFormat::NumDepthFormat);
    static constexpr size_t MaxSamples = 16;
    static_assert(std::has_single_bit(MaxSamples));

public:
    explicit RenderManager(const Instance& instance, Scheduler& scheduler);
    ~RenderManager();

    /// Renders to the framebuffer, in the pass that is open if it has those attachments and
    /// takes in the draw, and in a new one otherwise. Returns whether the pass went on with an
    /// attachment more
    bool BeginRendering(const Framebuffer* framebuffer, Common::Rectangle<u32> draw_rect);

    /// Whether the pass that is open has the attachments of the framebuffer and takes in the draw
    bool Covers(const Framebuffer* framebuffer, Common::Rectangle<u32> draw_rect) const;

    /// Clears a rectangle of the first level of a surface. The clear waits to be the load of the
    /// pass that renders there, and is a pass of its own when something else comes first
    void Clear(Surface& surface, const VideoCore::TextureClear& clear);

    /// The attachments of the pass that is open
    VideoCore::PixelFormat ColorFormat() const noexcept {
        return formats[0];
    }
    VideoCore::PixelFormat DepthFormat() const noexcept {
        return formats[1];
    }
    vk::ImageView ColorView() const noexcept {
        return views[0];
    }

    /// Begins a new renderpass with the provided render state.
    void BeginRendering(const RenderPass& new_pass);

    /// Exits from any currently active renderpass instance
    void EndRendering();

    /// Drops any deferred clear targeting the given image before it is destroyed
    void DiscardPendingClear(vk::Image image);

    /// The draw to come samples the image. What passes write is made readable only before
    /// something reads it: a draw that samples it, or anything recorded after EndRendering
    void Sampled(vk::Image image);

    /// Returns the renderpass associated with the color-depth format pair
    vk::RenderPass GetRenderpass(VideoCore::PixelFormat color, VideoCore::PixelFormat depth,
                                 bool is_clear, u8 sample_count = 1);

private:
    struct PendingClear {
        vk::ImageView view;
        vk::Image image;
        vk::ImageAspectFlags aspect;
        vk::AccessFlags access;
        vk::PipelineStageFlags stages;
        vk::Framebuffer framebuffer;
        vk::RenderPass render_pass;
        vk::Rect2D whole;
        vk::ClearValue value{};
        boost::container::static_vector<vk::Rect2D, 8> areas;
    };

    /// Begin and end a pass and leave the clears waiting
    void BeginPass(const RenderPass& new_pass);
    void EndPass();

    /// Clears what waited in passes of their own
    void FlushClear(PendingClear& pending);

    /// Clears the area in a pass of its own
    void ClearNow(const PendingClear& clear, const vk::Rect2D& area);

    /// Has the image be an attachment after what was done to it before
    void MakeAttachment(const PendingClear& clear);

    struct Written {
        vk::Image image;
        vk::ImageAspectFlags aspect;
        bool shadow;
    };
    static std::pair<vk::PipelineStageFlags, vk::AccessFlags> WriteScope(const Written& entry);
    bool IsWritten(vk::Image image) const;

    /// Lets shaders, transfers and passes read what passes wrote, and with after_reads orders
    /// what comes next after the draws that sampled images too
    void MakeReadable(bool after_reads = false);

    /// Whether the framebuffer renders to an image a pass wrote or a draw sampled since the
    /// last barrier
    bool Reuses(const Framebuffer* framebuffer) const;

    /// The images the draw samples are read
    void Read();

    /// Returns the renderpass that clears the attachments asked for and loads the others
    vk::RenderPass GetRenderpass(VideoCore::PixelFormat color, VideoCore::PixelFormat depth,
                                 bool clear_color, bool clear_depth, u8 sample_count);

    /// Creates a renderpass configured appropriately and stores it in cached_renderpasses
    vk::UniqueRenderPass CreateRenderPass(vk::Format color, vk::Format depth,
                                          vk::AttachmentLoadOp color_load_op,
                                          vk::AttachmentLoadOp depth_load_op) const;

    /// Creates an MSAA renderpass configured appropriately and stores it in cached_renderpasses
    vk::UniqueRenderPass CreateRenderPassMSAA(vk::Format color, vk::Format depth,
                                              vk::AttachmentLoadOp load_op,
                                              vk::SampleCountFlagBits sample_count) const;

private:
    const Instance& instance;
    Scheduler& scheduler;
    vk::UniqueRenderPass cached_renderpasses[NumColorFormats + 1][NumDepthFormats + 1]
                                            [std::bit_width(MaxSamples)][4];
    std::mutex cache_mutex;
    std::array<vk::Image, 4> images;
    std::array<vk::ImageAspectFlags, 4> aspects;
    bool shadow_rendering{};
    std::array<vk::ImageView, 2> views{};
    std::array<VideoCore::PixelFormat, 2> formats{VideoCore::PixelFormat::Invalid,
                                                  VideoCore::PixelFormat::Invalid};
    u8 samples{1};
    /// Color and depth. None waits while a pass is open
    std::array<PendingClear, 2> pending_clears{};
    RenderPass pass{};
    u32 num_draws{};
    /// Images passes wrote since they were last made readable
    boost::container::small_vector<Written, 8> written;
    /// Images the draw to come samples, and whether one of them is written
    boost::container::small_vector<vk::Image, 8> sampled;
    bool sampled_written{};
    /// Images draws sampled since the last barrier
    boost::container::small_vector<vk::Image, 16> read;
};

} // namespace Vulkan

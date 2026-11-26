#pragma once

#include "RenderDevice.hpp"
#include "DepthImage.hpp"

namespace vlk {
namespace render {

/// Offscreen render target: a device-local color image (VMA-allocated) with a
/// view for render-pass attachments and a sampler for post-pass inputs, plus
/// a matching depth attachment for the mesh pipeline's depth test.
struct OffscreenTarget {
    /// Creates the images, views and sampler. `colorFormat` is typically the
    /// swapchain's format so offscreen and final passes stay compatible.
    void init(const RenderDevice& context, uint32_t width, uint32_t height, VkFormat colorFormat);
    void shutdown(const RenderDevice& context);

    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    DepthImage depth;
    VkExtent2D extent{};
    VkFormat format = VK_FORMAT_UNDEFINED;
};

} // namespace render
} // namespace vlk

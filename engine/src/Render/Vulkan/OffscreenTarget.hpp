#pragma once

#include "Context.hpp"

namespace vlk {
namespace render {

/// Offscreen render target: a device-local color image (VMA-allocated) with a
/// view for render-pass attachments and a sampler for post-pass inputs.
/// Depth attachments are not needed for the demo pipeline; the structure
/// allows adding one later.
struct OffscreenTarget {
    /// Creates the image, view and sampler. `colorFormat` is typically the
    /// swapchain's format so offscreen and final passes stay compatible.
    void init(const Context& context, uint32_t width, uint32_t height, VkFormat colorFormat);
    void shutdown(const Context& context);

    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkExtent2D extent{};
    VkFormat format = VK_FORMAT_UNDEFINED;
};

} // namespace render
} // namespace vlk

#pragma once

#include "RenderDevice.hpp"

namespace vlk {
namespace render {

/// Depth-only attachment image (device-local, VMA-allocated) with a view for
/// render-pass attachment use. One per render target; recreated whenever the
/// owning target is rebuilt.
struct DepthImage {
    /// Creates the image and view. Defaults to D32_SFLOAT (universally
    /// supported for depth attachments; verified via format properties).
    void init(const RenderDevice& context, uint32_t width, uint32_t height,
              VkFormat format = VK_FORMAT_D32_SFLOAT);
    void shutdown(const RenderDevice& context);

    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkExtent2D extent{};
    VkFormat format = VK_FORMAT_UNDEFINED;
};

} // namespace render
} // namespace vlk

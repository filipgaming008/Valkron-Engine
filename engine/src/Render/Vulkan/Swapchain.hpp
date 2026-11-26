#pragma once

#include "RenderDevice.hpp"

#include <vector>

namespace vlk {
namespace render {

/// Swapchain + per-image views. `recreate()` tears down and rebuilds for a new
/// window size; the facade drives it when the framebuffer changed or the
/// swapchain went stale.
struct Swapchain {
    void init(const RenderDevice& context, uint32_t requestedWidth, uint32_t requestedHeight);
    void shutdown(const RenderDevice& context);
    void recreate(const RenderDevice& context, uint32_t requestedWidth, uint32_t requestedHeight) {
        shutdown(context);
        init(context, requestedWidth, requestedHeight);
    }

    VkSwapchainKHR handle = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    std::vector<VkImageView> views;
};

} // namespace render
} // namespace vlk

#pragma once

#include "VkResult.hpp"
#include "vlk/Core/Defines.hpp"

#include <vk_mem_alloc.h>

#include <cstdint>
#include <string>

namespace vlk {

class Window;

namespace render {

/// The instance's Vulkan API version (used for the instance itself and handed
/// to consumers through the facade's ImGuiBackendInfo handshake).
inline constexpr uint32_t kVulkanApiVersion = VK_API_VERSION_1_3;

/// Vulkan instance, logical device, window surface and VMA allocator.
/// Created once per renderer; swapchain and frame resources hang off it.
/// (Formerly render::Context — the struct moved here unchanged during the
/// phase-2 renderer split, only the type was renamed.)
struct RenderDevice {
    bool init(Window& window);
    void shutdown();

    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VmaAllocator allocator = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT debugMessenger = VK_NULL_HANDLE;

    uint32_t graphicsFamily = UINT32_MAX;
    uint32_t presentFamily = UINT32_MAX;
    VkQueue graphicsQueue = VK_NULL_HANDLE;
    VkQueue presentQueue = VK_NULL_HANDLE;

    std::string gpuName;
    bool validationEnabled = false;
};

} // namespace render
} // namespace vlk

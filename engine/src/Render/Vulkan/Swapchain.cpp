#include "Swapchain.hpp"

#include "vlk/Core/Log.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <string>

namespace vlk {
namespace render {

namespace {

std::string formatToString(VkFormat format) {
    switch (format) {
        case VK_FORMAT_B8G8R8A8_SRGB: return "B8G8R8A8_SRGB";
        case VK_FORMAT_R8G8B8A8_SRGB: return "R8G8B8A8_SRGB";
        case VK_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
        case VK_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
        case VK_FORMAT_R16G16B16A16_SFLOAT: return "R16G16B16A16_SFLOAT";
        default: break;
    }
    return "VkFormat(" + std::to_string(static_cast<int>(format)) + ")";
}

std::string presentModeToString(VkPresentModeKHR mode) {
    switch (mode) {
        case VK_PRESENT_MODE_IMMEDIATE_KHR: return "IMMEDIATE";
        case VK_PRESENT_MODE_MAILBOX_KHR: return "MAILBOX";
        case VK_PRESENT_MODE_FIFO_KHR: return "FIFO";
        case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO_RELAXED";
        default: break;
    }
    return "VkPresentMode(" + std::to_string(static_cast<int>(mode)) + ")";
}

VkSurfaceFormatKHR chooseSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& formats) {
    // Prefer sRGB in B8G8R8A8 layout; fall back to the first supported format.
    for (const VkSurfaceFormatKHR& candidate : formats) {
        if (candidate.format == VK_FORMAT_B8G8R8A8_SRGB &&
            candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            return candidate;
    }
    return formats.front();
}

VkPresentModeKHR choosePresentMode(const std::vector<VkPresentModeKHR>& modes) {
    // MAILBOX trades a little latency for no tearing; FIFO is the fallback the
    // Vulkan spec guarantees on every surface.
    for (VkPresentModeKHR mode : modes) {
        if (mode == VK_PRESENT_MODE_MAILBOX_KHR)
            return mode;
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

VkExtent2D chooseExtent(const VkSurfaceCapabilitiesKHR& capabilities,
                        uint32_t requestedWidth, uint32_t requestedHeight) {
    if (capabilities.currentExtent.width != std::numeric_limits<uint32_t>::max())
        return capabilities.currentExtent;

    VkExtent2D extent{requestedWidth, requestedHeight};
    extent.width = std::clamp(extent.width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width);
    extent.height = std::clamp(extent.height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height);
    return extent;
}

} // namespace

void Swapchain::init(const RenderDevice& context, uint32_t requestedWidth, uint32_t requestedHeight) {
    VkPhysicalDevice physicalDevice = context.physicalDevice;
    VkSurfaceKHR surface = context.surface;
    VkDevice device = context.device;

    VkSurfaceCapabilitiesKHR capabilities{};
    VLK_VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, surface, &capabilities));

    uint32_t formatCount = 0;
    VLK_VK_CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &formatCount, nullptr));
    VLK_VERIFY(formatCount > 0, "Surface reports no supported formats");
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    VLK_VK_CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &formatCount, formats.data()));

    uint32_t presentModeCount = 0;
    VLK_VK_CHECK(vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice, surface, &presentModeCount, nullptr));
    std::vector<VkPresentModeKHR> presentModes(presentModeCount);
    if (presentModeCount > 0)
        VLK_VK_CHECK(vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice, surface, &presentModeCount, presentModes.data()));

    const VkSurfaceFormatKHR surfaceFormat = chooseSurfaceFormat(formats);
    const VkPresentModeKHR presentMode = choosePresentMode(presentModes);
    extent = chooseExtent(capabilities, requestedWidth, requestedHeight);

    // Image count: one beyond the minimum when the driver allows it.
    uint32_t imageCount = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0 && imageCount > capabilities.maxImageCount)
        imageCount = capabilities.maxImageCount;

    VLK_VERIFY((capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) != 0,
               "Surface does not support opaque composite alpha");
    VLK_VERIFY(extent.width > 0 && extent.height > 0, "Swapchain extent is empty");

    // Family indices are kept alive until vkCreateSwapchainKHR below.
    const std::array<uint32_t, 2> familyIndices = {context.graphicsFamily, context.presentFamily};

    VkSwapchainCreateInfoKHR createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    createInfo.surface = surface;
    createInfo.minImageCount = imageCount;
    createInfo.imageFormat = surfaceFormat.format;
    createInfo.imageColorSpace = surfaceFormat.colorSpace;
    createInfo.imageExtent = extent;
    createInfo.imageArrayLayers = 1;
    createInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    createInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    createInfo.queueFamilyIndexCount = 0;
    createInfo.pQueueFamilyIndices = nullptr;
    createInfo.preTransform = capabilities.currentTransform;
    createInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    createInfo.presentMode = presentMode;
    createInfo.clipped = VK_TRUE;
    createInfo.oldSwapchain = VK_NULL_HANDLE;

    if ((capabilities.supportedTransforms & capabilities.currentTransform) == 0)
        createInfo.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;

    if (context.graphicsFamily != context.presentFamily) {
        createInfo.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        createInfo.queueFamilyIndexCount = static_cast<uint32_t>(familyIndices.size());
        createInfo.pQueueFamilyIndices = familyIndices.data();
    }

    VLK_VK_CHECK(vkCreateSwapchainKHR(device, &createInfo, nullptr, &handle));
    format = surfaceFormat.format;

    uint32_t actualImageCount = 0;
    VLK_VK_CHECK(vkGetSwapchainImagesKHR(device, handle, &actualImageCount, nullptr));
    VLK_VERIFY(actualImageCount > 0, "Swapchain reports zero images");
    std::vector<VkImage> images(actualImageCount);
    VLK_VK_CHECK(vkGetSwapchainImagesKHR(device, handle, &actualImageCount, images.data()));

    views.resize(images.size());
    for (size_t index = 0; index < images.size(); ++index) {
        VkImageViewCreateInfo viewInfo{};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = images[index];
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = format;
        viewInfo.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                               VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = 1;
        VLK_VK_CHECK(vkCreateImageView(device, &viewInfo, nullptr, &views[index]));
    }

    VLK_LOG_INFO("Swapchain created: {}x{}, {} image(s), format {}, present mode {}",
                 extent.width, extent.height, views.size(),
                 formatToString(format), presentModeToString(presentMode));
}

void Swapchain::shutdown(const RenderDevice& context) {
    for (VkImageView view : views) {
        if (view != VK_NULL_HANDLE)
            vkDestroyImageView(context.device, view, nullptr);
    }
    views.clear();

    if (handle != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(context.device, handle, nullptr);
        handle = VK_NULL_HANDLE;
    }
    format = VK_FORMAT_UNDEFINED;
    extent = {};
}

} // namespace render
} // namespace vlk

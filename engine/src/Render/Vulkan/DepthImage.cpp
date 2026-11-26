#include "DepthImage.hpp"

#include "vlk/Core/Log.hpp"

namespace vlk {
namespace render {

void DepthImage::init(const RenderDevice& context, uint32_t width, uint32_t height, VkFormat format) {
    VLK_VERIFY(width > 0 && height > 0, "Depth image size must be non-empty");
    extent = VkExtent2D{width, height};
    this->format = format;

    // Keep validation honest: the depth format must be attachment-capable.
    VkFormatProperties formatProperties{};
    vkGetPhysicalDeviceFormatProperties(context.physicalDevice, format, &formatProperties);
    VLK_VERIFY((formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0,
               "Depth format {} is not usable as a depth-stencil attachment",
               static_cast<int>(format));

    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = format;
    imageInfo.extent = VkExtent3D{width, height, 1};
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocationInfo{};
    allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
    VLK_VK_CHECK(vmaCreateImage(context.allocator, &imageInfo, &allocationInfo, &image, &allocation, nullptr));

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = format;
    viewInfo.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                           VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
    viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = 1;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount = 1;
    VLK_VK_CHECK(vkCreateImageView(context.device, &viewInfo, nullptr, &view));

    VLK_LOG_INFO("Depth image created ({}x{})", width, height);
}

void DepthImage::shutdown(const RenderDevice& context) {
    if (view != VK_NULL_HANDLE) {
        vkDestroyImageView(context.device, view, nullptr);
        view = VK_NULL_HANDLE;
    }
    if (image != VK_NULL_HANDLE) {
        vmaDestroyImage(context.allocator, image, allocation);
        image = VK_NULL_HANDLE;
        allocation = VK_NULL_HANDLE;
    }
    extent = {};
    format = VK_FORMAT_UNDEFINED;
}

} // namespace render
} // namespace vlk

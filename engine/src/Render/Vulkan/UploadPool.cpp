#include "UploadPool.hpp"

namespace vlk {
namespace render {

// -- Shared buffer helper -------------------------------------------------------

VkBuffer createVmaBuffer(VmaAllocator allocator, VkDeviceSize size, VkBufferUsageFlags usage,
                         VmaAllocationCreateFlags allocationFlags, VmaMemoryUsage memoryUsage,
                         VmaAllocation& outAllocation, void** outMapped) {
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = size;
    bufferInfo.usage = usage;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocationInfo{};
    allocationInfo.flags = allocationFlags;
    allocationInfo.usage = memoryUsage;

    VmaAllocationInfo allocationResult{};
    VkBuffer buffer = VK_NULL_HANDLE;
    VLK_VK_CHECK(vmaCreateBuffer(allocator, &bufferInfo, &allocationInfo, &buffer,
                                 &outAllocation, &allocationResult));
    if (outMapped != nullptr)
        *outMapped = allocationResult.pMappedData;
    return buffer;
}

// -- UploadPool ------------------------------------------------------------------

void UploadPool::init(const RenderDevice& context) {
    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.queueFamilyIndex = context.graphicsFamily;
    VLK_VK_CHECK(vkCreateCommandPool(context.device, &poolInfo, nullptr, &pool));
}

void UploadPool::shutdown(const RenderDevice& context) {
    if (pool != VK_NULL_HANDLE) {
        vkDestroyCommandPool(context.device, pool, nullptr);
        pool = VK_NULL_HANDLE;
    }
}

UploadPool::StagingBuffer UploadPool::createStaging(const RenderDevice& context,
                                                    VkDeviceSize size) {
    StagingBuffer staging{};
    staging.buffer = createVmaBuffer(
        context.allocator, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
            VMA_ALLOCATION_CREATE_MAPPED_BIT,
        VMA_MEMORY_USAGE_AUTO, staging.allocation, &staging.mapped);
    return staging;
}

void UploadPool::destroyStaging(const RenderDevice& context, StagingBuffer& staging) {
    if (staging.buffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(context.allocator, staging.buffer, staging.allocation);
        staging.buffer = VK_NULL_HANDLE;
        staging.allocation = VK_NULL_HANDLE;
        staging.mapped = nullptr;
    }
}

void UploadPool::submitImmediate(const RenderDevice& context,
                                 const std::function<void(VkCommandBuffer)>& record) {
    VkCommandBufferAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocateInfo.commandPool = pool;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocateInfo.commandBufferCount = 1;
    VkCommandBuffer uploadCommandBuffer = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkAllocateCommandBuffers(context.device, &allocateInfo, &uploadCommandBuffer));

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    VLK_VK_CHECK(vkBeginCommandBuffer(uploadCommandBuffer, &beginInfo));

    record(uploadCommandBuffer);

    VLK_VK_CHECK(vkEndCommandBuffer(uploadCommandBuffer));

    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence uploadFence = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkCreateFence(context.device, &fenceInfo, nullptr, &uploadFence));

    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &uploadCommandBuffer;
    VLK_VK_CHECK(vkQueueSubmit(context.graphicsQueue, 1, &submitInfo, uploadFence));
    VLK_VK_CHECK(vkWaitForFences(context.device, 1, &uploadFence, VK_TRUE, UINT64_MAX));

    // Cleanup: the one-off submission goes away.
    vkDestroyFence(context.device, uploadFence, nullptr);
    vkFreeCommandBuffers(context.device, pool, 1, &uploadCommandBuffer);
}

} // namespace render
} // namespace vlk

#include "FrameResources.hpp"

namespace vlk {
namespace render {

void FrameResources::init(const Context& context) {
    VkDevice device = context.device;

    // Command pool + primary command buffers, resettable per frame.
    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = context.graphicsFamily;
    VLK_VK_CHECK(vkCreateCommandPool(device, &poolInfo, nullptr, &commandPool));

    VkCommandBufferAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocateInfo.commandPool = commandPool;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocateInfo.commandBufferCount = MAX_FRAMES_IN_FLIGHT;
    VLK_VK_CHECK(vkAllocateCommandBuffers(device, &allocateInfo, commandBuffers.data()));

    VkSemaphoreCreateInfo semaphoreInfo{};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; ++frame) {
        VLK_VK_CHECK(vkCreateSemaphore(device, &semaphoreInfo, nullptr, &imageAvailable[frame]));
        VLK_VK_CHECK(vkCreateSemaphore(device, &semaphoreInfo, nullptr, &renderFinished[frame]));
        VLK_VK_CHECK(vkCreateFence(device, &fenceInfo, nullptr, &inFlight[frame]));
    }
}

void FrameResources::shutdown(const Context& context) {
    for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; ++frame) {
        if (imageAvailable[frame] != VK_NULL_HANDLE)
            vkDestroySemaphore(context.device, imageAvailable[frame], nullptr);
        if (renderFinished[frame] != VK_NULL_HANDLE)
            vkDestroySemaphore(context.device, renderFinished[frame], nullptr);
        if (inFlight[frame] != VK_NULL_HANDLE)
            vkDestroyFence(context.device, inFlight[frame], nullptr);
    }
    imageAvailable.fill(VK_NULL_HANDLE);
    renderFinished.fill(VK_NULL_HANDLE);
    inFlight.fill(VK_NULL_HANDLE);

    // Command buffers are freed along with their pool.
    if (commandPool != VK_NULL_HANDLE) {
        vkDestroyCommandPool(context.device, commandPool, nullptr);
        commandPool = VK_NULL_HANDLE;
    }
    commandBuffers.fill(VK_NULL_HANDLE);
}

} // namespace render
} // namespace vlk

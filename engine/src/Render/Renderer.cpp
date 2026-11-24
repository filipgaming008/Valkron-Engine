#include "vlk/Render/Renderer.hpp"

#include "Vulkan/Context.hpp"
#include "Vulkan/FrameResources.hpp"
#include "Vulkan/GraphicsPipeline.hpp"
#include "Vulkan/Swapchain.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Window/Window.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace vlk {

// ---------------------------------------------------------------------------
// Renderer::Impl
// ---------------------------------------------------------------------------

struct Renderer::Impl {
    Window* window = nullptr;

    render::Context context;
    render::Swapchain swapchain;
    render::FrameResources frames;
    render::GraphicsPipeline demoPipeline;

    VkRenderPass renderPass = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> framebuffers;
    /// Present-wait semaphores, one per swapchain image, indexed by the
    /// acquired image index (the presentation engine consumes them per image).
    std::vector<VkSemaphore> presentDone;

    std::filesystem::path vertexShaderPath;
    std::filesystem::path fragmentShaderPath;

    ClearColor clearColor;
    CommandBuffer activeCommandBuffer;

    uint32_t frameIndex = 0;
    uint32_t currentImageIndex = 0;
    // Framebuffer size the current swapchain was built for; resets the
    // recreate trigger once a rebuild has been applied.
    uint32_t lastFramebufferWidth = UINT32_MAX;
    uint32_t lastFramebufferHeight = UINT32_MAX;

    bool resizeDirty = false;
    bool recreateAfterPresent = false;

    void createFramebuffers();
    void recreateSwapchain(uint32_t width, uint32_t height);
    void createPresentDone();
    void destroyPresentDone();
};

namespace {

// -- Render pass / framebuffers -----------------------------------------------

VkRenderPass createRenderPass(VkDevice device, VkFormat colorFormat) {
    VkAttachmentDescription colorAttachment{};
    colorAttachment.format = colorFormat;
    colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colorAttachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference colorReference{};
    colorReference.attachment = 0;
    colorReference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorReference;

    VkRenderPassCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    createInfo.attachmentCount = 1;
    createInfo.pAttachments = &colorAttachment;
    createInfo.subpassCount = 1;
    createInfo.pSubpasses = &subpass;
    createInfo.dependencyCount = 0;

    VkRenderPass renderPass = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkCreateRenderPass(device, &createInfo, nullptr, &renderPass));
    return renderPass;
}

void destroyFramebuffers(VkDevice device, std::vector<VkFramebuffer>& framebuffers) {
    for (VkFramebuffer framebuffer : framebuffers) {
        if (framebuffer != VK_NULL_HANDLE)
            vkDestroyFramebuffer(device, framebuffer, nullptr);
    }
    framebuffers.clear();
}

} // namespace

void Renderer::Impl::createFramebuffers() {
    const VkDevice device = context.device;
    const std::vector<VkImageView>& views = swapchain.views;
    const VkExtent2D extent = swapchain.extent;

    destroyFramebuffers(device, framebuffers);
    framebuffers.resize(views.size());
    for (size_t index = 0; index < views.size(); ++index) {
        VkFramebufferCreateInfo createInfo{};
        createInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        createInfo.renderPass = renderPass;
        createInfo.attachmentCount = 1;
        createInfo.pAttachments = &views[index];
        createInfo.width = extent.width;
        createInfo.height = extent.height;
        createInfo.layers = 1;
        VLK_VK_CHECK(vkCreateFramebuffer(device, &createInfo, nullptr, &framebuffers[index]));
    }
}

void Renderer::Impl::destroyPresentDone() {
    for (VkSemaphore semaphore : presentDone) {
        if (semaphore != VK_NULL_HANDLE)
            vkDestroySemaphore(context.device, semaphore, nullptr);
    }
    presentDone.clear();
}

void Renderer::Impl::createPresentDone() {
    destroyPresentDone();
    VkSemaphoreCreateInfo semaphoreInfo{};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    presentDone.resize(swapchain.views.size(), VK_NULL_HANDLE);
    for (VkSemaphore& semaphore : presentDone)
        VLK_VK_CHECK(vkCreateSemaphore(context.device, &semaphoreInfo, nullptr, &semaphore));
}

/// Rebuilds swapchain + framebuffers (and render pass / demo pipeline when the
/// color format changed) for a new framebuffer size.
void Renderer::Impl::recreateSwapchain(uint32_t width, uint32_t height) {
    VLK_VK_CHECK(vkDeviceWaitIdle(context.device));

    destroyFramebuffers(context.device, framebuffers);

    const VkFormat previousFormat = swapchain.format;
    swapchain.recreate(context, width, height);
    lastFramebufferWidth = width;
    lastFramebufferHeight = height;

    if (swapchain.format != previousFormat) {
        // Render pass compatibility depends on the color format.
        vkDestroyRenderPass(context.device, renderPass, nullptr);
        renderPass = createRenderPass(context.device, swapchain.format);
        demoPipeline.shutdown(context);
        demoPipeline.init(context, renderPass, vertexShaderPath, fragmentShaderPath);
    }

    // Image count may have changed: rebuild the per-image present semaphores.
    createPresentDone();
    createFramebuffers();
}

// ---------------------------------------------------------------------------
// Renderer
// ---------------------------------------------------------------------------

Renderer::~Renderer() {
    shutdown();
}

bool Renderer::init(Window& window) {
    if (impl_ != nullptr) {
        VLK_LOG_WARN("Renderer::init called on an already initialized renderer");
        return true;
    }

    auto impl = std::make_unique<Impl>();
    impl->window = &window;

    // Instance + surface + device + VMA allocator.
    if (!impl->context.init(window)) {
        VLK_LOG_ERROR("Vulkan context initialization failed");
        return false;
    }

    impl->vertexShaderPath = fs::Paths::assetPath("shaders/triangle.vert.spv");
    impl->fragmentShaderPath = fs::Paths::assetPath("shaders/triangle.frag.spv");

    // Swapchain for the current window size.
    uint32_t width = 0;
    uint32_t height = 0;
    window.framebufferSize(width, height);
    impl->swapchain.init(impl->context, width, height);
    impl->lastFramebufferWidth = width;
    impl->lastFramebufferHeight = height;

    // Render pass follows the swapchain's color format.
    impl->renderPass = createRenderPass(impl->context.device, impl->swapchain.format);

    // Per-frame command buffers + synchronization.
    impl->frames.init(impl->context);

    // Milestone-2 demo pipeline.
    impl->demoPipeline.init(impl->context, impl->renderPass, impl->vertexShaderPath, impl->fragmentShaderPath);

    // Framebuffers tie the swapchain images to the render pass.
    impl->createPresentDone();
    impl->createFramebuffers();

    impl_ = impl.release();

    VLK_LOG_INFO("Vulkan renderer initialized ({}x{}, validation {})",
                 impl_->swapchain.extent.width, impl_->swapchain.extent.height,
                 impl_->context.validationEnabled ? "on" : "off");
    return true;
}

void Renderer::shutdown() {
    if (impl_ == nullptr)
        return;

    Impl& impl = *impl_;

    if (impl.context.device != VK_NULL_HANDLE)
        VLK_VK_CHECK(vkDeviceWaitIdle(impl.context.device));

    // Reverse creation order: pipeline, framebuffers, render pass, frame
    // resources, swapchain, then the context (allocator, surface, messenger,
    // device, instance).
    impl.demoPipeline.shutdown(impl.context);
    destroyFramebuffers(impl.context.device, impl.framebuffers);
    impl.destroyPresentDone();
    if (impl.renderPass != VK_NULL_HANDLE) {
        vkDestroyRenderPass(impl.context.device, impl.renderPass, nullptr);
        impl.renderPass = VK_NULL_HANDLE;
    }
    impl.frames.shutdown(impl.context);
    impl.swapchain.shutdown(impl.context);
    impl.context.shutdown();

    VLK_LOG_INFO("Vulkan renderer shut down");

    delete impl_;
    impl_ = nullptr;
}

void Renderer::handleResize() {
    if (impl_ == nullptr)
        return;
    impl_->resizeDirty = true;
}

CommandBuffer* Renderer::beginFrame() {
    if (impl_ == nullptr) {
        VLK_LOG_ERROR("Renderer::beginFrame called before init");
        return nullptr;
    }

    Impl& impl = *impl_;

    uint32_t width = 0;
    uint32_t height = 0;
    impl.window->framebufferSize(width, height);

    // Minimized or not yet sized: nothing to render into. Any pending dirty
    // flag stays set so the next sized frame recreates the swapchain.
    if (width == 0 || height == 0) {
        impl.activeCommandBuffer = CommandBuffer();
        return nullptr;
    }

    // Recreate at most once per frame, and only when the framebuffer actually
    // changed (guards against extent clamping causing endless recreation).
    if (impl.resizeDirty || width != impl.lastFramebufferWidth || height != impl.lastFramebufferHeight) {
        impl.resizeDirty = false;
        impl.recreateSwapchain(width, height);
    }

    VkDevice device = impl.context.device;
    const uint32_t frame = impl.frameIndex;
    VkFence fence = impl.frames.inFlight[frame];

    // Wait until this frame's command buffer is free, then acquire.
    VLK_VK_CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));

    uint32_t imageIndex = 0;
    VkResult acquireResult = vkAcquireNextImageKHR(device, impl.swapchain.handle, UINT64_MAX,
                                                   impl.frames.imageAvailable[frame], VK_NULL_HANDLE, &imageIndex);
    if (acquireResult == VK_ERROR_OUT_OF_DATE_KHR) {
        // The fence stays signaled: nothing was submitted for it this frame.
        impl.recreateSwapchain(width, height);
        impl.activeCommandBuffer = CommandBuffer();
        return nullptr;
    }
    if (acquireResult == VK_SUBOPTIMAL_KHR) {
        // Keep presenting this image; rebuild right after present.
        impl.recreateAfterPresent = true;
    } else if (acquireResult != VK_SUCCESS) {
        VLK_PANIC("vkAcquireNextImageKHR failed: {}", render::resultToString(acquireResult));
    }

    // From here on the frame is going to be submitted.
    VLK_VK_CHECK(vkResetFences(device, 1, &fence));

    VkCommandBuffer commandBuffer = impl.frames.commandBuffers[frame];
    VLK_VK_CHECK(vkResetCommandBuffer(commandBuffer, 0));

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    VLK_VK_CHECK(vkBeginCommandBuffer(commandBuffer, &beginInfo));

    // Render pass clears to the current clear color.
    VkClearValue clearValue{};
    clearValue.color.float32[0] = impl.clearColor.r;
    clearValue.color.float32[1] = impl.clearColor.g;
    clearValue.color.float32[2] = impl.clearColor.b;
    clearValue.color.float32[3] = impl.clearColor.a;

    VkRenderPassBeginInfo renderPassBegin{};
    renderPassBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    renderPassBegin.renderPass = impl.renderPass;
    renderPassBegin.framebuffer = impl.framebuffers[imageIndex];
    renderPassBegin.renderArea.offset = VkOffset2D{0, 0};
    renderPassBegin.renderArea.extent = impl.swapchain.extent;
    renderPassBegin.clearValueCount = 1;
    renderPassBegin.pClearValues = &clearValue;
    vkCmdBeginRenderPass(commandBuffer, &renderPassBegin, VK_SUBPASS_CONTENTS_INLINE);

    // Dynamic state for this frame's render target size.
    const VkExtent2D extent = impl.swapchain.extent;
    VkViewport viewport{};
    viewport.x = 0.0f;
    viewport.y = 0.0f;
    viewport.width = static_cast<float>(extent.width);
    viewport.height = static_cast<float>(extent.height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{};
    scissor.offset = VkOffset2D{0, 0};
    scissor.extent = extent;
    vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vkCmdSetScissor(commandBuffer, 0, 1, &scissor);

    impl.currentImageIndex = imageIndex;
    impl.activeCommandBuffer = CommandBuffer(commandBuffer);
    return &impl.activeCommandBuffer;
}

void Renderer::endFrame() {
    VLK_VERIFY(impl_ != nullptr, "Renderer::endFrame called before init");
    VLK_VERIFY(impl_->activeCommandBuffer.native() != nullptr,
               "Renderer::endFrame called without a successful beginFrame");

    Impl& impl = *impl_;
    VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(impl.activeCommandBuffer.native());
    const uint32_t frame = impl.frameIndex;

    vkCmdEndRenderPass(commandBuffer);
    VLK_VK_CHECK(vkEndCommandBuffer(commandBuffer));

    // Submit: wait on the acquire semaphore at the color attachment stage,
    // signal the per-image present semaphore and this frame's in-flight fence.
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.waitSemaphoreCount = 1;
    submitInfo.pWaitSemaphores = &impl.frames.imageAvailable[frame];
    submitInfo.pWaitDstStageMask = &waitStage;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &commandBuffer;
    submitInfo.signalSemaphoreCount = 1;
    submitInfo.pSignalSemaphores = &impl.presentDone[impl.currentImageIndex];
    VLK_VK_CHECK(vkQueueSubmit(impl.context.graphicsQueue, 1, &submitInfo, impl.frames.inFlight[frame]));

    // Present.
    VkPresentInfoKHR presentInfo{};
    presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores = &impl.presentDone[impl.currentImageIndex];
    presentInfo.swapchainCount = 1;
    presentInfo.pSwapchains = &impl.swapchain.handle;
    presentInfo.pImageIndices = &impl.currentImageIndex;
    presentInfo.pResults = nullptr;
    const VkResult presentResult = vkQueuePresentKHR(impl.context.presentQueue, &presentInfo);

    // Advance the frame ring regardless of presentation hiccups.
    impl.frameIndex = (impl.frameIndex + 1) % render::MAX_FRAMES_IN_FLIGHT;
    impl.activeCommandBuffer = CommandBuffer();

    if (presentResult == VK_ERROR_OUT_OF_DATE_KHR || presentResult == VK_SUBOPTIMAL_KHR) {
        impl.resizeDirty = true;
    } else if (presentResult != VK_SUCCESS) {
        VLK_PANIC("vkQueuePresentKHR failed: {}", render::resultToString(presentResult));
    }

    if (impl.recreateAfterPresent) {
        impl.recreateAfterPresent = false;
        impl.resizeDirty = true;
    }
}

void Renderer::setClearColor(ClearColor color) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::setClearColor called before init; ignoring");
        return;
    }
    impl_->clearColor = color;
}

void Renderer::drawDemoTriangle(CommandBuffer* cmd, const float positions[3][4], ClearColor triangleColor) {
    VLK_VERIFY(impl_ != nullptr, "Renderer::drawDemoTriangle called before init");
    VLK_VERIFY(cmd != nullptr && cmd->native() != nullptr,
               "Renderer::drawDemoTriangle called with no active command buffer");

    Impl& impl = *impl_;
    VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(cmd->native());

    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, impl.demoPipeline.handle);

    // Scale the NDC positions to the current framebuffer aspect so the demo
    // keeps its shape: the longer axis shrinks to match the shorter one.
    const VkExtent2D extent = impl.swapchain.extent;
    if (extent.width == 0 || extent.height == 0)
        return;
    const float smaller = static_cast<float>(std::min(extent.width, extent.height));
    const float xScale = smaller / static_cast<float>(extent.width);
    const float yScale = smaller / static_cast<float>(extent.height);

    render::DemoPushConstants pushConstants{};
    for (uint32_t vertex = 0; vertex < 3; ++vertex) {
        pushConstants.positions[vertex][0] = positions[vertex][0] * xScale;
        pushConstants.positions[vertex][1] = positions[vertex][1] * yScale;
        pushConstants.positions[vertex][2] = positions[vertex][2];
        pushConstants.positions[vertex][3] = positions[vertex][3];
    }
    pushConstants.color[0] = triangleColor.r;
    pushConstants.color[1] = triangleColor.g;
    pushConstants.color[2] = triangleColor.b;
    pushConstants.color[3] = triangleColor.a;

    vkCmdPushConstants(commandBuffer, impl.demoPipeline.layout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                       sizeof(render::DemoPushConstants), &pushConstants);
    vkCmdDraw(commandBuffer, 3, 1, 0, 0);
}

} // namespace vlk

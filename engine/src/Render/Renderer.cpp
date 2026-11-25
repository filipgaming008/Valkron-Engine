#include "vlk/Render/Renderer.hpp"

#include "Vulkan/Context.hpp"
#include "Vulkan/DepthImage.hpp"
#include "Vulkan/FrameResources.hpp"
#include "Vulkan/GraphicsPipeline.hpp"
#include "Vulkan/OffscreenTarget.hpp"
#include "Vulkan/Swapchain.hpp"
#include "vlk/Render/Camera.hpp"
#include "vlk/Render/Mesh.hpp"
#include "vlk/Render/RenderPipeline.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Serialize/Serialize.hpp"
#include "vlk/Window/Window.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace vlk {

// ---------------------------------------------------------------------------
// ClearColor serialization: stored as an [r, g, b, a] array in manifests;
// objects {"r": .., "g": .., "b": .., "a": ..} are accepted on load too.
// ---------------------------------------------------------------------------

void ClearColor::vlkSerialize(Serializer& s) {
    SerializeNode& node = s.raw();
    if (s.isSaving()) {
        node.makeArray();
        node.push(r);
        node.push(g);
        node.push(b);
        node.push(a);
        return;
    }
    if (node.isArray() && node.size() >= 4) {
        auto read = [&node](size_t index, float& out) {
            const SerializeNode* child = node.at(index);
            if (child && child->isNumber())
                out = static_cast<float>(child->asFloat());
        };
        read(0, r);
        read(1, g);
        read(2, b);
        read(3, a);
    } else if (node.isObject()) {
        auto read = [&node](std::string_view key, float& out) {
            const SerializeNode* child = node.find(key);
            if (child && child->isNumber())
                out = static_cast<float>(child->asFloat());
        };
        read("r", r);
        read("g", g);
        read("b", b);
        read("a", a);
    }
}

// ---------------------------------------------------------------------------
// Renderer::Impl
// ---------------------------------------------------------------------------

struct Renderer::Impl {
    Window* window = nullptr;

    render::Context context;
    render::Swapchain swapchain;
    render::FrameResources frames;

    RenderPipeline pipeline;
    /// True while the pipeline is the built-in default (scene -> swapchain):
    /// its scene pass clears with the setClearColor() value instead of the
    /// pass descriptor's own color.
    bool pipelineIsDefault = true;

    // Present-target rendering: one render pass (finalLayout PRESENT_SRC) and
    // one framebuffer per swapchain image, used by the single pass that
    // targets the swapchain.
    VkRenderPass renderPass = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> framebuffers;
    /// Depth attachment matching each swapchain image (same indices), built
    /// and torn down together with the framebuffers.
    std::vector<render::DepthImage> swapchainDepth;
    /// Present-wait semaphores, one per swapchain image, indexed by the
    /// acquired image index (the presentation engine consumes them per image).
    std::vector<VkSemaphore> presentDone;

    // Milestone-6 pipeline runtime: offscreen targets by name plus per-pass
    // GPU state, both rebuilt together whenever the pipeline or the swapchain
    // changes.
    std::vector<std::string> offscreenTargetNames;
    std::vector<render::OffscreenTarget> offscreenTargets;

    /// Camera data for the mesh pipeline (std140: view + projection). One
    /// slice per frame in flight inside a single persistently mapped buffer.
    struct CameraUbo {
        glm::mat4 view;
        glm::mat4 proj;
    };

    /// Push-constant block for the mesh pipeline ({mat4 model; vec4 tint;}).
    struct MeshPushConstants {
        glm::mat4 model;
        glm::vec4 tint;
    };

    struct PassRuntime {
        bool isPost = false;
        int32_t offscreenIndex = -1;                 // -1: renders to the swapchain
        VkRenderPass renderPass = VK_NULL_HANDLE;    // offscreen targets only
        VkFramebuffer framebuffer = VK_NULL_HANDLE;  // offscreen targets only
        // scene: the app geometry pipeline (64-byte push constants).
        render::GraphicsPipeline geometryPipeline;
        // scene: the mesh pipeline (vertex input from render::Vertex, camera
        // UBO at set 0, 80-byte push constants, depth test/write) plus one
        // camera descriptor set per frame in flight.
        render::GraphicsPipeline meshPipeline;
        VkDescriptorSetLayout meshSetLayout = VK_NULL_HANDLE;
        VkDescriptorPool meshDescriptorPool = VK_NULL_HANDLE;
        std::array<VkDescriptorSet, render::MAX_FRAMES_IN_FLIGHT> meshCameraSets{};
        // post: fullscreen triangle pipeline plus one descriptor set per
        // input target (combined image sampler); set 0 is bound at draw.
        render::GraphicsPipeline postPipeline;
        VkDescriptorSetLayout postSetLayout = VK_NULL_HANDLE;
        VkDescriptorPool postDescriptorPool = VK_NULL_HANDLE;
        std::vector<VkDescriptorSet> postInputSets;
    };
    std::vector<PassRuntime> passRuntimes;

    // Milestone A1/A2: active camera + uploaded meshes.
    const CameraNode* camera = nullptr;
    bool warnedNoCamera = false;

    VkBuffer cameraUboBuffer = VK_NULL_HANDLE;
    VmaAllocation cameraUboAllocation = VK_NULL_HANDLE;
    void* cameraUboMapped = nullptr;

    struct MeshBuffers {
        VkBuffer vertexBuffer = VK_NULL_HANDLE;
        VmaAllocation vertexAllocation = VK_NULL_HANDLE;
        VkBuffer indexBuffer = VK_NULL_HANDLE;
        VmaAllocation indexAllocation = VK_NULL_HANDLE;
        uint32_t indexCount = 0;
    };
    std::unordered_map<uint32_t, MeshBuffers> meshes;
    uint32_t nextMeshId = 1;

    /// Command pool for one-off staging uploads (mesh creation).
    VkCommandPool uploadPool = VK_NULL_HANDLE;

    ClearColor clearColor;
    CommandBuffer activeCommandBuffer;
    /// Extent of the target the open (first) scene pass renders into; the
    /// demo geometry scales its aspect ratio against it.
    VkExtent2D activeExtent{};

    uint32_t frameIndex = 0;
    uint32_t currentImageIndex = 0;
    // Framebuffer size the current swapchain was built for; resets the
    // recreate trigger once a rebuild has been applied.
    uint32_t lastFramebufferWidth = UINT32_MAX;
    uint32_t lastFramebufferHeight = UINT32_MAX;

    bool resizeDirty = false;
    bool recreateAfterPresent = false;

    void createFramebuffers();
    void destroySwapchainFramebuffers();
    void recreateSwapchain(uint32_t width, uint32_t height);
    void createPresentDone();
    void destroyPresentDone();

    void createCameraUbo();
    void destroyCameraUbo();
    void updateCameraUbo(VkExtent2D extent);
    void destroyAllMeshes();

    int32_t indexOfTarget(std::string_view name) const;
    void destroyPipelineRuntime();
    void createPipelineRuntime();
};

namespace {

// -- Pass vocabulary ----------------------------------------------------------

/// Pass target reserved for the presented swapchain image; everything else
/// names an offscreen target.
constexpr std::string_view kSwapchainTarget = "swapchain";
constexpr std::string_view kScenePassKind = "scene";
constexpr std::string_view kPostPassKind = "post";

// -- Render pass / framebuffers ----------------------------------------------

/// Depth format used by every depth attachment (scene offscreen targets and
/// the swapchain pass alike).
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;

/// Render pass for the presented swapchain image: clears the acquired image
/// (color + depth) and hands it back to the presentation engine at the end.
VkRenderPass createSwapchainRenderPass(VkDevice device, VkFormat colorFormat,
                                       VkFormat depthFormat) {
    std::array<VkAttachmentDescription, 2> attachments{};

    VkAttachmentDescription& colorAttachment = attachments[0];
    colorAttachment.format = colorFormat;
    colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colorAttachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentDescription& depthAttachment = attachments[1];
    depthAttachment.format = depthFormat;
    depthAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; // nothing samples depth later
    depthAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depthAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    depthAttachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference colorReference{};
    colorReference.attachment = 0;
    colorReference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkAttachmentReference depthReference{};
    depthReference.attachment = 1;
    depthReference.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorReference;
    subpass.pDepthStencilAttachment = &depthReference;

    VkRenderPassCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    createInfo.attachmentCount = static_cast<uint32_t>(attachments.size());
    createInfo.pAttachments = attachments.data();
    createInfo.subpassCount = 1;
    createInfo.pSubpasses = &subpass;
    createInfo.dependencyCount = 0;

    VkRenderPass renderPass = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkCreateRenderPass(device, &createInfo, nullptr, &renderPass));
    return renderPass;
}

/// Render pass for an offscreen target: clears (or discards, via the clear
/// values handed to vkCmdBeginRenderPass) and leaves the color image readable
/// by a later pass's fragment shader. Carries a depth attachment for the mesh
/// pipeline. External dependencies make the layout transitions and the
/// write -> sample ordering explicit.
VkRenderPass createOffscreenRenderPass(VkDevice device, VkFormat colorFormat,
                                       VkFormat depthFormat) {
    std::array<VkAttachmentDescription, 2> attachments{};

    VkAttachmentDescription& colorAttachment = attachments[0];
    colorAttachment.format = colorFormat;
    colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colorAttachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkAttachmentDescription& depthAttachment = attachments[1];
    depthAttachment.format = depthFormat;
    depthAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; // nothing samples depth later
    depthAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depthAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    depthAttachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference colorReference{};
    colorReference.attachment = 0;
    colorReference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkAttachmentReference depthReference{};
    depthReference.attachment = 1;
    depthReference.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorReference;
    subpass.pDepthStencilAttachment = &depthReference;

    std::array<VkSubpassDependency, 2> dependencies{};
    // Before the pass: attachment writes may start (color output and the
    // depth early-tests that perform the clear).
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                   VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependencies[0].srcAccessMask = 0;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                   VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    // After the pass: fragment shaders of later passes sample the color
    // target; color and depth writes must be complete first.
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                   VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    createInfo.attachmentCount = static_cast<uint32_t>(attachments.size());
    createInfo.pAttachments = attachments.data();
    createInfo.subpassCount = 1;
    createInfo.pSubpasses = &subpass;
    createInfo.dependencyCount = static_cast<uint32_t>(dependencies.size());
    createInfo.pDependencies = dependencies.data();

    VkRenderPass renderPass = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkCreateRenderPass(device, &createInfo, nullptr, &renderPass));
    return renderPass;
}

VkFramebuffer createFramebuffer(VkDevice device, VkRenderPass renderPass,
                                 VkImageView colorView, VkImageView depthView,
                                 VkExtent2D extent) {
    const std::array<VkImageView, 2> attachments = {colorView, depthView};
    VkFramebufferCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    createInfo.renderPass = renderPass;
    createInfo.attachmentCount = static_cast<uint32_t>(attachments.size());
    createInfo.pAttachments = attachments.data();
    createInfo.width = extent.width;
    createInfo.height = extent.height;
    createInfo.layers = 1;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkCreateFramebuffer(device, &createInfo, nullptr, &framebuffer));
    return framebuffer;
}

void destroyFramebuffers(VkDevice device, std::vector<VkFramebuffer>& framebuffers) {
    for (VkFramebuffer framebuffer : framebuffers) {
        if (framebuffer != VK_NULL_HANDLE)
            vkDestroyFramebuffer(device, framebuffer, nullptr);
    }
    framebuffers.clear();
}

void setViewportAndScissor(VkCommandBuffer commandBuffer, VkExtent2D extent) {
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
}

// -- Pipeline validation ------------------------------------------------------
/// Creates a VMA buffer, returning the allocation (and the persistently
/// mapped pointer when `outMapped` is non-null and the MAPPED flag is set).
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

// -- Pipeline validation ------------------------------------------------------

/// Strict structural validation for pipelines handed to applyPipeline(): the
/// renderer assumes these rules hold while recording frames. Violations keep
/// the currently active pipeline alive.
bool validatePipeline(const RenderPipeline& pipeline, std::string& error) {
    const std::vector<RenderPassDesc>& passes = pipeline.passes();
    auto fail = [&error](std::string message) {
        error = std::move(message);
        return false;
    };

    if (passes.empty())
        return fail("pipeline has no passes");
    // beginFrame() records the application geometry into the first pass, so
    // it must be a scene pass.
    if (passes.front().kind != kScenePassKind)
        return fail(std::format("first pass '{}' must be a 'scene' pass (it receives the "
                                "recorded application geometry)", passes.front().name));

    for (size_t index = 0; index < passes.size(); ++index) {
        const RenderPassDesc& desc = passes[index];
        if (desc.kind != kScenePassKind && desc.kind != kPostPassKind)
            return fail(std::format("pass '{}': unknown kind '{}' (expected 'scene' or 'post')",
                                    desc.name, desc.kind));
        if (desc.name.empty())
            return fail(std::format("pass at index {}: name must not be empty", index));
        for (size_t previous = 0; previous < index; ++previous) {
            if (passes[previous].name == desc.name)
                return fail(std::format("duplicate pass name '{}'", desc.name));
        }

        if (desc.target != kSwapchainTarget) {
            if (desc.target.empty())
                return fail(std::format("pass '{}': offscreen target name must not be empty", desc.name));
            if ((desc.targetWidth == 0) != (desc.targetHeight == 0))
                return fail(std::format("pass '{}': target '{}' must set targetWidth/targetHeight "
                                        "together (0x0 = swapchain size)", desc.name, desc.target));
            for (size_t previous = 0; previous < index; ++previous) {
                const RenderPassDesc& other = passes[previous];
                if (other.target != kSwapchainTarget && other.target == desc.target &&
                    (other.targetWidth != desc.targetWidth || other.targetHeight != desc.targetHeight))
                    return fail(std::format("pass '{}': target '{}' is already declared with a "
                                            "different size", desc.name, desc.target));
            }
        }

        if (desc.kind == kPostPassKind) {
            if (desc.inputs.empty())
                return fail(std::format("post pass '{}': at least one input target is required", desc.name));
            for (const std::string& input : desc.inputs) {
                bool found = false;
                for (const RenderPassDesc& other : passes)
                    found |= (other.target != kSwapchainTarget && other.target == input);
                if (!found)
                    return fail(std::format("post pass '{}': input '{}' does not name an offscreen "
                                            "target rendered by any pass", desc.name, input));
            }
        }
    }

    // Exactly one swapchain pass, and it must be the last one (its output is
    // the presented image).
    size_t swapchainPassCount = 0;
    size_t lastSwapchainIndex = passes.size();
    for (size_t index = 0; index < passes.size(); ++index) {
        if (passes[index].target == kSwapchainTarget) {
            ++swapchainPassCount;
            lastSwapchainIndex = index;
        }
    }
    if (swapchainPassCount != 1)
        return fail(std::format("expected exactly one pass targeting the swapchain, found {}",
                                swapchainPassCount));
    if (lastSwapchainIndex != passes.size() - 1)
        return fail("the swapchain pass must be the last pass (its output is presented)");
    return true;
}

} // namespace

void Renderer::Impl::createFramebuffers() {
    const VkDevice device = context.device;
    const std::vector<VkImageView>& views = swapchain.views;
    const VkExtent2D extent = swapchain.extent;

    destroySwapchainFramebuffers();
    swapchainDepth.resize(views.size());
    framebuffers.resize(views.size());
    for (size_t index = 0; index < views.size(); ++index) {
        swapchainDepth[index].init(context, extent.width, extent.height, kDepthFormat);
        framebuffers[index] = createFramebuffer(device, renderPass, views[index],
                                                swapchainDepth[index].view, extent);
    }
}

void Renderer::Impl::destroySwapchainFramebuffers() {
    destroyFramebuffers(context.device, framebuffers);
    for (render::DepthImage& depth : swapchainDepth)
        depth.shutdown(context);
    swapchainDepth.clear();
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

int32_t Renderer::Impl::indexOfTarget(std::string_view name) const {
    for (size_t index = 0; index < offscreenTargetNames.size(); ++index) {
        if (offscreenTargetNames[index] == name)
            return static_cast<int32_t>(index);
    }
    return -1;
}

// -- Camera UBO ----------------------------------------------------------------

/// One persistently mapped UBO with a slice per frame in flight; beginFrame()
/// rewrites the active slice from the camera and flushes it for the GPU.
void Renderer::Impl::createCameraUbo() {
    VLK_VERIFY(cameraUboBuffer == VK_NULL_HANDLE, "Camera UBO already created");

    const VkDeviceSize size = static_cast<VkDeviceSize>(sizeof(CameraUbo)) *
                              render::MAX_FRAMES_IN_FLIGHT;
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = size;
    bufferInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocationInfo{};
    allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocationInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                           VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo allocationResult{};
    VLK_VK_CHECK(vmaCreateBuffer(context.allocator, &bufferInfo, &allocationInfo,
                                 &cameraUboBuffer, &cameraUboAllocation, &allocationResult));
    cameraUboMapped = allocationResult.pMappedData;
}

void Renderer::Impl::destroyCameraUbo() {
    if (cameraUboBuffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(context.allocator, cameraUboBuffer, cameraUboAllocation);
        cameraUboBuffer = VK_NULL_HANDLE;
        cameraUboAllocation = VK_NULL_HANDLE;
        cameraUboMapped = nullptr;
    }
}

void Renderer::Impl::updateCameraUbo(VkExtent2D extent) {
    CameraUbo data{};
    if (camera != nullptr) {
        data.view = camera->view();
        const float aspect = extent.height > 0
            ? static_cast<float>(extent.width) / static_cast<float>(extent.height)
            : 1.0f;
        data.proj = camera->projection(aspect);
    } else {
        data.view = glm::mat4(1.0f);
        data.proj = glm::mat4(1.0f);
        if (!warnedNoCamera) {
            VLK_LOG_WARN("Renderer: no camera set (setCamera); meshes draw with an identity "
                         "view/projection");
            warnedNoCamera = true;
        }
    }

    const VkDeviceSize offset = static_cast<VkDeviceSize>(frameIndex) * sizeof(CameraUbo);
    std::memcpy(static_cast<std::uint8_t*>(cameraUboMapped) + offset, &data, sizeof(CameraUbo));
    vmaFlushAllocation(context.allocator, cameraUboAllocation, offset, sizeof(CameraUbo));
}

// -- Mesh storage ----------------------------------------------------------------

/// Frees every registered mesh. Must run with the device idle (shutdown path;
/// GpuMesh::destroy waits first on its own).
void Renderer::Impl::destroyAllMeshes() {
    if (meshes.empty())
        return;
    if (context.device != VK_NULL_HANDLE)
        VLK_VK_CHECK(vkDeviceWaitIdle(context.device));
    for (auto& [id, meshBuffers] : meshes) {
        vmaDestroyBuffer(context.allocator, meshBuffers.vertexBuffer, meshBuffers.vertexAllocation);
        vmaDestroyBuffer(context.allocator, meshBuffers.indexBuffer, meshBuffers.indexAllocation);
    }
    meshes.clear();
    nextMeshId = 1;
}

/// Tears down all per-pass GPU state and offscreen targets. Must run with the
/// device idle (shutdown path or recreateSwapchain/applyPipeline wait first).
void Renderer::Impl::destroyPipelineRuntime() {
    const VkDevice device = context.device;

    for (PassRuntime& runtime : passRuntimes) {
        runtime.geometryPipeline.shutdown(context);
        runtime.postPipeline.shutdown(context);
        runtime.meshPipeline.shutdown(context);
        if (runtime.postDescriptorPool != VK_NULL_HANDLE) {
            // Descriptor sets are freed with their pool.
            vkDestroyDescriptorPool(device, runtime.postDescriptorPool, nullptr);
            runtime.postDescriptorPool = VK_NULL_HANDLE;
        }
        if (runtime.postSetLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(device, runtime.postSetLayout, nullptr);
            runtime.postSetLayout = VK_NULL_HANDLE;
        }
        if (runtime.meshDescriptorPool != VK_NULL_HANDLE) {
            // Descriptor sets are freed with their pool.
            vkDestroyDescriptorPool(device, runtime.meshDescriptorPool, nullptr);
            runtime.meshDescriptorPool = VK_NULL_HANDLE;
        }
        if (runtime.meshSetLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(device, runtime.meshSetLayout, nullptr);
            runtime.meshSetLayout = VK_NULL_HANDLE;
        }
        runtime.meshCameraSets.fill(VK_NULL_HANDLE);
        if (runtime.framebuffer != VK_NULL_HANDLE) {
            vkDestroyFramebuffer(device, runtime.framebuffer, nullptr);
            runtime.framebuffer = VK_NULL_HANDLE;
        }
        if (runtime.renderPass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(device, runtime.renderPass, nullptr);
            runtime.renderPass = VK_NULL_HANDLE;
        }
        runtime.postInputSets.clear();
    }
    passRuntimes.clear();

    for (render::OffscreenTarget& target : offscreenTargets)
        target.shutdown(context);
    offscreenTargets.clear();
    offscreenTargetNames.clear();
}

/// Builds offscreen targets and per-pass GPU state (render passes,
/// framebuffers, pipelines, descriptor sets) from the current pipeline.
void Renderer::Impl::createPipelineRuntime() {
    const VkDevice device = context.device;
    const std::vector<RenderPassDesc>& passes = pipeline.passes();
    VLK_VERIFY(!passes.empty(), "createPipelineRuntime called with an empty pipeline");

    // 1. Offscreen targets, deduplicated by name; the first pass naming a
    //    target decides its size (0x0 follows the swapchain extent).
    for (const RenderPassDesc& desc : passes) {
        if (desc.target == kSwapchainTarget || indexOfTarget(desc.target) >= 0)
            continue;
        const uint32_t width = desc.targetWidth != 0 ? desc.targetWidth : swapchain.extent.width;
        const uint32_t height = desc.targetHeight != 0 ? desc.targetHeight : swapchain.extent.height;
        offscreenTargetNames.push_back(desc.target);
        render::OffscreenTarget& target = offscreenTargets.emplace_back();
        target.init(context, width, height, swapchain.format);
    }

    // 2. Per-pass runtime state.
    passRuntimes.resize(passes.size());
    for (size_t index = 0; index < passes.size(); ++index) {
        const RenderPassDesc& desc = passes[index];
        PassRuntime& runtime = passRuntimes[index];
        runtime.isPost = (desc.kind == kPostPassKind);

        // Swapchain passes share the present render pass and per-image
        // framebuffers; offscreen passes get their own render pass (final
        // layout: samplable, plus a depth attachment) plus a single
        // framebuffer.
        VkRenderPass targetRenderPass = VK_NULL_HANDLE;
        if (desc.target == kSwapchainTarget) {
            runtime.offscreenIndex = -1;
            targetRenderPass = renderPass;
        } else {
            runtime.offscreenIndex = indexOfTarget(desc.target);
            VLK_VERIFY(runtime.offscreenIndex >= 0, "Offscreen target '{}' missing", desc.target);
            const render::OffscreenTarget& target =
                offscreenTargets[static_cast<size_t>(runtime.offscreenIndex)];
            targetRenderPass = createOffscreenRenderPass(device, target.format, kDepthFormat);
            runtime.renderPass = targetRenderPass;
            runtime.framebuffer = createFramebuffer(device, targetRenderPass, target.view,
                                                    target.depth.view, target.extent);
        }

        const std::filesystem::path vertexPath = fs::Paths::assetPath(desc.vertexShader + ".spv");
        const std::filesystem::path fragmentPath = fs::Paths::assetPath(desc.fragmentShader + ".spv");

        if (runtime.isPost) {
            // Sampled-input set layout (binding 0: combined image sampler),
            // then the fullscreen pipeline built on top of it.
            VkDescriptorSetLayoutBinding binding{};
            binding.binding = 0;
            binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            binding.descriptorCount = 1;
            binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

            VkDescriptorSetLayoutCreateInfo layoutInfo{};
            layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            layoutInfo.bindingCount = 1;
            layoutInfo.pBindings = &binding;
            VLK_VK_CHECK(vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &runtime.postSetLayout));

            runtime.postPipeline.init(context, targetRenderPass, vertexPath, fragmentPath,
                                      0, {runtime.postSetLayout});

            // One descriptor set per input target; set 0 (inputs[0]) is the
            // one bound when drawing. Rebuilt whenever targets are rebuilt.
            if (!desc.inputs.empty()) {
                VkDescriptorPoolSize poolSize{};
                poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                poolSize.descriptorCount = static_cast<uint32_t>(desc.inputs.size());

                VkDescriptorPoolCreateInfo poolInfo{};
                poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
                poolInfo.maxSets = static_cast<uint32_t>(desc.inputs.size());
                poolInfo.poolSizeCount = 1;
                poolInfo.pPoolSizes = &poolSize;
                VLK_VK_CHECK(vkCreateDescriptorPool(device, &poolInfo, nullptr, &runtime.postDescriptorPool));

                runtime.postInputSets.resize(desc.inputs.size());
                for (size_t input = 0; input < desc.inputs.size(); ++input) {
                    const int32_t sourceIndex = indexOfTarget(desc.inputs[input]);
                    VLK_VERIFY(sourceIndex >= 0, "Post pass input '{}' names no offscreen target",
                               desc.inputs[input]);
                    const render::OffscreenTarget& source =
                        offscreenTargets[static_cast<size_t>(sourceIndex)];

                    VkDescriptorSetAllocateInfo allocateInfo{};
                    allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                    allocateInfo.descriptorPool = runtime.postDescriptorPool;
                    allocateInfo.descriptorSetCount = 1;
                    allocateInfo.pSetLayouts = &runtime.postSetLayout;
                    VLK_VK_CHECK(vkAllocateDescriptorSets(device, &allocateInfo,
                                                          &runtime.postInputSets[input]));

                    VkDescriptorImageInfo imageInfo{};
                    imageInfo.sampler = source.sampler;
                    imageInfo.imageView = source.view;
                    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

                    VkWriteDescriptorSet write{};
                    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                    write.dstSet = runtime.postInputSets[input];
                    write.dstBinding = 0;
                    write.descriptorCount = 1;
                    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                    write.pImageInfo = &imageInfo;
                    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
                }
            }
        } else {
            // Scene pass: the application geometry pipeline (push constants),
            // same shape as the milestone-2 demo pipeline.
            runtime.geometryPipeline.init(context, targetRenderPass, vertexPath, fragmentPath);

            // Mesh pipeline: vertex input matching render::Vertex, camera UBO
            // at set 0, 80-byte vertex-stage push constants, depth test/write
            // on. One camera descriptor set per frame in flight.
            VkDescriptorSetLayoutBinding cameraBinding{};
            cameraBinding.binding = 0;
            cameraBinding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            cameraBinding.descriptorCount = 1;
            cameraBinding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;

            VkDescriptorSetLayoutCreateInfo setLayoutInfo{};
            setLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            setLayoutInfo.bindingCount = 1;
            setLayoutInfo.pBindings = &cameraBinding;
            VLK_VK_CHECK(vkCreateDescriptorSetLayout(device, &setLayoutInfo, nullptr,
                                                     &runtime.meshSetLayout));

            VkDescriptorPoolSize poolSize{};
            poolSize.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            poolSize.descriptorCount = render::MAX_FRAMES_IN_FLIGHT;

            VkDescriptorPoolCreateInfo poolInfo{};
            poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            poolInfo.maxSets = render::MAX_FRAMES_IN_FLIGHT;
            poolInfo.poolSizeCount = 1;
            poolInfo.pPoolSizes = &poolSize;
            VLK_VK_CHECK(vkCreateDescriptorPool(device, &poolInfo, nullptr,
                                                &runtime.meshDescriptorPool));

            for (uint32_t frame = 0; frame < render::MAX_FRAMES_IN_FLIGHT; ++frame) {
                VkDescriptorSetAllocateInfo allocateInfo{};
                allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                allocateInfo.descriptorPool = runtime.meshDescriptorPool;
                allocateInfo.descriptorSetCount = 1;
                allocateInfo.pSetLayouts = &runtime.meshSetLayout;
                VLK_VK_CHECK(vkAllocateDescriptorSets(device, &allocateInfo,
                                                      &runtime.meshCameraSets[frame]));

                VkDescriptorBufferInfo bufferInfo{};
                bufferInfo.buffer = cameraUboBuffer;
                bufferInfo.offset = static_cast<VkDeviceSize>(frame) * sizeof(Impl::CameraUbo);
                bufferInfo.range = sizeof(Impl::CameraUbo);

                VkWriteDescriptorSet write{};
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet = runtime.meshCameraSets[frame];
                write.dstBinding = 0;
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                write.pBufferInfo = &bufferInfo;
                vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
            }

            VkVertexInputBindingDescription vertexBinding{};
            vertexBinding.binding = 0;
            vertexBinding.stride = sizeof(Vertex);
            vertexBinding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

            std::array<VkVertexInputAttributeDescription, 3> vertexAttributes{};
            vertexAttributes[0].location = 0; // position
            vertexAttributes[0].binding = 0;
            vertexAttributes[0].format = VK_FORMAT_R32G32B32_SFLOAT;
            vertexAttributes[0].offset = 0;
            vertexAttributes[1].location = 1; // normal
            vertexAttributes[1].binding = 0;
            vertexAttributes[1].format = VK_FORMAT_R32G32B32_SFLOAT;
            vertexAttributes[1].offset = sizeof(glm::vec3);
            vertexAttributes[2].location = 2; // uv
            vertexAttributes[2].binding = 0;
            vertexAttributes[2].format = VK_FORMAT_R32G32_SFLOAT;
            vertexAttributes[2].offset = 2 * sizeof(glm::vec3);

            VkPipelineVertexInputStateCreateInfo vertexInput{};
            vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
            vertexInput.vertexBindingDescriptionCount = 1;
            vertexInput.pVertexBindingDescriptions = &vertexBinding;
            vertexInput.vertexAttributeDescriptionCount =
                static_cast<uint32_t>(vertexAttributes.size());
            vertexInput.pVertexAttributeDescriptions = vertexAttributes.data();

            const std::filesystem::path meshVertexPath = fs::Paths::assetPath("shaders/mesh.vert.spv");
            const std::filesystem::path meshFragmentPath =
                fs::Paths::assetPath("shaders/mesh.frag.spv");
            runtime.meshPipeline.init(context, targetRenderPass, meshVertexPath, meshFragmentPath,
                                      sizeof(MeshPushConstants), {runtime.meshSetLayout},
                                      &vertexInput, /*depthTestAndWrite=*/true);
        }
    }
}

/// Rebuilds swapchain + render pipeline runtime for a new framebuffer size.
/// Offscreen targets sized 0x0 follow the swapchain extent; explicitly sized
/// targets keep their size (they are rebuilt from the same descriptors).
void Renderer::Impl::recreateSwapchain(uint32_t width, uint32_t height) {
    VLK_VK_CHECK(vkDeviceWaitIdle(context.device));

    destroySwapchainFramebuffers();

    const VkFormat previousFormat = swapchain.format;
    swapchain.recreate(context, width, height);
    lastFramebufferWidth = width;
    lastFramebufferHeight = height;

    if (swapchain.format != previousFormat) {
        // Render pass compatibility depends on the color format.
        vkDestroyRenderPass(context.device, renderPass, nullptr);
        renderPass = createSwapchainRenderPass(context.device, swapchain.format, kDepthFormat);
    }

    // Everything hanging off the old swapchain size/views is rebuilt: the
    // pass runtimes pick up fresh target views and pipelines.
    destroyPipelineRuntime();
    createPipelineRuntime();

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

    // Swapchain for the current window size.
    uint32_t width = 0;
    uint32_t height = 0;
    window.framebufferSize(width, height);
    impl->swapchain.init(impl->context, width, height);
    impl->lastFramebufferWidth = width;
    impl->lastFramebufferHeight = height;

    // Render pass follows the swapchain's color format (+ depth attachment).
    impl->renderPass = createSwapchainRenderPass(impl->context.device, impl->swapchain.format,
                                                 kDepthFormat);

    // Per-frame command buffers + synchronization.
    impl->frames.init(impl->context);

    impl->createPresentDone();
    impl->createFramebuffers();

    // Mesh pipeline support: persistently mapped camera UBO plus a command
    // pool for one-off staging uploads.
    impl->createCameraUbo();
    {
        VkCommandPoolCreateInfo uploadPoolInfo{};
        uploadPoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        uploadPoolInfo.queueFamilyIndex = impl->context.graphicsFamily;
        VLK_VK_CHECK(vkCreateCommandPool(impl->context.device, &uploadPoolInfo, nullptr,
                                         &impl->uploadPool));
    }

    // Milestone-6: render pipeline. Default = a single scene pass straight
    // into the swapchain (the milestone-2 behavior); a manifest next to the
    // executable replaces it.
    RenderPipelineBuilder defaultPipeline;
    RenderPassDesc scenePass;
    scenePass.name = "scene";
    scenePass.kind = kScenePassKind;
    scenePass.target = kSwapchainTarget;
    scenePass.clearColor = impl->clearColor;
    scenePass.vertexShader = "shaders/triangle.vert";
    scenePass.fragmentShader = "shaders/triangle.frag";
    impl->pipeline = defaultPipeline.addPass(scenePass).build();
    impl->createPipelineRuntime();

    impl_ = impl.release();

    if (std::optional<RenderPipeline> manifest =
            RenderPipeline::loadManifest(fs::Paths::assetPath("render_pipeline.json"))) {
        if (applyPipeline(*manifest))
            VLK_LOG_INFO("Render pipeline manifest applied");
        else
            VLK_LOG_WARN("Render pipeline manifest rejected; keeping the default pipeline");
    } else {
        VLK_LOG_INFO("Using the default built-in render pipeline (no usable manifest)");
    }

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

    // Reverse creation order: meshes + camera UBO + upload pool, pass
    // runtimes (pipelines, descriptor pools, offscreen targets), swapchain
    // framebuffers + depth images, present semaphores, the present render
    // pass, frame resources, swapchain, then the context (allocator, surface,
    // messenger, device, instance).
    impl.destroyAllMeshes();
    impl.destroyCameraUbo();
    if (impl.uploadPool != VK_NULL_HANDLE) {
        vkDestroyCommandPool(impl.context.device, impl.uploadPool, nullptr);
        impl.uploadPool = VK_NULL_HANDLE;
    }
    impl.destroyPipelineRuntime();
    impl.destroySwapchainFramebuffers();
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

    const std::vector<RenderPassDesc>& passes = impl.pipeline.passes();
    if (impl.passRuntimes.empty() || passes.empty()) {
        impl.activeCommandBuffer = CommandBuffer();
        return nullptr;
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

    // The first pass is the scene pass (validated): begin it against its own
    // target — either the acquired swapchain image or an offscreen target.
    const RenderPassDesc& firstPass = passes.front();
    const Impl::PassRuntime& firstRuntime = impl.passRuntimes.front();

    // Two attachments: color (the pass's clear color) and depth (cleared to 1
    // = far plane for the LessOrEqual compare op).
    std::array<VkClearValue, 2> clearValues{};
    const ClearColor& clear = impl.pipelineIsDefault ? impl.clearColor : firstPass.clearColor;
    clearValues[0].color.float32[0] = clear.r;
    clearValues[0].color.float32[1] = clear.g;
    clearValues[0].color.float32[2] = clear.b;
    clearValues[0].color.float32[3] = clear.a;
    clearValues[1].depthStencil = {1.0f, 0u};

    VkExtent2D extent{};
    VkRenderPassBeginInfo renderPassBegin{};
    renderPassBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    if (firstPass.target == kSwapchainTarget) {
        renderPassBegin.renderPass = impl.renderPass;
        renderPassBegin.framebuffer = impl.framebuffers[imageIndex];
        extent = impl.swapchain.extent;
    } else {
        const render::OffscreenTarget& target =
            impl.offscreenTargets[static_cast<size_t>(firstRuntime.offscreenIndex)];
        renderPassBegin.renderPass = firstRuntime.renderPass;
        renderPassBegin.framebuffer = firstRuntime.framebuffer;
        extent = target.extent;
    }
    renderPassBegin.renderArea.offset = VkOffset2D{0, 0};
    renderPassBegin.renderArea.extent = extent;
    renderPassBegin.clearValueCount = static_cast<uint32_t>(clearValues.size());
    renderPassBegin.pClearValues = clearValues.data();
    vkCmdBeginRenderPass(commandBuffer, &renderPassBegin, VK_SUBPASS_CONTENTS_INLINE);

    // Dynamic state for this pass's render target size.
    setViewportAndScissor(commandBuffer, extent);
    impl.activeExtent = extent;

    // Feed the mesh pipeline's camera UBO for this frame in flight (aspect
    // from the open scene pass's target extent).
    impl.updateCameraUbo(extent);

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
    const std::vector<RenderPassDesc>& passes = impl.pipeline.passes();

    // Finalize the first scene pass opened by beginFrame().
    vkCmdEndRenderPass(commandBuffer);

    // Execute the remaining passes in order: post passes draw a fullscreen
    // triangle sampling their input target; scene passes only clear their
    // target (the application geometry was recorded into the first pass).
    // The last pass targets the swapchain (presented by the submit below).
    for (size_t index = 1; index < passes.size() && index < impl.passRuntimes.size(); ++index) {
        const RenderPassDesc& desc = passes[index];
        const Impl::PassRuntime& runtime = impl.passRuntimes[index];

        VkExtent2D extent{};
        VkRenderPassBeginInfo renderPassBegin{};
        renderPassBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        if (desc.target == kSwapchainTarget) {
            renderPassBegin.renderPass = impl.renderPass;
            renderPassBegin.framebuffer = impl.framebuffers[impl.currentImageIndex];
            extent = impl.swapchain.extent;
        } else {
            const render::OffscreenTarget& target =
                impl.offscreenTargets[static_cast<size_t>(runtime.offscreenIndex)];
            renderPassBegin.renderPass = runtime.renderPass;
            renderPassBegin.framebuffer = runtime.framebuffer;
            extent = target.extent;
        }
        renderPassBegin.renderArea.offset = VkOffset2D{0, 0};
        renderPassBegin.renderArea.extent = extent;

        // Post passes fully cover their target; clear black as a safe
        // backdrop. Scene passes clear with their descriptor's color (or the
        // global one while the default pipeline is active). Both clear depth
        // alongside the color attachment.
        std::array<VkClearValue, 2> clearValues{};
        const ClearColor& clear = desc.kind == kPostPassKind
                                      ? ClearColor{0.0f, 0.0f, 0.0f, 1.0f}
                                      : (impl.pipelineIsDefault ? impl.clearColor : desc.clearColor);
        clearValues[0].color.float32[0] = clear.r;
        clearValues[0].color.float32[1] = clear.g;
        clearValues[0].color.float32[2] = clear.b;
        clearValues[0].color.float32[3] = clear.a;
        clearValues[1].depthStencil = {1.0f, 0u};
        renderPassBegin.clearValueCount = static_cast<uint32_t>(clearValues.size());
        renderPassBegin.pClearValues = clearValues.data();

        vkCmdBeginRenderPass(commandBuffer, &renderPassBegin, VK_SUBPASS_CONTENTS_INLINE);
        setViewportAndScissor(commandBuffer, extent);

        if (runtime.isPost) {
            vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, runtime.postPipeline.handle);
            if (!runtime.postInputSets.empty()) {
                vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                        runtime.postPipeline.layout, 0, 1, &runtime.postInputSets[0],
                                        0, nullptr);
            }
            vkCmdDraw(commandBuffer, 3, 1, 0, 0);
        }

        vkCmdEndRenderPass(commandBuffer);
    }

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
    if (impl.passRuntimes.empty())
        return;
    const Impl::PassRuntime& runtime = impl.passRuntimes.front();
    VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(cmd->native());

    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, runtime.geometryPipeline.handle);

    // Scale the NDC positions to the open scene pass's target aspect so the
    // demo keeps its shape: the longer axis shrinks to match the shorter one.
    const VkExtent2D extent = impl.activeExtent;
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

    vkCmdPushConstants(commandBuffer, runtime.geometryPipeline.layout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                       sizeof(render::DemoPushConstants), &pushConstants);
    vkCmdDraw(commandBuffer, 3, 1, 0, 0);
}

void Renderer::setCamera(const CameraNode* camera) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::setCamera called before init; ignoring");
        return;
    }
    impl_->camera = camera;
}

void Renderer::drawMesh(CommandBuffer* cmd, const GpuMesh& mesh, const glm::mat4& model,
                        const glm::vec4& tintColor) {
    VLK_VERIFY(impl_ != nullptr, "Renderer::drawMesh called before init");
    VLK_VERIFY(cmd != nullptr && cmd->native() != nullptr,
               "Renderer::drawMesh called with no active command buffer");

    if (!mesh.valid()) {
        VLK_LOG_WARN("Renderer::drawMesh called with an invalid mesh; ignoring");
        return;
    }

    Impl& impl = *impl_;
    if (impl.passRuntimes.empty())
        return;
    const Impl::PassRuntime& runtime = impl.passRuntimes.front();
    if (runtime.meshPipeline.handle == VK_NULL_HANDLE)
        return;

    const auto found = impl.meshes.find(mesh.id_);
    if (found == impl.meshes.end()) {
        VLK_LOG_WARN("Renderer::drawMesh: mesh {} is not registered (already destroyed?); ignoring",
                     mesh.id_);
        return;
    }
    const Impl::MeshBuffers& buffers = found->second;

    VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(cmd->native());

    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, runtime.meshPipeline.handle);

    // Camera UBO slice for this frame in flight.
    const VkDescriptorSet cameraSet = runtime.meshCameraSets[impl.frameIndex];
    if (cameraSet != VK_NULL_HANDLE) {
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                runtime.meshPipeline.layout, 0, 1, &cameraSet, 0, nullptr);
    }

    const Impl::MeshPushConstants pushConstants{model, tintColor};
    vkCmdPushConstants(commandBuffer, runtime.meshPipeline.layout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                       sizeof(Impl::MeshPushConstants), &pushConstants);

    VkDeviceSize vertexOffset = 0;
    vkCmdBindVertexBuffers(commandBuffer, 0, 1, &buffers.vertexBuffer, &vertexOffset);
    vkCmdBindIndexBuffer(commandBuffer, buffers.indexBuffer, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(commandBuffer, buffers.indexCount, 1, 0, 0, 0);
}

uint32_t Renderer::createMesh(const MeshData& data) {
    VLK_VERIFY(impl_ != nullptr, "Renderer::createMesh called before init");
    VLK_VERIFY(!data.vertices.empty(), "MeshData carries no vertices");
    VLK_VERIFY(!data.indices.empty(), "MeshData carries no indices");

    Impl& impl = *impl_;
    const render::Context& context = impl.context;
    const VkDevice device = context.device;
    VmaAllocator allocator = context.allocator;

    const VkDeviceSize vertexSize = static_cast<VkDeviceSize>(sizeof(Vertex)) * data.vertices.size();
    const VkDeviceSize indexSize = static_cast<VkDeviceSize>(sizeof(uint32_t)) * data.indices.size();

    // 1. Staging copies (host-visible, persistently mapped) + device-local
    //    targets created once and drawn from for the mesh's lifetime.
    void* stagingVertexMapped = nullptr;
    void* stagingIndexMapped = nullptr;
    VmaAllocation stagingVertexAllocation = VK_NULL_HANDLE;
    VmaAllocation stagingIndexAllocation = VK_NULL_HANDLE;
    VkBuffer stagingVertex = createVmaBuffer(
        allocator, vertexSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
            VMA_ALLOCATION_CREATE_MAPPED_BIT,
        VMA_MEMORY_USAGE_AUTO, stagingVertexAllocation, &stagingVertexMapped);
    VkBuffer stagingIndex = createVmaBuffer(
        allocator, indexSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
            VMA_ALLOCATION_CREATE_MAPPED_BIT,
        VMA_MEMORY_USAGE_AUTO, stagingIndexAllocation, &stagingIndexMapped);

    VmaAllocation vertexAllocation = VK_NULL_HANDLE;
    VmaAllocation indexAllocation = VK_NULL_HANDLE;
    VkBuffer vertexBuffer = createVmaBuffer(
        allocator, vertexSize,
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0,
        VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, vertexAllocation, nullptr);
    VkBuffer indexBuffer = createVmaBuffer(
        allocator, indexSize,
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0,
        VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, indexAllocation, nullptr);

    std::memcpy(stagingVertexMapped, data.vertices.data(), static_cast<size_t>(vertexSize));
    std::memcpy(stagingIndexMapped, data.indices.data(), static_cast<size_t>(indexSize));
    VLK_VK_CHECK(vmaFlushAllocation(allocator, stagingVertexAllocation, 0, vertexSize));
    VLK_VK_CHECK(vmaFlushAllocation(allocator, stagingIndexAllocation, 0, indexSize));

    // 2. One-off copy submission on the graphics queue, fenced wait.
    VkCommandBufferAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocateInfo.commandPool = impl.uploadPool;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocateInfo.commandBufferCount = 1;
    VkCommandBuffer uploadCommandBuffer = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkAllocateCommandBuffers(device, &allocateInfo, &uploadCommandBuffer));

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    VLK_VK_CHECK(vkBeginCommandBuffer(uploadCommandBuffer, &beginInfo));

    VkBufferCopy vertexCopy{0, 0, vertexSize};
    vkCmdCopyBuffer(uploadCommandBuffer, stagingVertex, vertexBuffer, 1, &vertexCopy);
    VkBufferCopy indexCopy{0, 0, indexSize};
    vkCmdCopyBuffer(uploadCommandBuffer, stagingIndex, indexBuffer, 1, &indexCopy);

    VLK_VK_CHECK(vkEndCommandBuffer(uploadCommandBuffer));

    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence uploadFence = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkCreateFence(device, &fenceInfo, nullptr, &uploadFence));

    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &uploadCommandBuffer;
    VLK_VK_CHECK(vkQueueSubmit(context.graphicsQueue, 1, &submitInfo, uploadFence));
    VLK_VK_CHECK(vkWaitForFences(device, 1, &uploadFence, VK_TRUE, UINT64_MAX));

    // 3. Cleanup: staging buffers and the one-off submission go away.
    vkDestroyFence(device, uploadFence, nullptr);
    vkFreeCommandBuffers(device, impl.uploadPool, 1, &uploadCommandBuffer);
    vmaDestroyBuffer(allocator, stagingVertex, stagingVertexAllocation);
    vmaDestroyBuffer(allocator, stagingIndex, stagingIndexAllocation);

    const uint32_t meshId = impl.nextMeshId++;
    Impl::MeshBuffers& meshBuffers = impl.meshes[meshId];
    meshBuffers.vertexBuffer = vertexBuffer;
    meshBuffers.vertexAllocation = vertexAllocation;
    meshBuffers.indexBuffer = indexBuffer;
    meshBuffers.indexAllocation = indexAllocation;
    meshBuffers.indexCount = static_cast<uint32_t>(data.indices.size());

    VLK_LOG_INFO("Mesh uploaded ({} vertices, {} indices)", data.vertices.size(),
                 data.indices.size());
    return meshId;
}

void Renderer::destroyMesh(uint32_t meshId) {
    if (impl_ == nullptr || meshId == 0)
        return;

    Impl& impl = *impl_;
    const auto found = impl.meshes.find(meshId);
    if (found == impl.meshes.end())
        return;

    // The buffers may still be referenced by the last submitted frame; go
    // through the device idle before freeing (meshes are destroyed rarely).
    if (impl.context.device != VK_NULL_HANDLE)
        VLK_VK_CHECK(vkDeviceWaitIdle(impl.context.device));

    vmaDestroyBuffer(impl.context.allocator, found->second.vertexBuffer,
                     found->second.vertexAllocation);
    vmaDestroyBuffer(impl.context.allocator, found->second.indexBuffer,
                     found->second.indexAllocation);
    impl.meshes.erase(found);
}

bool Renderer::applyPipeline(const RenderPipeline& pipeline) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::applyPipeline called before init; ignoring");
        return false;
    }

    std::string error;
    if (!validatePipeline(pipeline, error)) {
        VLK_LOG_ERROR("Render pipeline rejected: {}", error);
        return false;
    }

    Impl& impl = *impl_;
    VLK_VK_CHECK(vkDeviceWaitIdle(impl.context.device));

    // Rebuild all render target and pass state from the new pipeline. The
    // old pipeline stays active when validation failed (handled above);
    // Vulkan resource failures remain fatal per engine policy (VLK_VK_CHECK).
    impl.destroyPipelineRuntime();
    impl.pipeline = pipeline;
    impl.pipelineIsDefault = false;
    impl.createPipelineRuntime();

    std::string listing;
    for (const RenderPassDesc& desc : impl.pipeline.passes()) {
        if (!listing.empty())
            listing += ", ";
        listing += std::format("'{}' ({}) -> {}", desc.name, desc.kind, desc.target);
    }
    VLK_LOG_INFO("Render pipeline applied: {} pass(es): {}", impl.pipeline.passes().size(), listing);
    return true;
}

const RenderPipeline& Renderer::pipeline() const {
    VLK_VERIFY(impl_ != nullptr, "Renderer::pipeline() called before init");
    return impl_->pipeline;
}

} // namespace vlk

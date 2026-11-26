#include "vlk/Render/Renderer.hpp"

#include "Vulkan/Context.hpp"
#include "Vulkan/DepthImage.hpp"
#include "Vulkan/FrameResources.hpp"
#include "Vulkan/GraphicsPipeline.hpp"
#include "Vulkan/OffscreenTarget.hpp"
#include "Vulkan/Swapchain.hpp"
#include "vlk/Render/Camera.hpp"
#include "vlk/Render/Material.hpp"
#include "vlk/Render/Mesh.hpp"
#include "vlk/UI/UIRenderer.hpp"
#include "vlk/Render/MeshLoader.hpp"
#include "vlk/Render/RenderPipeline.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Serialize/Serialize.hpp"
#include "vlk/Window/Window.hpp"

// Editor overlay: ImGui draw data handed over via renderImGui() is recorded
// into the final swapchain pass by endFrame(). Included after Context.hpp so
// volk (and its VK_NO_PROTOTYPES) is already in effect.
#include <imgui.h>
#include <backends/imgui_impl_vulkan.h>

// Single TU defining the stb_image implementation for the whole engine: all
// texture decode paths (file, memory) go through Renderer.cpp so other TUs
// must not define STB_IMAGE_IMPLEMENTATION.
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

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

    // -- Editor (ImGui) overlay support -----------------------------------------
    /// Overlay variant of the present pass: LOADs the presented image instead
    /// of clearing (setOverlayFinalPass). The first frame after enabling —
    /// and after every swapchain recreate — still clears: a freshly created
    /// swapchain image starts in the UNDEFINED layout, which a LOAD pass is
    /// not allowed to reference (it requires initialLayout PRESENT_SRC).
    VkRenderPass overlayRenderPass = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> overlayFramebuffers;
    std::vector<render::DepthImage> overlayDepth;
    bool overlayFinalPass = false;
    bool overlayFirstFrame = true;

    /// ImGui draw data handed over by Editor::render() this frame; recorded
    /// into the final swapchain pass by endFrame().
    void* pendingImGuiDrawData = nullptr;

    /// Bumped whenever the pass runtime is rebuilt (init, resize, pipeline
    /// change); exposed through getImGuiBackendInfo so the editor can pin and
    /// re-create GPU objects tied to the pass runtime.
    uint32_t runtimeGeneration = 0;

    /// The instance's Vulkan API version (Context::init uses the same value).
    static constexpr uint32_t kVulkanApiVersion = VK_API_VERSION_1_3;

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

    /// Push-constant block for the mesh pipeline ({mat4 model;}). The tint
    /// and shininess moved into the material descriptor (set 1) in milestone
    /// A3; the model matrix stays a push constant.
    struct MeshPushConstants {
        glm::mat4 model;
    };

    /// Material params block for the mesh pipeline's set 1 binding 1
    /// (std140: vec4 tint, float shininess). Bound as a
    /// UNIFORM_BUFFER_DYNAMIC descriptor so the legacy tint-based drawMesh
    /// overload can write a fresh slice per draw call.
    struct MaterialParams {
        glm::vec4 tint;
        float shininess;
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

    /// Command pool for one-off staging uploads (mesh + texture creation).
    VkCommandPool uploadPool = VK_NULL_HANDLE;

    // Milestone A3: textures + materials. GPU state is keyed by the public
    // handle ids; Texture/Material are thin wrappers around create*/destroy*.
    struct TextureResources {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE;
    };
    struct MaterialGpu {
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkBuffer paramsBuffer = VK_NULL_HANDLE;
        VmaAllocation paramsAllocation = VK_NULL_HANDLE;
    };

    std::unordered_map<uint32_t, TextureResources> textures;
    uint32_t nextTextureId = 1;
    /// Renderer-owned 1x1 opaque white fallback texture (bound when a
    /// material has no albedo texture). Created at init with the first id.
    uint32_t defaultWhiteTextureId = 0;
    std::unordered_map<std::string, uint32_t> texturePathCache;

    std::unordered_map<uint32_t, MaterialGpu> materials;
    uint32_t nextMaterialId = 1;
    /// Material descriptor infra, shared by every scene pass's mesh pipeline
    /// (created once at init; survives pipeline rebuilds).
    VkDescriptorSetLayout materialSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool materialDescriptorPool = VK_NULL_HANDLE;
    /// Set for the legacy tint overload: white texture + a per-call params
    /// slice from the ring buffer below (UNIFORM_BUFFER_DYNAMIC binding).
    VkDescriptorSet defaultMaterialSet = VK_NULL_HANDLE;
    /// Persistently mapped params ring: kMaterialRingSlices aligned slices
    /// consumed round-robin by the legacy tint overload. A slice is only
    /// referenced by the command buffer that recorded it; with the usual
    /// draw counts far below the ring size per in-flight window, reuse
    /// cannot clobber a slice still being read (only 2 frames in flight).
    static constexpr uint32_t kMaterialRingSlices = 256;
    VkDeviceSize materialRingStride = 0;
    uint32_t materialUboAlignment = 256; // vk limits.minUniformBufferOffsetAlignment
    VkBuffer materialRingBuffer = VK_NULL_HANDLE;
    VmaAllocation materialRingAllocation = VK_NULL_HANDLE;
    void* materialRingMapped = nullptr;
    uint32_t materialRingCursor = 0;

    /// MeshNode asset cache: path -> uploaded mesh (renderer-owned; freed
    /// with all other meshes at shutdown).
    struct CachedMeshAsset {
        uint32_t id = 0;
        uint32_t indexCount = 0;
    };
    std::unordered_map<std::string, CachedMeshAsset> meshPathCache;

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

    void createMaterialRuntime();
    void destroyMaterialRuntime();
    uint32_t createTexture(uint32_t width, uint32_t height, const uint8_t* rgba);
    uint32_t loadTextureAsset(std::string_view path);      // stb_image decode, 0 on failure
    uint32_t loadTextureMemory(const uint8_t* data, size_t size);
    void destroyAllTextures();
    uint32_t resolveTextureForMaterial(const std::string& texturePath);
    uint32_t writeTintSlice(const glm::vec4& tint);

    int32_t indexOfTarget(std::string_view name) const;
    void destroyPipelineRuntime();
    void createPipelineRuntime();

    /// Shared tail of both drawMesh overloads: binds the mesh pipeline, the
    /// camera set (0) + the material set (1, with its dynamic params
    /// offset), pushes the model matrix and draws the indexed geometry.
    static void recordMeshDraw(VkCommandBuffer commandBuffer, const PassRuntime& runtime,
                               VkDescriptorSet cameraSet, VkDescriptorSet materialSet,
                               uint32_t paramsOffset, const glm::mat4& model,
                               const MeshBuffers& buffers);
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
/// In overlay mode the color attachment is LOADed instead (with
/// initialLayout PRESENT_SRC) so draws in the same pass land on top of the
/// previously presented content.
VkRenderPass createSwapchainRenderPass(VkDevice device, VkFormat colorFormat,
                                       VkFormat depthFormat, bool overlay) {
    std::array<VkAttachmentDescription, 2> attachments{};

    VkAttachmentDescription& colorAttachment = attachments[0];
    colorAttachment.format = colorFormat;
    colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    colorAttachment.loadOp = overlay ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAttachment.initialLayout =
        overlay ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_UNDEFINED;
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

/// Accepts absolute paths and cwd-relative paths as-is; anything else
/// resolves against the asset base.
std::filesystem::path resolveTexturePath(std::string_view path) {
    const std::filesystem::path candidate(path);
    if (candidate.is_absolute() || fs::fileExists(fs::normalized(path)))
        return candidate;
    return fs::Paths::assetPath(path);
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

    // The overlay pass gets its own framebuffer set (its render pass differs
    // from the default one). Built only while overlay mode is enabled.
    if (overlayFinalPass) {
        overlayDepth.resize(views.size());
        overlayFramebuffers.resize(views.size());
        for (size_t index = 0; index < views.size(); ++index) {
            overlayDepth[index].init(context, extent.width, extent.height, kDepthFormat);
            overlayFramebuffers[index] = createFramebuffer(device, overlayRenderPass,
                                                           views[index],
                                                           overlayDepth[index].view, extent);
        }
    }
}

void Renderer::Impl::destroySwapchainFramebuffers() {
    destroyFramebuffers(context.device, framebuffers);
    for (render::DepthImage& depth : swapchainDepth)
        depth.shutdown(context);
    swapchainDepth.clear();

    destroyFramebuffers(context.device, overlayFramebuffers);
    for (render::DepthImage& depth : overlayDepth)
        depth.shutdown(context);
    overlayDepth.clear();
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

// -- Textures & materials -------------------------------------------------------

/// Uploads RGBA8 pixels as an R8G8B8A8_SRGB device-local image (staging copy
/// -> one-off fenced submission, same pattern as mesh uploads), plus a view
/// and a linear wrap sampler. Single mip level (no mip chain yet).
uint32_t Renderer::Impl::createTexture(uint32_t width, uint32_t height, const uint8_t* rgba) {
    VLK_VERIFY(width > 0 && height > 0, "Texture size must be non-empty");
    VLK_VERIFY(rgba != nullptr, "Texture pixels must not be null");

    const render::Context& renderContext = context;
    const VkDeviceSize byteCount =
        static_cast<VkDeviceSize>(width) * static_cast<VkDeviceSize>(height) * 4;

    // 1. Staging copy (host-visible, persistently mapped).
    void* stagingMapped = nullptr;
    VmaAllocation stagingAllocation = VK_NULL_HANDLE;
    VkBuffer stagingBuffer = createVmaBuffer(
        renderContext.allocator, byteCount, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
            VMA_ALLOCATION_CREATE_MAPPED_BIT,
        VMA_MEMORY_USAGE_AUTO, stagingAllocation, &stagingMapped);
    std::memcpy(stagingMapped, rgba, static_cast<size_t>(byteCount));
    VLK_VK_CHECK(vmaFlushAllocation(renderContext.allocator, stagingAllocation, 0, byteCount));

    // 2. Device-local image.
    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = VK_FORMAT_R8G8B8A8_SRGB;
    imageInfo.extent = VkExtent3D{width, height, 1};
    imageInfo.mipLevels = 1; // no mip chain yet (single level)
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocationInfo{};
    allocationInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VLK_VK_CHECK(vmaCreateImage(renderContext.allocator, &imageInfo, &allocationInfo, &image,
                                &allocation, nullptr));

    // 3. One-off copy submission: UNDEFINED -> TRANSFER_DST -> SHADER_READ_ONLY.
    VkCommandBufferAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocateInfo.commandPool = uploadPool;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocateInfo.commandBufferCount = 1;
    VkCommandBuffer uploadCommandBuffer = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkAllocateCommandBuffers(renderContext.device, &allocateInfo,
                                          &uploadCommandBuffer));

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    VLK_VK_CHECK(vkBeginCommandBuffer(uploadCommandBuffer, &beginInfo));

    VkImageMemoryBarrier toTransfer{};
    toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.image = image;
    toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    toTransfer.srcAccessMask = 0;
    toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(uploadCommandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &toTransfer);

    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = VkExtent3D{width, height, 1};
    vkCmdCopyBufferToImage(uploadCommandBuffer, stagingBuffer, image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

    VkImageMemoryBarrier toShaderRead{};
    toShaderRead.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toShaderRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toShaderRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    toShaderRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toShaderRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toShaderRead.image = image;
    toShaderRead.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    toShaderRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toShaderRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(uploadCommandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &toShaderRead);

    VLK_VK_CHECK(vkEndCommandBuffer(uploadCommandBuffer));

    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence uploadFence = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkCreateFence(renderContext.device, &fenceInfo, nullptr, &uploadFence));

    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &uploadCommandBuffer;
    VLK_VK_CHECK(vkQueueSubmit(renderContext.graphicsQueue, 1, &submitInfo, uploadFence));
    VLK_VK_CHECK(vkWaitForFences(renderContext.device, 1, &uploadFence, VK_TRUE, UINT64_MAX));

    // 4. Cleanup + view + sampler.
    vkDestroyFence(renderContext.device, uploadFence, nullptr);
    vkFreeCommandBuffers(renderContext.device, uploadPool, 1, &uploadCommandBuffer);
    vmaDestroyBuffer(renderContext.allocator, stagingBuffer, stagingAllocation);

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = VK_FORMAT_R8G8B8A8_SRGB;
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkCreateImageView(renderContext.device, &viewInfo, nullptr, &view));

    VkFormatProperties formatProperties{};
    vkGetPhysicalDeviceFormatProperties(renderContext.physicalDevice, VK_FORMAT_R8G8B8A8_SRGB,
                                        &formatProperties);
    const bool linearFilterable =
        (formatProperties.optimalTilingFeatures &
         VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
    const VkFilter filter = linearFilterable ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;

    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = filter;
    samplerInfo.minFilter = filter;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    samplerInfo.maxAnisotropy = 1.0f;
    samplerInfo.minLod = 0.0f;
    samplerInfo.maxLod = 0.0f; // single mip level
    VkSampler sampler = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkCreateSampler(renderContext.device, &samplerInfo, nullptr, &sampler));

    const uint32_t textureId = nextTextureId++;
    TextureResources& resources = textures[textureId];
    resources.image = image;
    resources.allocation = allocation;
    resources.view = view;
    resources.sampler = sampler;

    VLK_LOG_INFO("Texture uploaded ({}x{}, sRGB RGBA8)", width, height);
    return textureId;
}

/// Decodes an image file via stb_image (forced RGBA) and uploads it.
uint32_t Renderer::Impl::loadTextureAsset(std::string_view path) {
    const std::filesystem::path resolved = resolveTexturePath(path);
    const std::string pathText = resolved.string();

    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* pixels = stbi_load(pathText.c_str(), &width, &height, &channels, 4);
    if (pixels == nullptr) {
        VLK_LOG_ERROR("Renderer: texture decode failed for '{}': {}", pathText,
                      stbi_failure_reason() ? stbi_failure_reason() : "unknown error");
        return 0;
    }

    const uint32_t textureId = createTexture(static_cast<uint32_t>(width),
                                             static_cast<uint32_t>(height), pixels);
    stbi_image_free(pixels);
    return textureId;
}

/// Decodes an in-memory image via stb_image (forced RGBA) and uploads it.
uint32_t Renderer::Impl::loadTextureMemory(const uint8_t* data, size_t size) {
    if (data == nullptr || size == 0) {
        VLK_LOG_ERROR("Renderer::createTextureFromMemory: empty image data");
        return 0;
    }

    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* pixels = stbi_load_from_memory(data, static_cast<int>(size), &width, &height,
                                            &channels, 4);
    if (pixels == nullptr) {
        VLK_LOG_ERROR("Renderer: texture decode failed for in-memory image ({} bytes): {}",
                      size, stbi_failure_reason() ? stbi_failure_reason() : "unknown error");
        return 0;
    }

    const uint32_t textureId = createTexture(static_cast<uint32_t>(width),
                                             static_cast<uint32_t>(height), pixels);
    stbi_image_free(pixels);
    return textureId;
}

void Renderer::Impl::destroyAllTextures() {
    if (textures.empty())
        return;
    if (context.device != VK_NULL_HANDLE)
        VLK_VK_CHECK(vkDeviceWaitIdle(context.device));
    for (auto& [id, texture] : textures) {
        if (texture.sampler != VK_NULL_HANDLE)
            vkDestroySampler(context.device, texture.sampler, nullptr);
        if (texture.view != VK_NULL_HANDLE)
            vkDestroyImageView(context.device, texture.view, nullptr);
        vmaDestroyImage(context.allocator, texture.image, texture.allocation);
    }
    textures.clear();
    texturePathCache.clear();
    nextTextureId = 1;
    defaultWhiteTextureId = 0;
}

/// Material descriptor infra: set layout (binding 0: albedo combined image
/// sampler, binding 1: params UBO), a pool, the params ring buffer for the
/// legacy tint overload, the 1x1 white fallback texture and the default
/// material set. Runs before any pipeline is built (the mesh pipeline layout
/// references the set layout) and survives pipeline rebuilds.
void Renderer::Impl::createMaterialRuntime() {
    VLK_VERIFY(materialSetLayout == VK_NULL_HANDLE, "Material runtime already created");

    VkPhysicalDeviceProperties deviceProperties{};
    vkGetPhysicalDeviceProperties(context.physicalDevice, &deviceProperties);
    materialUboAlignment = deviceProperties.limits.minUniformBufferOffsetAlignment;
    if (materialUboAlignment == 0)
        materialUboAlignment = 1;
    materialRingStride = (static_cast<VkDeviceSize>(sizeof(MaterialParams)) +
                          materialUboAlignment - 1) /
                         materialUboAlignment * materialUboAlignment;

    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = 2;
    layoutInfo.pBindings = bindings;
    VLK_VK_CHECK(vkCreateDescriptorSetLayout(context.device, &layoutInfo, nullptr,
                                             &materialSetLayout));

    VkDescriptorPoolSize poolSizes[2]{};
    poolSizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSizes[0].descriptorCount = 1024;
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    poolSizes[1].descriptorCount = 1024;
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    poolInfo.maxSets = 1024;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    VLK_VK_CHECK(vkCreateDescriptorPool(context.device, &poolInfo, nullptr,
                                        &materialDescriptorPool));

    // Params ring buffer (host-visible, persistently mapped).
    const VkDeviceSize ringSize = materialRingStride * kMaterialRingSlices;
    VkBufferCreateInfo ringBufferInfo{};
    ringBufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    ringBufferInfo.size = ringSize;
    ringBufferInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    VmaAllocationCreateInfo ringAllocationInfo{};
    ringAllocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
    ringAllocationInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                               VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo ringAllocationResult{};
    VLK_VK_CHECK(vmaCreateBuffer(context.allocator, &ringBufferInfo, &ringAllocationInfo,
                                 &materialRingBuffer, &materialRingAllocation,
                                 &ringAllocationResult));
    materialRingMapped = ringAllocationResult.pMappedData;

    // 1x1 white fallback texture (first registered texture).
    static const uint8_t whitePixel[4] = {255, 255, 255, 255};
    defaultWhiteTextureId = createTexture(1, 1, whitePixel);
    VLK_VERIFY(defaultWhiteTextureId != 0, "White fallback texture failed to upload");

    // Default material set: white texture + the params ring (dynamic UBO).
    VkDescriptorSetAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocateInfo.descriptorPool = materialDescriptorPool;
    allocateInfo.descriptorSetCount = 1;
    allocateInfo.pSetLayouts = &materialSetLayout;
    VLK_VK_CHECK(vkAllocateDescriptorSets(context.device, &allocateInfo, &defaultMaterialSet));

    const TextureResources& whiteTexture = textures[defaultWhiteTextureId];
    VkDescriptorImageInfo imageInfo{};
    imageInfo.sampler = whiteTexture.sampler;
    imageInfo.imageView = whiteTexture.view;
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorBufferInfo bufferInfo{};
    bufferInfo.buffer = materialRingBuffer;
    bufferInfo.offset = 0;
    bufferInfo.range = sizeof(MaterialParams);

    VkWriteDescriptorSet writes[2]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = defaultMaterialSet;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = &imageInfo;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = defaultMaterialSet;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    writes[1].pBufferInfo = &bufferInfo;
    vkUpdateDescriptorSets(context.device, 2, writes, 0, nullptr);

    VLK_LOG_INFO("Material runtime created (params stride {} B, ring slices {})",
                 static_cast<uint32_t>(materialRingStride), kMaterialRingSlices);
}

void Renderer::Impl::destroyMaterialRuntime() {
    if (context.device == VK_NULL_HANDLE)
        return;
    // Free each material's set + params buffer (sets die with the pool too,
    // but explicit frees keep the pool reusable across material churn).
    for (auto& [id, material] : materials) {
        if (material.set != VK_NULL_HANDLE)
            vkFreeDescriptorSets(context.device, materialDescriptorPool, 1, &material.set);
        if (material.paramsBuffer != VK_NULL_HANDLE)
            vmaDestroyBuffer(context.allocator, material.paramsBuffer,
                             material.paramsAllocation);
    }
    materials.clear();
    nextMaterialId = 1;
    defaultMaterialSet = VK_NULL_HANDLE;

    if (materialRingBuffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(context.allocator, materialRingBuffer, materialRingAllocation);
        materialRingBuffer = VK_NULL_HANDLE;
        materialRingAllocation = VK_NULL_HANDLE;
        materialRingMapped = nullptr;
        materialRingCursor = 0;
    }
    if (materialDescriptorPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(context.device, materialDescriptorPool, nullptr);
        materialDescriptorPool = VK_NULL_HANDLE;
    }
    if (materialSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(context.device, materialSetLayout, nullptr);
        materialSetLayout = VK_NULL_HANDLE;
    }
}

/// Resolves a material's texture path to a texture id ("" -> white
/// fallback; unknown paths load once and cache by normalized path;
/// failures fall back to white and are retried on the next create).
uint32_t Renderer::Impl::resolveTextureForMaterial(const std::string& texturePath) {
    if (texturePath.empty() || defaultWhiteTextureId == 0)
        return defaultWhiteTextureId;
    const std::string key = fs::normalized(texturePath);
    if (auto found = texturePathCache.find(key); found != texturePathCache.end())
        return found->second;

    const uint32_t textureId = loadTextureAsset(texturePath);
    if (textureId != 0) {
        texturePathCache[key] = textureId;
        return textureId;
    }
    VLK_LOG_WARN("Renderer: material texture '{}' could not be loaded; binding the white "
                 "fallback instead",
                 texturePath);
    return defaultWhiteTextureId;
}

/// Writes one MaterialParams slice into the ring (legacy tint overload) and
/// returns the slice index for the bind's dynamic offset.
uint32_t Renderer::Impl::writeTintSlice(const glm::vec4& tint) {
    const uint32_t slice = materialRingCursor++ % kMaterialRingSlices;
    const auto offset = static_cast<VkDeviceSize>(slice) * materialRingStride;
    const MaterialParams params{tint, 48.0f}; // matches the pre-A3 shader constant
    std::memcpy(static_cast<std::uint8_t*>(materialRingMapped) + offset, &params,
                sizeof(MaterialParams));
    vmaFlushAllocation(context.allocator, materialRingAllocation, offset,
                       sizeof(MaterialParams));
    return slice;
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
            // at set 0, material (albedo sampler + params UBO) at set 1,
            // 64-byte vertex-stage push constants (model matrix), depth
            // test/write on. One camera descriptor set per frame in flight.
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
                                      sizeof(MeshPushConstants),
                                      {runtime.meshSetLayout, materialSetLayout}, &vertexInput,
                                      /*depthTestAndWrite=*/true);
        }
    }

    // Consumers pinning GPU objects to the pass runtime (the editor's ImGui
    // pipeline) re-create them when this generation changes.
    ++runtimeGeneration;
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
        renderPass = createSwapchainRenderPass(context.device, swapchain.format, kDepthFormat,
                                               /*overlay=*/false);
        if (overlayRenderPass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(context.device, overlayRenderPass, nullptr);
            overlayRenderPass = createSwapchainRenderPass(context.device, swapchain.format,
                                                          kDepthFormat, /*overlay=*/true);
        }
    }

    // Fresh swapchain images start UNDEFINED: the overlay pass must clear on
    // the first frame after a recreate before it can LOAD presented content.
    overlayFirstFrame = true;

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
                                                 kDepthFormat, /*overlay=*/false);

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

    // Textures + materials: set layout, pool, params ring, white fallback.
    // Runs before the pipelines (the mesh pipeline layout includes the
    // material set layout).
    impl->createMaterialRuntime();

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

    // Reverse creation order: meshes, pass runtimes (pipelines, descriptor
    // pools, offscreen targets), then the material/texture runtime (the mesh
    // pipelines reference the material set layout, so those pipelines die
    // first), swapchain framebuffers + depth images, present semaphores, the
    // present render pass, frame resources, swapchain, then the context
    // (allocator, surface, messenger, device, instance).
    impl.destroyAllMeshes();
    impl.destroyPipelineRuntime();
    impl.destroyMaterialRuntime();
    impl.destroyAllTextures();
    impl.destroyCameraUbo();
    if (impl.uploadPool != VK_NULL_HANDLE) {
        vkDestroyCommandPool(impl.context.device, impl.uploadPool, nullptr);
        impl.uploadPool = VK_NULL_HANDLE;
    }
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
        // Overlay mode swaps in the LOAD variant of the present pass — except
        // for the first frame after enabling/recreating (images start
        // UNDEFINED and must be cleared first).
        const bool overlayFrame = impl.overlayFinalPass && !impl.overlayFirstFrame;
        renderPassBegin.renderPass = overlayFrame ? impl.overlayRenderPass : impl.renderPass;
        renderPassBegin.framebuffer = overlayFrame ? impl.overlayFramebuffers[imageIndex]
                                                   : impl.framebuffers[imageIndex];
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
    impl.pendingImGuiDrawData = nullptr; // each frame starts without an overlay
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

    // Game UI overlay (single-pass pipelines): draw widget quads + text
    // before ImGui so editor panels layer above the game UI.
    if (passes.size() == 1 && UIRenderer::get().initialized()) {
        UIRenderer::get().record(commandBuffer);
    }

    // Editor overlay (single-pass pipelines): the first scene pass IS the
    // final swapchain pass — record the pending ImGui draw data on top of the
    // application geometry before it ends.
    if (passes.size() == 1 && impl.pendingImGuiDrawData != nullptr) {
        ImGui_ImplVulkan_RenderDrawData(static_cast<ImDrawData*>(impl.pendingImGuiDrawData),
                                        commandBuffer);
    }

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
            const bool overlayFrame = impl.overlayFinalPass && !impl.overlayFirstFrame;
            renderPassBegin.renderPass = overlayFrame ? impl.overlayRenderPass : impl.renderPass;
            renderPassBegin.framebuffer = overlayFrame
                                              ? impl.overlayFramebuffers[impl.currentImageIndex]
                                              : impl.framebuffers[impl.currentImageIndex];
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

        // Game UI overlay: draw before ImGui so the editor sits above it.
        if (index + 1 == passes.size() && UIRenderer::get().initialized()) {
            UIRenderer::get().record(commandBuffer);
        }

        // Editor overlay: the final pass is the swapchain pass (validated) —
        // record the pending ImGui draw data after the pass's own draws so
        // the editor UI sits on top of everything.
        if (index + 1 == passes.size() && impl.pendingImGuiDrawData != nullptr) {
            ImGui_ImplVulkan_RenderDrawData(static_cast<ImDrawData*>(impl.pendingImGuiDrawData),
                                            commandBuffer);
        }

        vkCmdEndRenderPass(commandBuffer);
    }

    // The overlay pass may LOAD (instead of clear) from the next frame on.
    impl.overlayFirstFrame = false;
    impl.pendingImGuiDrawData = nullptr;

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

// Shared tail of both drawMesh overloads: binds the mesh pipeline, the
// camera set (0) + the material set (1, with its dynamic params offset),
// pushes the model matrix and draws the indexed geometry.
void Renderer::Impl::recordMeshDraw(VkCommandBuffer commandBuffer, const PassRuntime& runtime,
                                    VkDescriptorSet cameraSet, VkDescriptorSet materialSet,
                                    uint32_t paramsOffset, const glm::mat4& model,
                                    const MeshBuffers& buffers) {
    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, runtime.meshPipeline.handle);

    // Set 0: camera UBO slice for this frame in flight; set 1: the material
    // (its binding 1 is a UNIFORM_BUFFER_DYNAMIC descriptor -> one dynamic
    // offset for the params slice).
    std::array<VkDescriptorSet, 2> sets = {cameraSet, materialSet};
    const uint32_t dynamicOffset = paramsOffset;
    vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            runtime.meshPipeline.layout, 0,
                            static_cast<uint32_t>(sets.size()), sets.data(),
                            materialSet != VK_NULL_HANDLE ? 1u : 0u,
                            materialSet != VK_NULL_HANDLE ? &dynamicOffset : nullptr);

    const MeshPushConstants pushConstants{model};
    vkCmdPushConstants(commandBuffer, runtime.meshPipeline.layout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                       sizeof(MeshPushConstants), &pushConstants);

    VkDeviceSize vertexOffset = 0;
    vkCmdBindVertexBuffers(commandBuffer, 0, 1, &buffers.vertexBuffer, &vertexOffset);
    vkCmdBindIndexBuffer(commandBuffer, buffers.indexBuffer, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(commandBuffer, buffers.indexCount, 1, 0, 0, 0);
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

    // Legacy path: the tint maps onto the internal default material (white
    // fallback texture + params ring slice carrying the tint).
    const uint32_t slice = impl.writeTintSlice(tintColor);
    const uint32_t paramsOffset = static_cast<uint32_t>(slice * impl.materialRingStride);

    VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(cmd->native());
    const VkDescriptorSet cameraSet = runtime.meshCameraSets[impl.frameIndex];
    Impl::recordMeshDraw(commandBuffer, runtime, cameraSet, impl.defaultMaterialSet,
                         paramsOffset, model, buffers);
}

void Renderer::drawMesh(CommandBuffer* cmd, const GpuMesh& mesh, const glm::mat4& model,
                        const Material& material) {
    VLK_VERIFY(impl_ != nullptr, "Renderer::drawMesh called before init");
    VLK_VERIFY(cmd != nullptr && cmd->native() != nullptr,
               "Renderer::drawMesh called with no active command buffer");

    if (!mesh.valid()) {
        VLK_LOG_WARN("Renderer::drawMesh called with an invalid mesh; ignoring");
        return;
    }
    if (!material.valid()) {
        VLK_LOG_WARN("Renderer::drawMesh called with an invalid material; ignoring");
        return;
    }

    Impl& impl = *impl_;
    if (impl.passRuntimes.empty())
        return;
    const Impl::PassRuntime& runtime = impl.passRuntimes.front();
    if (runtime.meshPipeline.handle == VK_NULL_HANDLE)
        return;

    const auto meshFound = impl.meshes.find(mesh.id_);
    if (meshFound == impl.meshes.end()) {
        VLK_LOG_WARN("Renderer::drawMesh: mesh {} is not registered (already destroyed?); ignoring",
                     mesh.id_);
        return;
    }
    const auto materialFound = impl.materials.find(material.id_);
    if (materialFound == impl.materials.end()) {
        VLK_LOG_WARN("Renderer::drawMesh: material {} is not registered (already destroyed?); "
                     "ignoring",
                     material.id_);
        return;
    }

    VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(cmd->native());
    const VkDescriptorSet cameraSet = runtime.meshCameraSets[impl.frameIndex];
    Impl::recordMeshDraw(commandBuffer, runtime, cameraSet, materialFound->second.set,
                         /*paramsOffset=*/0, model, meshFound->second);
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

// -- Textures -------------------------------------------------------------------

uint32_t Renderer::createTextureFromAsset(std::string_view assetPath) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::createTextureFromAsset called before init; ignoring");
        return 0;
    }
    return impl_->loadTextureAsset(assetPath);
}

uint32_t Renderer::createTextureFromMemory(const uint8_t* data, size_t size) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::createTextureFromMemory called before init; ignoring");
        return 0;
    }
    return impl_->loadTextureMemory(data, size);
}

uint32_t Renderer::createTextureFromPixels(uint32_t width, uint32_t height, const uint8_t* rgba) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::createTextureFromPixels called before init; ignoring");
        return 0;
    }
    return impl_->createTexture(width, height, rgba);
}

void Renderer::destroyTexture(uint32_t textureId) {
    if (impl_ == nullptr || textureId == 0 || textureId == impl_->defaultWhiteTextureId)
        return;

    Impl& impl = *impl_;
    const auto found = impl.textures.find(textureId);
    if (found == impl.textures.end())
        return;

    // The image may still be sampled by the last submitted frame; go through
    // the device idle before freeing (textures are destroyed rarely).
    if (impl.context.device != VK_NULL_HANDLE)
        VLK_VK_CHECK(vkDeviceWaitIdle(impl.context.device));

    if (found->second.sampler != VK_NULL_HANDLE)
        vkDestroySampler(impl.context.device, found->second.sampler, nullptr);
    if (found->second.view != VK_NULL_HANDLE)
        vkDestroyImageView(impl.context.device, found->second.view, nullptr);
    vmaDestroyImage(impl.context.allocator, found->second.image, found->second.allocation);
    impl.textures.erase(found);
}

// -- Materials -------------------------------------------------------------------

uint32_t Renderer::createMaterial(const MaterialData& data) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::createMaterial called before init; ignoring");
        return 0;
    }

    Impl& impl = *impl_;
    // Texture resolution: explicit asset path (loaded + cached by path) wins
    // over a pre-uploaded texture handle; neither -> white fallback. Handles
    // that don't exist in the registry are ignored (already destroyed).
    uint32_t textureId = impl.defaultWhiteTextureId;
    if (!data.texturePath.empty()) {
        textureId = impl.resolveTextureForMaterial(data.texturePath);
    } else if (data.textureId != 0 && impl.textures.contains(data.textureId)) {
        textureId = data.textureId;
    }
    const auto textureFound = impl.textures.find(textureId);
    if (textureFound == impl.textures.end()) {
        VLK_LOG_ERROR("Renderer::createMaterial: material texture {} is missing", textureId);
        return 0;
    }
    const Impl::TextureResources& texture = textureFound->second;

    // Params UBO: a single persistently mapped slice written once (the
    // material is an immutable snapshot).
    VkBuffer paramsBuffer = VK_NULL_HANDLE;
    VmaAllocation paramsAllocation = VK_NULL_HANDLE;
    void* paramsMapped = nullptr;
    paramsBuffer = createVmaBuffer(
        impl.context.allocator, sizeof(Impl::MaterialParams), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
            VMA_ALLOCATION_CREATE_MAPPED_BIT,
        VMA_MEMORY_USAGE_AUTO, paramsAllocation, &paramsMapped);
    const Impl::MaterialParams params{data.albedoTint, data.shininess};
    std::memcpy(paramsMapped, &params, sizeof(Impl::MaterialParams));
    VLK_VK_CHECK(vmaFlushAllocation(impl.context.allocator, paramsAllocation, 0,
                                    sizeof(Impl::MaterialParams)));

    // Descriptor set: binding 0 = albedo texture, binding 1 = params
    // (UNIFORM_BUFFER_DYNAMIC; bound with offset 0 — the material's buffer
    // holds exactly one slice).
    VkDescriptorSetAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocateInfo.descriptorPool = impl.materialDescriptorPool;
    allocateInfo.descriptorSetCount = 1;
    allocateInfo.pSetLayouts = &impl.materialSetLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkAllocateDescriptorSets(impl.context.device, &allocateInfo, &set));

    VkDescriptorImageInfo imageInfo{};
    imageInfo.sampler = texture.sampler;
    imageInfo.imageView = texture.view;
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorBufferInfo bufferInfo{};
    bufferInfo.buffer = paramsBuffer;
    bufferInfo.offset = 0;
    bufferInfo.range = sizeof(Impl::MaterialParams);

    VkWriteDescriptorSet writes[2]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = set;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = &imageInfo;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = set;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    writes[1].pBufferInfo = &bufferInfo;
    vkUpdateDescriptorSets(impl.context.device, 2, writes, 0, nullptr);

    const uint32_t materialId = impl.nextMaterialId++;
    Impl::MaterialGpu& materialGpu = impl.materials[materialId];
    materialGpu.set = set;
    materialGpu.paramsBuffer = paramsBuffer;
    materialGpu.paramsAllocation = paramsAllocation;

    VLK_LOG_INFO("Material created (texture {}, tint ({:.3f}, {:.3f}, {:.3f}, {:.3f}), "
                 "shininess {})",
                 textureId, data.albedoTint.r, data.albedoTint.g, data.albedoTint.b,
                 data.albedoTint.a, data.shininess);
    return materialId;
}

void Renderer::destroyMaterial(uint32_t materialId) {
    if (impl_ == nullptr || materialId == 0)
        return;

    Impl& impl = *impl_;
    const auto found = impl.materials.find(materialId);
    if (found == impl.materials.end())
        return;

    // The descriptor set may still be referenced by the last submitted frame;
    // go through the device idle before freeing (materials are destroyed
    // rarely).
    if (impl.context.device != VK_NULL_HANDLE)
        VLK_VK_CHECK(vkDeviceWaitIdle(impl.context.device));

    vkFreeDescriptorSets(impl.context.device, impl.materialDescriptorPool, 1, &found->second.set);
    vmaDestroyBuffer(impl.context.allocator, found->second.paramsBuffer,
                     found->second.paramsAllocation);
    impl.materials.erase(found);
}

// -- Cached mesh assets ----------------------------------------------------------

GpuMesh Renderer::createOrGetMeshFromAsset(std::string_view assetPath) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::createOrGetMeshFromAsset called before init; ignoring");
        return {};
    }

    Impl& impl = *impl_;
    const std::string key = fs::normalized(assetPath);
    if (auto found = impl.meshPathCache.find(key); found != impl.meshPathCache.end()) {
        GpuMesh cached;
        cached.owner_ = this;
        cached.id_ = found->second.id;
        cached.indexCount_ = found->second.indexCount;
        return cached;
    }

    const MeshData data = loadMesh(assetPath);
    if (data.vertices.empty() || data.indices.empty()) {
        VLK_LOG_ERROR("Renderer: mesh asset '{}' could not be loaded", assetPath);
        return {};
    }

    GpuMesh mesh;
    mesh.owner_ = this;
    mesh.id_ = createMesh(data);
    mesh.indexCount_ = static_cast<uint32_t>(data.indices.size());
    impl.meshPathCache[key] = {mesh.id_, mesh.indexCount_};
    return mesh;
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

// -- Editor (ImGui) overlay support ---------------------------------------------

bool Renderer::getImGuiBackendInfo(ImGuiBackendInfo& out) const {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::getImGuiBackendInfo called before init");
        return false;
    }

    Impl& impl = *impl_;
    out.instance = impl.context.instance;
    out.physicalDevice = impl.context.physicalDevice;
    out.device = impl.context.device;
    out.queue = impl.context.graphicsQueue;
    out.queueFamily = &impl.context.graphicsFamily; // address stays valid for the Impl lifetime
    // The overlay target: the final swapchain render pass (endFrame records
    // ImGui draw data into it, after every pipeline pass has run).
    out.renderPass = impl.renderPass;
    out.imageCount = static_cast<uint32_t>(impl.swapchain.views.size());
    out.minImageCount = static_cast<uint32_t>(impl.swapchain.views.size());
    out.msaaSamples = 1;
    out.apiVersion = Impl::kVulkanApiVersion;
    out.runtimeGeneration = impl.runtimeGeneration;
    return true;
}

bool Renderer::getOffscreenView(std::string_view targetName, OffscreenViewInfo& out) const {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::getOffscreenView called before init");
        return false;
    }

    Impl& impl = *impl_;
    const int32_t index = impl.indexOfTarget(targetName);
    if (index < 0)
        return false;
    const render::OffscreenTarget& target = impl.offscreenTargets[static_cast<size_t>(index)];
    out.imageView = target.view;
    out.sampler = target.sampler;
    out.generation = impl.runtimeGeneration;
    out.width = target.extent.width;
    out.height = target.extent.height;
    return true;
}

const CameraNode* Renderer::activeCamera() const {
    return impl_ != nullptr ? impl_->camera : nullptr;
}

void Renderer::setOverlayFinalPass(bool overlay) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::setOverlayFinalPass called before init; ignoring");
        return;
    }
    Impl& impl = *impl_;
    if (impl.overlayFinalPass == overlay)
        return;

    // Render pass + framebuffers are replaced: nothing may reference them
    // (call between frames).
    VLK_VK_CHECK(vkDeviceWaitIdle(impl.context.device));

    if (overlay) {
        if (impl.overlayRenderPass == VK_NULL_HANDLE) {
            impl.overlayRenderPass = createSwapchainRenderPass(impl.context.device,
                                                               impl.swapchain.format,
                                                               kDepthFormat, /*overlay=*/true);
        }
        impl.overlayFinalPass = true;
        impl.overlayFirstFrame = true; // clear before the first LOAD frame
        impl.createFramebuffers();
    } else {
        impl.overlayFinalPass = false;
        impl.destroySwapchainFramebuffers(); // drops the overlay set with it
        if (impl.overlayRenderPass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(impl.context.device, impl.overlayRenderPass, nullptr);
            impl.overlayRenderPass = VK_NULL_HANDLE;
        }
    }

    VLK_LOG_INFO("Renderer: final swapchain pass overlay mode {}",
                 overlay ? "enabled" : "disabled");
}

void Renderer::renderImGui(void* drawData) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::renderImGui called before init; ignoring");
        return;
    }
    impl_->pendingImGuiDrawData = drawData;
}

void Renderer::waitIdle() const {
    if (impl_ == nullptr)
        return;
    if (impl_->context.device != VK_NULL_HANDLE)
        VLK_VK_CHECK(vkDeviceWaitIdle(impl_->context.device));
}

} // namespace vlk

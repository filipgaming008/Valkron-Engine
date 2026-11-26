#include "PassGraph.hpp"

#include "View.hpp"
#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace vlk {
namespace render {

namespace {

// -- Pass vocabulary ----------------------------------------------------------

/// Pass target reserved for the presented swapchain image; everything else
/// names an offscreen target.
constexpr std::string_view kSwapchainTarget = "swapchain";
constexpr std::string_view kScenePassKind = "scene";
constexpr std::string_view kPostPassKind = "post";

/// ED-8.1: named camera views a scene pass may declare ("view" key). Each
/// maps onto a camera UBO slice range + bound CameraNode (render::kGameView /
/// render::kEditorView); -1 marks an unknown name (validation error).
int32_t viewIndexForName(std::string_view name) {
    if (name.empty() || name == "game")
        return static_cast<int32_t>(render::kGameView);
    if (name == "editor")
        return static_cast<int32_t>(render::kEditorView);
    return -1;
}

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

// -- Pipeline validation ------------------------------------------------------

/// Strict structural validation for pipelines handed to applyPipeline(): the
/// renderer assumes these rules hold while recording frames. Violations keep
/// the currently active pipeline alive.
bool validatePipelineStructure(const RenderPipeline& pipeline, std::string& error) {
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

        // ED-8.1: scene passes render a named camera view ("game" default /
        // "editor"); unknown names would silently bind no camera UBO slice.
        if (desc.kind == kScenePassKind && viewIndexForName(desc.view) < 0)
            return fail(std::format("pass '{}': unknown view '{}' (expected 'game' or 'editor')",
                                    desc.name, desc.view));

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

// -- Lifecycle -------------------------------------------------------------------

void PassGraph::initSwapchain(const RenderDevice& context, uint32_t width, uint32_t height) {
    // Swapchain for the current window size.
    swapchain.init(context, width, height);

    // Render pass follows the swapchain's color format (+ depth attachment).
    renderPass = createSwapchainRenderPass(context.device, swapchain.format, kDepthFormat,
                                           /*overlay=*/false);
}

void PassGraph::destroyPresentDone(const RenderDevice& context) {
    for (VkSemaphore semaphore : presentDone) {
        if (semaphore != VK_NULL_HANDLE)
            vkDestroySemaphore(context.device, semaphore, nullptr);
    }
    presentDone.clear();
}

void PassGraph::createPresentDone(const RenderDevice& context) {
    destroyPresentDone(context);
    VkSemaphoreCreateInfo semaphoreInfo{};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    presentDone.resize(swapchain.views.size(), VK_NULL_HANDLE);
    for (VkSemaphore& semaphore : presentDone)
        VLK_VK_CHECK(vkCreateSemaphore(context.device, &semaphoreInfo, nullptr, &semaphore));
}

void PassGraph::createFramebuffers(const RenderDevice& context) {
    const VkDevice device = context.device;
    const std::vector<VkImageView>& views = swapchain.views;
    const VkExtent2D extent = swapchain.extent;

    destroySwapchainFramebuffers(context);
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

void PassGraph::destroySwapchainFramebuffers(const RenderDevice& context) {
    destroyFramebuffers(context.device, framebuffers);
    for (DepthImage& depth : swapchainDepth)
        depth.shutdown(context);
    swapchainDepth.clear();

    destroyFramebuffers(context.device, overlayFramebuffers);
    for (DepthImage& depth : overlayDepth)
        depth.shutdown(context);
    overlayDepth.clear();
}

void PassGraph::shutdownPresentState(const RenderDevice& context) {
    destroySwapchainFramebuffers(context);
    destroyPresentDone(context);
    if (renderPass != VK_NULL_HANDLE) {
        vkDestroyRenderPass(context.device, renderPass, nullptr);
        renderPass = VK_NULL_HANDLE;
    }
}

void PassGraph::shutdownSwapchain(const RenderDevice& context) {
    swapchain.shutdown(context);
}

// -- Pipeline runtime ---------------------------------------------------------------

int32_t PassGraph::indexOfTarget(std::string_view name) const {
    for (size_t index = 0; index < offscreenTargetNames.size(); ++index) {
        if (offscreenTargetNames[index] == name)
            return static_cast<int32_t>(index);
    }
    return -1;
}

/// ED-8.1: true when any scene pass declares the "editor" view — the editor
/// preview then renders that view (its own camera) instead of the "game" one.
bool PassGraph::hasEditorView() const {
    for (size_t index = 0; index < pipeline.passes().size(); ++index) {
        if (pipeline.passes()[index].kind == kScenePassKind &&
            passRuntimes[index].viewIndex == render::kEditorView)
            return true;
    }
    return false;
}

/// The render-target extent of the first scene pass declaring `view` — the
/// aspect its camera UBO uses. Offscreen targets follow the swapchain extent
/// when sized 0x0; `fallback` when no scene pass renders the view.
VkExtent2D PassGraph::extentForView(uint32_t view, VkExtent2D fallback) const {
    for (size_t index = 0; index < pipeline.passes().size() && index < passRuntimes.size();
         ++index) {
        const RenderPassDesc& desc = pipeline.passes()[index];
        if (desc.kind != kScenePassKind || passRuntimes[index].viewIndex != view)
            continue;
        if (desc.target == kSwapchainTarget)
            return swapchain.extent;
        const int32_t targetIndex = indexOfTarget(desc.target);
        if (targetIndex >= 0)
            return offscreenTargets[static_cast<size_t>(targetIndex)].extent;
    }
    return fallback;
}

/// Tears down all per-pass GPU state and offscreen targets. Must run with the
/// device idle (shutdown path or recreateSwapchain/applyPipeline wait first).
void PassGraph::destroyPipelineRuntime(const RenderDevice& context) {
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

    for (OffscreenTarget& target : offscreenTargets)
        target.shutdown(context);
    offscreenTargets.clear();
    offscreenTargetNames.clear();
}

/// Builds offscreen targets and per-pass GPU state (render passes,
/// framebuffers, pipelines, descriptor sets) from the current pipeline.
void PassGraph::createPipelineRuntime(const RenderDevice& context) {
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
        OffscreenTarget& target = offscreenTargets.emplace_back();
        target.init(context, width, height, swapchain.format);
    }

    // 2. Per-pass runtime state.
    passRuntimes.resize(passes.size());
    for (size_t index = 0; index < passes.size(); ++index) {
        const RenderPassDesc& desc = passes[index];
        PassRuntime& runtime = passRuntimes[index];
        runtime.isPost = (desc.kind == kPostPassKind);
        // ED-8.1: the named camera view this scene pass renders (the default
        // "game" parses to kGameView; validated above for scene passes).
        runtime.viewIndex = static_cast<uint32_t>(
            std::max<int32_t>(viewIndexForName(desc.view), 0));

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
            const OffscreenTarget& target =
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
                    const OffscreenTarget& source =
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
            poolSize.descriptorCount = MAX_FRAMES_IN_FLIGHT;

            VkDescriptorPoolCreateInfo poolInfo{};
            poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            poolInfo.maxSets = MAX_FRAMES_IN_FLIGHT;
            poolInfo.poolSizeCount = 1;
            poolInfo.pPoolSizes = &poolSize;
            VLK_VK_CHECK(vkCreateDescriptorPool(device, &poolInfo, nullptr,
                                                &runtime.meshDescriptorPool));

            for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; ++frame) {
                VkDescriptorSetAllocateInfo allocateInfo{};
                allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                allocateInfo.descriptorPool = runtime.meshDescriptorPool;
                allocateInfo.descriptorSetCount = 1;
                allocateInfo.pSetLayouts = &runtime.meshSetLayout;
                VLK_VK_CHECK(vkAllocateDescriptorSets(device, &allocateInfo,
                                                      &runtime.meshCameraSets[frame]));

                // ED-8.1: the set points at THIS pass's view slice range of
                // the shared camera UBO (view-major layout, see
                // ResourceRegistry::updateCameraUbo).
                const VkDeviceSize sliceIndex =
                    static_cast<VkDeviceSize>(runtime.viewIndex * MAX_FRAMES_IN_FLIGHT + frame);
                VkDescriptorBufferInfo bufferInfo{};
                bufferInfo.buffer = links.cameraUboBuffer;
                bufferInfo.offset = sliceIndex * links.cameraUboSliceSize;
                bufferInfo.range = links.cameraUboSliceSize;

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
                                      {runtime.meshSetLayout, links.materialSetLayout}, &vertexInput,
                                      /*depthTestAndWrite=*/true);
        }
    }

    // Consumers pinning GPU objects to the pass runtime (the editor's ImGui
    // pipeline) re-create them when this generation changes.
    ++runtimeGeneration;
}

void PassGraph::setDefaultPipeline(const RenderDevice& context) {
    RenderPipelineBuilder defaultPipeline;
    RenderPassDesc scenePass;
    scenePass.name = "scene";
    scenePass.kind = kScenePassKind;
    scenePass.target = kSwapchainTarget;
    scenePass.clearColor = clearColor;
    scenePass.vertexShader = "shaders/triangle.vert";
    scenePass.fragmentShader = "shaders/triangle.frag";
    pipeline = defaultPipeline.addPass(scenePass).build();
    createPipelineRuntime(context);
}

bool PassGraph::validatePipeline(const RenderPipeline& pipeline, std::string& error) {
    return validatePipelineStructure(pipeline, error);
}

void PassGraph::applyPipeline(const RenderPipeline& newPipeline, const RenderDevice& context) {
    // Rebuild all render target and pass state from the new pipeline. The
    // old pipeline stays active when validation failed (handled by the
    // caller); Vulkan resource failures remain fatal per engine policy
    // (VLK_VK_CHECK).
    destroyPipelineRuntime(context);
    pipeline = newPipeline;
    pipelineIsDefault = false;
    createPipelineRuntime(context);
}

/// Rebuilds swapchain + render pipeline runtime for a new framebuffer size.
/// Offscreen targets sized 0x0 follow the swapchain extent; explicitly sized
/// targets keep their size (they are rebuilt from the same descriptors).
void PassGraph::recreateSwapchain(const RenderDevice& context, uint32_t width, uint32_t height) {
    VLK_VK_CHECK(vkDeviceWaitIdle(context.device));

    destroySwapchainFramebuffers(context);

    const VkFormat previousFormat = swapchain.format;
    swapchain.recreate(context, width, height);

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
    destroyPipelineRuntime(context);
    createPipelineRuntime(context);

    // Image count may have changed: rebuild the per-image present semaphores.
    createPresentDone(context);
    createFramebuffers(context);
}

// -- Overlay mode ---------------------------------------------------------------------

void PassGraph::setOverlayFinalPass(const RenderDevice& context, bool overlay) {
    if (overlayFinalPass == overlay)
        return;

    // Render pass + framebuffers are replaced: nothing may reference them
    // (call between frames).
    VLK_VK_CHECK(vkDeviceWaitIdle(context.device));

    if (overlay) {
        if (overlayRenderPass == VK_NULL_HANDLE) {
            overlayRenderPass = createSwapchainRenderPass(context.device,
                                                          swapchain.format,
                                                          kDepthFormat, /*overlay=*/true);
        }
        overlayFinalPass = true;
        overlayFirstFrame = true; // clear before the first LOAD frame
        createFramebuffers(context);
    } else {
        overlayFinalPass = false;
        destroySwapchainFramebuffers(context); // drops the overlay set with it
        if (overlayRenderPass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(context.device, overlayRenderPass, nullptr);
            overlayRenderPass = VK_NULL_HANDLE;
        }
    }

    VLK_LOG_INFO("Renderer: final swapchain pass overlay mode {}",
                 overlay ? "enabled" : "disabled");
}

// -- Frame recording -------------------------------------------------------------------

/// Begins the pass that opens the frame (the first scene pass; validated)
/// against its own target — either the acquired swapchain image or an
/// offscreen target — and sets up viewport/scissor. Returns the target
/// extent (the demo geometry and the camera UBO scale against it).
VkExtent2D PassGraph::beginFirstPass(VkCommandBuffer commandBuffer, uint32_t imageIndex) {
    // The first pass is the scene pass (validated): begin it against its own
    // target — either the acquired swapchain image or an offscreen target.
    const RenderPassDesc& firstPass = pipeline.passes().front();
    const PassRuntime& firstRuntime = passRuntimes.front();

    // Two attachments: color (the pass's clear color) and depth (cleared to 1
    // = far plane for the LessOrEqual compare op).
    std::array<VkClearValue, 2> clearValues{};
    const ClearColor& clear = pipelineIsDefault ? clearColor : firstPass.clearColor;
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
        const bool overlayFrame = overlayFinalPass && !overlayFirstFrame;
        renderPassBegin.renderPass = overlayFrame ? overlayRenderPass : renderPass;
        renderPassBegin.framebuffer = overlayFrame ? overlayFramebuffers[imageIndex]
                                                   : framebuffers[imageIndex];
        extent = swapchain.extent;
    } else {
        const OffscreenTarget& target = offscreenTargets[static_cast<size_t>(firstRuntime.offscreenIndex)];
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
    return extent;
}

/// Finalizes the first scene pass opened by beginFirstPass().
void PassGraph::endFirstPass(VkCommandBuffer commandBuffer) {
    vkCmdEndRenderPass(commandBuffer);
}

/// Begins pass `index` (renderPassBegin + clear values + viewport/scissor,
/// then the post pass's fullscreen draw).
void PassGraph::beginPass(VkCommandBuffer commandBuffer, size_t index, uint32_t imageIndex) {
    const RenderPassDesc& desc = pipeline.passes()[index];
    const PassRuntime& runtime = passRuntimes[index];

    VkExtent2D extent{};
    VkRenderPassBeginInfo renderPassBegin{};
    renderPassBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    if (desc.target == kSwapchainTarget) {
        const bool overlayFrame = overlayFinalPass && !overlayFirstFrame;
        renderPassBegin.renderPass = overlayFrame ? overlayRenderPass : renderPass;
        renderPassBegin.framebuffer = overlayFrame ? overlayFramebuffers[imageIndex]
                                                   : framebuffers[imageIndex];
        extent = swapchain.extent;
    } else {
        const OffscreenTarget& target = offscreenTargets[static_cast<size_t>(runtime.offscreenIndex)];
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
                                  : (pipelineIsDefault ? clearColor : desc.clearColor);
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
}

void PassGraph::endPass(VkCommandBuffer commandBuffer, size_t /*index*/) {
    vkCmdEndRenderPass(commandBuffer);
}

} // namespace render
} // namespace vlk

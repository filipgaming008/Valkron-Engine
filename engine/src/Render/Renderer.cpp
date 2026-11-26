#include "vlk/Render/Renderer.hpp"

#include "Vulkan/FrameResources.hpp"
#include "Vulkan/PassGraph.hpp"
#include "Vulkan/RenderDevice.hpp"
#include "Vulkan/ResourceRegistry.hpp"
#include "Vulkan/UploadPool.hpp"
#include "vlk/Render/Material.hpp"
#include "vlk/Render/Mesh.hpp"
#include "vlk/Render/MeshLoader.hpp"
#include "vlk/Render/RenderPipeline.hpp"
#include "vlk/UI/UIRenderer.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Serialize/Serialize.hpp"
#include "vlk/Window/Window.hpp"

// Editor overlay: ImGui draw data handed over via renderImGui() is recorded
// into the final swapchain pass by endFrame(). Included after the Vulkan
// unit headers so volk (and its VK_NO_PROTOTYPES) is already in effect.
#include <imgui.h>
#include <backends/imgui_impl_vulkan.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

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
//
// The facade's private state: a window pointer plus the four internal
// render units (device, pass graph, resource registry, upload pool) and the
// per-frame orchestration state the beginFrame/endFrame flow carries.
// ---------------------------------------------------------------------------

struct Renderer::Impl {
    Window* window = nullptr;

    // Instance, device, surface, queue families + VMA allocator.
    render::RenderDevice context;
    // Per-frame command buffers + acquire/in-flight synchronization.
    render::FrameResources frames;
    // Active pipeline + per-pass runtimes + final swapchain pass rules.
    render::PassGraph graph;
    // Mesh/texture/material registries + camera UBO.
    render::ResourceRegistry resources;
    // Staging buffer allocation + fenced one-off submissions.
    render::UploadPool uploads;

    /// ImGui draw data handed over by Editor::render() this frame; recorded
    /// into the final swapchain pass by endFrame().
    void* pendingImGuiDrawData = nullptr;

    /// ED-8.1: the mesh draws recorded this frame (by the drawMesh overloads,
    /// which also record them into the open first scene pass). endFrame()
    /// replays them into every further scene pass so a second view renders
    /// the same geometry with ITS camera UBO slice.
    struct PendingDraw {
        uint32_t meshId = 0;
        uint32_t materialId = 0;      // 0 = legacy tint path (default material)
        uint32_t paramsOffset = 0;    // material ring slice offset (legacy path)
        glm::mat4 model;
    };
    std::vector<PendingDraw> frameDraws;

    CommandBuffer activeCommandBuffer;
    /// Extent of the target the open (first) scene pass renders into; the
    /// demo geometry scales its aspect ratio against it.
    VkExtent2D activeExtent{};

    /// Texture-store epoch (ED-4): bumped on every texture create/destroy
    /// handed out through the facade; getTextureView reports it as the
    /// OffscreenViewInfo generation so the editor re-wraps cached descriptor
    /// sets when a texture's GPU identity changed (same invalidation rule as
    /// the pass-runtime generation).
    uint64_t textureEpoch = 1;

    uint32_t frameIndex = 0;
    uint32_t currentImageIndex = 0;
    // Framebuffer size the current swapchain was built for; resets the
    // recreate trigger once a rebuild has been applied.
    uint32_t lastFramebufferWidth = UINT32_MAX;
    uint32_t lastFramebufferHeight = UINT32_MAX;

    bool resizeDirty = false;
    bool recreateAfterPresent = false;

    /// ED-8: the runtime generation the offscreen targets were last primed
    /// for (see primeOffscreenTargets()).
    uint32_t primedGeneration = 0;

    /// Fresh offscreen targets are created in UNDEFINED layout, but their
    /// color views are handed to ImGui descriptors (the editor preview, the
    /// ED-8 Game window) that can sample them OUTSIDE the renderer's own
    /// submissions — with multi-viewport, the secondary-viewport command
    /// buffers run between the renderer's frames, and on the frame a runtime
    /// rebuild (resize / pipeline apply) replaced the targets, such a sample
    /// would read a still-UNDEFINED image (VUID-vkCmdDraw-None-09600, caught
    /// by resizing during play). After every pass-runtime rebuild each new
    /// target image is therefore pre-transitioned to SHADER_READ_ONLY_OPTIMAL
    /// — the layout its render pass declares as the initial one — so every
    /// descriptor's promise holds at any submit boundary.
    void primeOffscreenTargets() {
        if (primedGeneration == graph.runtimeGeneration)
            return;
        primedGeneration = graph.runtimeGeneration;
        for (const render::OffscreenTarget& target : graph.offscreenTargets) {
            if (target.image == VK_NULL_HANDLE)
                continue;
            uploads.submitImmediate(context, [&target](VkCommandBuffer cmd) {
                VkImageMemoryBarrier barrier{};
                barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.image = target.image;
                barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                barrier.subresourceRange.levelCount = 1;
                barrier.subresourceRange.layerCount = 1;
                barrier.srcAccessMask = 0;
                barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                                     nullptr, 1, &barrier);
            });
        }
    }

    /// Shared tail of both drawMesh overloads: binds the mesh pipeline, the
    /// camera set (0) + the material set (1, with its dynamic params
    /// offset), pushes the model matrix and draws the indexed geometry.
    static void recordMeshDraw(VkCommandBuffer commandBuffer, const render::PassRuntime& runtime,
                               VkDescriptorSet cameraSet, VkDescriptorSet materialSet,
                               uint32_t paramsOffset, const glm::mat4& model,
                               const render::MeshBuffers& buffers);
};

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

    // Swapchain for the current window size (+ the present render pass).
    uint32_t width = 0;
    uint32_t height = 0;
    window.framebufferSize(width, height);
    impl->graph.initSwapchain(impl->context, width, height);
    impl->lastFramebufferWidth = width;
    impl->lastFramebufferHeight = height;

    // Per-frame command buffers + synchronization.
    impl->frames.init(impl->context);

    impl->graph.createPresentDone(impl->context);
    impl->graph.createFramebuffers(impl->context);

    // Mesh pipeline support: persistently mapped camera UBO plus a command
    // pool for one-off staging uploads.
    impl->resources.createCameraUbo(impl->context);
    impl->uploads.init(impl->context);

    // Textures + materials: set layout, pool, params ring, white fallback.
    // Runs before the pipelines (the mesh pipeline layout includes the
    // material set layout).
    impl->resources.createMaterialRuntime(impl->context, impl->uploads);

    // The mesh pipelines bind registry-owned GPU state (camera UBO +
    // material set layout); both are stable for the renderer's lifetime.
    impl->graph.links = {impl->resources.cameraUboBuffer, sizeof(render::CameraUbo),
                         impl->resources.materialSetLayout};

    // Milestone-6: render pipeline. Default = a single scene pass straight
    // into the swapchain (the milestone-2 behavior); a manifest next to the
    // executable replaces it.
    impl->graph.setDefaultPipeline(impl->context);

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
                 impl_->graph.swapchain.extent.width, impl_->graph.swapchain.extent.height,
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
    impl.resources.destroyAllMeshes(impl.context);
    impl.graph.destroyPipelineRuntime(impl.context);
    impl.resources.destroyMaterialRuntime(impl.context);
    impl.resources.destroyAllTextures(impl.context);
    impl.resources.destroyCameraUbo(impl.context);
    impl.uploads.shutdown(impl.context);
    impl.graph.shutdownPresentState(impl.context);
    impl.frames.shutdown(impl.context);
    impl.graph.shutdownSwapchain(impl.context);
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
    if (impl.resizeDirty || width != impl.lastFramebufferWidth ||
        height != impl.lastFramebufferHeight) {
        impl.resizeDirty = false;
        impl.graph.recreateSwapchain(impl.context, width, height);
        impl.lastFramebufferWidth = width;
        impl.lastFramebufferHeight = height;
    }

    if (!impl.graph.hasRuntime()) {
        impl.activeCommandBuffer = CommandBuffer();
        return nullptr;
    }

    // Fresh offscreen targets (a rebuild just swapped them) are pre-
    // transitioned before anything can sample them outside our submissions.
    impl.primeOffscreenTargets();

    VkDevice device = impl.context.device;
    const uint32_t frame = impl.frameIndex;
    VkFence fence = impl.frames.inFlight[frame];

    // Wait until this frame's command buffer is free, then acquire.
    VLK_VK_CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));

    uint32_t imageIndex = 0;
    VkResult acquireResult = vkAcquireNextImageKHR(device, impl.graph.swapchain.handle,
                                                   UINT64_MAX, impl.frames.imageAvailable[frame],
                                                   VK_NULL_HANDLE, &imageIndex);
    if (acquireResult == VK_ERROR_OUT_OF_DATE_KHR) {
        // The fence stays signaled: nothing was submitted for it this frame.
        impl.graph.recreateSwapchain(impl.context, width, height);
        impl.lastFramebufferWidth = width;
        impl.lastFramebufferHeight = height;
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
    impl.activeExtent = impl.graph.beginFirstPass(commandBuffer, imageIndex);

    // Feed the mesh pipelines' camera UBO slices for this frame in flight —
    // one slice per (view, frame); each view's aspect comes from its own
    // scene-pass target extent (ED-8.1).
    impl.resources.updateCameraUbo(impl.context,
                                   {impl.graph.extentForView(render::kGameView,
                                                             impl.activeExtent),
                                    impl.graph.extentForView(render::kEditorView,
                                                             impl.activeExtent)},
                                   impl.frameIndex);
    // Each frame's draw list is rebuilt from scratch (a skipped beginFrame
    // below must not leak draws into the next successful frame).
    impl.frameDraws.clear();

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

    // Game UI overlay (single-pass pipelines): draw widget quads + text
    // before ImGui so editor panels layer above the game UI.
    if (impl.graph.isSinglePassPipeline() && UIRenderer::get().initialized()) {
        UIRenderer::get().record(commandBuffer);
    }

    // Editor overlay (single-pass pipelines): the first scene pass IS the
    // final swapchain pass — record the pending ImGui draw data on top of the
    // application geometry before it ends.
    if (impl.graph.isSinglePassPipeline() && impl.pendingImGuiDrawData != nullptr) {
        ImGui_ImplVulkan_RenderDrawData(static_cast<ImDrawData*>(impl.pendingImGuiDrawData),
                                        commandBuffer);
    }

    // Finalize the first scene pass opened by beginFrame().
    impl.graph.endFirstPass(commandBuffer);

    // Execute the remaining passes in order: post passes draw a fullscreen
    // triangle sampling their input target; scene passes replay this frame's
    // recorded mesh draws with THEIR view's camera UBO slice (ED-8.1 — the
    // same geometry rendered from the second camera into the second target).
    // The last pass targets the swapchain (presented by the submit below).
    for (size_t index = 1; index < impl.graph.passCount() && index < impl.graph.runtimeCount();
         ++index) {
        impl.graph.beginPass(commandBuffer, index, impl.currentImageIndex);

        // ED-8.1: a later scene pass re-renders the application geometry
        // bound to its own view's camera set (the pass's descriptor sets
        // already point at the view's UBO slice range).
        const render::PassRuntime& runtime = impl.graph.runtime(index);
        if (!runtime.isPost && runtime.meshPipeline.handle != VK_NULL_HANDLE) {
            const VkDescriptorSet cameraSet = runtime.meshCameraSets[frame];
            for (const Impl::PendingDraw& draw : impl.frameDraws) {
                const render::MeshBuffers* buffers = impl.resources.findMesh(draw.meshId);
                if (buffers == nullptr)
                    continue; // destroyed mid-frame (deferred-delete boundary ordering)
                VkDescriptorSet materialSet = impl.resources.defaultMaterialSet;
                if (draw.materialId != 0) {
                    const render::MaterialGpu* materialGpu =
                        impl.resources.findMaterial(draw.materialId);
                    if (materialGpu == nullptr)
                        continue;
                    materialSet = materialGpu->set;
                }
                Impl::recordMeshDraw(commandBuffer, runtime, cameraSet, materialSet,
                                     draw.paramsOffset, draw.model, *buffers);
            }
        }

        // Game UI overlay: draw before ImGui so the editor sits above it.
        if (impl.graph.isFinalPass(index) && UIRenderer::get().initialized()) {
            UIRenderer::get().record(commandBuffer);
        }

        // Editor overlay: the final pass is the swapchain pass (validated) —
        // record the pending ImGui draw data after the pass's own draws so
        // the editor UI sits on top of everything.
        if (impl.graph.isFinalPass(index) && impl.pendingImGuiDrawData != nullptr) {
            ImGui_ImplVulkan_RenderDrawData(static_cast<ImDrawData*>(impl.pendingImGuiDrawData),
                                            commandBuffer);
        }

        impl.graph.endPass(commandBuffer, index);
    }

    // The overlay pass may LOAD (instead of clear) from the next frame on.
    impl.graph.onFrameRecorded();
    impl.pendingImGuiDrawData = nullptr;
    impl.frameDraws.clear();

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
    submitInfo.pSignalSemaphores = &impl.graph.presentDone[impl.currentImageIndex];
    VLK_VK_CHECK(vkQueueSubmit(impl.context.graphicsQueue, 1, &submitInfo,
                               impl.frames.inFlight[frame]));

    // Present.
    VkPresentInfoKHR presentInfo{};
    presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores = &impl.graph.presentDone[impl.currentImageIndex];
    presentInfo.swapchainCount = 1;
    presentInfo.pSwapchains = &impl.graph.swapchain.handle;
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
    impl_->graph.setClearColor(color);
}

void Renderer::drawDemoTriangle(CommandBuffer* cmd, const float positions[3][4], ClearColor triangleColor) {
    VLK_VERIFY(impl_ != nullptr, "Renderer::drawDemoTriangle called before init");
    VLK_VERIFY(cmd != nullptr && cmd->native() != nullptr,
               "Renderer::drawDemoTriangle called with no active command buffer");

    Impl& impl = *impl_;
    if (impl.graph.runtimeCount() == 0)
        return;
    const render::PassRuntime& runtime = impl.graph.runtime(0);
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
    // ED-8.1: setCamera binds the GAME view (the Game window's view — and
    // the editor preview's while the default single-view pipeline runs).
    impl_->resources.setCamera(camera);
}

void Renderer::setEditorCamera(const CameraNode* camera) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::setEditorCamera called before init; ignoring");
        return;
    }
    // ED-8.1: binds the EDITOR view (rendered by a scene pass declaring
    // "view": "editor" — the editor preview's independent camera).
    impl_->resources.setEditorCamera(camera);
}

// Shared tail of both drawMesh overloads: binds the mesh pipeline, the
// camera set (0) + the material set (1, with its dynamic params offset),
// pushes the model matrix and draws the indexed geometry.
void Renderer::Impl::recordMeshDraw(VkCommandBuffer commandBuffer,
                                    const render::PassRuntime& runtime,
                                    VkDescriptorSet cameraSet, VkDescriptorSet materialSet,
                                    uint32_t paramsOffset, const glm::mat4& model,
                                    const render::MeshBuffers& buffers) {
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

    const render::MeshPushConstants pushConstants{model};
    vkCmdPushConstants(commandBuffer, runtime.meshPipeline.layout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                       sizeof(render::MeshPushConstants), &pushConstants);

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
    if (impl.graph.runtimeCount() == 0)
        return;
    const render::PassRuntime& runtime = impl.graph.runtime(0);
    if (runtime.meshPipeline.handle == VK_NULL_HANDLE)
        return;

    const render::MeshBuffers* buffers = impl.resources.findMesh(mesh.id_);
    if (buffers == nullptr) {
        VLK_LOG_WARN("Renderer::drawMesh: mesh {} is not registered (already destroyed?); ignoring",
                     mesh.id_);
        return;
    }

    // Legacy path: the tint maps onto the internal default material (white
    // fallback texture + params ring slice carrying the tint).
    const uint32_t slice = impl.resources.writeTintSlice(impl.context, tintColor);
    const uint32_t paramsOffset = static_cast<uint32_t>(slice * impl.resources.materialRingStride);

    VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(cmd->native());
    const VkDescriptorSet cameraSet = runtime.meshCameraSets[impl.frameIndex];
    Impl::recordMeshDraw(commandBuffer, runtime, cameraSet, impl.resources.defaultMaterialSet,
                         paramsOffset, model, *buffers);

    // ED-8.1: remembered for the replay into further scene passes (each
    // renders the same geometry with its own view's camera UBO slice).
    impl.frameDraws.push_back({mesh.id_, 0, paramsOffset, model});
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
    if (impl.graph.runtimeCount() == 0)
        return;
    const render::PassRuntime& runtime = impl.graph.runtime(0);
    if (runtime.meshPipeline.handle == VK_NULL_HANDLE)
        return;

    const render::MeshBuffers* buffers = impl.resources.findMesh(mesh.id_);
    if (buffers == nullptr) {
        VLK_LOG_WARN("Renderer::drawMesh: mesh {} is not registered (already destroyed?); ignoring",
                     mesh.id_);
        return;
    }
    const render::MaterialGpu* materialGpu = impl.resources.findMaterial(material.id_);
    if (materialGpu == nullptr) {
        VLK_LOG_WARN("Renderer::drawMesh: material {} is not registered (already destroyed?); "
                     "ignoring",
                     material.id_);
        return;
    }

    VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(cmd->native());
    const VkDescriptorSet cameraSet = runtime.meshCameraSets[impl.frameIndex];
    Impl::recordMeshDraw(commandBuffer, runtime, cameraSet, materialGpu->set,
                         /*paramsOffset=*/0, model, *buffers);

    // ED-8.1: remembered for the replay into further scene passes.
    impl.frameDraws.push_back({mesh.id_, material.id_, 0, model});
}

// -- Mesh storage ----------------------------------------------------------------

uint32_t Renderer::createMesh(const MeshData& data) {
    VLK_VERIFY(impl_ != nullptr, "Renderer::createMesh called before init");
    VLK_VERIFY(!data.vertices.empty(), "MeshData carries no vertices");
    VLK_VERIFY(!data.indices.empty(), "MeshData carries no indices");

    return impl_->resources.createMesh(impl_->context, impl_->uploads, data);
}

void Renderer::destroyMesh(uint32_t meshId) {
    if (impl_ == nullptr || meshId == 0)
        return;

    impl_->resources.destroyMesh(impl_->context, meshId);
}

// -- Cached mesh assets ----------------------------------------------------------

GpuMesh Renderer::createOrGetMeshFromAsset(std::string_view assetPath) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::createOrGetMeshFromAsset called before init; ignoring");
        return {};
    }

    Impl& impl = *impl_;
    const std::string key = fs::normalized(assetPath);
    if (const render::CachedMeshAsset* cached = impl.resources.findCachedMeshAsset(key)) {
        GpuMesh cachedMesh;
        cachedMesh.owner_ = this;
        cachedMesh.id_ = cached->id;
        cachedMesh.indexCount_ = cached->indexCount;
        return cachedMesh;
    }

    const MeshData data = loadMesh(assetPath);
    if (data.vertices.empty() || data.indices.empty()) {
        VLK_LOG_ERROR("Renderer: mesh asset '{}' could not be loaded", assetPath);
        return {};
    }

    GpuMesh mesh;
    mesh.owner_ = this;
    mesh.id_ = impl.resources.createMesh(impl.context, impl.uploads, data);
    mesh.indexCount_ = static_cast<uint32_t>(data.indices.size());
    impl.resources.cacheMeshAsset(key, {mesh.id_, mesh.indexCount_});
    return mesh;
}

// -- Textures -------------------------------------------------------------------

uint32_t Renderer::createTextureFromAsset(std::string_view assetPath) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::createTextureFromAsset called before init; ignoring");
        return 0;
    }
    const uint32_t textureId =
        impl_->resources.loadTextureAsset(impl_->context, impl_->uploads, assetPath);
    if (textureId != 0)
        ++impl_->textureEpoch; // texture-store identity changed (see getTextureView)
    return textureId;
}

uint32_t Renderer::createTextureFromMemory(const uint8_t* data, size_t size) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::createTextureFromMemory called before init; ignoring");
        return 0;
    }
    const uint32_t textureId =
        impl_->resources.loadTextureMemory(impl_->context, impl_->uploads, data, size);
    if (textureId != 0)
        ++impl_->textureEpoch;
    return textureId;
}

uint32_t Renderer::createTextureFromPixels(uint32_t width, uint32_t height, const uint8_t* rgba) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::createTextureFromPixels called before init; ignoring");
        return 0;
    }
    const uint32_t textureId =
        impl_->resources.createTexture(impl_->context, impl_->uploads, width, height, rgba);
    if (textureId != 0)
        ++impl_->textureEpoch;
    return textureId;
}

void Renderer::destroyTexture(uint32_t textureId) {
    if (impl_ == nullptr || textureId == 0 || textureId == impl_->resources.defaultWhiteTextureId)
        return;

    impl_->resources.destroyTexture(impl_->context, textureId);
    ++impl_->textureEpoch; // the view/sampler handed out for this id are gone
}

// -- Materials -------------------------------------------------------------------

uint32_t Renderer::createMaterial(const MaterialData& data) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::createMaterial called before init; ignoring");
        return 0;
    }

    return impl_->resources.createMaterial(impl_->context, impl_->uploads, data);
}

void Renderer::destroyMaterial(uint32_t materialId) {
    if (impl_ == nullptr || materialId == 0)
        return;

    impl_->resources.destroyMaterial(impl_->context, materialId);
}

// -- Pipeline ---------------------------------------------------------------------

bool Renderer::applyPipeline(const RenderPipeline& pipeline) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::applyPipeline called before init; ignoring");
        return false;
    }

    std::string error;
    if (!render::PassGraph::validatePipeline(pipeline, error)) {
        VLK_LOG_ERROR("Render pipeline rejected: {}", error);
        return false;
    }

    Impl& impl = *impl_;
    VLK_VK_CHECK(vkDeviceWaitIdle(impl.context.device));
    impl.graph.applyPipeline(pipeline, impl.context);

    std::string listing;
    for (const RenderPassDesc& desc : impl.graph.pipeline.passes()) {
        if (!listing.empty())
            listing += ", ";
        listing += std::format("'{}' ({}) -> {}", desc.name, desc.kind, desc.target);
    }
    VLK_LOG_INFO("Render pipeline applied: {} pass(es): {}", impl.graph.pipeline.passes().size(),
                 listing);
    return true;
}

const RenderPipeline& Renderer::pipeline() const {
    VLK_VERIFY(impl_ != nullptr, "Renderer::pipeline() called before init");
    return impl_->graph.pipeline;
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
    out.renderPass = impl.graph.renderPass;
    out.imageCount = static_cast<uint32_t>(impl.graph.swapchain.views.size());
    out.minImageCount = static_cast<uint32_t>(impl.graph.swapchain.views.size());
    out.msaaSamples = 1;
    out.apiVersion = render::kVulkanApiVersion;
    out.runtimeGeneration = impl.graph.runtimeGeneration;
    return true;
}

bool Renderer::getOffscreenView(std::string_view targetName, OffscreenViewInfo& out) const {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::getOffscreenView called before init");
        return false;
    }

    return impl_->resources.getOffscreenView(impl_->graph, targetName, out);
}

/// Texture-asset view exposure (ED-4). Resolves the texture id through the
/// material path's registry cache (loading the asset on first use — the
/// one-off staging upload is a separate fenced submission, safe while a frame
/// is being recorded), then hands out the stored view/sampler with the
/// texture-store epoch as the generation. A stale path-cache entry (the
/// texture was destroyed since) is dropped and the load retried once.
bool Renderer::getTextureView(std::string_view assetPath, OffscreenViewInfo& out) const {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::getTextureView called before init");
        return false;
    }

    Impl& impl = *impl_;
    const std::string key = fs::normalized(assetPath);
    for (int attempt = 0; attempt < 2; ++attempt) {
        uint32_t textureId = 0;
        if (const auto cached = impl.resources.texturePathCache.find(key);
            cached != impl.resources.texturePathCache.end())
            textureId = cached->second;
        if (textureId == 0) {
            textureId = impl.resources.loadTextureAsset(impl.context, impl.uploads, key);
            if (textureId == 0)
                return false; // decode failure (logged by the loader)
            impl.resources.texturePathCache[key] = textureId;
            ++impl.textureEpoch; // a new texture entered the store
        }
        const auto found = impl.resources.textures.find(textureId);
        if (found != impl.resources.textures.end()) {
            out.imageView = found->second.view;
            out.sampler = found->second.sampler;
            out.generation = static_cast<uint32_t>(impl.textureEpoch);
            out.width = 0; // the registry does not track texture extents
            out.height = 0;
            return true;
        }
        impl.resources.texturePathCache.erase(key); // stale id — retry below
    }
    return false;
}

/// ED-9 (icon hot swap): drops the path-cache entry + destroys the cached
/// texture, so the next getTextureView() re-decodes the file. Mirrors the
/// stale-entry retry inside getTextureView (erase + fresh load) but forces
/// it eagerly — the icon reload's "overwritten PNG appears" path.
bool Renderer::invalidateTextureAsset(std::string_view assetPath) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::invalidateTextureAsset called before init");
        return false;
    }
    Impl& impl = *impl_;
    const std::string key = fs::normalized(assetPath);
    const auto cached = impl.resources.texturePathCache.find(key);
    if (cached == impl.resources.texturePathCache.end())
        return false; // nothing cached under this path
    const uint32_t textureId = cached->second;
    impl.resources.texturePathCache.erase(cached);
    if (textureId != 0 && textureId != impl.resources.defaultWhiteTextureId) {
        impl.resources.destroyTexture(impl.context, textureId);
        ++impl.textureEpoch; // the view/sampler handed out for this id are gone
    }
    return true;
}

const CameraNode* Renderer::activeCamera() const {
    if (impl_ == nullptr)
        return nullptr;
    // ED-8.1: the PREVIEW-facing camera — the editor view's when the
    // pipeline renders one (the preview's own camera), else the game view's
    // (the default single-view pipeline's only view, which the preview
    // shows). The editor's gizmo/pick/fly paths all read this.
    const uint32_t previewView =
        impl_->graph.hasEditorView() ? render::kEditorView : render::kGameView;
    return impl_->resources.boundCamera(previewView);
}

bool Renderer::viewCamera(std::string_view view, const CameraNode*& out) const {
    out = nullptr;
    if (impl_ == nullptr)
        return false;
    // Mirrors the pass graph's view-name mapping ("game" default/"editor").
    const uint32_t viewIndex = view == "editor" ? render::kEditorView
                              : view == "game"  ? render::kGameView
                                                : UINT32_MAX;
    if (viewIndex == UINT32_MAX)
        return false;
    out = impl_->resources.boundCamera(viewIndex);
    return true;
}

void Renderer::setOverlayFinalPass(bool overlay) {
    if (impl_ == nullptr) {
        VLK_LOG_WARN("Renderer::setOverlayFinalPass called before init; ignoring");
        return;
    }
    impl_->graph.setOverlayFinalPass(impl_->context, overlay);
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

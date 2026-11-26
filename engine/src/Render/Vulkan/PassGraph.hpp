#pragma once

#include "RenderDevice.hpp"
#include "DepthImage.hpp"
#include "FrameResources.hpp"
#include "GraphicsPipeline.hpp"
#include "OffscreenTarget.hpp"
#include "Swapchain.hpp"
#include "vlk/Render/Mesh.hpp"
#include "vlk/Render/RenderPipeline.hpp"
#include "vlk/Render/Renderer.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vlk {
namespace render {

/// Push-constant block for the mesh pipeline ({mat4 model;}). The tint
/// and shininess moved into the material descriptor (set 1) in milestone
/// A3; the model matrix stays a push constant. (Formerly
/// Renderer::Impl::MeshPushConstants.)
struct MeshPushConstants {
    glm::mat4 model;
};

/// Per-pass GPU state: render pass/framebuffer for offscreen targets, the
/// pipelines a pass draws with and their descriptor pools/sets. Rebuilt
/// together with the offscreen targets whenever the pipeline or the
/// swapchain changes. (Formerly Renderer::Impl::PassRuntime.)
struct PassRuntime {
    bool isPost = false;
    int32_t offscreenIndex = -1;                 // -1: renders to the swapchain
    VkRenderPass renderPass = VK_NULL_HANDLE;    // offscreen targets only
    VkFramebuffer framebuffer = VK_NULL_HANDLE;  // offscreen targets only
    // scene: the app geometry pipeline (64-byte push constants).
    render::GraphicsPipeline geometryPipeline;
    // scene: the mesh pipeline (vertex input from render::Vertex, camera
    // UBO at set 0, 80-byte push constants, depth test/write) plus one
    // camera descriptor set per frame in flight — allocated against the
    // pass's view slice range of the shared camera UBO (kGameView/
    // kEditorView, ED-8.1).
    render::GraphicsPipeline meshPipeline;
    VkDescriptorSetLayout meshSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool meshDescriptorPool = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, render::MAX_FRAMES_IN_FLIGHT> meshCameraSets{};
    /// ED-8.1: which named view this scene pass renders (render::kGameView /
    /// render::kEditorView) — selects the camera UBO slice range the pass's
    /// camera descriptor sets point at. 0 for post passes.
    uint32_t viewIndex = 0;
    // post: fullscreen triangle pipeline plus one descriptor set per
    // input target (combined image sampler); set 0 is bound at draw.
    render::GraphicsPipeline postPipeline;
    VkDescriptorSetLayout postSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool postDescriptorPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> postInputSets;
};

/// Registry-owned GPU state every scene pass's mesh pipeline binds: the
/// camera UBO (set 0) and the material set layout (set 1). Wired once after
/// the resource registry's material runtime is created and stable for the
/// renderer's lifetime.
struct PassRuntimeLinks {
    VkBuffer cameraUboBuffer = VK_NULL_HANDLE;
    /// Size of one per-frame camera UBO slice (std140 view + projection).
    VkDeviceSize cameraUboSliceSize = 0;
    VkDescriptorSetLayout materialSetLayout = VK_NULL_HANDLE;
};

/// Pass graph: the active RenderPipeline, its per-pass GPU runtimes
/// (render passes, framebuffers, offscreen targets + depth images, post
/// pipelines, descriptor pools/sets for post inputs) and the final
/// swapchain pass rules (validation, overlay LOAD behavior, pipeline
/// recreation on format change, swapchain-resize recreation). The facade
/// drives frame recording: beginFrame() opens the first (scene) pass via
/// beginFirstPass(); endFrame() closes it, walks the remaining passes with
/// beginPass()/endPass() and submits — the ImGui/UI overlay hooks between
/// those calls stay in the facade.
struct PassGraph {
    // -- Swapchain + present state --------------------------------------------
    Swapchain swapchain;

    /// Present-wait semaphores, one per swapchain image, indexed by the
    /// acquired image index (the presentation engine consumes them per image).
    std::vector<VkSemaphore> presentDone;

    // Present-target rendering: one render pass (finalLayout PRESENT_SRC) and
    // one framebuffer per swapchain image, used by the single pass that
    // targets the swapchain.
    VkRenderPass renderPass = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> framebuffers;
    /// Depth attachment matching each swapchain image (same indices), built
    /// and torn down together with the framebuffers.
    std::vector<DepthImage> swapchainDepth;

    // -- Editor (ImGui) overlay support -----------------------------------------
    /// Overlay variant of the present pass: LOADs the presented image instead
    /// of clearing (setOverlayFinalPass). The first frame after enabling —
    /// and after every swapchain recreate — still clears: a freshly created
    /// swapchain image starts in the UNDEFINED layout, which a LOAD pass is
    /// not allowed to reference (it requires initialLayout PRESENT_SRC).
    VkRenderPass overlayRenderPass = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> overlayFramebuffers;
    std::vector<DepthImage> overlayDepth;
    bool overlayFinalPass = false;
    bool overlayFirstFrame = true;

    // -- Pipeline runtime -------------------------------------------------------
    RenderPipeline pipeline;
    /// True while the pipeline is the built-in default (scene -> swapchain):
    /// its scene pass clears with the setClearColor() value instead of the
    /// pass descriptor's own color.
    bool pipelineIsDefault = true;
    /// Clear color used while the built-in default pipeline is active
    /// (setClearColor).
    ClearColor clearColor;

    /// Milestone-6 pipeline runtime: offscreen targets by name plus per-pass
    /// GPU state, both rebuilt together whenever the pipeline or the
    /// swapchain changes.
    std::vector<std::string> offscreenTargetNames;
    std::vector<OffscreenTarget> offscreenTargets;
    std::vector<PassRuntime> passRuntimes;

    /// Bumped whenever the pass runtime is rebuilt (init, resize, pipeline
    /// change); exposed through getImGuiBackendInfo so the editor can pin and
    /// re-create GPU objects tied to the pass runtime.
    uint32_t runtimeGeneration = 0;

    /// Registry-owned GPU state the mesh pipelines reference (see
    /// PassRuntimeLinks); must be set before the first runtime build.
    PassRuntimeLinks links;

    // -- Lifecycle (the facade drives the order) ---------------------------------
    /// Swapchain for the current window size plus the present render pass
    /// (which follows the swapchain's color format + a depth attachment).
    void initSwapchain(const RenderDevice& context, uint32_t width, uint32_t height);
    void createPresentDone(const RenderDevice& context);
    void destroyPresentDone(const RenderDevice& context);
    void createFramebuffers(const RenderDevice& context);
    void destroySwapchainFramebuffers(const RenderDevice& context);
    /// Present-state teardown for shutdown (reverse creation order): the
    /// swapchain framebuffers + depth images, the present semaphores and the
    /// present render pass. The swapchain itself is shut down separately so
    /// frame resources can be released in between.
    void shutdownPresentState(const RenderDevice& context);
    void shutdownSwapchain(const RenderDevice& context);

    // -- Pipeline ------------------------------------------------------------------
    void setClearColor(ClearColor color) { clearColor = color; }
    /// Builds the built-in default pipeline (a single scene pass straight
    /// into the swapchain) and its runtime. Runs after the swapchain init
    /// and the resource registry's material runtime (the mesh pipeline
    /// layout references its set layout).
    void setDefaultPipeline(const RenderDevice& context);
    /// Strict structural validation for pipelines handed to applyPipeline():
    /// the renderer assumes these rules hold while recording frames.
    /// Violations keep the currently active pipeline alive.
    static bool validatePipeline(const RenderPipeline& pipeline, std::string& error);
    /// Replaces the active pipeline (the caller idles the device first):
    /// tears down all render target and pass state, then rebuilds it from
    /// `newPipeline`.
    void applyPipeline(const RenderPipeline& newPipeline, const RenderDevice& context);
    /// Tears down all per-pass GPU state and offscreen targets. Must run
    /// with the device idle (shutdown path or recreateSwapchain/applyPipeline
    /// wait first).
    void destroyPipelineRuntime(const RenderDevice& context);
    /// Builds offscreen targets and per-pass GPU state (render passes,
    /// framebuffers, pipelines, descriptor sets) from the current pipeline.
    /// Requires the registry links (see PassRuntimeLinks) to be set.
    void createPipelineRuntime(const RenderDevice& context);

    /// Rebuilds swapchain + render pipeline runtime for a new framebuffer
    /// size. Offscreen targets sized 0x0 follow the swapchain extent;
    /// explicitly sized targets keep their size (they are rebuilt from the
    /// same descriptors).
    void recreateSwapchain(const RenderDevice& context, uint32_t width, uint32_t height);

    // -- Overlay mode ------------------------------------------------------------
    /// Switches the final swapchain pass between clear-on-begin (default)
    /// and overlay mode: loadOp LOAD + initialLayout PRESENT_SRC so content
    /// drawn in the same pass lands on top of the previous frame's presented
    /// image. The first frame after enabling (and after every swapchain
    /// recreate) still clears — freshly created swapchain images start in
    /// the UNDEFINED layout. Recreates the render pass + framebuffers; the
    /// facade calls it between frames.
    void setOverlayFinalPass(const RenderDevice& context, bool overlay);

    // -- Frame recording -------------------------------------------------------------
    /// Begins the pass that opens the frame (the first scene pass,
    /// validated) against its own target — either the acquired swapchain
    /// image or an offscreen target — and sets up viewport/scissor. Returns
    /// the target extent (the demo geometry and the camera UBO scale
    /// against it).
    VkExtent2D beginFirstPass(VkCommandBuffer commandBuffer, uint32_t imageIndex);
    /// Finalizes the first scene pass opened by beginFirstPass().
    void endFirstPass(VkCommandBuffer commandBuffer);
    /// Begins pass `index`: renderPassBegin + clear values, viewport/scissor,
    /// then the post pass's fullscreen draw. Post passes fully cover their
    /// target; clear black as a safe backdrop. Scene passes clear with their
    /// descriptor's color (or the global one while the default pipeline is
    /// active). Both clear depth alongside the color attachment.
    void beginPass(VkCommandBuffer commandBuffer, size_t index, uint32_t imageIndex);
    void endPass(VkCommandBuffer commandBuffer, size_t index);
    /// The overlay pass may LOAD (instead of clear) from the next frame on.
    void onFrameRecorded() { overlayFirstFrame = false; }

    // -- Queries ---------------------------------------------------------------------
    /// The pass runtime and the pipeline's pass list are both populated
    /// (beginFrame's precondition to record a frame).
    bool hasRuntime() const {
        return !passRuntimes.empty() && !pipeline.passes().empty();
    }
    /// True while the pipeline is a single scene pass straight into the
    /// swapchain: the facade records the game UI and editor overlays into it.
    bool isSinglePassPipeline() const { return pipeline.passes().size() == 1; }
    /// ED-8.1: true when any scene pass declares the "editor" view (the
    /// pipeline renders the editor preview from its own camera; otherwise the
    /// preview shows the "game" view).
    bool hasEditorView() const;
    /// The render-target extent of the first scene pass declaring `view` —
    /// the aspect the view's camera UBO uses. `fallback` when no scene pass
    /// renders that view (an unbound view's UBO is identity anyway).
    VkExtent2D extentForView(uint32_t view, VkExtent2D fallback) const;
    /// Pass `index` is the final pass (its output is the presented image).
    bool isFinalPass(size_t index) const { return index + 1 == pipeline.passes().size(); }
    size_t passCount() const { return pipeline.passes().size(); }
    size_t runtimeCount() const { return passRuntimes.size(); }
    const PassRuntime& runtime(size_t index) const { return passRuntimes[index]; }
    int32_t indexOfTarget(std::string_view name) const;
};

} // namespace render
} // namespace vlk

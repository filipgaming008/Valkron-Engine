#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Render/Mesh.hpp"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace vlk {

class Window;
class RenderPipeline;
class Serializer;
class CameraNode;
class GpuMesh;
struct MeshData;
class Texture;
class Material;
struct MaterialData;

/// Minimal wrapper around a Vulkan command buffer handed out by
/// Renderer::beginFrame(). The public API stays Vulkan-free; internal renderer
/// code casts native() back to the real VkCommandBuffer handle.
///
/// A returned pointer stays valid until the next beginFrame() call.
class VLK_API CommandBuffer {
public:
    CommandBuffer() = default;
    explicit CommandBuffer(void* handle)
        : handle_(handle) {}

    void* native() const { return handle_; }

private:
    void* handle_ = nullptr;
};

/// RGBA color used for swapchain clears (and the demo triangle tint).
/// Serializes as an [r, g, b, a] array.
struct ClearColor { float r = 0.08f, g = 0.09f, b = 0.12f, a = 1.0f;

    void vlkSerialize(Serializer& s); // defined in Renderer.cpp
};

/// Vulkan renderer facade. Owns the instance, device, surface, memory
/// allocator, swapchain, frame synchronization and the milestone-2 demo
/// pipeline. All Vulkan state lives in src/Render/Vulkan; the public header
/// carries no Vulkan types.
class VLK_API Renderer {
public:
    Renderer() = default;
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    /// Initializes the Vulkan stack for `window`: loader + instance
    /// (with validation in debug builds), window surface, physical/logical
    /// device, VMA allocator, swapchain, per-frame command buffers and sync
    /// objects, plus the demo triangle pipeline. Returns false on failure
    /// (details are logged); hard errors panic.
    bool init(Window& window);

    /// Waits for the GPU and destroys everything in reverse creation order.
    /// Safe to call on a default-constructed or already shut down renderer.
    void shutdown();

    /// Marks the swapchain dirty so the next beginFrame() recreates it.
    /// Hook this up to WindowResized events; main thread only.
    void handleResize();

    /// Acquires the next image and begins recording. Returns a CommandBuffer
    /// to record into, or nullptr when the frame must be skipped (swapchain
    /// out-of-date/suboptimal and was recreated — retry next frame).
    CommandBuffer* beginFrame();

    /// Submits and presents. Must only be called after a successful beginFrame.
    void endFrame();

    void setClearColor(ClearColor color);

    /// Milestone-2 demo: colored triangle via push constants (3 vertices),
    /// scaled to the current framebuffer aspect ratio. Pass 3 positions in NDC.
    void drawDemoTriangle(CommandBuffer* cmd, const float positions[3][4], ClearColor triangleColor);

    /// Sets the camera node whose view/projection feed the GAME view's camera
    /// UBO (aspect comes from the game view's scene-pass target extent).
    /// ED-8.1: the game view is what the Game window shows — and, while the
    /// default single-view pipeline is active, also what the editor preview
    /// renders. Pass nullptr to draw meshes with an identity view/projection
    /// (a warning is logged once). The pointer must stay valid.
    void setCamera(const CameraNode* camera);

    /// ED-8.1: sets the camera node feeding the EDITOR view's camera UBO —
    /// the view rendered by a scene pass declaring "view": "editor" (the
    /// editor preview's view when the pipeline separates the two). Bound
    /// separately from the game view so the editor viewport stays independent
    /// while a play session runs. No effect until such a pass exists.
    void setEditorCamera(const CameraNode* camera);

    /// Renders one indexed mesh with a per-object model matrix. Legacy
    /// overload: the tint maps onto the internal default material (1x1 white
    /// texture + a per-call params slice), keeping the pre-A3 tint-based
    /// call sites working. Must be called between beginFrame() and
    /// endFrame(); geometry is recorded into the open (first) scene pass.
    void drawMesh(CommandBuffer* cmd, const GpuMesh& mesh, const glm::mat4& model,
                  const glm::vec4& tintColor);

    /// Renders one indexed mesh with a per-object model matrix, sampling the
    /// material's albedo texture + tint + shininess (descriptor set 1, bound
    /// per object; set 0 stays the per-frame camera UBO).
    /// Must be called between beginFrame() and endFrame(); geometry is
    /// recorded into the open (first) scene pass.
    void drawMesh(CommandBuffer* cmd, const GpuMesh& mesh, const glm::mat4& model,
                  const Material& material);

    /// Loads a mesh asset (glTF/.glb, OBJ, STL, PLY) and uploads it, caching
    /// by path: repeated calls return the same GPU mesh. Returns an invalid
    /// mesh on failure (logged). Used by MeshNode — the renderer owns cached
    /// meshes and frees them at shutdown, so callers never destroy them.
    GpuMesh createOrGetMeshFromAsset(std::string_view assetPath);

    /// Milestone-6: replaces the render pipeline (offscreen targets, post
    /// passes, ...). Validates the pipeline first; on error the current
    /// pipeline stays active and false is returned. Must be called on the
    /// main thread; blocks until the GPU is idle while rebuilding.
    bool applyPipeline(const RenderPipeline& pipeline);

    /// The currently active pipeline (data view of what the renderer runs).
    const RenderPipeline& pipeline() const;

    // -- Editor (ImGui) overlay support ----------------------------------------

    /// Opaque handshake for the editor's ImGui Vulkan backend — no Vulkan
    /// types leak: every handle is a void* the editor casts back after
    /// including the backend headers. Filled by getImGuiBackendInfo().
    struct ImGuiBackendInfo {
        void* instance = nullptr;
        void* physicalDevice = nullptr;
        void* device = nullptr;
        void* queue = nullptr;       // graphics queue
        void* queueFamily = nullptr; // pointer to the graphics queue family index
        /// The final swapchain render pass — the overlay target ImGui's draw
        /// data is recorded into (inside endFrame()).
        void* renderPass = nullptr;
        uint32_t imageCount = 0;     // swapchain image count
        uint32_t minImageCount = 0;  // >= 2 (backend requirement)
        uint32_t msaaSamples = 1;    // sample count of the final pass target
        uint32_t apiVersion = 0;     // packed Vulkan API version of the instance
        /// Bumped whenever the pass runtime (render passes, pipelines,
        /// targets) is rebuilt — consumers pinning GPU objects (the editor's
        /// ImGui pipeline) re-create them when this changes.
        uint32_t runtimeGeneration = 0;
    };

    /// Fills `out` with the renderer's device/swapchain handshake for the
    /// editor's ImGui backend init. False before init.
    bool getImGuiBackendInfo(ImGuiBackendInfo& out) const;

    /// Opaque handle bundle for an offscreen target's color attachment,
    /// handed to the editor for its ImGui viewport preview (the editor wraps
    /// it into an ImGui_ImplVulkan_AddTexture descriptor set — no Vulkan
    /// types leak across this API).
    struct OffscreenViewInfo {
        void* imageView = nullptr;  // VkImageView of the color attachment
        void* sampler = nullptr;    // the target's sampler (as used by post inputs)
        /// Pass-runtime generation the view belongs to (target identity —
        /// consumers re-wrap when this changes).
        uint32_t generation = 0;
        uint32_t width = 0;         // target extent (aspect ratio / letterbox)
        uint32_t height = 0;
    };

    /// Fills `out` with the color view/sampler of the named offscreen target
    /// (a target named by one of the active pipeline's passes). False when no
    /// such target exists (e.g. the default single-pass pipeline).
    bool getOffscreenView(std::string_view targetName, OffscreenViewInfo& out) const;

    /// Fills `out` with the view/sampler of a texture ASSET (editor texture
    /// preview, ED-4) — mirrors getOffscreenView. The image is loaded through
    /// the same registry the material path uses (loaded once, cached by
    /// normalized path — a material already sampling the file shares the
    /// texture). `generation` is the texture-store epoch, bumped on every
    /// texture create/destroy: consumers re-wrap their descriptor set when it
    /// or the view pointer changes, exactly like the pass-runtime generation
    /// above. width/height stay 0 (the registry does not track texture
    /// extents; the consumer reads the image header for its aspect).
    /// False when the asset cannot be loaded.
    bool getTextureView(std::string_view assetPath, OffscreenViewInfo& out) const;

    /// ED-9 (icon hot swap): drops the GPU texture cached for `assetPath` —
    /// the texture-store path-cache entry is erased and the texture is
    /// destroyed (epoch bump, so epoch-tracking consumers re-wrap), making
    /// the next getTextureView() re-decode the file from disk. False when
    /// nothing is cached under the path. Only for editor-owned textures no
    /// material samples: existing descriptor sets holding the old view must
    /// re-resolve through getTextureView (the editor's IconCache does) — the
    /// caller quiesces the GPU first (the editor's reload path waits idle).
    bool invalidateTextureAsset(std::string_view assetPath);

    /// The camera node bound to the view the editor preview renders (ED-8.1):
    /// the EDITOR view's camera when the pipeline declares an editor-view
    /// scene pass, else the GAME view's camera (the default single-view
    /// pipeline's only view). Null before the first bind. The editor reads
    /// this to remember/restore the application's camera around its own fly
    /// camera, and to build gizmo/pick matrices from the camera that renders
    /// the preview it draws over.
    const CameraNode* activeCamera() const;

    /// ED-8.1: the camera bound to the NAMED view ("game" or "editor"),
    /// whatever pipeline is active — the editor's dangling-camera repair
    /// walks both views (a dead scene camera can dangle in either). Null
    /// before the first bind; false with an unknown view name.
    bool viewCamera(std::string_view view, const CameraNode*& out) const;

    /// Switches the final swapchain pass between clear-on-begin (default) and
    /// overlay mode: loadOp LOAD + initialLayout PRESENT_SRC so content drawn
    /// in the same pass lands on top of the previous frame's presented image.
    /// The first frame after enabling (and after every swapchain recreate)
    /// still clears — freshly created swapchain images start in the UNDEFINED
    /// layout. Recreates the render pass + framebuffers; call between frames.
    /// (Unused by the current editor overlay — see renderImGui.)
    void setOverlayFinalPass(bool overlay);

    /// Hands ImGui draw data (ImDrawData*, produced by Editor::render) to the
    /// renderer; endFrame() records it into the final swapchain pass, after
    /// every pipeline pass has run. Nullptr clears the pending overlay.
    void renderImGui(void* drawData);

    /// Blocks until all submitted GPU work has completed. Used by the editor
    /// before tearing down the ImGui backend, whose objects may still be
    /// referenced by the last frames in flight.
    void waitIdle() const;

private:
    struct Impl;
    Impl* impl_ = nullptr;

    // GpuMesh/Texture/Material use these to manage their GPU-side resources
    // (id-keyed storage inside the renderer; the public API stays
    // Vulkan-free).
    friend class GpuMesh;
    friend class Texture;
    friend class Material;
    uint32_t createMesh(const MeshData& data);
    void destroyMesh(uint32_t meshId);

    // Textures: RGBA8 sRGB images + views + linear wrap samplers.
    uint32_t createTextureFromAsset(std::string_view assetPath);
    uint32_t createTextureFromMemory(const uint8_t* data, size_t size);
    uint32_t createTextureFromPixels(uint32_t width, uint32_t height, const uint8_t* rgba);
    void destroyTexture(uint32_t textureId);

    // Materials: descriptor set (albedo sampler + params UBO) + params UBO.
    uint32_t createMaterial(const MaterialData& data);
    void destroyMaterial(uint32_t materialId);
};

} // namespace vlk

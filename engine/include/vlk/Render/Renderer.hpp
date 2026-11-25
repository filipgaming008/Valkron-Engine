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

    /// Sets the camera node whose view/projection feed the scene pass's
    /// camera UBO (aspect comes from the scene pass target's extent).
    /// Pass nullptr to draw meshes with an identity view/projection
    /// (a warning is logged once). The pointer must stay valid.
    void setCamera(const CameraNode* camera);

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

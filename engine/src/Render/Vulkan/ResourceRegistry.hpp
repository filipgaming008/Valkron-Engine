#pragma once

#include "UploadPool.hpp"
#include "View.hpp"
#include "vlk/Render/Material.hpp"
#include "vlk/Render/Mesh.hpp"
#include "vlk/Render/Renderer.hpp"

// volk/VMA are pulled in by RenderDevice.hpp (via VkResult.hpp); listed again
// so this header stays self-contained.
#include <volk.h>
#include <vk_mem_alloc.h>

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace vlk {
namespace render {

struct PassGraph;

// -- Named views (ED-8.1) -----------------------------------------------------
// The named camera views live in View.hpp (shared with PassGraph — the two
// units must not include each other; see View.hpp).

/// Camera data for the mesh pipeline (std140: view + projection). One slice
/// per (view, frame in flight) inside a single persistently mapped buffer.
/// (Formerly Renderer::Impl::CameraUbo.)
struct CameraUbo {
    glm::mat4 view;
    glm::mat4 proj;
};

/// Material params block for the mesh pipeline's set 1 binding 1
/// (std140: vec4 tint, float shininess). Bound as a
/// UNIFORM_BUFFER_DYNAMIC descriptor so the legacy tint-based drawMesh
/// overload can write a fresh slice per draw call. (Formerly
/// Renderer::Impl::MaterialParams.)
struct MaterialParams {
    glm::vec4 tint;
    float shininess;
};

/// Device-local vertex/index buffers of one uploaded mesh, keyed by the
/// public GpuMesh id. (Formerly Renderer::Impl::MeshBuffers.)
struct MeshBuffers {
    VkBuffer vertexBuffer = VK_NULL_HANDLE;
    VmaAllocation vertexAllocation = VK_NULL_HANDLE;
    VkBuffer indexBuffer = VK_NULL_HANDLE;
    VmaAllocation indexAllocation = VK_NULL_HANDLE;
    uint32_t indexCount = 0;
};

/// Device-local RGBA8 sRGB image + view + sampler of one uploaded texture,
/// keyed by the public Texture id. (Formerly
/// Renderer::Impl::TextureResources.)
struct TextureResources {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
};

/// Material snapshot: descriptor set (binding 0: albedo texture, binding 1:
/// params UBO) plus the params buffer, keyed by the public Material id.
/// (Formerly Renderer::Impl::MaterialGpu.)
struct MaterialGpu {
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkBuffer paramsBuffer = VK_NULL_HANDLE;
    VmaAllocation paramsAllocation = VK_NULL_HANDLE;
};

/// MeshNode asset cache entry: path -> uploaded mesh (renderer-owned; freed
/// with all other meshes at shutdown). (Formerly
/// Renderer::Impl::CachedMeshAsset.)
struct CachedMeshAsset {
    uint32_t id = 0;
    uint32_t indexCount = 0;
};

/// Id-keyed GPU resource storage for meshes, textures and materials plus
/// the camera UBO. GpuMesh/Texture/Material stay thin wrappers around the
/// facade's create*/destroy* calls, which delegate here; the registry owns
/// the Vulkan state keyed by the public handle ids.
struct ResourceRegistry {
    // -- Camera UBO ------------------------------------------------------------
    /// One persistently mapped UBO with a slice per (view, frame in flight);
    /// updateCameraUbo() rewrites each view's active slice from that view's
    /// bound camera and flushes it for the GPU.
    void createCameraUbo(const RenderDevice& context);
    void destroyCameraUbo(const RenderDevice& context);
    /// Uploads each view's active camera view/projection (aspect from the
    /// per-view scene-pass target extents, element-aligned with kGameView/
    /// kEditorView) into slice (view * MAX_FRAMES_IN_FLIGHT + frameIndex).
    void updateCameraUbo(const RenderDevice& context,
                         const std::array<VkExtent2D, kViewCount>& extents,
                         uint32_t frameIndex);

    /// Binds the camera whose view/projection feed the GAME view's camera
    /// UBO slices (the facade's setCamera() — ED-8.1: the Game window's view;
    /// with the default single-view pipeline this is also the view the editor
    /// preview renders).
    void setCamera(const CameraNode* camera) { cameraNodes_[kGameView] = camera; }
    /// Binds the EDITOR view's camera (the facade's setEditorCamera()) — the
    /// view the editor preview renders when the pipeline declares an
    /// editor-view scene pass (ED-8.1).
    void setEditorCamera(const CameraNode* camera) { cameraNodes_[kEditorView] = camera; }
    /// The camera bound to `view` (kGameView/kEditorView), or nullptr before
    /// the first bind.
    const CameraNode* boundCamera(uint32_t view) const { return cameraNodes_[view]; }

    // -- Lifecycle ---------------------------------------------------------------
    /// Material descriptor infra: set layout (binding 0: albedo combined
    /// image sampler, binding 1: params UBO), a pool, the params ring buffer
    /// for the legacy tint overload, the 1x1 white fallback texture and the
    /// default material set. Runs before any pipeline is built (the mesh
    /// pipeline layout references the set layout) and survives pipeline
    /// rebuilds.
    void createMaterialRuntime(const RenderDevice& context, UploadPool& uploads);
    void destroyMaterialRuntime(const RenderDevice& context);
    void destroyAllTextures(const RenderDevice& context);
    /// Frees every registered mesh. Must run with the device idle (shutdown
    /// path; GpuMesh::destroy waits first on its own).
    void destroyAllMeshes(const RenderDevice& context);

    // -- Meshes -----------------------------------------------------------------
    uint32_t createMesh(const RenderDevice& context, UploadPool& uploads, const MeshData& data);
    void destroyMesh(const RenderDevice& context, uint32_t meshId);
    /// nullptr when the id is not registered (already destroyed?).
    const MeshBuffers* findMesh(uint32_t meshId) const;

    /// MeshNode asset cache: path -> uploaded mesh.
    const CachedMeshAsset* findCachedMeshAsset(const std::string& key) const;
    void cacheMeshAsset(const std::string& key, const CachedMeshAsset& asset);

    // -- Textures ----------------------------------------------------------------
    /// Uploads RGBA8 pixels as an R8G8B8A8_SRGB device-local image (staging
    /// copy -> one-off fenced submission, same pattern as mesh uploads),
    /// plus a view and a linear wrap sampler. Single mip level (no mip chain
    /// yet).
    uint32_t createTexture(const RenderDevice& context, UploadPool& uploads,
                           uint32_t width, uint32_t height, const uint8_t* rgba);
    /// Decodes an image file via stb_image (forced RGBA) and uploads it.
    uint32_t loadTextureAsset(const RenderDevice& context, UploadPool& uploads,
                              std::string_view path);
    /// Decodes an in-memory image via stb_image (forced RGBA) and uploads it.
    uint32_t loadTextureMemory(const RenderDevice& context, UploadPool& uploads,
                               const uint8_t* data, size_t size);
    void destroyTexture(const RenderDevice& context, uint32_t textureId);

    // -- Materials -----------------------------------------------------------------
    uint32_t createMaterial(const RenderDevice& context, UploadPool& uploads,
                            const MaterialData& data);
    void destroyMaterial(const RenderDevice& context, uint32_t materialId);
    /// nullptr when the id is not registered (already destroyed?).
    const MaterialGpu* findMaterial(uint32_t materialId) const;
    /// Writes one MaterialParams slice into the ring (legacy tint overload)
    /// and returns the slice index for the bind's dynamic offset.
    uint32_t writeTintSlice(const RenderDevice& context, const glm::vec4& tint);
    /// Resolves a material's texture path to a texture id ("" -> white
    /// fallback; unknown paths load once and cache by normalized path;
    /// failures fall back to white and are retried on the next create).
    uint32_t resolveTextureForMaterial(const RenderDevice& context, UploadPool& uploads,
                                       const std::string& texturePath);

    // -- Editor offscreen-view exposure ---------------------------------------------
    /// Fills `out` with the color view/sampler of the named offscreen target
    /// (a target named by one of the active pipeline's passes). False when no
    /// such target exists (e.g. the default single-pass pipeline). The
    /// target state itself lives in the pass graph.
    bool getOffscreenView(const PassGraph& graph, std::string_view targetName,
                          Renderer::OffscreenViewInfo& out) const;

    // -- State -----------------------------------------------------------------------
    // Keyed by the public handle ids; Texture/Material/GpuMesh are thin
    // wrappers around create*/destroy*.

    std::unordered_map<uint32_t, MeshBuffers> meshes;
    uint32_t nextMeshId = 1;

    /// MeshNode asset cache: path -> uploaded mesh (renderer-owned; freed
    /// with all other meshes at shutdown).
    std::unordered_map<std::string, CachedMeshAsset> meshPathCache;

    std::unordered_map<uint32_t, TextureResources> textures;
    uint32_t nextTextureId = 1;
    /// Registry-owned 1x1 opaque white fallback texture (bound when a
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

    VkBuffer cameraUboBuffer = VK_NULL_HANDLE;
    VmaAllocation cameraUboAllocation = VK_NULL_HANDLE;
    void* cameraUboMapped = nullptr;

private:
    /// ED-8.1: per-view bound cameras (kGameView = setCamera,
    /// kEditorView = setEditorCamera) feeding the view-major camera UBO.
    std::array<const CameraNode*, kViewCount> cameraNodes_{};
    std::array<bool, kViewCount> warnedNoCamera_{};
};

} // namespace render
} // namespace vlk

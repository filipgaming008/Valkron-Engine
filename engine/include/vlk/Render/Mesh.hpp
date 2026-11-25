#pragma once

#include "vlk/Core/Defines.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace vlk {

class Renderer;

/// Interleaved static-mesh vertex (32 bytes): position + normal + uv.
struct VLK_API Vertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 uv;
};
static_assert(sizeof(Vertex) == 32, "Vertex must stay interleaved 32 bytes (pos/normal/uv)");

/// CPU-side mesh geometry, uploaded to the GPU via GpuMesh::create().
struct VLK_API MeshData {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
};

/// Handle to a mesh uploaded through the renderer's VMA allocator. Create
/// once, draw on many frames (Renderer::drawMesh); destroy() before the
/// renderer shuts down. Copies share the same GPU resources.
class VLK_API GpuMesh {
public:
    GpuMesh() = default;

    /// Uploads `data` (staging copy -> device-local vertex/index buffers).
    /// The renderer must be initialized. Panics on empty geometry.
    static GpuMesh create(Renderer& renderer, const MeshData& data);

    /// Releases the GPU buffers. Safe to call on default-constructed or
    /// already-destroyed meshes. Waits for the GPU to go idle first, so it is
    /// safe to call while the last frame may still be in flight.
    void destroy();

    bool valid() const { return owner_ != nullptr && id_ != 0; }
    uint32_t indexCount() const { return indexCount_; }

private:
    friend class Renderer;
    uint32_t id_ = 0;         // renderer keeps the real Vk buffers keyed by id
    uint32_t indexCount_ = 0;
    Renderer* owner_ = nullptr;
};

// -- Primitive generators -----------------------------------------------------

/// Axis-aligned box centered on the origin: 24 vertices (4 per face, hard
/// normals), 36 indices, CCW winding seen from outside.
MeshData makeBoxMesh(glm::vec3 halfExtents);

/// UV sphere centered on the origin, poles along +/-Y.
MeshData makeSphereMesh(float radius, int segments = 24, int rings = 16);

/// XZ plane centered on the origin with a +Y normal, spanning
/// [-halfSize.x, +halfSize.x] x [-halfSize.y, +halfSize.y].
MeshData makePlaneMesh(glm::vec2 halfSize);

} // namespace vlk

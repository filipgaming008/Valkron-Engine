#include "vlk/Render/Mesh.hpp"

#include "vlk/Render/Renderer.hpp"

#include <glm/gtc/constants.hpp>

#include <cmath>

namespace vlk {

// -- GpuMesh ------------------------------------------------------------------

GpuMesh GpuMesh::create(Renderer& renderer, const MeshData& data) {
    GpuMesh mesh;
    mesh.owner_ = &renderer;
    mesh.id_ = renderer.createMesh(data);
    mesh.indexCount_ = static_cast<uint32_t>(data.indices.size());
    return mesh;
}

void GpuMesh::destroy() {
    if (owner_ != nullptr && id_ != 0)
        owner_->destroyMesh(id_);
    id_ = 0;
    indexCount_ = 0;
    owner_ = nullptr;
}

// -- Generators ---------------------------------------------------------------

namespace {

/// Appends one quad (4 vertices + 2 triangles) to `out`. `center` is the face
/// center, `u` x `v` == `normal` (keeps the winding CCW seen from outside),
/// and sizeU/sizeV are the half-extents along u/v.
void appendQuad(MeshData& out, const glm::vec3& center, const glm::vec3& normal,
                const glm::vec3& u, const glm::vec3& v, float sizeU, float sizeV) {
    const uint32_t base = static_cast<uint32_t>(out.vertices.size());
    const glm::vec2 uvs[4] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
    const float signsU[4] = {-1.0f, 1.0f, 1.0f, -1.0f};
    const float signsV[4] = {-1.0f, -1.0f, 1.0f, 1.0f};
    for (int corner = 0; corner < 4; ++corner) {
        Vertex& vertex = out.vertices.emplace_back();
        vertex.position = center + u * (signsU[corner] * sizeU) + v * (signsV[corner] * sizeV);
        vertex.normal = normal;
        vertex.uv = uvs[corner];
    }
    const uint32_t indices[6] = {base, base + 1, base + 2, base, base + 2, base + 3};
    out.indices.insert(out.indices.end(), indices, indices + 6);
}

} // namespace

MeshData makeBoxMesh(glm::vec3 halfExtents) {
    MeshData out;
    out.vertices.reserve(24);
    out.indices.reserve(36);

    const glm::vec3 axes[3] = {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};
    for (int axis = 0; axis < 3; ++axis) {
        for (int sign = 0; sign < 2; ++sign) {
            const float s = (sign == 0) ? -1.0f : 1.0f;
            const glm::vec3 normal = axes[axis] * s;
            // Choose the face span so that u x v == normal: +axis faces use
            // the cyclic order (axes[axis+1], axes[axis+2]), -axis faces the
            // swapped one.
            const int uAxis = (s > 0.0f) ? (axis + 1) % 3 : (axis + 2) % 3;
            const int vAxis = (s > 0.0f) ? (axis + 2) % 3 : (axis + 1) % 3;
            appendQuad(out, normal * halfExtents[axis], normal, axes[uAxis], axes[vAxis],
                       halfExtents[uAxis], halfExtents[vAxis]);
        }
    }
    return out;
}

MeshData makeSphereMesh(float radius, int segments, int rings) {
    if (segments < 3)
        segments = 3;
    if (rings < 2)
        rings = 2;

    MeshData out;
    out.vertices.reserve(static_cast<size_t>(rings + 1) * static_cast<size_t>(segments));
    out.indices.reserve(static_cast<size_t>(rings) * static_cast<size_t>(segments) * 6);

    // UV sphere: rings stack theta from the +Y pole (0) to the -Y pole (pi);
    // segments walk phi around the Y axis.
    for (int ring = 0; ring <= rings; ++ring) {
        const float theta = glm::pi<float>() * static_cast<float>(ring) / static_cast<float>(rings);
        const float sinTheta = std::sin(theta);
        const float cosTheta = std::cos(theta);
        for (int segment = 0; segment < segments; ++segment) {
            const float phi = 2.0f * glm::pi<float>() * static_cast<float>(segment)
                                  / static_cast<float>(segments);
            Vertex& vertex = out.vertices.emplace_back();
            vertex.normal = glm::vec3{sinTheta * std::cos(phi), cosTheta, sinTheta * std::sin(phi)};
            vertex.position = vertex.normal * radius;
            vertex.uv = {static_cast<float>(segment) / static_cast<float>(segments),
                         static_cast<float>(ring) / static_cast<float>(rings)};
        }
    }

    const auto index = [segments](int ring, int segment) {
        return static_cast<uint32_t>(ring * segments + (segment % segments));
    };
    for (int ring = 0; ring < rings; ++ring) {
        for (int segment = 0; segment < segments; ++segment) {
            const uint32_t a = index(ring, segment);
            const uint32_t b = index(ring, segment + 1);
            const uint32_t c = index(ring + 1, segment);
            const uint32_t d = index(ring + 1, segment + 1);
            const uint32_t indices[6] = {a, b, d, a, d, c};
            out.indices.insert(out.indices.end(), indices, indices + 6);
        }
    }
    return out;
}

MeshData makePlaneMesh(glm::vec2 halfSize) {
    MeshData out;
    out.vertices.reserve(4);
    out.indices.reserve(6);

    const glm::vec3 normal{0.0f, 1.0f, 0.0f};
    const glm::vec3 positions[4] = {
        {-halfSize.x, 0.0f,  halfSize.y},
        { halfSize.x, 0.0f,  halfSize.y},
        { halfSize.x, 0.0f, -halfSize.y},
        {-halfSize.x, 0.0f, -halfSize.y},
    };
    const glm::vec2 uvs[4] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
    for (int corner = 0; corner < 4; ++corner)
        out.vertices.push_back({positions[corner], normal, uvs[corner]});

    const uint32_t indices[6] = {0, 1, 2, 0, 2, 3};
    out.indices.insert(out.indices.end(), indices, indices + 6);
    return out;
}

} // namespace vlk

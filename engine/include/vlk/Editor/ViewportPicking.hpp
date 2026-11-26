#pragma once

#include "vlk/Core/Defines.hpp"

#include <glm/glm.hpp>

namespace vlk {

/// World-space ray used by the editor's viewport picking (ED-1). `direction`
/// is unit length, so ray parameters from the intersection helpers are
/// world-space distances.
struct VLK_API PickRay {
    glm::vec3 origin{0.0f};
    glm::vec3 direction{0.0f, 0.0f, -1.0f};
};

/// Builds the world-space ray through `ndc` for the camera described by
/// `view` (CameraNode::view()) and `projection` (CameraNode::projection —
/// Vulkan convention: NDC y flipped top-down, depth mapped to [0, 1]).
///
/// `ndc` follows the same convention as the render that produced the image
/// the user clicked in: x in [-1, 1] left -> right, y in [-1, 1] TOP -> BOTTOM
/// (-1 = top row, matching Vulkan's framebuffer orientation; the editor
/// converts preview-image pixels to this directly through the letterbox
/// rect). The origin lands on the projection's near plane and the direction
/// points through the far plane.
PickRay viewportRayFromNdc(const glm::vec2& ndc, const glm::mat4& view,
                           const glm::mat4& projection);

/// Möller–Trumbore ray/triangle intersection, two-sided (no backface culling
/// — picking must hit any winding). On a hit returns true and writes
/// `outDistance` = the ray parameter t of the triangle entry point (a
/// distance in the ray's own space; normalized directions make it a
/// world-space distance).
bool viewportRayTriangleHit(const PickRay& ray, const glm::vec3& a,
                            const glm::vec3& b, const glm::vec3& c,
                            float& outDistance);

} // namespace vlk

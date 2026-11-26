#include "vlk/Editor/ViewportPicking.hpp"

#include <cmath>

namespace vlk {

PickRay viewportRayFromNdc(const glm::vec2& ndc, const glm::mat4& view,
                           const glm::mat4& projection) {
    PickRay ray;

    // Unproject both depth extremes of the clip volume (the engine's
    // projections map depth 0 = near plane, 1 = far plane —
    // GLM_FORCE_DEPTH_ZERO_TO_ONE) and join them: works for perspective and
    // orthographic projections alike.
    const glm::mat4 inverse = glm::inverse(projection * view);
    const glm::vec4 nearClip = inverse * glm::vec4(ndc.x, ndc.y, 0.0f, 1.0f);
    const glm::vec4 farClip = inverse * glm::vec4(ndc.x, ndc.y, 1.0f, 1.0f);
    if (!std::isfinite(nearClip.w) || !std::isfinite(farClip.w) ||
        nearClip.w <= 0.0f || farClip.w <= 0.0f)
        return ray; // degenerate view-projection — keep the default ray

    const glm::vec3 nearPos = glm::vec3(nearClip) / nearClip.w;
    const glm::vec3 farPos = glm::vec3(farClip) / farClip.w;
    const glm::vec3 direction = farPos - nearPos;
    const float length = glm::length(direction);
    if (!std::isfinite(length) || length < 1e-8f)
        return ray;

    ray.origin = nearPos;
    ray.direction = direction / length;
    return ray;
}

bool viewportRayTriangleHit(const PickRay& ray, const glm::vec3& a,
                            const glm::vec3& b, const glm::vec3& c,
                            float& outDistance) {
    outDistance = 0.0f;

    const glm::vec3 edge1 = b - a;
    const glm::vec3 edge2 = c - a;
    const glm::vec3 pvec = glm::cross(ray.direction, edge2);
    const float det = glm::dot(edge1, pvec);
    // |det| ~ 0: the ray is parallel to the triangle's plane. Two-sided
    // picking keeps both windings, so no sign culling here.
    if (std::abs(det) < 1e-9f)
        return false;
    const float inverseDet = 1.0f / det;

    const glm::vec3 tvec = ray.origin - a;
    const float u = glm::dot(tvec, pvec) * inverseDet;
    if (u < 0.0f || u > 1.0f)
        return false;

    const glm::vec3 qvec = glm::cross(tvec, edge1);
    const float v = glm::dot(ray.direction, qvec) * inverseDet;
    if (v < 0.0f || u + v > 1.0f)
        return false;

    const float t = glm::dot(edge2, qvec) * inverseDet;
    if (t <= 1e-6f)
        return false; // behind the ray origin (or on it)

    outDistance = t;
    return true;
}

} // namespace vlk

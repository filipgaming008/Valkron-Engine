// ED-1 viewport picking math (headless): ray construction from NDC through
// the REAL CameraNode view/projection matrices, and Möller–Trumbore ray/
// triangle intersection. No Vulkan/ImGui involvement.

#include "vlk/Editor/ViewportPicking.hpp"
#include "vlk/Render/Camera.hpp"

#include <gtest/gtest.h>

#include <glm/gtc/epsilon.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <limits>

namespace {

constexpr float kEpsilon = 1e-4f;

vlk::PickRay rayAt(const vlk::CameraNode& camera, float ndcX, float ndcY) {
    return vlk::viewportRayFromNdc(glm::vec2(ndcX, ndcY), camera.view(),
                                   camera.projection(1.0f));
}

} // namespace

// ---------------------------------------------------------------------------
// viewportRayFromNdc
// ---------------------------------------------------------------------------

TEST(Ed1ViewportPicking, CenterRayFollowsCameraForward) {
    vlk::CameraNode camera;
    camera.setPosition({0.0f, 0.0f, 5.0f}); // identity rotation: looks down -Z

    const vlk::PickRay ray = rayAt(camera, 0.0f, 0.0f);
    EXPECT_TRUE(glm::all(glm::epsilonEqual(
        ray.direction, glm::vec3(0.0f, 0.0f, -1.0f), kEpsilon)));
    EXPECT_NEAR(ray.origin.z, 5.0f - camera.nearPlane, kEpsilon);
    EXPECT_NEAR(ray.origin.x, 0.0f, kEpsilon);
    EXPECT_NEAR(ray.origin.y, 0.0f, kEpsilon);
}

// Vulkan NDC y = -1 is the TOP framebuffer row (the engine flips the
// projection's Y). A ray through the top of the image must point world-up.
TEST(Ed1ViewportPicking, VulkanNdcTopPointsWorldUp) {
    vlk::CameraNode camera;
    camera.setPosition({0.0f, 0.0f, 5.0f});
    camera.fovDegrees = 90.0f; // top edge of the frustum = 45 degrees up

    const vlk::PickRay ray = rayAt(camera, 0.0f, -1.0f);
    EXPECT_GT(ray.direction.y, 0.7f);
    EXPECT_LT(ray.direction.z, -0.7f);
    EXPECT_NEAR(ray.origin.y, camera.nearPlane * std::tan(glm::radians(45.0f)), 1e-3f);
}

TEST(Ed1ViewportPicking, VulkanNdcBottomPointsWorldDown) {
    vlk::CameraNode camera;
    camera.setPosition({0.0f, 0.0f, 5.0f});
    camera.fovDegrees = 90.0f;

    const vlk::PickRay ray = rayAt(camera, 0.0f, 1.0f);
    EXPECT_LT(ray.direction.y, -0.7f);
    EXPECT_LT(ray.direction.z, -0.7f);
}

// A world point projected with the camera's proj*view lands at some NDC; the
// ray through exactly that NDC must pass back through the point. This pins
// the whole convention (including the Vulkan Y flip and 0..1 depth).
TEST(Ed1ViewportPicking, RayRoundTripsThroughProjectedPoint) {
    vlk::CameraNode camera;
    camera.setPosition({0.0f, 0.0f, 5.0f});
    camera.fovDegrees = 60.0f;

    const glm::vec3 point{0.5f, 0.25f, 0.0f};
    const glm::vec4 clip = camera.projection(1.0f) * camera.view() * glm::vec4(point, 1.0f);
    const glm::vec2 ndc{clip.x / clip.w, clip.y / clip.w};

    const vlk::PickRay ray = rayAt(camera, ndc.x, ndc.y);

    // The ray must intersect a triangle around the point (in the z=0 plane)
    // at the point itself.
    const glm::vec3 a{-1.0f, -1.0f, 0.0f};
    const glm::vec3 b{1.0f, -1.0f, 0.0f};
    const glm::vec3 c{1.0f, 1.0f, 0.0f};
    float distance = 0.0f;
    ASSERT_TRUE(vlk::viewportRayTriangleHit(ray, a, b, c, distance));
    const glm::vec3 hit = ray.origin + ray.direction * distance;
    EXPECT_TRUE(glm::all(glm::epsilonEqual(hit, point, 1e-3f)));
    // The ray origin sits on the near plane: distance to the point is the
    // eye->point range minus the near-plane cut (within the skew of an
    // off-axis ray).
    EXPECT_NEAR(distance, glm::length(point - camera.worldPosition()) - camera.nearPlane,
                0.02f);
}

// The same round trip through a rotated camera (the sandbox's pose: looking
// down at the scene origin from (3, 3, 6)).
TEST(Ed1ViewportPicking, RayRoundTripsThroughRotatedCamera) {
    vlk::CameraNode camera;
    camera.setPosition({3.0f, 3.0f, 6.0f});
    const glm::vec3 target{0.0f, 0.0f, 0.0f};
    const glm::vec3 forward = glm::normalize(target - glm::vec3(3.0f, 3.0f, 6.0f));
    // The camera looks down its -Z axis: basis columns = right, up, -forward.
    const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f)));
    const glm::vec3 up = glm::cross(right, forward);
    camera.setRotation(glm::quat_cast(glm::mat3(right, up, -forward)));

    const glm::vec3 point{0.2f, 0.4f, 0.1f};
    const glm::vec4 clip = camera.projection(1.7777f) * camera.view() * glm::vec4(point, 1.0f);
    const glm::vec2 ndc{clip.x / clip.w, clip.y / clip.w};

    const vlk::PickRay ray = vlk::viewportRayFromNdc(ndc, camera.view(),
                                                     camera.projection(1.7777f));
    // A camera-facing triangle through the point (in the plane perpendicular
    // to the view direction), large enough to contain it.
    const glm::vec3 axisR = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f)));
    const glm::vec3 axisU = glm::cross(axisR, forward);
    const glm::vec3 a = point - 0.3f * axisR - 0.3f * axisU;
    const glm::vec3 b = point + 0.3f * axisR - 0.1f * axisU;
    const glm::vec3 c = point - 0.1f * axisR + 0.3f * axisU;
    float distance = 0.0f;
    ASSERT_TRUE(vlk::viewportRayTriangleHit(ray, a, b, c, distance));
    const glm::vec3 hit = ray.origin + ray.direction * distance;
    EXPECT_TRUE(glm::all(glm::epsilonEqual(hit, point, 1e-3f)));
    EXPECT_FALSE(glm::any(glm::isnan(hit)));
}

// Orthographic cameras: the ray origin tracks the NDC laterally and the
// direction stays the view direction.
TEST(Ed1ViewportPicking, OrthographicRayTracksNdcLaterally) {
    vlk::CameraNode camera;
    camera.perspective = false;
    camera.orthoHalfHeight = 5.0f; // aspect 1: half width 5
    camera.setPosition({0.0f, 0.0f, 10.0f});

    const vlk::PickRay left = rayAt(camera, -1.0f, 0.0f);
    EXPECT_NEAR(left.origin.x, -5.0f, kEpsilon);
    EXPECT_NEAR(left.origin.z, 10.0f - camera.nearPlane, kEpsilon);
    EXPECT_TRUE(glm::all(glm::epsilonEqual(left.direction,
                                           glm::vec3(0.0f, 0.0f, -1.0f), kEpsilon)));

    const vlk::PickRay right = rayAt(camera, 1.0f, 0.0f);
    EXPECT_NEAR(right.origin.x, 5.0f, kEpsilon);
}

// ---------------------------------------------------------------------------
// viewportRayTriangleHit (Möller–Trumbore)
// ---------------------------------------------------------------------------

TEST(Ed1RayTriangle, HitsAtExpectedDistance) {
    const vlk::PickRay ray{{0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, -1.0f}};
    const glm::vec3 a{-1.0f, -1.0f, 0.0f};
    const glm::vec3 b{1.0f, -1.0f, 0.0f};
    const glm::vec3 c{0.0f, 1.0f, 0.0f};

    float distance = 0.0f;
    EXPECT_TRUE(vlk::viewportRayTriangleHit(ray, a, b, c, distance));
    EXPECT_NEAR(distance, 5.0f, kEpsilon);
}

TEST(Ed1RayTriangle, IsTwoSided) {
    const vlk::PickRay ray{{0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, -1.0f}};
    const glm::vec3 a{-1.0f, -1.0f, 0.0f};
    const glm::vec3 b{1.0f, -1.0f, 0.0f};
    const glm::vec3 c{0.0f, 1.0f, 0.0f};

    float distance = 0.0f;
    EXPECT_TRUE(vlk::viewportRayTriangleHit(ray, c, b, a, distance)); // flipped winding
    EXPECT_NEAR(distance, 5.0f, kEpsilon);
}

TEST(Ed1RayTriangle, RejectsParallelMissesAndBehind) {
    const glm::vec3 a{-1.0f, -1.0f, 0.0f};
    const glm::vec3 b{1.0f, -1.0f, 0.0f};
    const glm::vec3 c{0.0f, 1.0f, 0.0f};

    float distance = 0.0f;
    // Parallel to the triangle's plane (inside it).
    const vlk::PickRay coplanar{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}};
    EXPECT_FALSE(vlk::viewportRayTriangleHit(coplanar, a, b, c, distance));
    // Triangle behind the ray origin.
    const vlk::PickRay away{{0.0f, 0.0f, -5.0f}, {0.0f, 0.0f, -1.0f}};
    EXPECT_FALSE(vlk::viewportRayTriangleHit(away, a, b, c, distance));
    // Ray pointing off to the side.
    const vlk::PickRay sideways{{0.0f, 5.0f, 5.0f}, {0.0f, 1.0f, 0.0f}};
    EXPECT_FALSE(vlk::viewportRayTriangleHit(sideways, a, b, c, distance));
    // Degenerate (zero-area) triangle.
    const vlk::PickRay ray{{0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, -1.0f}};
    EXPECT_FALSE(vlk::viewportRayTriangleHit(ray, a, a, a, distance));

    // No NaN leaking out of the rejected cases.
    EXPECT_FALSE(std::isnan(distance));
}

TEST(Ed1RayTriangle, RejectsOutsideBarycentrics) {
    // Ray through the triangle's plane OUTSIDE the triangle (u/v out of range).
    const vlk::PickRay ray{{2.0f, 0.0f, 5.0f}, {0.0f, 0.0f, -1.0f}};
    const glm::vec3 a{-1.0f, -1.0f, 0.0f};
    const glm::vec3 b{1.0f, -1.0f, 0.0f};
    const glm::vec3 c{0.0f, 1.0f, 0.0f};

    float distance = 0.0f;
    EXPECT_FALSE(vlk::viewportRayTriangleHit(ray, a, b, c, distance));
}

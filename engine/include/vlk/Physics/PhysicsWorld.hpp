#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Core/EngineContext.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <memory>

namespace vlk {

/// Handle to a body inside a PhysicsWorld.
using PhysicsBodyId = uint32_t;
inline constexpr PhysicsBodyId kInvalidPhysicsBody = 0xFFFFFFFFu;

/// Description for creating a rigid body. All serializable through scene
/// files (RigidBodyNode uses these fields directly).
struct VLK_API RigidBodyDesc {
    enum class Shape : int { Box = 0, Sphere = 1 };

    Shape shape = Shape::Box;
    /// Box half extents per axis (when shape == Box).
    glm::vec3 halfExtents{0.5f, 0.5f, 0.5f};
    /// Sphere radius (when shape == Sphere).
    float radius = 0.5f;
    /// Mass in kg. Zero or negative makes the body static (immovable).
    float mass = 1.0f;
    /// Kinematic bodies are moved by code, not by forces/gravity.
    bool kinematic = false;
    /// Initial world transform.
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    /// Initial linear velocity (dynamic bodies only).
    glm::vec3 velocity{0.0f};

    /// True when the described body cannot move by simulation.
    bool isStatic() const { return mass <= 0.0f && !kinematic; }

    VLK_SERIALIZABLE_FIELDS(shape, halfExtents, radius, mass, kinematic, position, rotation, velocity)
};

/// Fixed-timestep physics world (Jolt backend). The public API is free of
/// Jolt types; bodies are addressed with PhysicsBodyId handles.
///
/// One world instance per application. step(dt) advances the simulation by
/// exactly one fixed step; create bodies before stepping (usually from
/// node onStart callbacks).
class VLK_API PhysicsWorld {
public:
    PhysicsWorld();
    ~PhysicsWorld();
    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

/// Application-owned instance nodes attach to via get() (null-safe:
/// nodes skip body creation when no world exists, e.g. in unit tests).
/// Resolution order: the frame's EngineContext (Application-run path),
/// then the process instance (headless tests that init their own world).
static PhysicsWorld* get() {
    if (sInstance_ != nullptr)
        return sInstance_;
    return currentContext() != nullptr ? currentContext()->physics : nullptr;
}

    /// Initializes the Jolt backend (types are registered once per process)
    /// and the simulation system.
    bool init(glm::vec3 gravity = {0.0f, -9.81f, 0.0f}, uint32_t maxBodies = 4096);
    void shutdown();
    bool isInitialized() const { return impl_ != nullptr; }

    /// Advances the simulation by one fixed step of `dt` seconds.
    void step(float dt);

    // -- Body management -------------------------------------------------------
    PhysicsBodyId createBody(const RigidBodyDesc& desc);
    void destroyBody(PhysicsBodyId id);
    bool isBodyValid(PhysicsBodyId id) const;

    // -- Per-body access -------------------------------------------------------
    void setLinearVelocity(PhysicsBodyId id, glm::vec3 velocity);
    glm::vec3 linearVelocity(PhysicsBodyId id) const;
    glm::vec3 position(PhysicsBodyId id) const;
    glm::quat rotation(PhysicsBodyId id) const;
    /// Applies a world-space transform directly (kinematic bodies).
    void setKinematicTransform(PhysicsBodyId id, glm::vec3 position, glm::quat rotation);
    /// Teleports a body to `position`/`rotation` (world space), keeping its
    /// velocity (ED-6.2). Works for every motion type — dynamics, kinematics
    /// and statics (activation is a no-op on statics).
    void setBodyPose(PhysicsBodyId id, glm::vec3 position, glm::quat rotation);

    /// Global gravity (world-space acceleration).
    void setGravity(glm::vec3 gravity);

    /// Result of PhysicsWorld::raycast.
    struct VLK_API RayHit {
        PhysicsBodyId bodyId = kInvalidPhysicsBody;
        glm::vec3 position{0.0f};
        glm::vec3 normal{0.0f};
        float fraction = 0.0f; // 0 = at `from`, 1 = at `to`
    };

    /// Casts a ray from `from` towards `to` (world space); returns the first
    /// hit body or nullopt.
    std::optional<RayHit> raycast(glm::vec3 from, glm::vec3 to) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    static inline PhysicsWorld* sInstance_ = nullptr;
};

} // namespace vlk

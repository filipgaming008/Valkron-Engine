#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Node/TransformNode.hpp"
#include "vlk/Physics/PhysicsWorld.hpp"

namespace vlk {

/// A TransformNode backed by a physics body. On start it creates a body in
/// the application's PhysicsWorld (PhysicsWorld::get()); on destroy it
/// removes it. Every physics tick the simulated transform is written back
/// into the node so children and renderers follow the body.
///
/// Scene-file properties (all optional):
///     "shape": 0=box, 1=sphere
///     "halfExtents": [x, y, z]   (box)
///     "radius": r                (sphere)
///     "mass": kg (<= 0 makes the body static)
///     "kinematic": bool
///     "position"/"rotation"/"scale": from TransformNode
///     "velocity": [x, y, z]      (initial linear velocity)
class VLK_API RigidBodyNode : public TransformNode {
public:
    VLK_NODE_TYPE(RigidBodyNode, "RigidBodyNode")

    RigidBodyNode() = default;
    explicit RigidBodyNode(std::string_view name) : TransformNode(name) {}

    RigidBodyDesc body;

    void vlkSerializeProperties(Serializer& s) override {
        // Transform first (position/rotation/scale = initial body transform),
        // then the body properties that don't collide with transform keys.
        TransformNode::vlkSerializeProperties(s);
        s.field("shape", body.shape);
        s.field("halfExtents", body.halfExtents);
        s.field("radius", body.radius);
        s.field("mass", body.mass);
        s.field("kinematic", body.kinematic);
        s.field("velocity", body.velocity);
    }

    /// The Jolt body handle created in onStart (kInvalidPhysicsBody when
    /// static/missing world). Exposed for scripts and tooling.
    PhysicsBodyId bodyId() const { return bodyId_; }

    /// Copies the node's current transform into the body's pose (ED-6.2).
    /// Bodies are created ONCE at scene load from the then-current transform;
    /// edits made while stopped move the node but not the body, so a play
    /// session would otherwise simulate from the stale load-time pose. The
    /// editor calls this on every RigidBodyNode (dynamics AND statics) when a
    /// play session starts. No-op for invalid/missing bodies or world.
    void syncBodyFromNode();

protected:
    void onStart() override;
    void onDestroy() override;
    void onPhysicsUpdate(float fixedDt) override;

private:
    PhysicsBodyId bodyId_ = kInvalidPhysicsBody;
};

} // namespace vlk

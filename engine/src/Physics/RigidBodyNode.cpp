#include "vlk/Physics/RigidBodyNode.hpp"

#include "vlk/Core/Log.hpp"

namespace vlk {

void RigidBodyNode::onStart() {
    PhysicsWorld* world = PhysicsWorld::get();
    if (world == nullptr) {
        VLK_LOG_WARN("RigidBodyNode '{}': no PhysicsWorld initialized; body skipped",
                     name());
        bodyId_ = kInvalidPhysicsBody;
        return;
    }

    // The serialized transform is the body's initial state.
    body.position = local.position;
    body.rotation = local.rotation;
    bodyId_ = world->createBody(body);
    if (bodyId_ == kInvalidPhysicsBody)
        VLK_LOG_WARN("RigidBodyNode '{}': body creation failed", name());
}

void RigidBodyNode::onDestroy() {
    if (bodyId_ != kInvalidPhysicsBody) {
        if (PhysicsWorld* world = PhysicsWorld::get())
            world->destroyBody(bodyId_);
        bodyId_ = kInvalidPhysicsBody;
    }
}

void RigidBodyNode::onPhysicsUpdate(float) {
    if (bodyId_ == kInvalidPhysicsBody)
        return;
    PhysicsWorld* world = PhysicsWorld::get();
    if (world == nullptr || !world->isBodyValid(bodyId_))
        return;

    // Static bodies never move; skip the sync to avoid needless invalidation.
    if (body.isStatic())
        return;

    // TODO(milestone-6+): compose with transformed ancestors. For now nodes
    // are expected to live directly under non-transformed parents.
    local.position = world->position(bodyId_);
    local.rotation = world->rotation(bodyId_);
    invalidateTransform();
}

void RigidBodyNode::syncBodyFromNode() {
    PhysicsWorld* world = PhysicsWorld::get();
    if (bodyId_ == kInvalidPhysicsBody || world == nullptr)
        return;
    if (!world->isBodyValid(bodyId_))
        return;

    // The node transform is the source of truth (pre-play edits never reach
    // the body on their own — the inverse of onPhysicsUpdate's body->node
    // sync). Velocity is untouched: while stopped the simulation never steps,
    // so the body still carries its creation-time velocity.
    world->setBodyPose(bodyId_, local.position, local.rotation);
}

} // namespace vlk

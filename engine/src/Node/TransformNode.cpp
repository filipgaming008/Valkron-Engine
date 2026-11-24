#include "vlk/Node/TransformNode.hpp"

#include "vlk/Serialize/Serialize.hpp"

#include <glm/gtc/quaternion.hpp>

#include <cmath>

namespace vlk {

const glm::mat4& TransformNode::worldMatrix() const {
    if (dirty_) {
        glm::mat4 parentWorld(1.0f);
        for (const Node* ancestor = parent(); ancestor != nullptr;
             ancestor = ancestor->parent()) {
            if (const auto* transformAncestor = dynamic_cast<const TransformNode*>(ancestor)) {
                parentWorld = transformAncestor->worldMatrix();
                break;
            }
        }
        world_ = parentWorld * local.matrix();
        dirty_ = false;
    }
    return world_;
}

void TransformNode::invalidateTransform() {
    dirty_ = true;
    // Recurse through ALL children: plain group nodes must not break the
    // invalidation chain for TransformNode descendants.
    forEachChild(
        [](Node& child) {
            if (auto* transformChild = dynamic_cast<TransformNode*>(&child))
                transformChild->dirty_ = true;
        },
        /*recursive=*/true);
}

glm::vec3 TransformNode::worldPosition() const {
    return glm::vec3(worldMatrix()[3]);
}

glm::vec3 TransformNode::worldScale() const {
    const glm::mat4& m = worldMatrix();
    const float sx = glm::length(glm::vec3(m[0]));
    const float sy = glm::length(glm::vec3(m[1]));
    const float sz = glm::length(glm::vec3(m[2]));
    return {sx, sy, sz};
}

glm::vec3 TransformNode::forward() const {
    return glm::normalize(-glm::vec3(worldMatrix()[2]));
}

glm::vec3 TransformNode::right() const {
    return glm::normalize(glm::vec3(worldMatrix()[0]));
}

glm::vec3 TransformNode::up() const {
    return glm::normalize(glm::vec3(worldMatrix()[1]));
}

void TransformNode::vlkSerializeProperties(Serializer& s) {
    // NOTE: Node::vlkSerialize() has already run (base data + scripts +
    // children) and is calling this for subclass properties only.

    s.field("position", local.position);

    // Rotation as euler angles (degrees) for human-editable scene files.
    // GLM euler convention: x=pitch, y=yaw, z=roll (radians).
    if (s.isSaving()) {
        glm::vec3 eulerDegrees = glm::degrees(glm::eulerAngles(local.rotation));
        s.field("rotation", eulerDegrees);
    } else {
        glm::vec3 eulerDegrees{};
        s.field("rotation", eulerDegrees);
        local.rotation = glm::quat(glm::radians(eulerDegrees));
    }

    s.field("scale", local.scale);

    // Loaded transforms start dirty.
    invalidateTransform();
}

} // namespace vlk

#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Node/Node.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <string>

namespace vlk {

/// Local-space transform (relative to the parent node).
struct VLK_API Transform {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f};

    glm::mat4 matrix() const {
        glm::mat4 m = glm::translate(glm::mat4(1.0f), position);
        m *= glm::mat4_cast(rotation);
        return glm::scale(m, scale);
    }
};

/// A node with a spatial transform. World matrices are cached and
/// recomputed lazily; changing a transform invalidates the subtree below it.
class VLK_API TransformNode : public Node {
public:
    VLK_NODE_TYPE(TransformNode, "TransformNode")

    TransformNode() = default;
    explicit TransformNode(std::string_view name) : Node(name) {}

    Transform local;

    /// World-space matrix (lazily computed, cached).
    const glm::mat4& worldMatrix() const;

    /// Marks this node and its whole subtree's cached world matrices stale.
    void invalidateTransform();

    // -- Local-space editing ---------------------------------------------------
    void setPosition(const glm::vec3& position) {
        local.position = position;
        invalidateTransform();
    }
    void setRotation(const glm::quat& rotation) {
        local.rotation = rotation;
        invalidateTransform();
    }
    void setScale(const glm::vec3& scale) {
        local.scale = scale;
        invalidateTransform();
    }

    // -- World-space accessors (computed from the world matrix) ----------------
    glm::vec3 worldPosition() const;
    glm::vec3 worldScale() const;
    glm::vec3 forward() const;  // -Z in world space (right-handed)
    glm::vec3 right() const;    // +X in world space
    glm::vec3 up() const;       // +Y in world space

    /// Serializes the transform as euler angles in degrees for editability.
    void vlkSerializeProperties(Serializer& s) override;

private:
    mutable glm::mat4 world_ = glm::mat4(1.0f);
    mutable bool dirty_ = true;
};

} // namespace vlk

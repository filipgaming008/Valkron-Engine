#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Node/TransformNode.hpp"

#include <string_view>

namespace vlk {

class Serializer;

/// A scene camera: the view matrix is the inverse of the node's world
/// transform, the projection comes from the fov/ortho settings below. The
/// renderer reads the active camera once per frame (Renderer::setCamera) to
/// fill the scene pass's view/projection UBO.
class VLK_API CameraNode : public TransformNode {
public:
    VLK_NODE_TYPE(CameraNode, "CameraNode")

    CameraNode() = default;
    explicit CameraNode(std::string_view name) : TransformNode(name) {}

    // -- Projection parameters (all serialized) -------------------------------
    float fovDegrees = 60.0f;      // vertical field of view (perspective only)
    float nearPlane = 0.1f;
    float farPlane = 1000.0f;
    bool perspective = true;       // false: orthographic
    float orthoHalfHeight = 5.0f;  // ortho only: half-height, half-width follows aspect

    /// World -> view matrix: inverse of the node's world transform.
    glm::mat4 view() const;

    /// Clip projection for `aspect` = width / height. Depth maps to [0, 1]
    /// (Vulkan clip space; GLM_FORCE_DEPTH_ZERO_TO_ONE is defined engine-wide).
    glm::mat4 projection(float aspect) const;

    void vlkSerializeProperties(Serializer& s) override;
};

} // namespace vlk

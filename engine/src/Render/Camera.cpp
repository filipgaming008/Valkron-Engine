#include "vlk/Render/Camera.hpp"

#include "vlk/Serialize/Serialize.hpp"

#include <glm/gtc/matrix_transform.hpp>

namespace vlk {

glm::mat4 CameraNode::view() const {
    return glm::inverse(worldMatrix());
}

glm::mat4 CameraNode::projection(float aspect) const {
    glm::mat4 result;
    if (perspective)
        result = glm::perspective(glm::radians(fovDegrees), aspect, nearPlane, farPlane);
    else {
        const float halfWidth = orthoHalfHeight * aspect;
        result = glm::ortho(-halfWidth, halfWidth, -orthoHalfHeight, orthoHalfHeight,
                            nearPlane, farPlane);
    }

    // Vulkan framebuffers have their origin at the TOP-LEFT (NDC y=-1 maps to
    // the first row), the opposite of the GL convention GLM's projection
    // assumes. Flip the projection's Y axis so world-up renders at the top of
    // the screen; image row 0 then corresponds to world-up, which the post
    // pass's uv = pos*0.5+0.5 mapping samples without any extra flip.
    result[1][1] *= -1.0f;
    return result;
}

void CameraNode::vlkSerializeProperties(Serializer& s) {
    // Transform first (position/rotation/scale), then the camera parameters.
    TransformNode::vlkSerializeProperties(s);
    s.field("fovDegrees", fovDegrees);
    s.field("nearPlane", nearPlane);
    s.field("farPlane", farPlane);
    s.field("perspective", perspective);
    s.field("orthoHalfHeight", orthoHalfHeight);
}

} // namespace vlk

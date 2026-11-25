#include "vlk/Render/Camera.hpp"

#include "vlk/Serialize/Serialize.hpp"

#include <glm/gtc/matrix_transform.hpp>

namespace vlk {

glm::mat4 CameraNode::view() const {
    return glm::inverse(worldMatrix());
}

glm::mat4 CameraNode::projection(float aspect) const {
    if (perspective)
        return glm::perspective(glm::radians(fovDegrees), aspect, nearPlane, farPlane);

    const float halfWidth = orthoHalfHeight * aspect;
    return glm::ortho(-halfWidth, halfWidth, -orthoHalfHeight, orthoHalfHeight,
                      nearPlane, farPlane);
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

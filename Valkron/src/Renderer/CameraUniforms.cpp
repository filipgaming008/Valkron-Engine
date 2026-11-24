#include "Renderer/CameraUniforms.hpp"

namespace Valkron {

    CameraUniformBuffer::CameraUniformBuffer()
        : m_buffer(sizeof(CameraData), BindingPoint) {}

    void CameraUniformBuffer::update(const Camera& camera, const glm::vec3& position, float aspectRatio) {
        CameraData data;
        data.view = camera.getViewMatrix();
        data.projection = camera.getProjectionMatrix(aspectRatio);
        data.position = position;
        data._pad = 0.0f;
        m_buffer.setData(&data, sizeof(data));
    }

    void CameraUniformBuffer::update(const CameraData& data) {
        m_buffer.setData(&data, sizeof(data));
    }

}

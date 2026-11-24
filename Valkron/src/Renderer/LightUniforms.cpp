#include "Renderer/LightUniforms.hpp"

namespace Valkron {

    LightUniformBuffer::LightUniformBuffer()
        : m_buffer(sizeof(LightData), BindingPoint) {}

    void LightUniformBuffer::update(const LightData& data) {
        m_buffer.setData(&data, sizeof(data));
    }

    void LightUniformBuffer::clear() {
        LightData empty{};
        m_buffer.setData(&empty, sizeof(empty));
    }

}

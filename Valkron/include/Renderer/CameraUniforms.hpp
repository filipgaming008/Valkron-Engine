#pragma once

#include "Core/Core.hpp"
#include "Renderer/UniformBuffer.hpp"
#include "Renderer/Camera.hpp"

#include "glm/glm.hpp"

namespace Valkron {

    struct VALKRON_API CameraData {
        glm::mat4 view;
        glm::mat4 projection;
        glm::vec3 position;
        float _pad;
    };

    static_assert(sizeof(CameraData) == 144, "CameraData must match std140 layout: 2x mat4 + vec3 + pad");

    class VALKRON_API CameraUniformBuffer {
        public:
            static constexpr uint32_t BindingPoint = 0;

            CameraUniformBuffer();
            ~CameraUniformBuffer() = default;

            CameraUniformBuffer(const CameraUniformBuffer&) = delete;
            CameraUniformBuffer& operator=(const CameraUniformBuffer&) = delete;

            void update(const Camera& camera, const glm::vec3& position, float aspectRatio);
            void update(const CameraData& data);

            const UniformBuffer& getBuffer() const { return m_buffer; }

        private:
            UniformBuffer m_buffer;
    };

}

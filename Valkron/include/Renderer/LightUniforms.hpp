#pragma once

#include "Core/Core.hpp"
#include "Renderer/UniformBuffer.hpp"

#include "glm/glm.hpp"

namespace Valkron {

    struct VALKRON_API LightData {
        glm::vec4 direction;
        glm::vec4 color;
        glm::vec4 position;
        int type;
        int enabled;
        float _pad0;
        float _pad1;
    };

    static_assert(sizeof(LightData) == 64, "LightData must match std140 layout: 3x vec4 + 4x int/float");

    class VALKRON_API LightUniformBuffer {
        public:
            static constexpr uint32_t BindingPoint = 1;

            LightUniformBuffer();
            ~LightUniformBuffer() = default;

            LightUniformBuffer(const LightUniformBuffer&) = delete;
            LightUniformBuffer& operator=(const LightUniformBuffer&) = delete;

            void update(const LightData& data);
            void clear();

            const UniformBuffer& getBuffer() const { return m_buffer; }

        private:
            UniformBuffer m_buffer;
    };

}

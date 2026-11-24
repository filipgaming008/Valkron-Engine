#pragma once

#include "Scene/Component.hpp"

#include "glm/glm.hpp"

namespace Valkron {

    enum class LightType : int {
        Directional = 0,
        Point       = 1,
        Spot        = 2
    };

    class VALKRON_API LightComponent : public Component {
        public:
            LightComponent() = default;

            void setType(LightType type) { m_type = type; }
            LightType getType() const { return m_type; }

            void setColor(const glm::vec3& color) { m_color = color; }
            const glm::vec3& getColor() const { return m_color; }

            void setIntensity(float intensity) { m_intensity = intensity; }
            float getIntensity() const { return m_intensity; }

            void setDirection(const glm::vec3& direction) { m_direction = direction; }
            const glm::vec3& getDirection() const { return m_direction; }

            void setRange(float range) { m_range = range; }
            float getRange() const { return m_range; }

            void setEnabled(bool enabled) { m_enabled = enabled; }
            bool isEnabled() const { return m_enabled; }

        private:
            LightType m_type = LightType::Directional;
            glm::vec3 m_color{1.0f, 1.0f, 1.0f};
            float m_intensity = 1.0f;
            glm::vec3 m_direction{-0.5f, -1.0f, -0.3f};
            float m_range = 50.0f;
            bool m_enabled = true;
    };

}

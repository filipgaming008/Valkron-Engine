#pragma once

#include "Scene/ScriptComponent.hpp"
#include "Renderer/Camera.hpp"
#include "Event/Event.hpp"

#include "glm/glm.hpp"

namespace Valkron {

    enum class CameraControllerMode {
        Orbit,
        Fly
    };

    class VALKRON_API CameraControllerComponent : public ScriptComponent {
        public:
            CameraControllerComponent() = default;
            ~CameraControllerComponent() override = default;

            Camera& getCamera() { return m_camera; }
            const Camera& getCamera() const { return m_camera; }

            void setMode(CameraControllerMode mode);
            CameraControllerMode getMode() const { return m_mode; }

            void setMoveSpeed(float speed) { m_moveSpeed = speed; }
            void setLookSensitivity(float sensitivity) { m_lookSensitivity = sensitivity; }
            void setZoomSpeed(float speed) { m_zoomSpeed = speed; }

            float getMoveSpeed() const { return m_moveSpeed; }
            float getLookSensitivity() const { return m_lookSensitivity; }
            float getZoomSpeed() const { return m_zoomSpeed; }

            void setOrbitTarget(const glm::vec3& target);
            void setOrbitDistance(float distance);
            glm::vec3 getOrbitTarget() const { return m_orbitTarget; }
            float getOrbitDistance() const { return m_orbitDistance; }

            void setPosition(const glm::vec3& position);
            glm::vec3 getPosition() const { return m_position; }

            void onAwake() override;
            void onUpdate(float deltaTime) override;
            void onEvent(Event& event) override;

        private:
            void applyOrbit();
            void applyFly();
            void handleOrbitLook();
            void handleOrbitZoom();
            void handleFlyLook();
            void handleFlyMovement(float deltaTime);

            Camera m_camera;
            CameraControllerMode m_mode = CameraControllerMode::Orbit;

            float m_moveSpeed = 3.0f;
            float m_lookSensitivity = 0.1f;
            float m_zoomSpeed = 2.0f;

            glm::vec3 m_position{0.0f, 0.0f, 5.0f};
            float m_yaw = -90.0f;
            float m_pitch = 0.0f;

            glm::vec3 m_orbitTarget{0.0f, 0.0f, 0.0f};
            float m_orbitDistance = 5.0f;
            float m_orbitYaw = 0.0f;
            float m_orbitPitch = 20.0f;
    };

}

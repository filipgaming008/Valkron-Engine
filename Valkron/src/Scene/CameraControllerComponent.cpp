#include "Scene/CameraControllerComponent.hpp"
#include "Input/InputManager.hpp"
#include "Core/Log.hpp"

#include "glm/gtc/matrix_transform.hpp"
#include "GLFW/glfw3.h"

namespace Valkron {

    void CameraControllerComponent::setMode(CameraControllerMode mode) {
        m_mode = mode;
        if (m_mode == CameraControllerMode::Fly) {
            m_camera.setTarget(m_position + glm::vec3(0.0f, 0.0f, -1.0f));
        }
        m_camera.setPosition(m_position);
    }

    void CameraControllerComponent::setOrbitTarget(const glm::vec3& target) {
        m_orbitTarget = target;
        if (m_mode == CameraControllerMode::Orbit) {
            applyOrbit();
        }
    }

    void CameraControllerComponent::setOrbitDistance(float distance) {
        m_orbitDistance = distance;
        if (m_mode == CameraControllerMode::Orbit) {
            applyOrbit();
        }
    }

    void CameraControllerComponent::setPosition(const glm::vec3& position) {
        m_position = position;
        m_camera.setPosition(m_position);
        if (m_mode == CameraControllerMode::Fly) {
            const glm::vec3 forward = glm::vec3(
                cos(glm::radians(m_pitch)) * cos(glm::radians(m_yaw)),
                sin(glm::radians(m_pitch)),
                cos(glm::radians(m_pitch)) * sin(glm::radians(m_yaw))
            );
            m_camera.setTarget(m_position + forward);
        }
    }

    void CameraControllerComponent::onAwake() {
        m_camera.setPerspective(60.0f, 0.1f, 100.0f);
        m_camera.setUp(glm::vec3(0.0f, 1.0f, 0.0f));
        m_camera.setPosition(m_position);
        if (m_mode == CameraControllerMode::Orbit) {
            applyOrbit();
        } else {
            applyFly();
        }
    }

    void CameraControllerComponent::onUpdate(float deltaTime) {
        if (m_mode == CameraControllerMode::Orbit) {
            handleOrbitLook();
            handleOrbitZoom();
            applyOrbit();
        } else {
            handleFlyLook();
            handleFlyMovement(deltaTime);
            applyFly();
        }
    }

    void CameraControllerComponent::onEvent(Event& event) {
        if (event.type == EventType::MouseScroll) {
            const auto& scroll = static_cast<const MouseScrollEvent&>(event);
            if (m_mode == CameraControllerMode::Orbit) {
                m_orbitDistance = glm::max(0.1f, m_orbitDistance - static_cast<float>(scroll.yOffset) * m_zoomSpeed);
                event.handled = true;
            } else {
                m_moveSpeed = glm::max(0.1f, m_moveSpeed + static_cast<float>(scroll.yOffset) * 0.5f);
                event.handled = true;
            }
        }
    }

    void CameraControllerComponent::handleOrbitLook() {
        InputManager& input = InputManager::getInstance();
        if (!input.isMouseButtonPressed(GLFW_MOUSE_BUTTON_LEFT)) {
            return;
        }
        const glm::vec2 delta = input.getMouseDelta();
        m_orbitYaw   -= delta.x * m_lookSensitivity;
        m_orbitPitch += delta.y * m_lookSensitivity;
        m_orbitPitch = glm::clamp(m_orbitPitch, -89.0f, 89.0f);
    }

    void CameraControllerComponent::handleOrbitZoom() {
    }

    void CameraControllerComponent::handleFlyLook() {
        InputManager& input = InputManager::getInstance();
        if (!input.isMouseButtonPressed(GLFW_MOUSE_BUTTON_RIGHT)) {
            return;
        }
        const glm::vec2 delta = input.getMouseDelta();
        m_yaw   -= delta.x * m_lookSensitivity;
        m_pitch += delta.y * m_lookSensitivity;
        m_pitch = glm::clamp(m_pitch, -89.0f, 89.0f);
    }

    void CameraControllerComponent::handleFlyMovement(float deltaTime) {
        InputManager& input = InputManager::getInstance();

        const glm::vec3 forward = glm::normalize(glm::vec3(
            cos(glm::radians(m_pitch)) * cos(glm::radians(m_yaw)),
            sin(glm::radians(m_pitch)),
            cos(glm::radians(m_pitch)) * sin(glm::radians(m_yaw))
        ));
        const glm::vec3 worldUp(0.0f, 1.0f, 0.0f);
        const glm::vec3 right = glm::normalize(glm::cross(forward, worldUp));

        glm::vec3 velocity(0.0f);
        if (input.isKeyPressed(GLFW_KEY_W)) velocity += forward;
        if (input.isKeyPressed(GLFW_KEY_S)) velocity -= forward;
        if (input.isKeyPressed(GLFW_KEY_D)) velocity += right;
        if (input.isKeyPressed(GLFW_KEY_A)) velocity -= right;
        if (input.isKeyPressed(GLFW_KEY_SPACE)) velocity += worldUp;
        if (input.isKeyPressed(GLFW_KEY_LEFT_SHIFT)) velocity -= worldUp;

        if (velocity != glm::vec3(0.0f)) {
            velocity = glm::normalize(velocity) * m_moveSpeed * deltaTime;
            m_position += velocity;
        }
    }

    void CameraControllerComponent::applyOrbit() {
        const float yawRad   = glm::radians(m_orbitYaw);
        const float pitchRad = glm::radians(m_orbitPitch);

        const glm::vec3 offset(
            m_orbitDistance * cos(pitchRad) * sin(yawRad),
            m_orbitDistance * sin(pitchRad),
            m_orbitDistance * cos(pitchRad) * cos(yawRad)
        );

        m_position = m_orbitTarget + offset;
        m_camera.setPosition(m_position);
        m_camera.setTarget(m_orbitTarget);
    }

    void CameraControllerComponent::applyFly() {
        const glm::vec3 forward = glm::vec3(
            cos(glm::radians(m_pitch)) * cos(glm::radians(m_yaw)),
            sin(glm::radians(m_pitch)),
            cos(glm::radians(m_pitch)) * sin(glm::radians(m_yaw))
        );
        m_camera.setPosition(m_position);
        m_camera.setTarget(m_position + forward);
    }

}

#include "SampleEntities.hpp"

#include "Scene/MeshRendererComponent.hpp"
#include "Scene/LightComponent.hpp"
#include "Renderer/GpuMesh.hpp"
#include "Renderer/Material.hpp"

#include "glm/gtc/matrix_transform.hpp"
#include "glm/gtc/type_ptr.hpp"
#include "GLFW/glfw3.h"

namespace Valkron::Sample {

    RenderableEntity::RenderableEntity(const std::string& name)
        : Entity(name) {
        addComponent<TransformComponent>();
    }

    TransformComponent& RenderableEntity::getTransform() {
        auto* transform = getComponent<TransformComponent>();
        VALKRON_CORE_ASSERT(transform != nullptr, "RenderableEntity must own a TransformComponent");
        return *transform;
    }

    void RenderableEntity::onEntityAwake() {
        m_shader = AssetManager::instance().load<Shader>(m_shaderId);
        if (!m_textureId.empty()) {
            m_texture = AssetManager::instance().load<Texture>(m_textureId);
        }
    }

    void RenderableEntity::onEntityRender() {
    }

    void TriangleEntity::onEntityAwake() {
        RenderableEntity::onEntityAwake();

        const float vertices[] = {
            -0.5f, -0.5f, 0.0f,  1.0f, 0.0f, 0.0f,
             0.5f, -0.5f, 0.0f,  0.0f, 1.0f, 0.0f,
             0.0f,  0.5f, 0.0f,  0.0f, 0.0f, 1.0f
        };
        const unsigned int indices[] = {0, 1, 2};

        VertexLayout layout;
        layout.push<float>(3);
        layout.push<float>(3);

        m_vertexArray   = std::make_unique<VertexArray>();
        m_vertexBuffer  = std::make_unique<VertexBuffer>(vertices, sizeof(vertices));
        m_indexBuffer   = std::make_unique<IndexBuffer>(indices, 3);
        m_vertexArray->addBuffer(*m_vertexBuffer, layout);
    }

    void TriangleEntity::onEntityDestroy() {
        m_vertexArray.reset();
        m_vertexBuffer.reset();
        m_indexBuffer.reset();
    }

    void TriangleEntity::drawGeometry() {
        if (!m_vertexArray || !m_vertexBuffer || !m_indexBuffer) {
            return;
        }
        RenderCommand::bindVertexArray(m_vertexArray->getID());
        RenderCommand::drawIndexed(m_indexBuffer->getID(), m_indexBuffer->getCount());
    }

    CameraEntity::CameraEntity(const std::string& name)
        : Entity(name) {
        auto& controller = addComponent<CameraControllerComponent>();
        controller.setMode(CameraControllerMode::Orbit);
        controller.setOrbitTarget(glm::vec3(0.0f, 0.0f, 0.0f));
        controller.setOrbitDistance(5.0f);
        m_controller = &controller;
    }

    Camera& CameraEntity::getCamera() {
        VALKRON_CORE_ASSERT(m_controller != nullptr, "CameraEntity has no controller");
        return m_controller->getCamera();
    }

    const Camera& CameraEntity::getCamera() const {
        VALKRON_CORE_ASSERT(m_controller != nullptr, "CameraEntity has no controller");
        return m_controller->getCamera();
    }

    CameraControllerComponent& CameraEntity::getController() {
        VALKRON_CORE_ASSERT(m_controller != nullptr, "CameraEntity has no controller");
        return *m_controller;
    }

    CameraControllerMode CameraEntity::getMode() const {
        VALKRON_CORE_ASSERT(m_controller != nullptr, "CameraEntity has no controller");
        return m_controller->getMode();
    }

    void CameraEntity::setMode(CameraControllerMode mode) {
        VALKRON_CORE_ASSERT(m_controller != nullptr, "CameraEntity has no controller");
        m_controller->setMode(mode);
    }

    PlayerEntity::PlayerEntity(const std::string& name)
        : Entity(name) {
        addComponent<TransformComponent>();
    }

    TransformComponent& PlayerEntity::getTransform() {
        auto* transform = getComponent<TransformComponent>();
        VALKRON_CORE_ASSERT(transform != nullptr, "PlayerEntity must own a TransformComponent");
        return *transform;
    }

    void PlayerEntity::onEntityAwake() {
        LOG_INFO("PlayerEntity '" + getName() + "' awake at origin");
    }

    void PlayerEntity::onEntityUpdate(float deltaTime) {
        TransformComponent& transform = getTransform();
        const glm::vec3 current = transform.getPosition();
        const glm::vec3 target(m_targetX, current.y, current.z);
        const glm::vec3 next = glm::mix(current, target, std::min(1.0f, deltaTime * m_moveSpeed * 5.0f));
        transform.setPosition(next);
    }

    void PlayerEntity::onEntityEvent(Event& event) {
        if (event.type != EventType::Key) {
            return;
        }
        const auto& keyEvent = static_cast<const KeyEvent&>(event);
        if (keyEvent.action != 0) {
            if (keyEvent.key == GLFW_KEY_LEFT) {
                m_targetX -= 0.25f;
                LOG_DEBUG("PlayerEntity '" + getName() + "' target X = " + std::to_string(m_targetX));
                event.handled = true;
            } else if (keyEvent.key == GLFW_KEY_RIGHT) {
                m_targetX += 0.25f;
                LOG_DEBUG("PlayerEntity '" + getName() + "' target X = " + std::to_string(m_targetX));
                event.handled = true;
            }
        }
    }

    CubeEntity::CubeEntity(const std::string& name)
        : Entity(name) {
        addComponent<TransformComponent>();
        addComponent<MeshRendererComponent>();
    }

    void CubeEntity::onEntityAwake() {
        auto meshAsset = AssetManager::instance().load<Mesh>("meshes/cube.obj");
        if (!meshAsset || !meshAsset.valid()) {
            LOG_ERROR("CubeEntity: failed to load cube mesh");
            return;
        }

        m_gpuMesh = std::make_shared<GpuMesh>();
        m_gpuMesh->upload(*meshAsset);

        m_material = AssetManager::instance().load<Material>("materials/lit.mat");
        if (!m_material || !m_material.valid()) {
            LOG_ERROR("CubeEntity: failed to load lit material");
            return;
        }

        auto* renderer = getComponent<MeshRendererComponent>();
        renderer->setGpuMesh(m_gpuMesh);
        renderer->setMaterial(m_material);

        auto* transform = getComponent<TransformComponent>();
        if (transform) {
            transform->setScale(1.5f);
        }
    }

    void CubeEntity::onEntityUpdate(float deltaTime) {
        auto* transform = getComponent<TransformComponent>();
        if (transform) {
            transform->rotate(glm::vec3(0.0f, m_rotationSpeed * deltaTime, 0.0f));
        }
    }

    DirectionalLightEntity::DirectionalLightEntity(const std::string& name)
        : Entity(name) {
        addComponent<TransformComponent>();
        addComponent<LightComponent>();
    }

    void DirectionalLightEntity::onEntityAwake() {
        auto* light = getComponent<LightComponent>();
        if (light) {
            light->setType(LightType::Directional);
            light->setColor(glm::vec3(1.0f, 0.95f, 0.9f));
            light->setIntensity(1.2f);
            light->setDirection(glm::vec3(-0.4f, -0.8f, -0.3f));
            light->setEnabled(true);
        }

        auto* transform = getComponent<TransformComponent>();
        if (transform) {
            transform->setPosition(glm::vec3(5.0f, 8.0f, 3.0f));
        }
    }

}

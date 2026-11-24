#include "Scene/SceneManager.hpp"
#include "Scene/CameraControllerComponent.hpp"
#include "Scene/LightComponent.hpp"
#include "Scene/TransformComponent.hpp"
#include "Renderer/Renderer.hpp"
#include "Renderer/LightUniforms.hpp"

#include "Core/Log.hpp"

namespace Valkron {

    SceneManager::~SceneManager() {
        unload();
    }

    Scene& SceneManager::loadEmpty(const std::string& name) {
        auto scene = std::make_unique<Scene>(name);
        Scene& ref = *scene;
        setActive(std::move(scene));
        return ref;
    }

    void SceneManager::setActive(std::unique_ptr<Scene> scene) {
        unload();
        m_active = std::move(scene);
        if (m_active) {
            m_active->onLoad();
        }
    }

    bool SceneManager::loadFromManifest(const std::string& manifestPath, const EntityRegistry& registry) {
        auto scene = std::make_unique<Scene>();
        if (!scene->loadFromManifest(manifestPath, registry)) {
            return false;
        }
        setActive(std::move(scene));
        LOG_INFO("SceneManager: loaded scene '" + m_active->getName() + "' (" + std::to_string(m_active->getEntityCount()) + " entities)");
        return true;
    }

    void SceneManager::unload() {
        if (m_active) {
            m_active->unloadAll();
            m_active.reset();
        }
    }

    void SceneManager::update(float deltaTime) {
        if (m_active) {
            m_active->update(deltaTime);
        }
    }

    void SceneManager::fixedUpdate(float deltaTime) {
        if (m_active) {
            m_active->fixedUpdate(deltaTime);
        }
    }

    void SceneManager::lateUpdate(float deltaTime) {
        if (m_active) {
            m_active->lateUpdate(deltaTime);
        }
    }

    void SceneManager::render() {
        if (m_active) {
            m_active->render();
        }
    }

    void SceneManager::onEvent(Event& event) {
        if (m_active) {
            m_active->onEvent(event);
        }
    }

    void SceneManager::updateActiveCamera() {
        if (!m_active) {
            Renderer::clearActiveCamera();
            return;
        }

        Entity* camEntity = m_active->findEntityWithComponent<CameraControllerComponent>();
        if (!camEntity) {
            Renderer::clearActiveCamera();
            return;
        }

        auto* ctrl = camEntity->getComponent<CameraControllerComponent>();
        if (ctrl) {
            Renderer::setActiveCamera(ctrl->getCamera(), ctrl->getPosition());
        }
    }

    void SceneManager::updateActiveLights() {
        if (!m_active) {
            Renderer::clearActiveLight();
            return;
        }

        Entity* lightEntity = m_active->findEntityWithComponent<LightComponent>();
        if (!lightEntity) {
            Renderer::clearActiveLight();
            return;
        }

        auto* light = lightEntity->getComponent<LightComponent>();
        if (!light || !light->isEnabled()) {
            Renderer::clearActiveLight();
            return;
        }

        LightData data{};
        data.direction = glm::vec4(light->getDirection(), 0.0f);
        data.color = glm::vec4(light->getColor(), light->getIntensity());

        glm::vec3 lightPos{0.0f, 0.0f, 0.0f};
        auto* transform = lightEntity->getComponent<TransformComponent>();
        if (transform) {
            lightPos = transform->getPosition();
        }
        data.position = glm::vec4(lightPos, 1.0f);

        data.type = static_cast<int>(light->getType());
        data.enabled = 1;
        data._pad0 = 0.0f;
        data._pad1 = 0.0f;

        Renderer::setActiveLight(data);
    }

}
#pragma once

#include "Core/Core.hpp"
#include "Scene/Scene.hpp"
#include "Scene/EntityRegistry.hpp"
#include "Event/Event.hpp"

#include <memory>
#include <string>

namespace Valkron {

    class VALKRON_API SceneManager {
        public:
            SceneManager() = default;
            ~SceneManager();

            SceneManager(const SceneManager&) = delete;
            SceneManager& operator=(const SceneManager&) = delete;

            Scene& loadEmpty(const std::string& name);
            void setActive(std::unique_ptr<Scene> scene);
            bool loadFromManifest(const std::string& manifestPath, const EntityRegistry& registry);
            void unload();

            void update(float deltaTime);
            void fixedUpdate(float deltaTime);
            void lateUpdate(float deltaTime);
            void render();
            void onEvent(Event& event);

            void updateActiveCamera();
            void updateActiveLights();

            Scene* getActiveScene() const { return m_active.get(); }

            EntityRegistry& getRegistry() { return m_registry; }
            const EntityRegistry& getRegistry() const { return m_registry; }

        private:
            std::unique_ptr<Scene> m_active;
            EntityRegistry m_registry;
    };

}

#pragma once

#include "Core/Core.hpp"
#include "Event/Event.hpp"
#include "Scene/Entity.hpp"
#include "Scene/EntityRegistry.hpp"

#include <memory>
#include <string>
#include <vector>

namespace Valkron {

    class EntityRegistry;

    class VALKRON_API Scene {
        public:
            Scene() = default;
            explicit Scene(std::string name);
            ~Scene();

            Scene(const Scene&) = delete;
            Scene& operator=(const Scene&) = delete;

            Entity& createEntity(const std::string& name = "Entity");

            template<typename T, typename... Args>
            T& createEntity(Args&&... args) {
                static_assert(std::is_base_of_v<Entity, T>,
                              "T must derive from Valkron::Entity");
                auto entity = std::make_unique<T>(std::forward<Args>(args)...);
                T* raw = entity.get();
                raw->m_scene = this;
                m_entities.push_back(std::move(entity));
                return *raw;
            }

            bool destroyEntity(Entity& entity);

            void unloadAll();
            void clear();
            void onLoad();

            void update(float deltaTime);
            void fixedUpdate(float deltaTime);
            void lateUpdate(float deltaTime);
            void render();
            void onEvent(Event& event);

            bool loadFromManifest(const std::string& manifestPath, const EntityRegistry& registry);

            Entity* findEntityByName(const std::string& name);

            template<typename T>
            Entity* findEntityWithComponent() {
                for (auto& entity : m_entities) {
                    if (entity && entity->hasComponent<T>()) {
                        return entity.get();
                    }
                }
                return nullptr;
            }

            const std::string& getName() const { return m_name; }
            void setName(const std::string& name) { m_name = name; }

            std::size_t getEntityCount() const { return m_entities.size(); }

        private:
            bool loadFromManifestText(const std::string& manifestPath, const EntityRegistry& registry);
            bool loadFromManifestJSON(const std::string& manifestPath, const EntityRegistry& registry);

            std::string m_name;
            std::vector<std::unique_ptr<Entity>> m_entities;
    };

}

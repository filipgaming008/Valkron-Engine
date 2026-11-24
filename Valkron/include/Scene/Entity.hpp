#pragma once

#include "Core/Core.hpp"
#include "Event/Event.hpp"
#include "Scene/Component.hpp"

#include <memory>
#include <string>
#include <vector>

namespace Valkron {

    class Scene;

    class VALKRON_API Entity {
        public:
            explicit Entity(std::string name = "Entity");
            virtual ~Entity();

            template<typename T, typename... Args>
            T& addComponent(Args&&... args) {
                static_assert(std::is_base_of_v<Component, T>,
                              "T must derive from Valkron::Component");
                auto component = std::make_unique<T>(std::forward<Args>(args)...);
                T* rawComponent = component.get();
                rawComponent->m_owner = this;
                rawComponent->onAttach(*this);
                m_components.push_back(std::move(component));
                return *rawComponent;
            }

            template<typename T>
            T* getComponent() {
                for (auto& component : m_components) {
                    if (auto* casted = dynamic_cast<T*>(component.get())) {
                        return casted;
                    }
                }
                return nullptr;
            }

            template<typename T>
            const T* getComponent() const {
                for (const auto& component : m_components) {
                    if (const auto* casted = dynamic_cast<const T*>(component.get())) {
                        return casted;
                    }
                }
                return nullptr;
            }

            template<typename T>
            bool hasComponent() const {
                return getComponent<T>() != nullptr;
            }

            template<typename T>
            bool removeComponent() {
                for (auto it = m_components.begin(); it != m_components.end(); ++it) {
                    if (dynamic_cast<T*>(it->get()) != nullptr) {
                        if (*it) {
                            (*it)->onDisable();
                            (*it)->onDestroy();
                            (*it)->onDetach(*this);
                        }
                        m_components.erase(it);
                        return true;
                    }
                }
                return false;
            }

            void awake();
            void start();
            void update(float deltaTime);
            void fixedUpdate(float deltaTime);
            void lateUpdate(float deltaTime);
            void render();
            void onEvent(Event& event);

            const std::string& getName() const { return m_name; }
            void setName(const std::string& name) { m_name = name; }

            bool isActive() const { return m_active; }
            bool isHierarchyActive() const;
            void setActive(bool active);

            Scene* getScene() const { return m_scene; }

            void setParent(Entity* parent);
            Entity* getParent() const { return m_parent; }

            const std::vector<Entity*>& getChildren() const { return m_children; }
            bool isChildOf(const Entity* parent) const;
            bool hasChildren() const { return !m_children.empty(); }

        protected:
            virtual void onEntityAwake() {}
            virtual void onEntityStart() {}
            virtual void onEntityUpdate(float) {}
            virtual void onEntityFixedUpdate(float) {}
            virtual void onEntityLateUpdate(float) {}
            virtual void onEntityRender() {}
            virtual void onEntityEvent(Event&) {}
            virtual void onEntityEnabled(bool) {}
            virtual void onEntityDestroy() {}

            std::vector<std::unique_ptr<Component>>& components() { return m_components; }
            const std::vector<std::unique_ptr<Component>>& components() const { return m_components; }

        private:
            friend class Scene;

            std::string m_name;
            Scene* m_scene = nullptr;
            Entity* m_parent = nullptr;
            std::vector<Entity*> m_children;
            bool m_active = true;
            bool m_awoken = false;
            bool m_started = false;
            std::vector<std::unique_ptr<Component>> m_components;
    };

}

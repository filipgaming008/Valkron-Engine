#include "Scene/Entity.hpp"
#include "Scene/Component.hpp"

#include <algorithm>

namespace Valkron {

    Entity::Entity(std::string name)
        : m_name(std::move(name)) {}

    Entity::~Entity() {
        for (auto& component : m_components) {
            if (component && m_active) {
                component->onDisable();
            }
        }
        for (auto& component : m_components) {
            if (component) {
                component->onDestroy();
            }
        }
        for (auto& component : m_components) {
            if (component) {
                component->onDetach(*this);
            }
        }

        onEntityDestroy();

        if (m_parent) {
            auto& siblings = m_parent->m_children;
            siblings.erase(std::remove(siblings.begin(), siblings.end(), this), siblings.end());
            m_parent = nullptr;
        }

        for (auto* child : m_children) {
            if (child) {
                child->m_parent = nullptr;
            }
        }
        m_children.clear();

        m_components.clear();
    }

    void Entity::awake() {
        if (m_awoken) {
            return;
        }
        m_awoken = true;

        onEntityAwake();

        for (auto& component : m_components) {
            if (component) {
                component->onAwake();
                if (m_active) {
                    component->onEnable();
                }
            }
        }
    }

    void Entity::start() {
        if (m_started) {
            return;
        }
        m_started = true;

        for (auto& component : m_components) {
            if (component) {
                component->onStart();
            }
        }

        onEntityStart();
    }

    void Entity::setActive(bool active) {
        if (m_active == active) {
            return;
        }
        m_active = active;

        for (auto& component : m_components) {
            if (!component) {
                continue;
            }
            if (m_active) {
                component->onEnable();
            } else {
                component->onDisable();
            }
        }

        onEntityEnabled(m_active);
    }

    bool Entity::isHierarchyActive() const {
        const Entity* current = m_parent;
        while (current) {
            if (!current->m_active) {
                return false;
            }
            current = current->m_parent;
        }
        return true;
    }

    void Entity::update(float deltaTime) {
        if (!m_active || !isHierarchyActive()) {
            return;
        }

        if (!m_awoken) {
            awake();
        }
        if (!m_started) {
            start();
        }

        for (auto& component : m_components) {
            if (component) {
                component->onUpdate(deltaTime);
            }
        }

        onEntityUpdate(deltaTime);
    }

    void Entity::fixedUpdate(float deltaTime) {
        if (!m_active || !isHierarchyActive()) {
            return;
        }
        for (auto& component : m_components) {
            if (component) {
                component->onFixedUpdate(deltaTime);
            }
        }
        onEntityFixedUpdate(deltaTime);
    }

    void Entity::lateUpdate(float deltaTime) {
        if (!m_active || !isHierarchyActive()) {
            return;
        }
        for (auto& component : m_components) {
            if (component) {
                component->onLateUpdate(deltaTime);
            }
        }
        onEntityLateUpdate(deltaTime);
    }

    void Entity::render() {
        if (!m_active || !isHierarchyActive()) {
            return;
        }

        for (auto& component : m_components) {
            if (component) {
                component->onRender();
            }
        }

        onEntityRender();
    }

    void Entity::onEvent(Event& event) {
        for (auto& component : m_components) {
            if (component) {
                component->onEvent(event);
                if (event.handled) {
                    return;
                }
            }
        }
        onEntityEvent(event);
    }

    void Entity::setParent(Entity* parent) {
        if (m_parent == parent) {
            return;
        }

        if (parent == this) {
            return;
        }

        if (parent && parent->isChildOf(this)) {
            return;
        }

        if (m_parent) {
            auto& siblings = m_parent->m_children;
            siblings.erase(std::remove(siblings.begin(), siblings.end(), this), siblings.end());
        }

        m_parent = parent;

        if (m_parent) {
            m_parent->m_children.push_back(this);
        }
    }

    bool Entity::isChildOf(const Entity* parent) const {
        const Entity* current = m_parent;
        while (current) {
            if (current == parent) {
                return true;
            }
            current = current->m_parent;
        }
        return false;
    }

}

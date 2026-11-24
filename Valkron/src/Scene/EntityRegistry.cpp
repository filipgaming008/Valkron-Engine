#include "Scene/EntityRegistry.hpp"
#include "Scene/Entity.hpp"

namespace Valkron {

    void EntityRegistry::registerFactory(const std::string& typeName, Factory factory) {
        m_factories[typeName] = std::move(factory);
    }

    std::unique_ptr<Entity> EntityRegistry::create(const std::string& typeName, const std::string& name) const {
        auto it = m_factories.find(typeName);
        if (it == m_factories.end() || !it->second) {
            return nullptr;
        }
        return it->second(name);
    }

    bool EntityRegistry::knows(const std::string& typeName) const {
        return m_factories.find(typeName) != m_factories.end();
    }

    void EntityRegistry::clear() {
        m_factories.clear();
    }

}
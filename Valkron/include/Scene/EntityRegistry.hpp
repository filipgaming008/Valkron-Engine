#pragma once

#include "Core/Core.hpp"

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

namespace Valkron {

    class Entity;

    class VALKRON_API EntityRegistry {
        public:
            using Factory = std::function<std::unique_ptr<Entity>(const std::string& name)>;

            template<typename T>
            void registerType(const std::string& typeName) {
                static_assert(std::is_base_of_v<Entity, T>,
                              "T must derive from Valkron::Entity");
                m_factories[typeName] = [](const std::string& name) -> std::unique_ptr<Entity> {
                    return std::make_unique<T>(name);
                };
            }

            void registerFactory(const std::string& typeName, Factory factory);

            std::unique_ptr<Entity> create(const std::string& typeName, const std::string& name) const;

            bool knows(const std::string& typeName) const;
            void clear();

        private:
            std::unordered_map<std::string, Factory> m_factories;
    };

}

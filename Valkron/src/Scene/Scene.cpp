#include "Scene/Scene.hpp"
#include "Scene/EntityRegistry.hpp"
#include "Scene/TransformComponent.hpp"

#include "Core/FileSystem.hpp"
#include "Core/Log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace Valkron {

    namespace {

        std::string toLowerExt(const std::filesystem::path& p) {
            std::string ext = p.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return ext;
        }

    }

    Scene::Scene(std::string name)
        : m_name(std::move(name)) {}

    Scene::~Scene() {
        unloadAll();
    }

    Entity& Scene::createEntity(const std::string& name) {
        auto entity = std::make_unique<Entity>(name);
        Entity* raw = entity.get();
        raw->m_scene = this;
        m_entities.push_back(std::move(entity));
        return *raw;
    }

    bool Scene::destroyEntity(Entity& entity) {
        for (auto it = m_entities.begin(); it != m_entities.end(); ++it) {
            if (it->get() == &entity) {
                if (entity.isActive()) {
                    entity.setActive(false);
                }
                m_entities.erase(it);
                return true;
            }
        }
        return false;
    }

    void Scene::unloadAll() {
        for (auto& entity : m_entities) {
            if (entity && entity->isActive()) {
                entity->setActive(false);
            }
        }
        m_entities.clear();
    }

    void Scene::clear() {
        m_entities.clear();
    }

    void Scene::onLoad() {
        for (auto& entity : m_entities) {
            if (entity) {
                entity->awake();
            }
        }
    }

    void Scene::update(float deltaTime) {
        for (auto& entity : m_entities) {
            if (entity) {
                entity->update(deltaTime);
            }
        }
    }

    void Scene::fixedUpdate(float deltaTime) {
        for (auto& entity : m_entities) {
            if (entity) {
                entity->fixedUpdate(deltaTime);
            }
        }
    }

    void Scene::lateUpdate(float deltaTime) {
        for (auto& entity : m_entities) {
            if (entity) {
                entity->lateUpdate(deltaTime);
            }
        }
    }

    void Scene::render() {
        for (auto& entity : m_entities) {
            if (entity) {
                entity->render();
            }
        }
    }

    void Scene::onEvent(Event& event) {
        for (auto& entity : m_entities) {
            if (entity && event.handled) {
                break;
            }
            if (entity) {
                entity->onEvent(event);
            }
        }
    }

    bool Scene::loadFromManifest(const std::string& manifestPath, const EntityRegistry& registry) {
        const std::filesystem::path resolved = FileSystem::resolveExistingPath(manifestPath);
        const std::string ext = toLowerExt(resolved);

        if (ext == ".json") {
            return loadFromManifestJSON(manifestPath, registry);
        }
        return loadFromManifestText(manifestPath, registry);
    }

    bool Scene::loadFromManifestText(const std::string& manifestPath, const EntityRegistry& registry) {
        const std::filesystem::path resolved = FileSystem::resolveExistingPath(manifestPath);
        std::ifstream file(resolved);
        if (!file.is_open()) {
            LOG_ERROR("Scene::loadFromManifest: cannot open '" + resolved.string() + "'");
            return false;
        }

        std::vector<std::pair<std::string, std::string>> pendingParents;

        std::string line;
        while (std::getline(file, line)) {
            std::istringstream iss(line);
            std::string token;
            if (!(iss >> token)) {
                continue;
            }
            if (token == "#" || token.rfind("//", 0) == 0) {
                continue;
            }

            if (token == "name") {
                std::string value;
                std::getline(iss >> std::ws, value);
                m_name = value;
            } else if (token == "entity") {
                std::string typeName;
                std::string entityName = "Entity";
                iss >> typeName;
                if (!(iss >> entityName)) {
                    entityName = typeName;
                } else {
                    std::string rest;
                    if (std::getline(iss >> std::ws, rest) && !rest.empty()) {
                        entityName += " " + rest;
                    }
                }

                if (typeName.empty()) {
                    continue;
                }

                if (!registry.knows(typeName)) {
                    LOG_WARN("Scene manifest: unknown entity type '" + typeName + "' (skipped)");
                    continue;
                }

                auto entity = registry.create(typeName, entityName);
                if (!entity) {
                    LOG_WARN("Scene manifest: factory for '" + typeName + "' returned null (skipped)");
                    continue;
                }
                entity->m_scene = this;
                m_entities.push_back(std::move(entity));
            } else if (token == "parent") {
                std::string childName, parentName;
                iss >> childName >> parentName;
                if (!childName.empty() && !parentName.empty()) {
                    pendingParents.emplace_back(childName, parentName);
                }
            }
        }

        for (const auto& [childName, parentName] : pendingParents) {
            Entity* child = findEntityByName(childName);
            Entity* parent = findEntityByName(parentName);
            if (child && parent) {
                child->setParent(parent);
            } else {
                if (!child) {
                    LOG_WARN("Scene manifest: parent directive references unknown child '" + childName + "'");
                }
                if (!parent) {
                    LOG_WARN("Scene manifest: parent directive references unknown parent '" + parentName + "'");
                }
            }
        }

        return true;
    }

    bool Scene::loadFromManifestJSON(const std::string& manifestPath, const EntityRegistry& registry) {
        const std::filesystem::path resolved = FileSystem::resolveExistingPath(manifestPath);
        std::ifstream file(resolved);
        if (!file.is_open()) {
            LOG_ERROR("Scene::loadFromManifestJSON: cannot open '" + resolved.string() + "'");
            return false;
        }

        nlohmann::json j;
        try {
            file >> j;
        } catch (const nlohmann::json::parse_error& e) {
            LOG_ERROR("Scene::loadFromManifestJSON: parse error: " + std::string(e.what()));
            return false;
        }

        if (j.contains("name") && j["name"].is_string()) {
            m_name = j["name"].get<std::string>();
        }

        if (!j.contains("entities") || !j["entities"].is_array()) {
            LOG_ERROR("Scene::loadFromManifestJSON: no 'entities' array found");
            return false;
        }

        struct PendingParent {
            std::string childName;
            std::string parentName;
        };
        std::vector<PendingParent> pendingParents;

        for (const auto& entityJson : j["entities"]) {
            if (!entityJson.is_object()) {
                continue;
            }

            std::string typeName;
            std::string entityName = "Entity";

            if (entityJson.contains("type") && entityJson["type"].is_string()) {
                typeName = entityJson["type"].get<std::string>();
            }
            if (entityJson.contains("name") && entityJson["name"].is_string()) {
                entityName = entityJson["name"].get<std::string>();
            }

            if (typeName.empty()) {
                continue;
            }

            if (!registry.knows(typeName)) {
                LOG_WARN("Scene manifest (JSON): unknown entity type '" + typeName + "' (skipped)");
                continue;
            }

            auto entity = registry.create(typeName, entityName);
            if (!entity) {
                LOG_WARN("Scene manifest (JSON): factory for '" + typeName + "' returned null (skipped)");
                continue;
            }
            entity->m_scene = this;

            if (entityJson.contains("parent") && entityJson["parent"].is_string()) {
                pendingParents.push_back({entityName, entityJson["parent"].get<std::string>()});
            }

            if (entityJson.contains("transform") && entityJson["transform"].is_object()) {
                const auto& tj = entityJson["transform"];
                auto* transform = entity->getComponent<TransformComponent>();
                if (!transform) {
                    transform = &entity->addComponent<TransformComponent>();
                }

                if (tj.contains("position") && tj["position"].is_array() && tj["position"].size() >= 3) {
                    transform->setPosition(glm::vec3(
                        tj["position"][0].get<float>(),
                        tj["position"][1].get<float>(),
                        tj["position"][2].get<float>()));
                }
                if (tj.contains("rotation") && tj["rotation"].is_array() && tj["rotation"].size() >= 3) {
                    transform->setRotation(glm::vec3(
                        tj["rotation"][0].get<float>(),
                        tj["rotation"][1].get<float>(),
                        tj["rotation"][2].get<float>()));
                }
                if (tj.contains("scale") && tj["scale"].is_array() && tj["scale"].size() >= 3) {
                    transform->setScale(glm::vec3(
                        tj["scale"][0].get<float>(),
                        tj["scale"][1].get<float>(),
                        tj["scale"][2].get<float>()));
                }
            }

            m_entities.push_back(std::move(entity));
        }

        for (const auto& pp : pendingParents) {
            Entity* child = findEntityByName(pp.childName);
            Entity* parent = findEntityByName(pp.parentName);
            if (child && parent) {
                child->setParent(parent);
            } else {
                if (!child) {
                    LOG_WARN("Scene manifest (JSON): parent references unknown child '" + pp.childName + "'");
                }
                if (!parent) {
                    LOG_WARN("Scene manifest (JSON): parent references unknown parent '" + pp.parentName + "'");
                }
            }
        }

        return true;
    }

    Entity* Scene::findEntityByName(const std::string& name) {
        for (auto& entity : m_entities) {
            if (entity && entity->getName() == name) {
                return entity.get();
            }
        }
        return nullptr;
    }

}

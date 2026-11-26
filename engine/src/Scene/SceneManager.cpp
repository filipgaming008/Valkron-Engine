#include "vlk/Scene/SceneManager.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Serialize/JsonSerializer.hpp"
#include "vlk/Serialize/Serialize.hpp"

namespace vlk {

SceneManager& SceneManager::get() {
    static SceneManager manager;
    return manager;
}

void SceneManager::init(Node* root) {
    root_ = root;
}

void SceneManager::shutdown() {
    if (currentScene_) {
        currentScene_->destroyTree();
        currentScene_.reset();
    }
    currentScenePath_.clear();
    pendingPath_.reset();
    root_ = nullptr;
}

namespace {

/// Parses a scene file into a root node (registry-driven, recursive via
/// Node::vlkSerialize). Returns nullptr on failure (reason is logged).
std::shared_ptr<Node> buildSceneTree(const std::filesystem::path& path) {
    std::string json;
    if (!fs::readFileText(path.string(), json)) {
        VLK_LOG_ERROR("Scene file not found: {}", path.string());
        return nullptr;
    }

    SerializeNode parsed;
    if (!JsonSerializer::fromJson(json, parsed)) {
        VLK_LOG_ERROR("Scene file '{}' is not valid JSON", path.string());
        return nullptr;
    }

    // Accept a wrapped { "scene": {...} } document or a bare node object.
    const SerializeNode* rootNode = &parsed;
    if (!parsed.isObject() || parsed.find("type") == nullptr) {
        if (const SerializeNode* wrapped = parsed.find("scene"))
            rootNode = wrapped;
    }

    if (rootNode->isNull() || !rootNode->isObject()) {
        VLK_LOG_ERROR("Scene file '{}' has no root node object", path.string());
        return nullptr;
    }

    const SerializeNode* typeNode = rootNode->find("type");
    if (typeNode == nullptr || typeNode->asStringSafe().empty()) {
        VLK_LOG_ERROR("Scene file '{}' root has no 'type'", path.string());
        return nullptr;
    }

    auto sceneRoot = NodeTypeRegistry::get().createNode(typeNode->asStringSafe());
    if (!sceneRoot) {
        VLK_LOG_ERROR("Scene file '{}': unknown root node type '{}'", path.string(),
                      typeNode->asStringSafe());
        return nullptr;
    }

    Serializer serializer(const_cast<SerializeNode&>(*rootNode), false);
    sceneRoot->vlkSerialize(serializer);
    return sceneRoot;
}

} // namespace

bool SceneManager::loadScene(const std::filesystem::path& path) {
    if (root_ == nullptr) {
        VLK_LOG_ERROR("SceneManager not initialized (init(root) required)");
        return false;
    }

    std::shared_ptr<Node> scene = buildSceneTree(path);
    if (!scene)
        return false;

    if (currentScene_) {
        currentScene_->destroyTree();
        currentScene_.reset();
    }

    root_->addChild(scene); // starts the tree when the root is active
    if (!scene->isStarted()) {
        // Defensive: guarantee a started scene even if the app did not start
        // its root node.
        scene->startTree();
    }
    scene->resolvePendingConnections(*scene);
    currentScene_ = std::move(scene);
    currentScenePath_ = fs::normalized(path.string());
    pendingPath_.reset();

    VLK_LOG_INFO("Loaded scene '{}' ({})", currentScene_->name(), path.string());
    return true;
}

void SceneManager::changeScene(const std::filesystem::path& path) {
    pendingPath_ = fs::normalized(path.string());
}

void SceneManager::applyPendingSceneChange() {
    if (!pendingPath_)
        return;
    loadScene(*pendingPath_); // resets pendingPath_ on success
}

bool SceneManager::adoptScene(std::shared_ptr<Node> scene,
                              const std::filesystem::path& path) {
    if (root_ == nullptr) {
        VLK_LOG_ERROR("SceneManager not initialized (init(root) required)");
        return false;
    }
    if (!scene)
        return false;

    if (currentScene_) {
        currentScene_->destroyTree();
        currentScene_.reset();
    }

    root_->addChild(scene); // starts the tree when the root is active
    if (!scene->isStarted()) {
        // Defensive: guarantee a started scene even if the app did not start
        // its root node (mirrors loadScene).
        scene->startTree();
    }
    scene->resolvePendingConnections(*scene);
    currentScene_ = std::move(scene);
    currentScenePath_ = path.empty()
        ? std::filesystem::path{}
        : std::filesystem::path(fs::normalized(path.string()));

    VLK_LOG_INFO("Adopted scene '{}' as the current scene", currentScene_->name());
    return true;
}

std::shared_ptr<Node> SceneManager::instantiate(const std::filesystem::path& path) const {
    std::shared_ptr<Node> instance = buildSceneTree(path);
    if (!instance)
        return nullptr;

    // Prefab instances get the file stem as their instance name.
    const std::string stem = fs::stem(path.string());
    if (!stem.empty() && instance->name().empty())
        instance->setName(stem);

    return instance;
}

} // namespace vlk

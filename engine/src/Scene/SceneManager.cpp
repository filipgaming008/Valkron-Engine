#include "vlk/Scene/SceneManager.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Node/Node.hpp"
#include "vlk/Node/NodeTypeRegistry.hpp"
#include "vlk/Node/TransformNode.hpp"
#include "vlk/Serialize/JsonSerializer.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <algorithm>

namespace vlk {

// ---------------------------------------------------------------------------
// SceneTab
// ---------------------------------------------------------------------------

std::string SceneTab::title() const {
    // File stem; untitled tabs show the root's name (createScene's default
    // is literally "untitled"). While SUSPENDED the root is destroyed — the
    // name survives inside the serialized document.
    std::string stem;
    if (!path.empty()) {
        stem = path.filename().stem().string();
    } else if (root && !root->name().empty()) {
        stem = root->name();
    } else if (const SerializeNode* name = suspendedTree.find("name");
               name != nullptr && name->isString() && !name->asString().empty()) {
        stem = name->asString();
    }
    if (stem.empty())
        stem = "untitled";
    return dirty ? stem + " ●" : stem;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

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

/// Node count of a subtree (the tab's own tree, not the engine root).
uint32_t countTreeNodes(const Node* node) {
    if (node == nullptr)
        return 0;
    uint32_t count = 1;
    for (const auto& child : node->children())
        count += countTreeNodes(child.get());
    return count;
}

} // namespace

// ---------------------------------------------------------------------------
// SceneManager — lifecycle
// ---------------------------------------------------------------------------

SceneManager& SceneManager::get() {
    static SceneManager manager;
    return manager;
}

void SceneManager::init(Node* root) {
    root_ = root;
}

void SceneManager::shutdown() {
    // The active tab's tree runs its destroy cascade (physics bodies removed
    // while the world is alive); suspended tabs hold no live tree anymore.
    for (SceneTab& tab : tabs_)
        destroyTabTree(tab.root);
    tabs_.clear();
    active_ = -1;
    pendingPath_.reset();
    root_ = nullptr;
}

// ---------------------------------------------------------------------------
// SceneManager — tab model
// ---------------------------------------------------------------------------

SceneTab* SceneManager::tab(int index) {
    if (index < 0 || index >= static_cast<int>(tabs_.size()))
        return nullptr;
    return &tabs_[static_cast<size_t>(index)];
}

SceneTab* SceneManager::activeTab() {
    return tab(active_);
}

const SceneTab* SceneManager::tab(int index) const {
    if (index < 0 || index >= static_cast<int>(tabs_.size()))
        return nullptr;
    return &tabs_[static_cast<size_t>(index)];
}

const SceneTab* SceneManager::activeTab() const {
    return tab(active_);
}

void SceneManager::markDirty(int index) {
    if (SceneTab* tab = this->tab(index))
        tab->dirty = true;
}

int SceneManager::indexOfTabId(uint64_t id) const {
    for (size_t index = 0; index < tabs_.size(); ++index) {
        if (tabs_[index].id == id)
            return static_cast<int>(index);
    }
    return -1;
}

void SceneManager::destroyTabTree(std::shared_ptr<Node>& tree) {
    if (!tree)
        return;
    // Runs the destroy cascade when the tree is started (onDestroy: physics
    // bodies removed, materials freed) and detaches it from the engine root.
    // A suspended/never-started tree cascades as a no-op.
    tree->destroyTree();
    tree.reset();
}

void SceneManager::attach(std::shared_ptr<Node> tree) {
    root_->addChild(tree); // starts the tree when the root is active
    if (!tree->isStarted()) {
        // Defensive: guarantee a started scene even if the app did not start
        // its root node.
        tree->startTree();
    }
    tree->resolvePendingConnections(*tree);
    // Transform-cache coherence across attach: any worldMatrix() observed
    // while the tree hung under a different (or no) parent must not survive
    // as a cached value — recompute against the final parent chain.
    if (auto* transform = dynamic_cast<TransformNode*>(tree.get()))
        transform->invalidateTransform();
}

void SceneManager::suspendTab(int index) {
    SceneTab* tab = this->tab(index);
    if (!tab || !tab->root)
        return;

    // Capture the live tree's full state (the same document format play/stop
    // snapshots and scene files use), then destroy it. The tree object does
    // not survive the switch (Node's detach cascade clears script instances
    // and removes physics bodies) — the SERIALIZED state does.
    tab->rootType = tab->root->vlkTypeName();
    SerializeNode tree;
    tree.makeObject();
    {
        Serializer saver(tree, true);
        tab->root->vlkSerialize(saver);
    }
    tab->suspendedTree = std::move(tree);
    destroyTabTree(tab->root);
    VLK_LOG_INFO("Scene tab {} suspended: '{}' (state serialized, tree detached)",
                 index, tab->title());
}

bool SceneManager::resumeTab(int index) {
    SceneTab* tab = this->tab(index);
    if (!tab || tab->rootType.empty())
        return false;
    if (tab->suspendedTree.isNull()) {
        VLK_LOG_ERROR("Scene tab {}: no suspend state to resume from", index);
        return false;
    }

    // The restore recipe of the play/stop snapshot (Scene-side copy: the
    // Scene module cannot depend on the Editor module): registry-create the
    // root, load the serialized tree; attach() resolves the connections.
    std::shared_ptr<Node> root = NodeTypeRegistry::get().createNode(tab->rootType);
    if (!root) {
        VLK_LOG_ERROR("Scene tab {}: resume failed: unknown root node type '{}'",
                      index, tab->rootType);
        return false;
    }
    Serializer loader(tab->suspendedTree, false);
    root->vlkSerialize(loader);
    tab->root = std::move(root);
    tab->rootType.clear();
    tab->suspendedTree = SerializeNode{};
    return true;
}

int SceneManager::openScene(const std::filesystem::path& path) {
    if (root_ == nullptr) {
        VLK_LOG_ERROR("SceneManager not initialized (init(root) required)");
        return -1;
    }

    const std::filesystem::path normalized =
        std::filesystem::path(fs::normalized(path.string()));

    // Already open: focus it (index returned) without reloading — unsaved
    // edits stay untouched.
    for (size_t index = 0; index < tabs_.size(); ++index) {
        if (tabs_[index].path == normalized) {
            VLK_LOG_INFO("Scene tab {} already open: '{}'", index, normalized.string());
            return static_cast<int>(index);
        }
    }

    std::shared_ptr<Node> scene = buildSceneTree(normalized);
    if (!scene)
        return -1;

    SceneTab tab;
    tab.root = std::move(scene);
    tab.path = normalized;
    tab.id = nextTabId_++;
    tabs_.push_back(std::move(tab));
    const size_t index = tabs_.size() - 1;
    VLK_LOG_INFO("Opened scene tab {}: '{}' ({} nodes, not attached yet)", index,
                 tabs_[index].title(), countTreeNodes(tabs_[index].root.get()));
    return static_cast<int>(index);
}

int SceneManager::createScene(std::string_view rootType, std::string_view name) {
    if (root_ == nullptr) {
        VLK_LOG_ERROR("SceneManager not initialized (init(root) required)");
        return -1;
    }
    std::shared_ptr<Node> root = NodeTypeRegistry::get().createNode(rootType);
    if (!root) {
        VLK_LOG_ERROR("Scene tab create failed: unknown root node type '{}'",
                      std::string(rootType));
        return -1;
    }
    if (!name.empty())
        root->setName(name);

    SceneTab tab;
    tab.root = std::move(root);
    tab.id = nextTabId_++;
    tabs_.push_back(std::move(tab));
    const size_t index = tabs_.size() - 1;
    VLK_LOG_INFO("Created scene tab {}: '{}' (in-memory, untitled)", index,
                 tabs_[index].title());
    return static_cast<int>(index);
}

void SceneManager::closeScene(int index) {
    SceneTab* closing = tab(index);
    if (!closing) {
        VLK_LOG_WARN("Scene tab {}: nothing to close", index);
        return;
    }

    const uint64_t closedId = closing->id;
    const bool wasActive = index == active_;
    const std::string closedTitle = closing->title();

    destroyTabTree(closing->root);
    tabs_.erase(tabs_.begin() + index);

    if (!wasActive) {
        if (index < active_)
            --active_; // a tab left of the active one shifted
        VLK_LOG_INFO("Closed scene tab {} ('{}', id {}) — {} tab(s) remain, active: {}",
                     index, closedTitle, closedId, tabs_.size(), active_);
        return;
    }

    // The active tab closed: neighbor semantics — the tab to the left (else
    // index 0) becomes active (attached + started), like a tab bar would.
    active_ = -1;
    if (!tabs_.empty()) {
        const int neighbor = std::min(index, static_cast<int>(tabs_.size()) - 1);
        activateScene(neighbor);
    }
    VLK_LOG_INFO("Closed scene tab {} ('{}', id {}) — {} tab(s) remain, active: {}", index,
                 closedTitle, closedId, tabs_.size(), active_);
}

void SceneManager::activateScene(int index) {
    if (root_ == nullptr) {
        VLK_LOG_ERROR("SceneManager not initialized (init(root) required)");
        return;
    }
    SceneTab* target = tab(index);
    if (!target) {
        VLK_LOG_WARN("Scene tab {}: nothing to activate", index);
        return;
    }
    if (index == active_ && target->root)
        return; // already the active, live tab

    // Suspend the outgoing active tab (serialize + destroy its tree). Only
    // one tree is ever attached to the engine root.
    if (active_ >= 0 && active_ != index)
        suspendTab(active_);

    active_ = index;

    // Rebuild a suspended tab; a freshly built/opened tab already holds its
    // tree and goes straight to attach.
    if (!target->root && !resumeTab(index))
        return; // broken tab (logged) — active but empty

    if (target->root->parent() == nullptr)
        attach(target->root);

    VLK_LOG_INFO("Scene tab {} activated: '{}' (root '{}', started={})", index,
                 target->title(), target->root->name(), target->root->isStarted());
}

// ---------------------------------------------------------------------------
// SceneManager — single-scene facade (active tab)
// ---------------------------------------------------------------------------

Node* SceneManager::currentScene() const {
    if (active_ < 0)
        return nullptr;
    return tabs_[static_cast<size_t>(active_)].root.get();
}

const std::filesystem::path& SceneManager::currentScenePath() const {
    static const std::filesystem::path empty;
    if (active_ < 0)
        return empty;
    return tabs_[static_cast<size_t>(active_)].path;
}

void SceneManager::setCurrentScenePath(const std::filesystem::path& path) {
    if (SceneTab* tab = activeTab()) {
        tab->path = path.empty() ? std::filesystem::path{}
                                 : std::filesystem::path(fs::normalized(path.string()));
    }
}

bool SceneManager::loadScene(const std::filesystem::path& path) {
    if (root_ == nullptr) {
        VLK_LOG_ERROR("SceneManager not initialized (init(root) required)");
        return false;
    }

    const std::filesystem::path normalized =
        std::filesystem::path(fs::normalized(path.string()));

    // loadScene replaces: an existing tab for this file is reloaded fresh
    // (unsaved edits discarded), matching the historical single-scene
    // semantic — openScene alone focuses without reloading.
    for (size_t index = 0; index < tabs_.size(); ++index) {
        if (tabs_[index].path != normalized)
            continue;
        destroyTabTree(tabs_[index].root);
        tabs_.erase(tabs_.begin() + static_cast<long>(index));
        if (static_cast<int>(index) == active_)
            active_ = -1;
        else if (static_cast<int>(index) < active_)
            --active_;
        break;
    }

    const int index = openScene(normalized);
    if (index < 0)
        return false;
    activateScene(index);
    pendingPath_.reset();

    if (Node* current = currentScene())
        VLK_LOG_INFO("Loaded scene '{}' ({})", current->name(), normalized.string());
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

    // Replace the active tab's tree with the given one (no rebuild — the
    // editor's stop-restore hands over a tree built from the snapshot).
    if (active_ >= 0)
        destroyTabTree(tabs_[static_cast<size_t>(active_)].root);
    if (active_ < 0) {
        tabs_.push_back(SceneTab{});
        active_ = static_cast<int>(tabs_.size()) - 1;
        tabs_[static_cast<size_t>(active_)].id = nextTabId_++;
    }

    SceneTab& tab = tabs_[static_cast<size_t>(active_)];
    tab.root = std::move(scene);
    tab.path = path.empty() ? std::filesystem::path{}
                            : std::filesystem::path(fs::normalized(path.string()));
    tab.rootType.clear();
    tab.suspendedTree = SerializeNode{};
    attach(tab.root);

    VLK_LOG_INFO("Adopted scene '{}' as the active tab {}", tab.root->name(), active_);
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

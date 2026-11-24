#include "vlk/Node/Node.hpp"

#include "vlk/Core/Hash.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Core/Assert.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <algorithm>

namespace vlk {

Node::Node(std::string_view name)
    : name_(name) {
    nameHash_ = fnv1a64(name);
}

Node::~Node() {
    // Explicit destroyTree() is the normal path; this is a safety net.
    for (auto& child : children_) {
        if (child->isStarted()) {
            child->destroyTree();
        }
    }
}

// -- Identity ----------------------------------------------------------------

void Node::setName(std::string_view name) {
    name_ = std::string(name);
    nameHash_ = fnv1a64(name);
}

void Node::setEnabled(bool enabled) {
    enabled_ = enabled;
}

// -- Hierarchy ---------------------------------------------------------------

Node* Node::root() {
    Node* current = this;
    while (current->parent_)
        current = current->parent_;
    return current;
}

bool Node::isDescendantOf(const Node* other) const {
    if (other == nullptr)
        return false;
    const Node* current = this;
    while (current != nullptr) {
        if (current == other)
            return true;
        current = current->parent_;
    }
    return false;
}

void Node::addChild(std::shared_ptr<Node> child) {
    VLK_VERIFY(child != nullptr, "Node::addChild: child is null");
    VLK_VERIFY(child.get() != this, "Node::addChild: cannot add self as child");
    VLK_VERIFY(!isDescendantOf(child.get()),
               "Node::addChild: '{}' cannot become a child of its own descendant '{}'",
               child->name(), name_);

    if (Node* previousParent = child->parent_)
        previousParent->detachChild(child.get());

    child->parent_ = this;
    children_.push_back(std::move(child));

    Node& added = *children_.back();
    if (started_ && !added.started_)
        added.startTree();
}

std::shared_ptr<Node> Node::detachChild(const Node* child) {
    if (child == nullptr)
        return nullptr;

    auto it = std::find_if(children_.begin(), children_.end(),
                           [child](const auto& entry) { return entry.get() == child; });
    if (it == children_.end())
        return nullptr;

    std::shared_ptr<Node> detached = *it;
    children_.erase(it);
    detached->parent_ = nullptr;

    if (detached->started_)
        detached->destroyTree();
    return detached;
}

std::shared_ptr<Node> Node::detachFromParent() {
    if (parent_ == nullptr)
        return std::enable_shared_from_this<Node>::shared_from_this();
    return parent_->detachChild(this);
}

Node* Node::findChild(std::string_view name, bool recursive) const {
    return findChildByHash(fnv1a64(name), recursive);
}

Node* Node::findChildByHash(uint64_t hash, bool recursive) const {
    for (const auto& child : children_) {
        if (child->nameHash_ == hash)
            return child.get();
    }
    if (recursive) {
        for (const auto& child : children_) {
            if (Node* found = child->findChildByHash(hash, true))
                return found;
        }
    }
    return nullptr;
}

void Node::forEachChild(const std::function<void(Node&)>& fn, bool recursive) {
    for (const auto& child : children_) {
        fn(*child);
        if (recursive)
            child->forEachChild(fn, true);
    }
}

// -- Scripts -----------------------------------------------------------------

Script* Node::addScript(std::unique_ptr<Script> script) {
    VLK_VERIFY(script != nullptr, "Node::addScript: script is null");
    script->node_ = this;
    Script* raw = script.get();
    if (started_)
        raw->onStart();
    scripts_.push_back(std::move(script));
    return raw;
}

void Node::removeScript(Script* script) {
    if (script == nullptr)
        return;
    // Deferred: scripts may remove themselves while being ticked.
    removingScripts_.push_back(std::unique_ptr<Script>(script));
}

void Node::detachScript(Script* script) {
    auto it = std::find_if(scripts_.begin(), scripts_.end(),
                           [script](const auto& entry) { return entry.get() == script; });
    if (it == scripts_.end())
        return;
    (*it)->onDestroy();
    (*it)->node_ = nullptr;
    scripts_.erase(it);
}

// -- Lifecycle ---------------------------------------------------------------

void Node::startTree() {
    if (started_)
        return;
    started_ = true;

    // Children first (Godot-style readiness), then self, then scripts.
    for (auto& child : children_) {
        if (!child->started_)
            child->startTree();
    }

    onStart();
    for (auto& script : scripts_)
        script->onStart();

    // Flush any deferred removals queued during start callbacks.
    if (!removingScripts_.empty()) {
        auto pending = std::move(removingScripts_);
        removingScripts_.clear();
        for (auto& script : pending)
            detachScript(script.get());
    }
}

void Node::destroyTree() {
    if (!started_) {
        // Still not started: just detach from the parent.
        detachFromParent();
        return;
    }

    for (auto& child : children_) {
        if (child->started_)
            child->destroyTree();
    }

    onDestroy();
    for (auto& script : scripts_) {
        script->onDestroy();
        script->node_ = nullptr;
    }
    scripts_.clear();
    removingScripts_.clear();

    started_ = false;
    detachFromParent();
}

// -- Ticks -------------------------------------------------------------------

void Node::update(float dt) {
    if (!enabled_)
        return;

    // Children first, then self, then scripts (leaf-to-root execution order).
    for (auto& child : children_)
        child->update(dt);

    if (started_) {
        onUpdate(dt);
        for (auto& script : scripts_)
            script->onUpdate(dt);
    }

    // Flush deferred script removals queued during this tick.
    if (!removingScripts_.empty()) {
        auto pending = std::move(removingScripts_);
        removingScripts_.clear();
        for (auto& script : pending)
            detachScript(script.get());
    }
}

void Node::physicsUpdate(float fixedDt) {
    if (!enabled_)
        return;

    for (auto& child : children_)
        child->physicsUpdate(fixedDt);

    if (started_) {
        onPhysicsUpdate(fixedDt);
        for (auto& script : scripts_)
            script->onPhysicsUpdate(fixedDt);
    }
}

// -- Serialization -----------------------------------------------------------

void Node::vlkSerialize(Serializer& s) {
    std::string typeName = vlkTypeName();
    s.field("type", typeName);
    s.field("name", name_);
    s.field("enabled", enabled_);

    vlkSerializeProperties(s);

    SerializeNode& nodeData = s.raw();

    if (s.isSaving()) {
        // Scripts: array of { "type", ...properties }.
        SerializeNode& scriptArray = nodeData.findOrCreate("scripts");
        scriptArray.makeArray();
        for (const auto& script : scripts_) {
            SerializeNode& entry = scriptArray.asElement(scriptArray.size());
            entry.makeObject();
            Serializer entrySerializer(entry, true);
            std::string scriptType = script->vlkTypeName();
            entrySerializer.field("type", scriptType);
            script->vlkSerialize(entrySerializer);
        }

        // Children: array of node objects (recursive).
        SerializeNode& childArray = nodeData.findOrCreate("children");
        childArray.makeArray();
        for (const auto& child : children_) {
            SerializeNode& entry = childArray.asElement(childArray.size());
            entry.makeObject();
            Serializer childSerializer(entry, true);
            child->vlkSerialize(childSerializer);
        }
    } else {
        if (const SerializeNode* scriptArray = nodeData.find("scripts")) {
            for (size_t i = 0; i < scriptArray->size(); ++i) {
                const SerializeNode* entry = scriptArray->at(i);
                if (entry == nullptr) continue;
                const SerializeNode* typeNode = entry->find("type");
                if (typeNode == nullptr) {
                    VLK_LOG_WARN("Node '{}' script entry missing 'type'", name_);
                    continue;
                }
                auto script = NodeTypeRegistry::get().createScript(typeNode->asStringSafe());
                if (!script) {
                    VLK_LOG_WARN("Node '{}': unknown script type '{}'", name_,
                                 typeNode->asStringSafe());
                    continue;
                }
                Serializer entrySerializer(*const_cast<SerializeNode*>(entry), false);
                script->vlkSerialize(entrySerializer);
                addScript(std::move(script));
            }
        }

        if (const SerializeNode* childArray = nodeData.find("children")) {
            for (size_t i = 0; i < childArray->size(); ++i) {
                const SerializeNode* entry = childArray->at(i);
                if (entry == nullptr) continue;
                const SerializeNode* typeNode = entry->find("type");
                if (typeNode == nullptr) {
                    VLK_LOG_WARN("Node '{}' child entry missing 'type'", name_);
                    continue;
                }
                auto child = NodeTypeRegistry::get().createNode(typeNode->asStringSafe());
                if (!child) {
                    VLK_LOG_WARN("Node '{}': unknown node type '{}'", name_,
                                 typeNode->asStringSafe());
                    continue;
                }
                addChild(child);
                Serializer childSerializer(*const_cast<SerializeNode*>(entry), false);
                child->vlkSerialize(childSerializer);
            }
        }
    }
}

} // namespace vlk

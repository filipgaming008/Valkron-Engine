#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Node/NodeTypeRegistry.hpp"
#include "vlk/Node/Script.hpp"
#include "vlk/Node/Signal.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace vlk {

class Serializer;

/// The atomic building block of the scene system. Nodes form a parent/child
/// hierarchy, host attachable Scripts, and drive a standard lifecycle:
///
///     onStart()          when the node enters an active tree (children first)
///     onUpdate(dt)       once per frame, variable timestep
///     onPhysicsUpdate(fixedDt) at the fixed physics rate (60 Hz default)
///     onDestroy()        when the node leaves the tree (children first)
///
/// Nodes serialize to/from the scene file format (name, enabled state,
/// scripts with properties, children).
class VLK_API Node : public std::enable_shared_from_this<Node> {
public:
    Node() = default;
    explicit Node(std::string_view name);
    virtual ~Node();

    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    /// Stable registry/serialization name (VLK_NODE_TYPE).
    virtual const char* vlkTypeName() const { return "Node"; }

    /// Serializes node data (name, enabled, scripts, children). Subclasses
    /// override vlkSerializeProperties for their own fields and call the
    /// base implementation.
    virtual void vlkSerialize(Serializer& s);

    // -- Identity -------------------------------------------------------------
    const std::string& name() const { return name_; }
    uint64_t nameHash() const { return nameHash_; }
    void setName(std::string_view name);

    bool isEnabled() const { return enabled_; }
    void setEnabled(bool enabled);

    // -- Hierarchy ------------------------------------------------------------
    Node* parent() const { return parent_; }
    bool isRoot() const { return parent_ == nullptr; }
    Node* root();
    const std::vector<std::shared_ptr<Node>>& children() const { return children_; }

    /// Attaches a child (reparenting it from any previous tree). If this node
    /// is inside a started tree, the child subtree starts immediately.
    void addChild(std::shared_ptr<Node> child);

    /// Detaches a child by pointer; returns the detached node or nullptr.
    std::shared_ptr<Node> detachChild(const Node* child);

    /// Detaches this node from its parent (keeps the subtree alive).
    std::shared_ptr<Node> detachFromParent();

    /// True when `other` is this node or an ancestor of it (cycle safety for
    /// reparenting).
    bool isDescendantOf(const Node* other) const;

    /// First matching child by name; recursive search is breadth-first.
    Node* findChild(std::string_view name, bool recursive = false) const;
    Node* findChildByHash(uint64_t nameHash, bool recursive = false) const;

    /// Depth-first traversal over children (self is not visited).
    void forEachChild(const std::function<void(Node&)>& fn, bool recursive = false);

    // -- Scripts --------------------------------------------------------------
    /// Attaches a script. If this node is started, the script's onStart runs.
    Script* addScript(std::unique_ptr<Script> script);

    /// Convenience: creates and attaches a script of type T.
    template <typename T, typename... Args>
    T* createScript(Args&&... args) {
        auto script = std::make_unique<T>(std::forward<Args>(args)...);
        return static_cast<T*>(addScript(std::move(script)));
    }

    /// First script of the given type, or nullptr.
    template <typename T>
    T* getScript() const {
        for (const auto& script : scripts_) {
            if (T* typed = dynamic_cast<T*>(script.get()))
                return typed;
        }
        return nullptr;
    }

    /// All scripts of the given type.
    template <typename T>
    std::vector<T*> getScripts() const {
        std::vector<T*> found;
        for (const auto& script : scripts_) {
            if (T* typed = dynamic_cast<T*>(script.get()))
                found.push_back(typed);
        }
        return found;
    }

    /// Marks a script for removal; actual destruction happens at the end of
    /// the current tick (safe from inside script callbacks).
    void removeScript(Script* script);

    const std::vector<std::unique_ptr<Script>>& scripts() const { return scripts_; }

    // -- Signals & slots --------------------------------------------------------
    /// This node's named signal (created on first access).
    Signal& signal(std::string_view name);
    bool hasSignal(std::string_view name) const;
    /// Convenience: emits the named signal when it exists (no-op otherwise).
    void emitSignal(std::string_view name);

    /// Registers a named slot — a callable invoked when a connected signal
    /// emits. Multiple slots may share a name.
    void addSlot(std::string_view name, std::function<void()> slot);
    void invokeSlot(std::string_view name);

    /// Connects this node's named signal to another node's named slot. The
    /// connection is recorded for scene serialization; `to` must outlive the
    /// connection (nodes in the same scene tree normally satisfy this).
    void connect(Node* to, std::string_view signalName, std::string_view slotName);

    /// Resolves connections loaded from a scene file: 'to' nodes are looked
    /// up by name under `searchBase` (usually the scene root). Called by the
    /// scene manager after building the tree.
    void resolvePendingConnections(Node& searchBase);

    // -- Lifecycle state ------------------------------------------------------
    /// True once onStart has run (node entered an active tree).
    bool isStarted() const { return started_; }

    /// Runs the start cascade for this subtree (children first, then self).
    void startTree();

    /// Runs the destroy cascade for this subtree (children first, then self),
    /// then detaches from the parent.
    void destroyTree();

    // -- Per-frame ticks (called by the scene/application loop) ---------------
    void update(float dt);
    void physicsUpdate(float fixedDt);

protected:
    /// Node subclass hooks (called alongside scripts).
    virtual void onStart() {}
    virtual void onUpdate(float) {}
    virtual void onPhysicsUpdate(float) {}
    virtual void onDestroy() {}

    /// Subclass properties: override to serialize your own fields. Called by
    /// Node::vlkSerialize() after the base data (name/enabled/scripts/
    /// children) is handled — do NOT call Node::vlkSerialize() from here.
    virtual void vlkSerializeProperties(Serializer&) {}

    // -- Script access for derived systems ------------------------------------
    std::vector<std::unique_ptr<Script>>& scriptStorage() { return scripts_; }

private:
    struct RecordedConnection {
        std::string signalName;
        std::string toName;
        std::string slotName;
    };
    struct PendingConnection {
        std::string signalName;
        std::string toName;
        std::string slotName;
    };

    void invokeSlotByHash(uint64_t nameHash);
    void destroyCascade();

    std::string name_;
    uint64_t nameHash_ = 0;
    bool enabled_ = true;
    bool started_ = false;
    Node* parent_ = nullptr;
    std::vector<std::shared_ptr<Node>> children_;
    std::vector<std::unique_ptr<Script>> scripts_;
    std::vector<std::unique_ptr<Script>> removingScripts_;

    std::unordered_map<uint64_t, Signal> signals_;
    std::unordered_map<uint64_t, std::vector<std::function<void()>>> slots_;
    std::vector<RecordedConnection> connections_;
    std::vector<PendingConnection> pendingConnections_;

    void detachScript(Script* script);
};

} // namespace vlk

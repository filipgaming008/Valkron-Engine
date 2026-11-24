#pragma once

#include "vlk/Core/Defines.hpp"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace vlk {

class Node;
class Script;
class Serializer;

/// Attachable behavior for nodes. Scripts are instantiated by factories and
/// attached to nodes; they receive the same lifecycle ticks as their host
/// node (onStart, onUpdate, onPhysicsUpdate, onDestroy).
///
///     class SpinScript : public vlk::Script {
///     public:
///         VLK_SERIALIZABLE_NAME("Spin")
///         float speed = 1.0f;
///         VLK_SERIALIZABLE_FIELDS(speed)
///         void onStart() override { /* subscribe to events via node() */ }
///         void onUpdate(float dt) override { /* use node() */ }
///     };
class VLK_API Script {
public:
    virtual ~Script() = default;

    /// Stable type name for registries/serialization (VLK_SERIALIZABLE_NAME).
    virtual const char* vlkTypeName() const = 0;

    /// Property serialization (same tree path on save and load).
    virtual void vlkSerialize(Serializer& s) {}

    // -- Lifecycle (host node drives these) -----------------------------------
    virtual void onStart() {}
    virtual void onUpdate(float dt) {}
    virtual void onPhysicsUpdate(float fixedDt) {}
    virtual void onDestroy() {}

    /// The node this script is attached to. Valid between attach and destroy.
    Node& node();
    const Node& node() const;
    /// True when attached to a live node.
    bool hasNode() const { return node_ != nullptr; }

private:
    friend class Node;
    Node* node_ = nullptr;
};

} // namespace vlk

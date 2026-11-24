#pragma once

#include "vlk/Core/Defines.hpp"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace vlk {

class Node;

/// Global factory registry mapping stable type-name strings to node/script
/// constructors. Used by scene manifests and prefab instancing.
class VLK_API NodeTypeRegistry {
public:
    using NodeFactory = std::function<std::shared_ptr<Node>()>;
    using ScriptFactory = std::function<std::unique_ptr<class Script>()>;

    static NodeTypeRegistry& get();

    void registerNodeType(std::string_view typeName, NodeFactory factory);
    void registerScriptType(std::string_view typeName, ScriptFactory factory);

    std::shared_ptr<Node> createNode(std::string_view typeName) const;
    std::unique_ptr<Script> createScript(std::string_view typeName) const;

    bool hasNodeType(std::string_view typeName) const;
    bool hasScriptType(std::string_view typeName) const;

    const std::unordered_map<std::string, NodeFactory>& nodeTypes() const { return nodeFactories_; }
    const std::unordered_map<std::string, ScriptFactory>& scriptTypes() const { return scriptFactories_; }

private:
    NodeTypeRegistry() = default;
    std::unordered_map<std::string, NodeFactory> nodeFactories_;
    std::unordered_map<std::string, ScriptFactory> scriptFactories_;
};

/// Registers a node class (its vlkStaticTypeName() comes from VLK_NODE_TYPE).
/// The class must be default-constructible; use registerNodeType(name, factory)
/// for types with required constructor arguments.
template <typename T>
    requires std::is_default_constructible_v<T>
void registerNodeType() {
    NodeTypeRegistry::get().registerNodeType(T::vlkStaticTypeName(), [] {
        return std::static_pointer_cast<Node>(std::make_shared<T>());
    });
}

/// Registers a script class (its vlkStaticTypeName() from VLK_SERIALIZABLE_NAME).
template <typename T>
void registerScriptType() {
    NodeTypeRegistry::get().registerScriptType(T::vlkStaticTypeName(), [] {
        return std::unique_ptr<Script>(new T());
    });
}

} // namespace vlk

/// Inside a Node subclass: declares the stable registry name and the virtual
/// override.
///     class Player : public vlk::Node {
///     public: VLK_NODE_TYPE(Player, "Player")
///     ...
///     };
#define VLK_NODE_TYPE(Class, TypeName)                                             \
    static const char* vlkStaticTypeName() { return TypeName; }                    \
    const char* vlkTypeName() const override { return vlkStaticTypeName(); }

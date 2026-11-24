#include "vlk/Node/NodeTypeRegistry.hpp"

#include "vlk/Node/Script.hpp"
#include "vlk/Core/Log.hpp"

namespace vlk {

NodeTypeRegistry& NodeTypeRegistry::get() {
    static NodeTypeRegistry registry;
    return registry;
}

void NodeTypeRegistry::registerNodeType(std::string_view typeName, NodeFactory factory) {
    if (typeName.empty()) {
        VLK_LOG_WARN("NodeTypeRegistry: refusing to register node type with empty name");
        return;
    }
    std::string key(typeName);
    if (nodeFactories_.contains(key))
        VLK_LOG_WARN("NodeTypeRegistry: node type '{}' re-registered (overwriting)", key);
    nodeFactories_[std::move(key)] = std::move(factory);
}

void NodeTypeRegistry::registerScriptType(std::string_view typeName, ScriptFactory factory) {
    if (typeName.empty()) {
        VLK_LOG_WARN("NodeTypeRegistry: refusing to register script type with empty name");
        return;
    }
    std::string key(typeName);
    if (scriptFactories_.contains(key))
        VLK_LOG_WARN("NodeTypeRegistry: script type '{}' re-registered (overwriting)", key);
    scriptFactories_[std::move(key)] = std::move(factory);
}

std::shared_ptr<Node> NodeTypeRegistry::createNode(std::string_view typeName) const {
    auto it = nodeFactories_.find(std::string(typeName));
    if (it == nodeFactories_.end())
        return nullptr;
    std::shared_ptr<Node> node = it->second();
    if (!node)
        VLK_LOG_WARN("NodeTypeRegistry: factory for node type '{}' returned null", typeName);
    return node;
}

std::unique_ptr<Script> NodeTypeRegistry::createScript(std::string_view typeName) const {
    auto it = scriptFactories_.find(std::string(typeName));
    if (it == scriptFactories_.end())
        return nullptr;
    std::unique_ptr<Script> script = it->second();
    if (!script)
        VLK_LOG_WARN("NodeTypeRegistry: factory for script type '{}' returned null", typeName);
    return script;
}

bool NodeTypeRegistry::hasNodeType(std::string_view typeName) const {
    return nodeFactories_.contains(std::string(typeName));
}

bool NodeTypeRegistry::hasScriptType(std::string_view typeName) const {
    return scriptFactories_.contains(std::string(typeName));
}

} // namespace vlk

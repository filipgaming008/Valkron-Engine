#include "vlk/Lua/ScriptHost.hpp"

#include "vlk/Core/EngineContext.hpp"

#include "vlk/Core/Log.hpp"
#include "vlk/Event/EventBus.hpp"

namespace vlk {

ScriptHost& ScriptHost::get() {
    // Context-first: during an application run the frame context points at
    // the application's host. Falls back to the process instance for tests.
    if (currentContext() != nullptr && currentContext()->scripts != nullptr)
        return *currentContext()->scripts;
    static ScriptHost host;
    return host;
}

void ScriptHost::configure(InputManager* input, Node* sceneRoot, EventBus* bus) {
    input_ = input;
    sceneRoot_ = sceneRoot;
    bus_ = bus;
}

void ScriptHost::clear() {
    input_ = nullptr;
    sceneRoot_ = nullptr;
    bus_ = nullptr;
}

EventBus& ScriptHost::bus() {
    return bus_ != nullptr ? *bus_ : EventBus::get();
}

void ScriptHost::reportError(const std::string& scriptName, const std::string& message) {
    VLK_LOG_ERROR("[lua] script '{}': {}", scriptName, message);
}

} // namespace vlk

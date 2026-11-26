#pragma once

#include "vlk/Core/Defines.hpp"

#include <string>

namespace vlk {

class EventBus;
class InputManager;
class Node;

/// Process-wide context scripts use to reach engine systems. Application owns
/// the instance; tests construct their own.
///
///     vlk::ScriptHost::get().configure(&input, &sceneRoot);
///
/// configure() accepts null pointers: a null InputManager makes the
/// vlk.action_* queries return false and a null scene root makes
/// vlk.find_node() return nil, so scripts must tolerate both (headless tests,
/// tooling). Raised script errors funnel through reportError().
class VLK_API ScriptHost {
public:
    /// Resolution order: the frame's EngineContext (Application-run path),
    /// then the process instance (headless tests that configure their own).
    static ScriptHost& get();

    /// Points the host at the live engine systems. Passing nullptr for `bus`
    /// selects the global EventBus instance.
    void configure(InputManager* input, Node* sceneRoot, EventBus* bus = nullptr);

    /// Drops all references (back to the unconfigured state).
    void clear();

    InputManager* input() { return input_; }
    Node* sceneRoot() { return sceneRoot_; }
    EventBus& bus();

    /// Raised script errors go here (logged with context) — call from LuaScript.
    void reportError(const std::string& scriptName, const std::string& message);

private:
    ScriptHost() = default;

    InputManager* input_ = nullptr;
    Node* sceneRoot_ = nullptr;
    EventBus* bus_ = nullptr;
};

} // namespace vlk

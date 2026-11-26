#pragma once

#include "vlk/Core/Defines.hpp"

#include <cassert>

namespace vlk {

class EventBus;
class InputManager;
class Window;
class Renderer;
class PhysicsWorld;
class AudioDevice;
class SceneManager;
class ScriptHost;
class Node;

/// Explicit handle to the engine's systems, owned by the Application and
/// passed to everything that needs engine services. Replaces the previous
/// singleton constellation (EventBus::get() et al.): tests construct their
/// own context, and no system reaches another through hidden global state.
///
/// Access pattern: `vlk::context()` returns the context of the frame in
/// progress (the Application sets it at loop entry and clears it after).
/// Headless tests set their own context with null members for the systems
/// they don't exercise.
struct VLK_API EngineContext {
    EventBus* events = nullptr;
    InputManager* input = nullptr;
    Window* window = nullptr;
    Renderer* renderer = nullptr;
    PhysicsWorld* physics = nullptr;
    AudioDevice* audio = nullptr;
    SceneManager* scenes = nullptr;
    ScriptHost* scripts = nullptr;

    /// Per-frame state (Application-owned).
    Node* sceneRoot = nullptr;      // engine root the scene tree hangs off
    float fixedDt = 1.0f / 60.0f;
    bool playing = true;            // editor play/pause gate
    double frameTime = 0.0;         // seconds, monotonic
};

/// The context of the frame in progress. Null between frames (accessors
/// below assert; debug builds fail loudly on use outside the loop).
EngineContext*& currentContext();
const EngineContext& context();

} // namespace vlk

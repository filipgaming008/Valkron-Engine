# Valkron Engine

A C++23 game/graphics framework with a node-based scene architecture,
attachable C++ scripts, an event-driven input system, a Vulkan-first
renderer, and data-driven serialization for scenes, assets and pipelines.

## Status

The framework is being rebuilt from the ground up (the old OpenGL 0.0.1
engine lives in git history under `043df30 Pre-rewrite snapshot`). See the
[rewrite plan](docs/rewrite-plan.md) for the target architecture.

Milestones:

- [x] 1. Core: logging, asserts, filesystem, StringId, EventBus, serializer (tree + JSON)
- [x] 2. Vulkan renderer foundation: context, swapchain, frame sync, demo pipeline
- [x] 3. Node system: hierarchy, attachable scripts, lifecycle, registries
- [ ] 4. Asset system + scene manager (manifests, changeScene, prefab instancing)
- [ ] 5. Physics (Jolt) with fixed-timestep integration
- [ ] 6. Modifiable render pipelines (JSON manifests + builder API)
- [ ] 7. Audio (miniaudio) + UI widget set
- [ ] 8. Signal graph (node-to-node wiring), docs, sample game polish

## Layout

```
engine/        the engine (shared library, namespace vlk)
  include/vlk/ public headers
  src/         implementation (all Vulkan/GLFW calls live here)
  vendor/      glfw, glm, stb, cgltf, json, gtest, volk, vma, miniaudio, jolt
  assets/      engine-builtin assets (shaders)
app/           sample application (Sandbox)
tests/         GoogleTest unit tests
```

## Building

Requires CMake 3.28+, Ninja, a C++23 compiler, and the Vulkan SDK headers
(`glslangValidator` is used to compile engine shaders).

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
```

Artifacts:

- `build/engine/libValkron.so` — the engine
- `build/bin/Sandbox` — sample app (assets copied next to it)
- `build/tests/ValkronTests` — unit tests (`ctest --test-dir build/tests`)

## Running the sample

```sh
./build/bin/Sandbox
```

Space cycles the triangle color through the input-action system
(`app/assets/actions.json`), Escape quits, closing the window quits.

## Core concepts

### Nodes and scripts

Everything in a scene is a `vlk::Node` in a parent/child tree. Behaviors
attach to nodes as `vlk::Script` subclasses. Both use the same lifecycle:

```cpp
class Player : public vlk::Node {
public:
    VLK_NODE_TYPE(Player, "Player")
    float speed = 4.0f;
    void vlkSerializeProperties(vlk::Serializer& s) override {
        Node::vlkSerialize(s);          // base data (name, enabled, scripts, children)
        s.field("speed", speed);        // your properties
    }
    void onUpdate(float dt) override { /* per-frame logic */ }
};

class BounceScript : public vlk::Script {
public:
    VLK_SERIALIZABLE_NAME("Bounce")
    float strength = 1.0f;
    VLK_SERIALIZABLE_FIELDS(strength)
    void onUpdate(float dt) override { /* node() gives the host */ }
};

// attach to any node:
playerNode->createScript<BounceScript>();
```

Standard lifecycle hooks (nodes and scripts):
`onStart` (entered an active tree) → `onUpdate(dt)` per frame →
`onPhysicsUpdate(fixedDt)` at the fixed rate → `onDestroy`.

### Events and input

All input flows through the typed `vlk::EventBus` — key presses, mouse
moves, window resizes, and named input actions:

```cpp
getBus().subscribe<vlk::KeyPressed>([](const vlk::KeyPressed& e) {
    return false; // true = consumed, stops other listeners
});

getInput().loadActionMap(vlk::Paths::assetPath("actions.json"));
// {"actions": { "jump": { "keys": ["Space"], "mouse": [] } }}
```

### Serialization

One reflection path backs JSON scenes, materials, action maps, save games:

```cpp
struct Weapon { int damage; VLK_SERIALIZABLE_FIELDS(damage) };
auto tree = vlk::serializeToTree(weapon);
std::string json = vlk::JsonSerializer::toJson(tree);
```

### Renderer

Vulkan-first behind an opaque facade (`vlk/Render/Renderer.hpp`); the
pipeline manifests and builder API land in milestone 6.

## License / dependencies

Vendored: GLFW (windowing), GLM (math), stb (images), cgltf (glTF),
nlohmann/json, googletest, volk (Vulkan loader), VMA (memory),
miniaudio (audio), Jolt (physics). All under their own licenses (MIT/zlib
family; see each `vendor/` directory).

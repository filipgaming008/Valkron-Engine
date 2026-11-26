# Valkron Engine

A C++23 game/graphics framework with a node-based scene architecture,
attachable C++ scripts, an event-driven input system, a Vulkan renderer,
Jolt physics, miniaudio audio, UI widgets, and data-driven serialization
for scenes, assets and pipelines.

## Status

The framework was rebuilt from the ground up (the old OpenGL 0.0.1 engine
lives in git history under `043df30 Pre-rewrite snapshot`).

Milestones:

- [x] 1. Core: logging, asserts, filesystem, StringId, EventBus, serializer (tree + JSON)
- [x] 2. Vulkan renderer foundation: context, swapchain, frame sync, demo pipeline
- [x] 3. Node system: hierarchy, attachable scripts, lifecycle, registries
- [x] 4. Scene system: JSON manifests, changeScene, prefab instancing
- [x] 5. Physics: Jolt integration, RigidBodyNode, fixed-timestep sync
- [x] 6. Modifiable render pipelines: JSON manifests + builder API, offscreen targets, post pass
- [x] 7a. Audio: miniaudio device, clip cache, AudioSourceNode
- [x] 7b. UI widget framework: Panel/Button/CheckBox/Slider/ProgressBar (logic + events; visual quads/text rendering pending)
- [x] 8a. Signal graph: node signals/slots, connections serialized in scenes
- [x] 8b. Docs refresh + sample polish
- [x] B. Editor shell: ImGui docking, hierarchy, serializer inspector, save/load, play/pause
- [x] B2. Lua scripting: ScriptHost, LuaScript nodes, error isolation, physics/signal bindings
- [x] C. Gizmos + viewport preview + editor fly camera + undo/redo + save-as
- [x] D. Text + quad rendering for game UI widgets (Label + widget painting)
- [x] A0. Cross-platform hardening: VALKRON_STATIC, MSVC conformance, CI matrix (linux+windows+asan)
- [x] ARCH. Modernization: EngineContext, renderer internals split, EngineSystem contract, lint/format
- [x] ED-1..5. Editor maturation: viewport picking, gizmo alignment, play/stop snapshots,
      scene tabs, asset browser + script editing, `.vproj` projects
- [x] ED-6..9. Second wave: scene-node demo geometry, physics play-sync, browser/tab/camera fixes,
      script tabs in viewport, Game window (multi-view renderer), hot-swappable editor icons

## Roadmaps

Dispatchable milestone specs (each file is self-contained for agent dispatch):

- [`docs/roadmap-ui.md`](docs/roadmap-ui.md) — UI-1…UI-5: the in-game widget
  system (layout containers, theming, visual richness, TextInput, menus)
- [`docs/roadmap-editor.md`](docs/roadmap-editor.md) — ED-1…ED-9 (complete)
  + the second-wave fix specs
- [`docs/roadmap-world.md`](docs/roadmap-world.md) — the forward pipeline:
  World & gameplay (ED-10…14), graphics modernization (ED-15…20), runtime
  systems (W-1…7), frameworks & shipping (C-1…8), and the finale — replacing
  ImGui with the engine's own dockable editor UI (D-1…5)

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
(`glslangValidator` compiles the engine shaders; CI builds without it skip
shader compilation).

**Linux**

```sh
sudo apt install ninja-build glslang-tools libx11-dev libxrandr-dev \
  libxinerama-dev libxcursor-dev libxi-dev libwayland-dev \
  libxkbcommon-dev libxkbcommon-x11-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
```

**Windows** (VS 2022 + [Vulkan SDK](https://vulkan.lunarg.com/))

```sh
git submodule update --init --recursive
cmake -S . -B build -DVALKRON_STATIC=ON
cmake --build build --config Debug
```

Windows builds the engine **static** by default (`VALKRON_STATIC=ON` — set
it OFF on Linux for the shared build). CI (`.github/workflows/ci.yml`)
builds and runs the headless test suite on both platforms on every push.

Artifacts:

- `build/engine/libValkron.so` — the engine
- `build/bin/Sandbox` — sample app (assets copied next to it)
- `build/bin/ValkronTests` — unit tests (`./build/bin/ValkronTests`)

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
        s.field("speed", speed);        // your properties (base data is
    }                                   // serialized by Node::vlkSerialize)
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

### Signals and slots

Nodes communicate through named signals/slots — and connections serialize
into scene files:

```cpp
button->connect(menu.get(), "pressed", "startGame");
// in a scene manifest:
// "connections": [{ "signal": "pressed", "to": "menu_controller", "slot": "startGame" }]
```

### Events and input

All input flows through the typed `vlk::EventBus` — key presses, mouse
moves, window resizes, and named input actions:

```cpp
getBus().subscribe<vlk::KeyPressed>([](const vlk::KeyPressed& e) {
    return false; // true = consumed, stops other listeners
});

getInput().loadActionMap(vlk::fs::Paths::assetPath("actions.json"));
// {"actions": { "jump": { "keys": ["Space"], "mouse": [] } }}
```

### Physics

Bodies are nodes: `vlk::RigidBodyNode` creates a Jolt body in `onStart`,
syncs its transform at the fixed rate, and removes it in `onDestroy`.
Declare them directly in scene files (`"shape"`, `"mass"`, `"velocity"`, ...).

### Audio

`vlk::AudioSourceNode` plays clips via the miniaudio-backed
`vlk::AudioDevice` (WAV/MP3/OGG/FLAC); clips are path-cached assets.

### UI

`vlk::WidgetNode` derives from `TransformNode`: anchor/offset-based layout,
hit-testing, focus, and widget state. Stock widgets: `Panel`, `Button`,
`CheckBox`, `Slider`, `ProgressBar` — all serialize into scenes and emit
signals (`"pressed"`, `"toggled"`, `"value_changed"`).

### Serialization

One reflection path backs JSON scenes, action maps, pipeline manifests and
save games:

```cpp
struct Weapon { int damage; VLK_SERIALIZABLE_FIELDS(damage) };
auto tree = vlk::serializeToTree(weapon);
std::string json = vlk::JsonSerializer::toJson(tree);
```

### Renderer

Vulkan behind an opaque facade (`vlk/Render/Renderer.hpp`). The render
pipeline is data: passes (scene/post) come from a JSON manifest
(`app/assets/render_pipeline.json`) or the `vlk::RenderPipelineBuilder`
API — insert, remove, and reorder passes without touching C++. Post
passes sample offscreen targets; the demo manifest chains scene →
vignette/tint post pass.

## License / dependencies

Vendored: GLFW (windowing), GLM (math), stb (images), cgltf (glTF),
nlohmann/json, googletest, volk (Vulkan loader), VMA (memory),
miniaudio (audio), Jolt (physics). All under their own licenses (MIT/zlib
family; see each `vendor/` directory).

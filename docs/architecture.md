# Architecture

This document states the module structure of the engine and the dependency
rules that keep it maintainable. These rules are enforced by review; new code
must follow them.

## Module map

```
engine/include/vlk/
  Core/         Defines, Log, Assert, FileSystem, StringId/Hash,
                EngineContext, EngineSystem
  Serialize/    Serializer (value tree + backends) — the single data path
  Event/        EventBus (typed, queued + immediate), EngineEvents
  Node/         Node hierarchy, Script, Signal, registries, TransformNode
  Scene/        SceneManager (load/change/defer, prefab instancing)
  Render/       Renderer facade, Camera, Mesh(+Loader), Texture, Material,
                MeshNode, RenderPipeline, UI text/UIRenderer
  Physics/      PhysicsWorld (Jolt behind pimpl), RigidBodyNode
  Audio/        AudioDevice (miniaudio behind pimpl), AudioSourceNode
  Lua/          ScriptHost, LuaScript (sol2 behind pimpl)
  UI/           WidgetNode + widgets (layout/input/signals/painting), Label
  Editor/       ImGui editor shell (hierarchy/inspector/viewport/gizmos)
  Application/  Application: owns systems, runs the loop
```

Internal implementation units live under `engine/src/**` and are never
included by anything outside their own module (`src/Render/Vulkan/*` is
private to the render module).

## Dependency rules

Direction of allowed `#include`s (top depends on bottom):

```
Application ─┐
Editor ──────┤
UI ──────────┼─► Render, Physics, Audio, Lua, Scene, Node, Event,
Lua ─────────┤    Serialize, Core
Physics/Audio┘
Node ──► Serialize, Event, Core          (never Render/Physics/Audio)
Core  ──► (nothing above it)
```

Hard rules:

1. **Core includes nothing above it.** No engine types in Core headers.
2. **Node stays simulation-only.** Nodes may serialize, emit signals, and
   tick — they must not include Render/Physics/Audio headers. Node *types*
   that bind to systems (RigidBodyNode, MeshNode, AudioSourceNode, widgets)
   live in their owning module and are registered as builtins by the
   Application.
3. **Render/Physics/Audio/Lua are pimpl facades.** No Vulkan, miniaudio,
   lua/sol2, or Jolt types in public headers. Internal units under `src/`
   own the third-party types.
4. **Editor is the only imgui consumer.** Gameplay/UI code must not include
   ImGui.
5. **The Serializer is the only persistence path.** Scene files, materials,
   action maps, pipeline manifests, save games — all through
   `Serialize`/`SerializeNode`/`JsonSerializer`. No ad-hoc JSON parsing.
6. **Everything reaches services through `EngineContext`.** No new
   singletons. The remaining static accessors (`EventBus::get` for the OS
   event stream, `UIRenderer::get` for the render hook) are documented
   exceptions; `PhysicsWorld::get()`/`ScriptHost::get()`/`AudioDevice::get()`
   resolve context-first and exist for headless-test compatibility.
7. **No `#ifdef _WIN32` outside `Core/` and CMake.** Platform divergence is
   contained in Core (and vendor code).

## The frame

```
Application::run()
  pollEvents ─► input.beginFrame ─► bus.dispatch
  fixedUpdate loop (fixedDt, gated by editor.playing):
      physics.step ─► node tree fixedUpdate ─► app onPhysicsUpdate
  node tree update ─► app onUpdate
  renderer.beginFrame ─► app onRender ─► MeshNode::renderTree ─►
      editor.render ─► endFrame (UI overlay under ImGui overlay ─► present)
  deferred: scene change ─► editor node ops
```

## Conventions

- `.clang-format` / `.clang-tidy` in the repo root; engine builds with
  warnings-as-errors in CI.
- Public headers: no third-party includes (glm allowed), pimpl for
  third-party-heavy systems.
- Every subsystem has headless tests (no GPU/window/audio required);
  renderer behavior is verified by running the Sandbox with validation
  layers and zero VUIDs.

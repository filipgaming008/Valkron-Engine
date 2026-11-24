# Valkron Engine

A framework-first game engine built with C++23, OpenGL 4.6, GLFW, GLAD, GLM, and
stb. The engine provides the infrastructure (window, input, renderer, scene/
entity/component model, asset manager, camera controller); your client project
provides the content and gameplay.

## Features

- **Renderer API abstraction** — `RendererId` opaque IDs, `RendererAPI` factory
  pattern, typed enums instead of magic GL constants in public headers.
- **Uniform buffers** — Camera and light data uploaded via std140 UBOs at
  binding points 0 and 1, avoiding per-draw uniform uploads.
- **Material system** — `Material` pairs a shader with `PipelineState` (depth,
  blend, cull) and uniform values. Text `.mat` and JSON `.mat.json` file formats
  for data-driven materials.
- **GpuMesh** — GPU-side mesh with VAO/VBO/IBO, per-vertex position/normal/UV/
  color layout.
- **Multi-format mesh loading** — OBJ (native parser), glTF 2.0 text and binary
  (via cgltf), PLY, STL. Extension-based dispatch via `Mesh::loadFromFile()`.
  FBX stub requires Assimp.
- **RenderPass / RenderTarget** — Framebuffer abstraction for multi-pass
  rendering (shadow maps, post-processing).
- **Typed render queue** — `RenderItem{Material*, GpuMesh*, model}` sorted by
  material sort key to minimize state changes.
- **Lighting** — `LightComponent` with directional/point/spot lights, Phong
  shading in the lit shader.
- **Entity parenting** — Parent-child hierarchy with transform inheritance.
  `TransformComponent` computes world matrices by walking the parent chain.
  Dirty flag propagation ensures children update when parents change. Scene
  manifests support `parent` directives (text and JSON).
- **Scene system** — Entity/Component model with lifecycle hooks, scene
  manifests (text `.scene` and JSON `.scene.json`), entity registry for
  factory-based serialization, parent-child hierarchy with active-state
  propagation.
- **Asset manager** — Typed cache with registered loaders for shaders, textures,
  meshes, and materials. Auto-dispatches by file extension.
- **Camera controller** — Orbit and Fly modes with mouse/keyboard input.
- **Testing** — GoogleTest harness (38 tests) gated behind
  `VALKRON_BUILD_TESTS`.

## Project layout

```
Valkron/                 engine shared library
  include/               public headers (no GL types)
    Renderer/            Camera, Shader, Texture, Mesh, Material, GpuMesh,
                         RenderPass, RenderTarget, RenderItem, UBOs, ...
    Scene/               Entity, Component, Scene, SceneManager, components
    Asset/               AssetHandle, AssetManager, BuiltinLoaders
    Application/         Application, Layer
    Core/                Core, Log, FileSystem
    Event/               Event types
    Input/               InputManager
    Window/              Window
  src/                   implementation files (GL calls live here)
  vendor/                glfw, glm, glad, stb, googletest, cgltf, nlohmann/json
  assets/                engine shaders and textures
App/                     sample application
  assets/                meshes, materials, scene manifests
  include/               sample entity types
  src/                   sample entities, scene, main
Tests/                   GoogleTest test files
docs/                    documentation
bin/                     build output
```

## Building

### Prerequisites

- CMake 4.2+
- C++23 compiler (clang 17+, gcc 13+, MSVC 2022+)
- Ninja (recommended)
- X11 or Wayland (Linux)

### Configuration

```bash
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
```

### Build

```bash
cmake --build build
```

### Run the sample app

```bash
./bin/src/App
```

The sample renders a rotating 3D cube lit by a directional light, viewed through
an orbit camera. Drag to orbit, scroll to zoom.

### Build and run tests

```bash
cmake -B build -G Ninja -DVALKRON_BUILD_TESTS=ON
cmake --build build
./bin/tests/ValkronTests
```

## Documentation

- [Framework Guide](docs/framework-guide.md) — application structure, layers,
  scene system, entity/component model, asset manager, building.
- [Renderer Architecture](docs/renderer.md) — API abstraction, UBOs, materials,
  GpuMesh, render passes, render queue, lighting, shader conventions.
- [Camera Controller](docs/camera-controller.md) — orbit and fly modes, input
  mapping.

## Key design decisions

- **No GL types in public headers.** All public APIs use `RendererId` and typed
  enums; `glad/gl.h` is only included in `.cpp` files.
- **UBOs over per-draw uniforms.** Camera and light data are in UBOs, so shaders
  reference them via `layout(std140, binding = N)` blocks.
- **Data-driven materials.** Materials are loaded from `.mat` or `.mat.json`
  files, not hardcoded. The loader resolves shaders and textures through the
  asset manager and auto-dispatches by extension.
- **Multi-format mesh loading.** `Mesh::loadFromFile()` dispatches by extension
  to the appropriate parser (OBJ, glTF, PLY, STL). No need to call format-
  specific loaders directly.
- **Entity parenting with transform inheritance.** `setParent()` creates a
  parent-child hierarchy. `TransformComponent::getModelMatrix()` walks the
  parent chain to compute world matrices. Dirty flags propagate to children.
- **Typed render queue.** The old lambda-based `submit()` path is removed.
  `RenderItem` is sorted by material key for efficient batched drawing.
- **Framework-first.** Engine code stays generic; sample/game logic lives in
  `App/`.

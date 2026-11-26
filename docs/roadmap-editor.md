# Editor Maturation — Milestone Specs (ED-1 … ED-5)

This document is the complete, self-contained spec for the editor maturation
milestones. Each milestone section can be handed to an implementing agent on
its own: read the "Context" block + the milestone section + "Global
constraints" and everything needed is here.

---

## Context (read this regardless of milestone)

**Engine**: C++23, namespace `vlk`, shared library `Valkron` built by
`engine/CMakeLists.txt` (globs `engine/src/**.cpp`), sample app target
`Sandbox` from `app/`, tests `ValkronTests` from `tests/` (GoogleTest, run
`./build/bin/ValkronTests`). Vulkan via volk; physics via Jolt; audio via
miniaudio; scripting via Lua/sol2; editor via ImGui (docking branch).

**Configure** (SCANS_FOR_MODULES=OFF dodges a ninja 1.13.2 dyndep bug — keep it):

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_SCAN_FOR_MODULES=OFF
cmake --build build
./build/bin/ValkronTests       # 91 tests must stay green
cd build/bin && ./Sandbox      # editor + scene; DISPLAY available
```

**Key files**:

| Area | Files |
|------|-------|
| Editor | `engine/include/vlk/Editor/Editor.hpp`, `engine/src/Editor/Editor.cpp` |
| Renderer | `engine/include/vlk/Render/Renderer.hpp` (public facade, Vulkan-free), `engine/src/Render/Renderer.cpp` (frame loop: beginFrame/endFrame, ImGui + UI overlay hooks), `engine/src/Render/Vulkan/{RenderDevice,PassGraph,ResourceRegistry,UploadPool,Swapchain,FrameResources,GraphicsPipeline,OffscreenTarget,DepthImage,VkResult}.{hpp,cpp}` |
| Camera/Mesh/Texture | `engine/include/vlk/Render/{Camera,Mesh,MeshLoader,MeshNode,Texture,Material,RenderPipeline}.hpp` |
| Scenes | `engine/include/vlk/Scene/SceneManager.hpp` |
| Nodes | `engine/include/vlk/Node/{Node,TransformNode,Script,Signal,NodeTypeRegistry}.hpp` |
| Serializer | `engine/include/vlk/Serialize/{Serialize,JsonSerializer}.hpp` |
| Physics | `engine/include/vlk/Physics/PhysicsWorld.hpp` (`raycast(from, to) -> optional<RayHit{bodyId, position, normal, fraction}>`) |
| App | `app/src/main.cpp` (sandbox demo), `app/assets/scenes/sandbox.scene`, `app/assets/render_pipeline.json` |
| UI widgets | `engine/include/vlk/UI/{Widget,Text,UIRenderer}.hpp` |
| Context | `engine/include/vlk/Core/EngineContext.hpp` (`vlk::currentContext()`, members: events/input/window/renderer/physics/audio/scenes/scripts, sceneRoot, playing) |

**Architecture rules** (enforced by review, see `docs/architecture.md`):
core includes nothing above it; Node stays simulation-only (system-bound node
types live in their module); third-party types stay in pimpl TUs; Editor is
the only ImGui consumer; serializer is the only persistence path; platform
`#ifdef`s only in Core/CMake.

**Conventions**: 4-space indent, `} // namespace vlk` comments, `VLK_LOG_*`
logging, `VLK_ASSERT`/`VLK_VERIFY`/`VLK_PANIC`, public headers
third-party-free (glm allowed), pimpl for third-party-heavy classes.

---

## Global constraints (every milestone)

1. **Behavior/verification bar**: build green; **all existing tests stay
   green without editing existing tests**; Sandbox runs 5+ s with **zero
   VUIDs** (`grep -c VUID` on the sandbox log); graceful shutdown
   ("Editor shut down" → "Vulkan renderer shut down" → "GLFW terminated").
2. **Never commit.** Report deviations + the exact "integration lines" (any
   one-or-two-line edits outside your owned files) for the integrator.
3. **File ownership is exclusive** — touch only files listed in your
   milestone (plus explicitly sanctioned surgical edits).
4. Public headers stay Vulkan/ImGui/Jolt/lua-free (pimpl or opaque handles).
5. New tests are welcome when headless-able; name them
   `tests/Ed<X>Tests.cpp` and report the filename for `tests/CMakeLists.txt`
   registration (integrator owns that file).

---

## ED-1 — Viewport picking + gizmo positioning

**Goal**: click objects in the scene preview to select them; gizmos render
exactly aligned with the preview image and behave visually correctly.

### Root-cause notes (from user reports)
- Gizmos are drawn at the *panel* rect, but the preview image is
  **letterboxed inside the panel** — so gizmos appear offset/mis-scaled.
  Fix: compute the exact image sub-rect each frame and use it for
  `ImGuizmo::SetRect` (and for any click→pixel mapping).
- If axis directions still look inverted after rect alignment, audit the
  projection convention: the engine flips `proj[1][1] *= -1` (Vulkan
  top-left framebuffer). ImGuizmo draws into ImGui's y-down screen space via
  proj*view projection — work through the expected sign; the fix is at most
  one matrix tweak at the gizmo boundary (e.g. flip proj for gizmo draw
  only). Verify empirically with screenshots: gizmo axes must visually match
  world axes (red=X, green=Y, blue=Z as ImGuizmo renders them).

### Viewport picking
- Map mouse position in the Viewport panel → preview-image pixel via the
  letterbox rect → NDC → ray from the **active camera** (the same camera
  whose view/proj rendered the preview — `Renderer::activeCamera()`).
- Resolution order:
  1. `PhysicsWorld::raycast(from, to)` (uses the frame `EngineContext`'s
     physics; guard null) → hit body → map `bodyId` to node by walking the
     scene tree for the `RigidBodyNode` whose `bodyId()` matches.
  2. Fallback: CPU triangle picking over loaded meshes — for each
     `MeshNode` (and any node with a cached mesh), intersect the ray
     (transformed into local space) against the mesh's triangles
     (Möller–Trumbore; meshes are small). Closest hit wins; return the node.
  3. Miss → clear selection (or keep, if Shift held — pick your default and
     document it in the panel hint).
- Click = left mouse press+release inside the image rect without dragging
  (don't fight gizmo drags: skip picking when `ImGuizmo::IsUsing()` or when
  a drag threshold is exceeded).
- Selecting highlights the node (hierarchy syncs; inspector shows it).

### Owned files
`engine/src/Editor/*`, `engine/include/vlk/Editor/*`,
`engine/src/Render/Renderer.cpp` + `.hpp` (surgical, if picking needs a
helper), `app/src/main.cpp` (only if a call signature changed).

### Verification
- Sandbox: click each object in the preview → correct selection (hierarchy +
  inspector update); click empty space → expected behavior; gizmo sits exactly
  on the selected object and its axis arrows visually match world axes;
  translate-drag moves the object along the axis under the cursor; rotate
  behaves sensibly. Screenshots for the report. Zero VUIDs, 91+ tests green.

---

## ED-2 — Play / Stop (scene snapshot semantics)

**Goal**: replace the Playing checkbox with ▶ Play / ⏹ Stop buttons using
editor-standard semantics: **playing never permanently edits the scene —
Stop restores the pre-play state** (user confirmed: edits made during play
are discarded on stop).

### Design
- Toolbar (top of viewport): `▶ Play` (or `⏸ Pause` while playing) and
  `⏹ Stop`. State in Editor: `PlayState { Stopped, Playing, Paused }`.
- On **Play** (from Stopped): serialize the current scene root to a
  `SerializeNode` snapshot (`vlk::serializeToTree`-style via the node's
  `vlkSerialize`), store it + the scene path, set state Playing, enable
  simulation (the existing `playing` gate in Application).
- On **Stop**: destroy the current scene tree and **rebuild** it from the
  snapshot (registry-create root by stored type, `vlkSerialize` load,
  re-attach to the engine root, resolve pending connections). Restore
  `setPlaying(false)`. This must work for the ACTIVE tab (ED-3 extends this
  per tab — structure the snapshot as `{scenePath, rootType, tree}` ready
  for reuse).
- **Pause** (between Play and Stop): freeze simulation ticks, keep rendering
  + editing. Pause → Play resumes; Stop always restores.
- While playing: keep editing allowed (inspector edits affect the live run —
  they are discarded on Stop). Disable structural ops (delete/reparent) or
  allow them with a "changes are discarded on Stop" hint — pick one, document.
- Edge: Play when no scene loaded → disabled button. Play twice → no-op.
  Stop while stopped → no-op.

### Owned files
`engine/src/Editor/*` + `engine/include/vlk/Editor/*`, `app/src/main.cpp`
(toolbar hook if needed), `engine/src/Application/Application.cpp` +
`.hpp` (surgical: replace the editor `playing()` bool with a
`PlayState`-shaped query — keep the loop's gate logic equivalent).

### Verification
Headless-safe tests (`tests/Ed2Tests.cpp`): snapshot→mutate→restore round
trip (node positions/script fields/connections restored exactly; registry
drives re-creation). Sandbox: play (crate falls), stop (crate back at start),
play again (falls again), pause (frozen mid-air), stop (restored). Zero
VUIDs, tests green.

---

## ED-3 — Scene tabs (multiple open scenes)

**Goal**: work on multiple scenes simultaneously with switchable tabs.

### Design
- `SceneManager` grows from single-scene to a tabbed model:
```cpp
struct VLK_API SceneTab {
    std::shared_ptr<Node> root;             // detached or attached tree
    std::filesystem::path path;             // source file (may be empty for untitled)
    bool dirty = false;
    std::string title() const;              // file stem + " ●" when dirty
};
// SceneManager API (replaces currentScene()-centric usage):
int openScene(const std::filesystem::path& path);   // returns tab index; -1 on failure
int createScene(std::string_view rootType = "TransformNode", std::string_view name = "untitled");
void closeScene(int index);                          // may prompt via callback (editor owns prompting)
void activateScene(int index);                       // attach to engine root, detach others
SceneTab* tab(int index); SceneTab* activeTab();
int tabCount() const; int activeIndex() const;
void markDirty(int index);
```
- **Only the active tab is attached to the engine root** (simulated +
  rendered); switching detaches the previous tree (keeps it alive in the
  tab) and attaches the new one. Node trees survive detach/attach (started_
  cascades run on attach — verify transform caches stay coherent).
- `loadScene(path)` and `changeScene(path)` keep working as
  openScene+activate for backward compatibility (Application + tests use
  them).
- **Undo stacks become per-tab** (move the editor's command stack into the
  tab struct or key it by tab index — editor's choice, report it).
- Editor: tab bar at the top (ImGui TabBar; middle-click close, close
  button with unsaved prompt: Save / Don't Save / Cancel modal), per-tab
  dirty tracking on: gizmo drags, inspector edits, any property apply.
- Play/Stop (ED-2) snapshots the active tab; switching tabs while playing
  → stop first (or per-tab play state — simplest: switching tabs stops
  playback; document).
- Scene switching must keep: camera re-bind (main.cpp re-sets the scene
  camera each frame — verify it handles the tab switch, fixing any dangling
  camera on close).

### Owned files
`engine/src/Scene/*` + `engine/include/vlk/Scene/*`, `engine/src/Editor/*`
+ `.hpp`, `engine/src/Application/Application.cpp` (surgical),
`app/src/main.cpp` (surgical). Tests: `tests/Ed3Tests.cpp` (tab open/close/
activate/dirty; backward compat of loadScene; play-snapshot per tab).

### Verification
Tests + sandbox: open two scenes as tabs, switch (each renders its own
tree), edit one (dirty dot), close with prompt, zero VUIDs, graceful
shutdown, tests green.

---

## ED-4 — File browser (bottom-left) + script editor tabs

**Goal**: browse the asset root; open scenes as tabs; **edit Lua scripts
in-editor with save** (user confirmed: full edit with save).

### Design
- **Browser panel** (docked bottom-left, below Hierarchy): recursive tree of
  `Paths::base()/assets/` (folders: scenes/, meshes/, textures/, materials/,
  scripts/, audio/, fonts/). Filter text box. Refresh button (+ auto-refresh
  via directory mtime polling at 2 Hz — no hot-reload promises).
- Rows: folder/file icons (text glyphs fine), size. Double-click / Enter:
  - `.scene` → `SceneManager::openScene` (new tab, ED-3)
  - `.lua` → **script tab**: new editor tab kind (same tab bar as scenes or
    a separate "Scripts" tab group — pick one, document) with
    `ImGui::InputTextMultiline`, Save (Ctrl+S / button) writing the buffer to
    the file, dirty tracking, monospace-ish font (scale the default font or
    note that a monospace bake is future work). Syntax highlighting NOT in
    scope.
  - `.png/.jpg` → thumbnail preview popup/panel (see renderer hook below)
  - `.gltf/.obj/...` → info (mesh name/counts) — read-only for now
  - other → no action
- **Texture preview hook**: extend the renderer's editor exposure with
  `bool getTextureView(std::string_view assetPath, OffscreenViewInfo& out)`
  mirroring `getOffscreenView` (Texture registry already has views/samplers;
  cache + generation invalidation like the preview). Editor uses
  `ImGui_ImplVulkan_AddTexture` to display.
- Script tab lifecycle: closing with unsaved changes → prompt modal. Saving
  a script triggers NO auto-reload of running LuaScripts in this milestone
  (document); (LuaScript instances re-read on scene reload/play).

### Owned files
`engine/src/Editor/*` + `.hpp`, `engine/src/Render/Renderer.cpp` + `.hpp`
(surgical: getTextureView), `app/src/main.cpp` (surgical only if needed).
Tests: `tests/Ed4Tests.cpp` (headless: browser file listing logic over a
temp dir with nested folders + filter; script buffer save/load round trip
via the editor's file I/O helpers exposed testably).

### Verification
Tests + sandbox: browse real assets, open a second scene from the browser
as a tab, edit a .lua file and save (verify file content on disk), preview a
texture, zero VUIDs, tests green.

---

## ED-5 — Project save/load

**Goal**: `.vproj` project files persisting the whole working session.

### Design
- `vlk::Project` (editor module, `engine/src/Editor/Project.cpp` +
  `engine/include/vlk/Editor/Project.hpp`), serialized via the Serializer:
```cpp
struct VLK_API ProjectData {
    std::string name = "Untitled Project";
    std::vector<std::string> openScenes;   // asset-relative paths, tab order
    int activeScene = 0;
    std::vector<std::string> recentProjects;
    VLK_SERIALIZABLE_FIELDS(name, openScenes, activeScene, recentProjects)
};
```
- File menu: **New Project**, **Open Project...** (browser filtered on
  `.vproj`), **Save Project**, **Save Project As...** (modal path input).
  Project path stored; title bar shows `name — project.vproj`.
- Open Project: closes current tabs (with prompts), reads the file, opens
  each scene as a tab, activates the stored active index.
- Save Project: writes the current tab list/active/name. Also updates
  `recentProjects` (persisted in the project file + a recents submenu).
- `.vproj` files live anywhere browsable (typically the project root —
  `Paths::base()` default in the browser).
- Dirty semantics: closing the app with unsaved scenes/project → prompt
  (reuse ED-3/ED-4 modals). Document what counts as dirty.

### Owned files
`engine/src/Editor/*` + `.hpp`, `app/src/main.cpp` (surgical). Tests:
`tests/Ed5Tests.cpp` (headless: project serialize/deserialize round trip,
tab-restore sequencing against a temp dir with two scene files).

### Verification
Tests + sandbox: create project with two open scene tabs → save → quit →
relaunch → open project → both tabs restored with correct active; zero
VUIDs; tests green.

---

## Suggested execution order

```
ED-1 (picking + gizmo fixes)  →  ED-2 (play/stop)  →  ED-3 (tabs)
   →  ED-4 (browser + script tabs)  →  ED-5 (project files)
```
Each milestone lands as its own commit after integrator verification.

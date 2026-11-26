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

---

# Second wave — user-reported issues (ED-6 … ED-9)

Shipped-state summary of ED-1..ED-5 (context for these specs): viewport picking
+ gizmo alignment landed; Play/Pause/Stop with snapshot restore (`PlaySnapshot`
in `engine/include/vlk/Editor/PlaySnapshot.hpp`, per-tab `playSessions` keyed by
stable tab id, stop restore deferred to the frame boundary in
`applyPendingNodeDestruction`); tabbed `SceneManager` (`SceneTab{root, path,
dirty, id, rootType, suspendedTree}`, serialize-on-suspend, per-tab undo in
`Impl::tabUndo`); asset browser (`AssetBrowser` model + `drawBrowserPanel`,
script tabs sharing the top tab bar, `Renderer::getTextureView` +
`OffscreenViewInfo{imageView, sampler, generation}`); `.vproj` projects
(`Project`/`ProjectData`, File menu actions, session-shape dirty tracking).

---

## ED-6 — Bug-fix batch (demo nodes, play-stale-body, browser UI, tab clicks, camera)

### ED-6.1 — Demo geometry becomes scene nodes (user item 1)
The sphere/cube/floor in the viewport are drawn by `app/src/main.cpp`
`onRender` via direct `renderer.drawMesh` calls (legacy pre-MeshNode demo
path): the falling crate + floor are RigidBodyNodes whose VISUALS live in
main.cpp, and the sphere is a raw static draw with no node at all — invisible
to the hierarchy, unpickable, uneditable.
**Fix**: migrate all demo visuals into `app/assets/scenes/sandbox.scene` as
scene nodes; strip the direct draws from main.cpp:
- crate: keep RigidBodyNode "crate"; add a MeshNode child (mesh
  "meshes/unit_box.gltf") so the visual follows the body transform;
- floor: keep the static RigidBodyNode "floor"; MeshNode child with a plane
  mesh (add `app/assets/meshes/unit_plane.gltf` — generate it the same way
  unit_box.gltf was made, or write the OBJ by hand: two triangles);
- sphere: REMOVE the sphere marker (no sphere mesh asset exists; writing an
  exporter is out of scope — note it in the report);
- main.cpp keeps: action map, scene load, camera bind, editor attach, and the
  `next_color` action is REMOVED (materials are edited live in the inspector
  now — delete crateMaterials_/checker procedural texture/direct draws and the
  Space-cycle subscription).
Verification: hierarchy shows crate/floor (+mesh children), every visible
object is click-selectable in the viewport, gizmos attach to them, sandbox
still runs clean.

### ED-6.2 — Play must run from the CURRENT edited state (user item 2)
**Root cause (confirmed by code read)**: `RigidBodyNode::onStart` creates the
Jolt body from the node transform ONCE at scene load (trees start when loaded,
even while stopped). Pre-play edits move the NODE but never the BODY
(`onPhysicsUpdate` body→node sync only runs during steps). First play steps
physics from the stale load-time body pose; Stop destroys the tree, the
rebuilt tree re-creates bodies from current transforms — hence "correct only
on the second run".
**Fix**: one-shot node→body sync when a play session starts (and it must cover
statics: a moved floor collider has the same staleness):
- `RigidBodyNode::syncBodyFromNode()` — set the body pose from the current
  node transform (needs a `PhysicsWorld::setBodyPose(id, pos, rot)` or
  existing teleport API); guard invalid bodies/world.
- Editor::play() (after the snapshot capture) walks the active tree and calls
  it on every RigidBodyNode — dynamic AND static.
Verification (debug hook, log-verified): move the crate via gizmo pre-play →
Play → first logged sim position starts from the MOVED pose; play→edit→stop
round trip unaffected; second-run/first-run behavior now identical.

### ED-6.3 — Assets panel interaction fixes (user item 3, "dropdown for assets")
The report is ambiguous (no repro given) — AUDIT the whole path and fix what
is broken:
- Browser rows: the size column uses `SameLine`+`SetCursorPosX` INSIDE a
  TreeNode row — verify it doesn't break the row's click/hover/arrow hit
  areas (rework to a clean two-column child or right-aligned end-item if so).
- Verify: folder expand/collapse arrows, double-click open, Enter-open, filter
  (typing then Enter must NOT open — WantTextInput gate), 2 Hz refresh while
  collapsed/expanded.
- File > "Open Project..." raises the Assets panel filtered on `.vproj` —
  verify it actually RAISES + FOCUS + FILTERS (if the panel is docked away or
  collapsed this looks like nothing happened; make it visible + focused).
- "Open Recent Project" with empty recents must show a disabled "(none)"
  placeholder, not an empty submenu.
- Add a right-click context menu on browser rows: Open / Show in Explorer is
  out of scope — just Open + Copy Path (clipboard via Window if trivially
  available, else skip + note).
Report exactly which of these were actually broken + the fixes.

### ED-6.4 — Top tab-bar click switching (user item 4, first half)
Scene tabs switch only via the Assets panel today; top-bar clicks don't
activate. ED-5 switched activation to `IsItemClicked` on `BeginTabItem` —
diagnose why clicks still don't activate (instrument IsItemClicked firing;
check the bar's window/hit region, the queued `activateTab` boundary op, and
whether `SetSelected`/script-selection suppression starves the engine-side
activation). Fix activation so a left-click on a scene tab switches scenes;
keep the close X + middle-click + dirty-prompt flow intact. Prove via the
debug hook + a synthetic click (ImGui can be driven: `ImGui::SetNextWindow`
no — use the existing hook grammar to log activation attempts; extend the
hook with a `clicktab:N` action that synthesizes the same code path the click
takes).

### ED-6.5 — Camera: remove the Fly checkbox, scene camera is active (user items 5 + 6a)
- DELETE the "Fly camera" checkbox from the toolbar; fly controls are ALWAYS
  available while the viewport is hovered (existing gesture: RMB-look +
  WASD/QE + wheel dolly — see `updateEditorCamera`).
- Camera selection rule (replaces useEditorCamera): the preview renders from
  the scene's CameraNode when one exists, else the editor-owned camera. Fly
  input moves the ACTIVE (bound) camera — scene camera included (it becomes
  dirty when moved; that is expected and visible). The editor camera inherits
  the active camera's pose when it becomes active (existing
  `editorCameraInitialized=false` path).
- `useEditorCamera` becomes internal "is the editor camera currently bound"
  state (true when no scene camera exists, and during play — see ED-8), not a
  user toggle. Keep `setUseEditorCamera` only if still referenced; remove if
  dead.
Verification: no checkbox; with the sandbox camera present the preview is the
scene camera's view; WASD+RMB moves it (hierarchy camera node follows, dirty
dot); delete the camera → editor camera takes over seamlessly.

### Owned files (ED-6)
`engine/src/Editor/*` + `.hpp`, `engine/src/Physics/RigidBodyNode.cpp` +
`engine/include/vlk/Physics/RigidBodyNode.hpp` (sync method),
`engine/src/Physics/PhysicsWorld.cpp` + `.hpp` (pose API if missing),
`app/src/main.cpp`, `app/assets/scenes/sandbox.scene`,
`app/assets/meshes/*` (new plane asset), `tests/Ed6Tests.cpp` (headless:
body-sync on play — create world+node, move node, sync, assert body pose).
Do NOT touch tests/CMakeLists.txt (report the line).

---

## ED-7 — Script tabs move into the viewport (user item 4, second half)

Scripts must NOT be top-level tabs. The Viewport window becomes a tab
container: `[Scene] [Script: foo.lua] [Script: bar.lua]` (inner
`BeginTabBar`), plus a "Scripts" dropdown (BeginMenu in the viewport window
content corner or a `+` button) that lists open scripts (Selectable), a
browsable open action (via the Assets panel), and a Close for the current
script. The Scene tab shows the preview image + gizmos; picking/gizmo input
is only live while the Scene tab is selected (gate `updateViewportPicking` +
gizmo drawing + fly input on it). The top bar returns to SCENE tabs only.
Keep: dirty dots on script tab labels, Save (Ctrl+S), close-with-unsaved
prompt, queued boundary ops.
Owned files: `engine/src/Editor/*` + `.hpp`. Verification: script opens into
the viewport tab group, menu switches between scripts, scene input dead while
a script tab is selected, tests + sandbox clean.

---

## ED-8 — Game view window on Play (user item 6b)

When Play starts, a separate **Game window** pops up showing the scene
camera's view; the editor viewport stays independent (its own camera view).
Two parts:

### ED-8.1 — Named views in the renderer (multi-view)
The pass graph renders the scene ONCE with one camera UBO today. Add named
views: each `kind: "scene"` pass may declare `"view": "game"` (default) or
`"editor"`; each view owns a camera UBO slice + descriptor set + bound
CameraNode. Facade: `setCamera(node)` binds the GAME view; new
`setEditorCamera(node)` binds the editor view. Default pipeline (no JSON
change): single "game" view — the editor preview keeps rendering it (with
whatever camera is bound), so nothing else breaks. With a second target
("game_color") + a second scene pass declared in
`app/assets/render_pipeline.json`, the scene renders TWICE per frame (game
view → game_color; editor view → scene_color). Post pass inputs unchanged
(swapchain still composites the editor view).
- During play: editor viewport = editor camera view; game target = scene
  camera view. Stopped: preview = active camera (ED-6.5 rule) bound to BOTH
  the editor and game views (game window hidden when stopped anyway) —
  simplest: when stopped, the game view binds the same active camera.
- No scene camera: game view falls back to the editor camera (the Game
  window mirrors the editor view; document in the window).

### ED-8.2 — The Game window (ImGui multi-viewport)
Enable `ImGuiConfigFlags_ViewportsEnable` (+ the platform window-attach
flags) in the editor's ImGui init and verify the vendored 1.93.1
imgui_impl_glfw + imgui_impl_vulkan support the multi-viewport platform
pipeline with the existing renderer init (the Vulkan backend manages
per-viewport swapchains when given the render-pass/device info — check the
backend headers; the render loop must call the platform_NEWFRAME for
viewports and RenderDrawData per viewport as the backend requires).
On Play: `ImGui::Begin("Game")` positioned OUTSIDE the main window bounds
(right of it) so the viewport system materializes it as a real OS window;
content = the game_color view via ImGui_ImplVulkan_AddTexture (letterboxed,
ED-4 preview pattern). On Stop: window closes. If multi-viewport proves
unusable with this renderer (validation errors / backend gaps), FALL BACK to
an in-editor undockable-by-default Game panel docked next to the viewport and
document the fallback + reason in the report.
Owned files: `engine/src/Render/*` + internal Vulkan units (surgical, views),
`engine/src/Editor/*` (window + camera routing), `app/assets/render_pipeline.json`,
`engine/include/vlk/Render/Renderer.hpp` (setEditorCamera only).
Verification: play → game window pops out (screenshot), editor viewport keeps
orbiting independently, zero VUIDs incl. the second view, resize tolerable
(letterbox), stop → window closes, 149+ tests green.

---

## ED-9 — Editor icon placeholders (user item 7)

A hot-swappable icon set for editor UI elements, rendered as images when
available, text-glyph fallback otherwise:
- Manifest `app/assets/editor/icons.json` (serializer/JSON): semantic name →
  asset-relative PNG path + display size. Names: `play`, `pause`, `stop`,
  `folder`, `folder_open`, `file_scene`, `file_lua`, `file_texture`,
  `file_mesh`, `file_audio`, `file_font`, `file_project`, `file`, `camera`,
  `mesh`, `save`, `refresh`. Ship SIMPLE PLACEHOLDER PNGs (16x16 or 24x24
  solid-color shapes — generate programmatically once into the asset dir) so
  replacement is a file overwrite (hot swap; a "Reload Icons" action in Help
  re-reads the manifest + textures).
- Editor IconCache in `engine/src/Editor/` (ImGui/Vulkan in the .cpp only):
  name → {descriptor set, epoch} using `Renderer::getTextureView` (ED-4
  pattern: epoch-invalidated re-wrap; missing file → text fallback).
- Apply: transport toolbar buttons (icon + tooltip), browser rows (replaces
  `[D]`/`[F]`), script/scene tab labels can't take images inline (ImGui
  limits) — leave tabs as text, mesh info panel, viewport Scripts menu (ED-7).
Owned files: `engine/src/Editor/*` + `.hpp`, `app/assets/editor/*` (new).
Tests: manifest load/fallback logic headless (`tests/Ed9Tests.cpp`).
Verification: icons render in the toolbar + browser; overwrite a placeholder
PNG + Reload Icons → new image appears; delete a PNG → text fallback; zero
VUIDs; tests green.

---

## Second-wave execution order

```
ED-6 (bug-fix batch)  →  ED-7 (script tabs in viewport)  →  ED-8 (game window)  →  ED-9 (icons)
```
ED-6 first (correctness), ED-8 is the heaviest (renderer multi-view), ED-9 is
cosmetic and lands last.

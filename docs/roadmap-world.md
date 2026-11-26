# World & Gameplay Wave — Milestone Specs (ED-10 … ED-14)

Dispatchable spec for the node/physics/inspector wave. Companion to
`docs/roadmap-editor.md` (same conventions, same Context, same Global
constraints — read those sections there first). This wave runs AFTER the UI
milestones (UI-1…UI-5 in `docs/roadmap-ui.md`); test counts cited below are
pre-UI-wave numbers and will have moved — the bar is always "all existing
tests green without editing them".

---

## Context addendum (what this wave builds on)

Node system state (post ED-1…ED-9, all committed):
- `TransformNode` (engine/include/vlk/Node/TransformNode.hpp): `Transform
  local` (position/quaternion/scale), lazily-cached `worldMatrix()`
  (composes ancestors correctly), `invalidateTransform()` cascades,
  euler-degree serialization.
- `RigidBodyNode` (engine/src/Physics/RigidBodyNode.cpp): Jolt body created in
  `onStart` from **`local.position/rotation` (parent-relative — the bug this
  wave fixes)**; `onPhysicsUpdate` copies body pose back into `local`
  (body→node sync only, during physics steps); `syncBodyFromNode()` (ED-6
  play-fix) copies node→body from `local` too; statics skip sync entirely.
- `PhysicsWorld` (engine/src/Physics/PhysicsWorld.cpp): createBody/destroyBody
  from `RigidBodyDesc{shape, halfExtents, radius, mass, kinematic, position,
  rotation, velocity}`, `setBodyPose(id, pos, rot)` (ED-6), raycast, fixed
  60 Hz step gated by the playing state.
- Node types registered: TransformNode, CameraNode, MeshNode, RigidBodyNode,
  AudioSourceNode + UI widgets (Panel/Button/CheckBox/Slider/ProgressBar/
  Label). The mesh shader (`engine/assets/shaders/mesh.frag`) has ONE baked
  directional light (per-vertex `vLightDir`, hardcoded light color).
- Inspector: serializer-driven (fields render from `vlkSerializeProperties`),
  gizmo integration, per-tab undo, dirty marking. Reparent exists as a
  menu-driven pending op (`Impl::PendingOp::Kind::Reparent`). No duplicate,
  no hierarchy search, no drag-drop, no multi-select.
- IconCache (ED-9) exists with `camera`/`mesh` manifest entries currently
  unused by any slot.

---

## ED-10 — Physics transform composition (child bodies under parents)

**Goal**: a RigidBodyNode ANYWHERE in the tree behaves correctly — spawns at
its composed world pose, collides, and syncs back without fighting ancestors.
This is the user's headline complaint ("if we have a rigid body as a child
node it should also collide").

### Root cause (confirmed)
`RigidBodyNode` is the only node family ignoring ancestor transforms:
onStart seeds the body from parent-relative `local`; onPhysicsUpdate writes
body poses into `local` (fighting the parent); scale never reaches the
collider. Rendering nodes compose correctly via `worldMatrix()`.

### Design
- **World-pose helpers** on TransformNode: `glm::vec3 worldPosition()`,
  `glm::quat worldRotation()` exist (via matrix decomposition) — add
  `setWorldPosition / setWorldRotation` (recompute local =
  `parentWorld⁻¹ · world`) if not present. Guard null/root parents.
- **onStart**: body pose = composed WORLD position/rotation. Collider extents
  scale by the world scale (uniform-scale assumption: use the mean of the
  three world-scale components per axis-pair — document that non-uniform
  scale under rotation is approximated; every engine does some variant of
  this). `RigidBodyDesc` gains nothing — compute before createBody.
- **Dynamic bodies** (body→node): onPhysicsUpdate writes the body pose as the
  node's WORLD pose: `setWorldPosition/setWorldRotation` (local recomputed
  against the parent). Under a non-transformed parent this is identical to
  today's behavior (verify no test regression).
- **Kinematic/static bodies** (node→body): sync EVERY FRAME from the node's
  world pose (kinematics follow animated parents → moving platforms; statics
  follow editor drags). Kinematic velocity for platform carry: compute
  per-frame delta and feed Jolt's kinematic target (check the Jolt 5.7 API —
  `SetLinearAndAngularVelocity` vs motion-quality char movement; simplest
  correct v1: teleport kinematics via setBodyPose and document that
  platform-carry of riders needs the velocity path — add it if cheap).
- **syncBodyFromNode** (play-start sync, ED-6): world-pose version — a moved
  child body spawns its collider at the right spot on Play.
- **Serialization unchanged**: `local` remains the file format (world poses
  are derived). Round-trip test proves it.
- **known TODO resolved**: the "TODO(milestone-6+): compose with transformed
  ancestors" comment in onPhysicsUpdate is closed by this work.

### Owned files
`engine/include/vlk/Node/TransformNode.hpp` (+world setters),
`engine/src/Physics/RigidBodyNode.{cpp}` + `.hpp`,
`engine/src/Physics/PhysicsWorld.{cpp}` + `.hpp` (if the kinematic-velocity
path needs new API), `tests/Ed10Tests.cpp`.

### Verification
Headless: body under translated+rotated parent spawns at the composed world
pose (assert via PhysicsWorld::position after create); dynamic body under a
moving kinematic parent syncs; scaled parent scales collider extents (drop a
dynamic sphere onto a 2x-scaled floor — rest height differs correctly);
local-serialization round trip; existing physics tests untouched and green.
Sandbox: nest a body under a group node, gizmo the parent → Play → child
collides at the right place (log positions), zero VUIDs.

---

## ED-11 — LightNode + multi-light forward shading

**Goal**: `LightNode` (point + directional) — lights become scene nodes,
editable, serializable; the renderer shades N lights instead of the baked one.

### Design
- `class VLK_API LightNode : public TransformNode` (engine/src/Render/ or a
  new engine/src/Lighting/ — follow the module rules; Render is fine):
  `enum class Kind { Directional, Point }`; shared `color`, `intensity`;
  Point adds `range` (and `radius` for the light's own extent); serialized
  via VLK_SERIALIZABLE-style fields; registry-registered.
- **GPU**: light array UBO (vec4 pos+range, vec4 color*intensity+kind — keep
  the struct 32 B/light, cap 16 lights v1, documented) uploaded per frame by
  collecting LightNodes during the scene traversal (renderTree walk or a
  dedicated collect pass — pick one, document). The mesh pipeline binds it
  (new descriptor set or an extension of the camera set — study the existing
  set layout; a separate `set 1`-style light set may be cleaner).
- **mesh.frag**: loop over `lightCount` — directional (dot(N,L), no
  attenuation) + point (attenuation = clamp(1 - d/range, 0, 1)² style);
  Blinn-Phong per light summed; ambient stays. Push constant or UBO head
  carries the count.
- **Back-compat**: scenes with no LightNode → a default directional light
  matching today's baked direction (so existing scenes/sandbox render
  identically — test the delta in a screenshot/log).
- **Camera Y-flip caution**: light positions come from world matrices — no
  NDC involvement, but verify the analytic direction convention (TOWARD the
  light) survives the refactor.

### Owned files
`engine/src/Render/LightNode.{cpp}` + `engine/include/vlk/Render/LightNode.hpp`,
`engine/src/Render/Vulkan/{PassGraph,ResourceRegistry}.cpp` + `.hpp` (light
UBO + set wiring — surgical), `engine/assets/shaders/mesh.{vert,frag}`,
`app/assets/scenes/sandbox.scene` (demo lights), `tests/Ed11Tests.cpp`
(headless: light collection from a tree, UBO packing, kind parsing).

### Verification
Headless: collect/pack logic. Sandbox: add a red point light + move the
directional light node → shading changes live (before/after screenshots),
default-light back-compat (no LightNode → identical render), zero VUIDs,
tests green.

---

## ED-12 — TriggerNode (sensor volumes + gameplay signals)

**Goal**: invisible volume nodes firing `on_enter`/`on_exit` signals —
doors, pickups, kill zones, level logic scriptable from Lua/C++ without
engine code.

### Design
- `class VLK_API TriggerNode : public TransformNode` (engine/src/Physics/):
  box or sphere shape (reuse RigidBodyDesc's shape union, always sensor),
  filter by node-type/name tag (optional `filterTag` string, empty = any).
  Jolt sensor body (`RigidBodyDesc` gains `isSensor` or create with the
  sensor flag — check the Jolt 5.7 API for `EMotionType::Static` +
  `EActivation` + sensor semantics / `ContactListener` overlap events).
- **Signal graph integration**: emits `"entered"` / `"exited"` through the
  existing node Signal system (connections serialize in scenes — Lua scripts
  connect via the standard mechanism; see docs/lua-scripting.md).
- Transform composition INHERITED from ED-10 (sensors under parents work).
- **Activation edge**: sensor events only fire while playing (physics steps
  only then) — document. Enter/exit state machine per overlapping body id,
  mapped back to the entering NODE (walk bodyId → RigidBodyNode like picking
  does).
- Demo: sandbox gains a trigger zone + a Lua script logging "player entered"
  (the crates roll through it).

### Owned files
`engine/src/Physics/{TriggerNode,PhysicsWorld}.{cpp}` + headers (sensor API +
overlap listener), `app/assets/scenes/sandbox.scene` (demo), a demo Lua
script under `app/assets/scripts/`, `tests/Ed12Tests.cpp` (headless: enter/
exit state machine with a stubbed world or real PhysicsWorld if
headless-safe — follow PhysicsTests.cpp's pattern).

### Verification
Headless: overlap state machine (enter once, no re-fire, exit fires, filter
tag respected). Sandbox: crate falls through the trigger → Lua on_enter log
line + signal proof, zero VUIDs, tests green.

---

## ED-13 — Inspector & hierarchy overhaul

**Goal**: the editor's day-to-day editing ergonomics. User asked to "improve
the inspector" + "everything you can think of".

### Features (each independently testable; implement all)
1. **Node-type icons in hierarchy rows** (IconCache `camera`/`mesh` entries
   exist unused — extend the manifest with `node`, `rigidbody`, `audio`,
   `light`, `trigger`, `transform` and map by `vlkTypeName()`; text fallback
   per ED-9 rules).
2. **Hierarchy search box** (top of the panel; filters rows by
   name/type substring, parents of matches stay visible — the ED-6.3
   collapseDepth pattern applies).
3. **Duplicate (Ctrl+D + context menu)**: deep-copy the selected subtree via
   serialize→registry-create→load (the PlaySnapshot recipe), rename
   `<name>_copy`, select the clone, undoable (pushes an undo op — per-tab
   stack).
4. **Drag-drop reparent in the hierarchy** (drag a row onto another node →
   reparent pending op, cycle prevention: cannot drop into own subtree;
   Alt-free simple model, document; keep the menu-driven path working).
5. **Asset drag-drop from the browser onto inspector fields**: dragging a
   browser row (ImGui drag-drop payload with the asset path) onto a
   string-typed inspector field whose key matches (`meshPath`, texture paths,
   `clip`) sets the field + marks dirty. Type compatibility by extension.
6. **Number dragging + color pickers in the inspector**: vec2/vec3/vec4
   float fields render as drag-sliders (ImGui `DragFloatN` semantics,
   speed 0.02, double-click to type); vec4/vec3 color-ish keys
   (`albedoTint`, `color`, light colors) get `ColorPicker` (heuristic:
   field name OR a `VLK_COLOR_FIELD` annotation — prefer the annotation if
   the serializer supports field metadata; else the name heuristic,
   documented).
7. **Multi-select** (Ctrl+click in hierarchy): group transform gizmo
   translation only (rotation/scale stay single-select v1 — document);
   delete/duplicate act on the selection set.
8. **Add-node palette**: the Add Child menu gains a search filter + type
   descriptions (registry-driven).

### Owned files
`engine/src/Editor/*` + `.hpp`, `app/assets/editor/icons.json` (+ any new
placeholder PNGs — ED-9's IconCache/reload path), `tests/Ed13Tests.cpp`
(headless: duplicate round trip, drag-drop payload type mapping, search
filter logic — the ImGui-independent parts).

### Verification
Headless tests for the pure logic; sandbox: every feature exercised via the
debug-hook grammar (extend `VLK_EDITOR_BROWSER_DEBUG`/tab hook with
`duplicate`, `search:TEXT`, `drag:N:TO`, `multiselect:N,N,...`), zero VUIDs,
screenshots if the desktop allows, all tests green.

---

## ED-14 — Node diversity pack (particles, spatial audio, paths)

**Goal**: the "more diverse nodes" ask. Three independent node types; if the
milestone runs long, ship them as separate sub-milestones in this order.

### ED-14.1 — ParticleEmitterNode
CPU-simulated particles rendered as camera-facing billboards through a
minimal particle pipeline (reuses the mesh pipeline's material set or a
dedicated tiny pipeline — study the data-driven pipeline builder; a
`kind: "particles"` pass in the pipeline JSON keeps it data-driven).
`ParticleEmitterDesc{rate, lifetime, speed, spread, size, colorStart,
colorEnd, texturePath}` serialized; spawn/update/drain logic headless-testable
(pure simulation, no GPU). Pool capped (v1: 1000, documented). Emission gated
by the playing state (editor shows nothing when stopped — or a hint).
### ED-14.2 — AudioListenerNode + spatial audio
A listener node (default: follows the active camera if no listener node
exists — document) + per-AudioSourceNode 3D position (miniaudio spatializer:
`ma_spatializer` or inline panner — check the vendored miniaudio version's
API); distance attenuation + stereo pan v1. Listener pose updates per frame
from the node's world transform (ED-10 composition applies).
### ED-14.3 — WaypointPathNode
Ordered waypoint children (or a `points` array) + `closed` loop flag +
`sample(t)`/`next(from)` helpers exposed to Lua (patrol routes for enemies,
camera paths). Signals: `waypoint_reached` when driven by a script helper.
Pure data + math — fully headless-testable.

### Owned files
`engine/src/Particles/*` or `engine/src/Render/ParticleEmitterNode.*`,
`engine/src/Audio/{AudioListenerNode,AudioSourceNode}.*`,
`engine/src/Node/WaypointPathNode.*` (module placement per architecture
rules — Node stays simulation-only; audio/physics-bound types live in their
modules), `engine/assets/shaders/` (particle pass), `app/assets/render_pipeline.json`
(particles pass), `app/assets/scenes/sandbox.scene` (demo emitter + path),
`tests/Ed14Tests.cpp`.

### Verification
Headless: particle sim math, listener/attenuation math, path sampling.
Sandbox: emitter visible when playing (screenshot), spatial audio pans as
the camera orbits (log attenuation per frame), Lua drives a crate along a
waypoint path, zero VUIDs, tests green.

---

## Suggested execution order

```
ED-10 (physics composition)  →  ED-11 (lights)  →  ED-12 (triggers)
   →  ED-13 (inspector overhaul)  →  ED-14 (diversity pack)
```
ED-10 unblocks everything (composition is a prerequisite for ED-12/ED-14
nodes under parents); ED-11 is the only renderer-heavy one; ED-13 is
independent and could slot anywhere after ED-10; ED-14 last (optional
sub-split). Run AFTER the UI milestones (UI-1…UI-5), per plan.

---

# Future wave A — Graphics modernization (ED-15 … ED-20)

Sketched specs (each gets the full dispatchable treatment when dispatched).
Order by impact; ED-11's light UBO and ED-8's named views are the
foundations they build on.

| # | Feature | Sketch |
|---|---------|--------|
| **ED-15** | **Shadows + post-FX** | Shadow-map pass for the sun (directional) + point lights (cubes or one 2D atlas v1) — a `kind: "shadow"` pass in the pipeline JSON, sampler bound in the light set; bloom + ACES tonemapping as two new post-pass kinds (HDR-ish chain: scene → bloom extract/blur → tonemap → swapchain). Biggest visual jump per effort |
| **ED-16** | **PBR materials** | Metallic-roughness workflow: `MaterialData` gains `metallic`, `roughness` (+ factor textures from cgltf, which already loads them); mesh.frag rewritten to the standard GGX/Smith split-sum approximation (no IBL required for v1 — environment ambient stays constant). Back-compat: old scenes' Blinn-Phong-ish materials map to roughness≈0.4 |
| **ED-17** | **Lua console + hot reload** | In-editor dockable console: Lua REPL against the live scene (ScriptHost eval, history, autocomplete later — TextInput UI-4 pattern for the input line); hot reload: file-watch on `scripts/` re-initializing matching LuaScripts on save (the ED-4 deferral closed); asset hot reload (textures/meshes) via `invalidateTextureAsset`-style paths + file watching |
| **ED-18** | **Skeletal animation** | glTF skins via cgltf: `SkinnedMeshNode` (joint matrices UBO, skinning in mesh.vert), `AnimationPlayerNode` (clips, crossfade, speed, loop), inspector clip preview. The deepest single item in the backlog — schedule alone |
| **ED-19** | **Profiler overlay** | CPU frame timers per system + Vulkan timestamp queries per pass (data-driven pipelines report per-pass GPU ms); ImGui overlay graph + table; Lua script cost attribution |
| **ED-20** | **Capability pack** | Sky/environment (gradient or cubemap skybox node + constant IBL ambient), render-to-texture CameraNodes (more named views in the pipeline JSON — ED-8's exact mechanism), GPU instancing (per-mesh instance count + instance buffer) |

---

# Future wave B — Runtime & gameplay (W-1 … W-7)

Non-graphics systems. Sketches now, full specs when dispatched.

| # | System | Sketch |
|---|--------|--------|
| **W-1** | **Tween/Timer + Time service** | `tween(node, target, seconds, easing)` (ease library: linear/quad/cubic/in-out/back), `after(t, fn)` / `every(t, fn)` engine timers; global `timeScale` (slow-mo) + unscaled delta for UI. All headless-testable; exposed to Lua. Tiny, transforms gameplay expressiveness |
| **W-2** | **CharacterControllerNode** | Jolt `CharacterVirtual` behind a pimpl facade: move/rotate/jump/grounded API, slope + step settings serialized; Lua bindings; demo third-person controller in the sandbox |
| **W-3** | **Joints + physics materials** | `JointNode` (fixed/hinge/spring via Jolt constraints) parented between bodies; per-body `friction`/`restitution` on RigidBodyDesc; doors/chains/ragdolls become scriptable |
| **W-4** | **Save system + user storage** | `Paths::userData()` (platform user dir); runtime world-state capture (PlaySnapshot recipe generalized to a SaveGame: scene trees + script vars to slots); `SaveGame/LoadGame` from Lua; settings persistence (resolution/volume/keybinds) |
| **W-5** | **Gamepad + remap + audio buses** | GLFW gamepad backend feeding the action map (gamepad bindings per action); in-game remap screen (built with the UI system — its showcase); audio mixer buses (Master/Music/SFX/Voice) with crossfade + ducking |
| **W-6** | **StateMachineNode + waypoint A\*** | HSM node: states = Lua functions, transitions on signals, serialized as data; A* over WaypointPathNode graphs (ED-14.3) with an `requestPath(from, to)` Lua API — cheapest real AI navigation |
| **W-7** | **Async loading + scene transitions** | Background loader threads (job queue) for meshes/textures with frame-budgeted uploads (no hitches); fade transition service around changeScene (loading states, async instantiation) |

Parking lot (real, but each is its own project — not specced): navmesh
(Recast), networking, video playback, terrain-v2 sculpting/brushes, replays.

---

# Future wave C — Frameworks & shipping (C-1 … C-8)

Gameplay frameworks, world building, and shipping tooling — the things that
make it a product, not a renderer. Sketches; full dispatchable specs when
dispatched.

| # | System | Sketch |
|---|--------|--------|
| **C-1** | **Timeline/Sequencer** | Keyframe tracks on node properties (transform/light color/audio/event markers), editor timeline UI + playhead, easing shared with W-1's tween library; cutscenes/intros/animated traps; serialization as data |
| **C-2** | **TerrainNode** | Heightmap → generated mesh + Jolt heightfield collider (native); splat-map texturing (contained shader work); import image heightmaps; sculpt brushes = later |
| **C-3** | **Game Exporter** | File ▸ Export Game: runtime binary + assets + scenes → standalone distributable folder (the library/app split exists for exactly this); export presets (window title, icon, default scene); Windows/Linux targets from CI |
| **C-4** | **UTF-8 fonts + Localization** | Font v2: multi-range glyph atlas + fallback chain (closes the known single-bake/ASCII gap); string tables (JSON/CSV), runtime language switch; UI widgets + console render any script |
| **C-5** | **BehaviorTreeNode** | Composites/decorators/leaves as Lua functions; tree serialized as data, edited in the inspector; blackboard for shared state; pairs with W-6 state machines |
| **C-6** | **Vehicles + ragdolls** | Jolt's vehicle controller (raycast wheels/suspension/engine) behind `VehicleControllerNode`; ragdoll = joints (W-3) + skins (ED-18) activation on signal |
| **C-7** | **Dialogue system** | Data-driven dialogue trees (nodes/choices/conditions as JSON or Lua tables), rendered through the in-game UI system, signal/Quest hooks; editor preview panel |
| **C-8** | **Tooling pack** | Screenshot/video capture; asset import settings sidecars + dependency viewer ("which scenes reference this mesh?"); camera bookmarks (Ctrl+1…5); script-error toasts; cvar layer under the ED-17 console |

Final parking lot additions: water/fluids, volumetrics, replay system,
mobile/console export targets.

---

# Master pipeline (all waves)

```
UI wave (UI-1..5)  →  World (ED-10..14)  →  Graphics (ED-15..20)
   →  Runtime (W-1..7)  →  Frameworks & shipping (C-1..8)
   →  OWN EDITOR UI (D-1..5)  →  ImGui removed
```
Each milestone = one dispatchable spec + one commit. Roadmap documents:
`docs/roadmap-ui.md` (committed), `docs/roadmap-world.md` (this file,
ED-10..14 + future waves A/B/C/D), plus a README roadmap index linking all.

---

# Future wave D — OUR editor UI (ImGui replacement, the finale)

**The goal (user decision, informed)**: the editor ditches ImGui entirely and
runs on the engine's OWN widget system — docks, tabs, floating panels,
whatever we want to build, themed by the engine's own theming. More work,
full control, and the editor becomes the widget system's most demanding
customer (which hardens it for users' games). Sequenced LAST deliberately:
UI-1…UI-5 + C-4 (UTF-8 fonts) must land first — docking-grade UI needs
containers, text input, menus, and real text rendering as foundations.

### D-1 — Dockspace foundations (the hard one)
Split containers (horizontal/vertical, draggable resize splitters, nested),
tab containers, floating windows (drag by title bar, resize edges, z-order,
focus), layout serialization (persist dock arrangements — the ImGui layout
JSON equivalent), DPI-aware metrics. All headless-testable layout math;
rendering through UIRenderer. Keyboard navigation model (tab/arrow focus
traversal).
### D-2 — Panel framework + editor rebuild
Panel registry (name/icon/factory — IconCache applies), panels as widget
trees: Hierarchy, Inspector, Assets, and the **Viewport panel rendering the
editor view texture** (the offscreen preview — same as today, no ImGui
texture dance). Content widgets gained: ScrollView/clipping, resizable
panes, rich rows.
### D-3 — Chrome: menus, toolbars, modals, input completeness
Menu bars + dropdown/context menus (UI-5 widgets at editor quality),
toolbars, modal dialogs (Save/Don't Save/Cancel etc.), clipboard, IME,
text input at caret/selection maturity, global shortcut handling (Ctrl+S,
Ctrl+Z, Ctrl+D…), drag-drop across panels (hierarchy reparent, asset drops).
### D-4 — Gizmos & editor polish
The gizmo moves from screen-space draw lists to **in-scene rendering**
(manipulators drawn through the editor view pass with view-aligned handles —
arguably better than ImGuizmo: depth-tested, occluded correctly). Hover/
selection halos, editor theming via the UI-2 theme system (users can theme
the editor), icon set completion.
### D-5 — ImGui removed
Last ImGui call sites replaced; vendor imgui/imguizmo dropped from the
build; CI matrix verified Windows/Linux; editor feature parity checklist
walked (every current editor interaction re-verified against the
implementation).

Honest notes (preserved from the original discussion): this wave is months,
not weeks — it is deliberately last, after every other milestone. The payoff:
editor and games share ONE UI system, the editor is themeable/extendable by
users, and no third-party UI code remains in the engine.

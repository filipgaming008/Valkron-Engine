# UI Enrichment — Milestone Specs (UI-1 … UI-5)

Dispatchable spec for growing the engine's OWN in-game UI system (the
widget framework) into a complete toolkit. Read "Context" + the milestone
section + "Global constraints" — everything needed is in this file.

Companion doc: `docs/roadmap-editor.md` (same conventions). The editor keeps
ImGui; THIS system is for in-game UI — game menus, HUD, settings — authored
as scene nodes, themed by the engine, shipped without any tool dependency.

---

## Context (read this regardless of milestone)

**Engine**: C++23, namespace `vlk`, shared lib `Valkron` (engine/CMakeLists.txt
globs `engine/src/**.cpp`), app `Sandbox`, tests `ValkronTests`. Vulkan via
volk. Configure + verify:

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_SCAN_FOR_MODULES=OFF
cmake --build build
./build/bin/ValkronTests       # 91 tests must stay green
cd build/bin && ./Sandbox      # DISPLAY available
```

**UI subsystem files** (the system you're extending):

| File | Contents |
|------|----------|
| `engine/include/vlk/UI/Widget.hpp` | `UIRect`, `WidgetNode` (anchors+offsets layout via `layout(parentRect)`, hit-test, focus, hovered/pressed state, `onPaint` virtual, `accept()`, signal wiring via EventBus subscriptions, `vlkSerializeWidget`), widgets: `Panel`, `Button`, `CheckBox`, `Slider`, `ProgressBar`, `Label` (text + fontSize + textColor), `paintWidgets(Node& root, fbSize, UIBatch&)` traversal |
| `engine/include/vlk/UI/Text.hpp` | `UIVertex{pos,uv,color}` (32 B), `Font` (stb_truetype bake: ASCII 32–126, one pixel height per bake, `textWidth`, `appendTextQuads(text, topLeft, color, out)`), `Font::load(renderer-not-required)` CPU bake + `UIRenderer` uploads |
| `engine/include/vlk/UI/UIRenderer.hpp` | `UIBatch` sink interface (testable, headless), `UIRenderer` singleton: own pipeline (set 0 sampler + push ortho matrix), dynamic vertex ring (sliced per frame in flight), two draws per frame (quads w/ 1×1 white texture; glyphs w/ R8 atlas), `init(Renderer&)`, `buildFrame(widgetRoot, fbSize)`, `record(nativeCmd)` (called by Renderer::endFrame BEFORE ImGui so editor overlays above game UI) |
| Shaders | `engine/assets/shaders/ui.vert/.frag` (ortho push constant, `.r`-as-coverage sampling) |
| Scenes | `app/assets/scenes/ui_demo.scene` (demo scene), widgets serialize as scene nodes |
| Renderer hook | `engine/src/Render/Renderer.cpp` endFrame: UI record sites (single-pass + final pass); `Renderer.hpp`: `ImGuiBackendInfo`, `getOffscreenView`, `getTextureView` (patterns for exposing GPU handles opaquely) |

**Architecture rules** (see `docs/architecture.md`): public headers
third-party-free (glm allowed; pimpl for stb/Vulkan); Node stays
simulation-only — UI widgets live in the UI module; serializer is the only
persistence path; no new singletons (UIRenderer::get is a documented
exception — the render hook).

**Widget contract**: widgets are `TransformNode`s — they serialize into
scene files, wire via signals/slots, tick with the standard lifecycle, and
paint through `onPaint(UIBatch&)`. Layout is currently anchors+offsets only
(no flow containers) — UI-1 changes that.

---

## Global constraints (every milestone)

1. Build green; **all existing tests stay green without editing them**;
   zero VUIDs in Sandbox runs; graceful shutdown.
2. **Never commit.** Report deviations + exact "integration lines" for files
   outside your ownership.
3. Headless testability: batch building must stay separated from GPU upload
   (the `UIBatch` sink pattern) — tests paint into a fake sink with no
   renderer.
4. New tests: `tests/UI<X>Tests.cpp`, report filename for registration.
5. Do not break: anchor/offset layout semantics, serialization round-trips
   of existing widgets, scene files loading (missing keys = defaults).
6. Public headers stay third-party-free; keep `UIVertex` at 32 bytes.

---

## UI-1 — Layout containers

**Goal**: flowing layouts beyond absolute anchors.

### Design
- New container widgets (`engine/src/UI/` + `engine/include/vlk/UI/Containers.hpp`):
```cpp
class VLK_API LayoutGroup : public WidgetNode {  // abstract: arranges children
    Orientation orientation;                      // horizontal | vertical
    float spacing = 4.0f;                         // px between children
    glm::vec4 padding{0,0,0,0};                   // px, left/top/right/bottom
    enum class ChildSizing { Fixed, Hug, Fill };  // per axis
    ChildSizing childSizing = ChildSizing::Hug;
    // layout() override: after WidgetNode::layout positions THIS rect,
    // arrange children sequentially (Fixed: use child offsets;
    // Hug: shrink to content; Fill: distribute leftover space equally)
};
class VLK_API VBox final : public LayoutGroup { ... };
class VLK_API HBox final : public LayoutGroup { ... };
class VLK_API Grid : public LayoutGroup { int columns = 2; float rowSpacing; ... };
```
- **Content sizing**: widgets gain `glm::vec2 preferredSize() const` (virtual;
  default = current offsets-derived size; Label returns textWidth+padding;
  containers sum/stack children). `layout()` resolves Hug children to
  preferredSize, Fill children share remaining space.
- Serialization: all new fields via `vlkSerializeWidget`-pattern (orientation
  as int enum, spacenames consistent with existing keys).
- Mixed anchors + containers: a child with anchors inside a LayoutGroup is
  positioned by the group (its anchors ignored — document in the header);
  plain WidgetNode parents keep anchor semantics.
- Demo: extend `app/assets/scenes/ui_demo.scene` with a VBox of widgets.

### Owned files
`engine/include/vlk/UI/{Widget,Containers}.hpp`, `engine/src/UI/{Widget,Containers}.cpp`,
`app/assets/scenes/ui_demo.scene`, `tests/UI1Tests.cpp`.

### Verification
Headless tests: nested VBox/HBox arrangement math (spacing, padding, Hug vs
Fill distribution, Grid columns), serialization round-trip. Sandbox:
`ui_demo.scene` renders the new containers (screenshot), tests green, zero
VUIDs.

---

## UI-2 — Theming

**Goal**: widgets stop hardcoding colors; a serialized style table drives appearance.

### Design
- `engine/include/vlk/UI/Theme.hpp` + `engine/src/UI/Theme.cpp`:
```cpp
struct VLK_API WidgetStyle {
    glm::vec4 background{0.25f,0.27f,0.33f,1.0f};
    glm::vec4 backgroundHover, backgroundPressed, backgroundFocused;
    glm::vec4 text{1,1,1,1};
    glm::vec4 accent{0.31f,0.60f,0.93f,1.0f};   // fills, checked states, sliders
    float fontSize = 24.0f;
    float cornerRadius = 6.0f;                  // consumed by UI-3's shader path
    float borderWidth = 0.0f;
};
struct VLK_API Theme {
    std::string name = "default";
    std::unordered_map<std::string, WidgetStyle> widgetStyles;  // "Button", "Panel", ...
    WidgetStyle& style(std::string_view widgetType);            // get-or-default
    // serialize: JSON theme file ("theme": { "Button": {...}, ... })
    static Theme loadOrDefault(const std::filesystem::path& path);
    void save(const std::filesystem::path& path) const;
};
```
- `UIRenderer::setTheme(Theme)` + per-node override: `WidgetNode::styleOverride`
  (optional partial WidgetStyle — non-zeroed fields win over theme).
- Widgets' existing hardcoded colors (Button::normalColor etc.) become
  **fallbacks**: resolution order styleOverride → theme → widget member
  default. Resolution helper: `WidgetStyle WidgetNode::resolvedStyle(const
  Theme&) const` (keyed by `vlkTypeName()`).
- Application/theme management: `UIRenderer::loadTheme(path)`; scenes may
  set `"theme": "themes/dark.json"` on a root panel (document: theme is
  per-build, first-loaded-wins, root-panel hint changes it).
- Default theme file: `engine/assets/themes/default.json` serialized from
  the shipped defaults (dark). A second `light.json` demonstrating
  switchability.

### Owned files
`engine/include/vlk/UI/{Theme,Widget,UIRenderer,Text}.hpp` (surgical where
needed), `engine/src/UI/*.cpp`, `engine/assets/themes/*.json` (new),
`app/assets/scenes/ui_demo.scene`, `tests/UI2Tests.cpp`.

### Verification
Headless tests: theme load/round-trip, resolution order (override > theme >
member default), widgets pick up theme colors in painted batches (fake sink
captures colors). Sandbox: switch themes at runtime (temporary key via
action map — document it), screenshots of both themes, tests green.

---

## UI-3 — Visual richness

**Goal**: panels/widgets that don't look like flat colored rectangles.

### Design (shader-side SDF rendering)
- UIVertex gains per-vertex params (keep ≤ 40 bytes): `glm::vec4 cornerData`
  (radius + border width) — OR a second small uniform buffer for style
  params; choose + document (uniform buffer per draw batch is simpler).
- `ui.frag` SDF path: rounded-rect coverage (corner radius), border ring
  (border width + border color), soft edges (fwidth-based antialiasing —
  requires `GL_OES_standard_derivatives`-equivalent: Vulkan derivatives are
  core in fragment shaders, fine).
- **Nine-slice** for panels (engine/include/vlk/UI/NineSlice.hpp): a
  `NineSliceBrush{texture, sliceInsets}` used by Panel via
  `styleOverride.texturePath` — draws 9 quads (center + edges + corners)
  with correct uv regions; falls back to SDF rounded rect when no texture.
- **Animation hooks**: `WidgetNode::onStyleTransition(float t)` — widgets
  lerp hover/press color transitions over `hoverFadeSeconds` (default 0.08)
  using per-widget animation state updated in a new `onUpdate` tick (they
  already tick via the node lifecycle). No tweening engine — simple linear
  fades only.
- **Opacity**: `WidgetNode::opacity` (0..1) multiplies paint colors;
  containers multiply through to children.

### Owned files
`engine/include/vlk/UI/{Widget,Containers,NineSlice,UIRenderer,Text}.hpp`
(surgical), `engine/src/UI/*.cpp`, `engine/assets/shaders/ui.vert/.frag`,
`app/assets/scenes/ui_demo.scene`, `tests/UI3Tests.cpp`.

### Verification
Headless: opacity multiplication, animation state transitions, nine-slice
uv-quad math (fake sink captures quad uv regions). Sandbox: screenshots of
rounded/bordered panels, nine-slice panel, hover fades; tests green; zero
VUIDs.

---

## UI-4 — TextInput

**Goal**: the caret/selection/clipboard widget — makes settings screens and chat possible.

### Design
- `class VLK_API TextInput : public WidgetNode` (new, `Widget.hpp`/own .cpp):
  `std::string text; std::string placeholder; int max_length = 256; bool
  password = false;` — emits `"text_changed"` and `"submitted"` (Enter)
  signals.
- **Editing state machine**: caret index, selection anchor, left/right arrow
  movement, Home/End, Backspace/Delete (with selection), character insert
  via the GLFW `TextTyped` event (already on the EventBus — codepoints, IME
  composited), Ctrl+A/V/C/X (clipboard via GLFW: `glfwSetClipboardString` /
  `glfwGetClipboardString` — pimpl-safe: call through a small internal
  wrapper since Window owns GLFW — access via context().window; if that
  requires a new facade method, add `setClipboard/getClipboard` to Window,
  surgical, report it).
- Rendering: text quads via Font + caret bar (thin quad blinking at 2 Hz —
  time from context().frameTime) + selection highlight quads; focused
  widget gets keyboard input first (`WidgetNode::focused` already exists;
  Tab/arrow navigation hooks into the existing focus model).
- Double-click selects word; drag selects range (mouse state already
  tracked); click positions caret via Font metrics (glyph width walk).
- Serialization: text/placeholder/maxLength/password fields.

### Owned files
`engine/include/vlk/UI/{Widget,Text}.hpp`, `engine/src/UI/Widget.cpp` +
new `engine/src/UI/TextInput.cpp`, `engine/src/Window/Window.cpp` + `.hpp`
(surgical clipboard methods), `app/assets/scenes/ui_demo.scene`,
`tests/UI4Tests.cpp`.

### Verification
Headless tests: text editing state machine (insert/delete/move/select ops
driven through a testable EditState API), clipboard round trip (no-window
safe path: stub if no GLFW), serialization. Sandbox: type into the widget,
select/copy/paste, caret blink, Enter emits submitted (screenshot + log),
tests green, zero VUIDs.

---

## UI-5 — Menu system

**Goal**: dropdown menus, context menus, modal dialogs as widgets.

### Design
- `MenuBar` (docks top of screen root), `Menu` (label + popup list),
  `MenuItem` (label + shortcut hint + `"triggered"` signal + disabled
  state + checkable option), `PopupMenu` (right-click context menu, owned
  by any widget: `contextMenu` property listing items), `Dialog` (modal:
  overlay dim quad + centered panel + title bar + content child area +
  button row; `open()/close()`; blocks input behind it).
- Popups render ABOVE everything (paint last — UIRenderer sorts: popups
  layer after normal widgets; document the layering rule).
- Focus/input capture: an open menu/dialog consumes clicks outside its
  bounds (close-on-outside-click) and keyboard (Esc closes; arrows navigate
  items; Enter triggers).
- Menus serialize as scene nodes (nested `items` arrays via the existing
  serializer array support).
- Demo: `ui_demo.scene` gains a MenuBar (File: New/Open/Save/Quit items) +
  a right-click context menu on the panel + a confirm Dialog.

### Owned files
`engine/include/vlk/UI/{Widget,Containers,Menu}.hpp`, `engine/src/UI/{Menu,Widget,UIRenderer}.cpp`
(layering support in the batch builder), `app/assets/scenes/ui_demo.scene`,
`tests/UI5Tests.cpp`.

### Verification
Headless tests: menu open/close/navigate state machine, dialog modality
(clicks behind blocked — fake sink + input simulation), serialization.
Sandbox: working menu bar + context menu + dialog with confirm/cancel
(signals fire), screenshots, tests green, zero VUIDs.

---

## Suggested execution order

```
UI-1 (containers)  →  UI-2 (theming)  →  UI-3 (visuals)  →  UI-4 (text input)  →  UI-5 (menus)
```
UI-1 and UI-2 are the highest payoff-per-effort; UI-4 is the deepest single
widget. Each milestone lands as its own commit after integrator verification.

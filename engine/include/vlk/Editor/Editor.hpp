#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Editor/AssetBrowser.hpp"
#include "vlk/Editor/IconCache.hpp"
#include "vlk/Editor/Project.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace vlk {

class Window;
class Renderer;
class CommandBuffer;
class Node;
class TransformNode;
class CameraNode;
class SerializeNode;

/// Editor transport state (ED-2). Stopped: the scene shows its saved (pre-
/// play) state and the simulation is off. Playing: physics + node updates
/// step (the application's existing playing gate). Paused: the simulation is
/// frozen while rendering and editing continue; Play resumes it, Stop always
/// restores the pre-play snapshot.
enum class PlayState { Stopped, Playing, Paused };

/// Result of an icon-button slot draw (ED-9, Editor::iconButton): `drawn`
/// marks that the icon wrapped and the button IS the image (the caller must
/// not draw its text fallback too); `clicked` is the button's activation.
struct VLK_API IconButtonResult {
    bool drawn = false;
    bool clicked = false;
};

/// Editor shell (milestone B): a Dear ImGui dockspace overlaying the
/// application window — hierarchy, inspector, viewport/stats panels and
/// scene-file controls. The application owns the editor (composition) and
/// drives its lifecycle:
///
///     editor.init(window, renderer);          // once, after renderer init
///     ... loop:  onRender(cmd);
///                editor.render(cmd);          // between onRender and endFrame
///                renderer.endFrame();
///     editor.shutdown();                      // BEFORE the renderer shuts down
///
/// The produced ImGui draw data is recorded by the renderer into the FINAL
/// swapchain pass of the current frame, so the UI always draws on top of
/// everything the render pipeline produced.
///
/// While the editor has the mouse/keyboard (ImGui capture), the application
/// is expected to gate game input via wantsMouse()/wantsKeyboard(), and
/// simulation via playState() (stepped only while Playing).
///
/// Milestone C adds the editing capabilities on top of the shell:
///  - Viewport panel: live camera preview (the scene pass's offscreen
///    "scene_color" target displayed via ImGui::Image) with a letterboxed
///    image, gizmo operation toolbar and always-on fly controls. The preview
///    renders the scene's CameraNode when one exists (and playback is off),
///    else the editor-owned camera; fly input moves the ACTIVE camera.
///  - Editor camera: a standalone CameraNode owned by the editor (never
///    attached to the scene tree). It is bound when the scene has no
///    CameraNode or during play, inheriting the outgoing view's pose
///    (right-mouse look, WASD+QE fly, wheel dolly while the viewport is
///    hovered).
///  - Gizmos: ImGuizmo translate/rotate/scale on the selected TransformNode
///    (world-space manipulation converted back to local space).
///  - Undo/redo: transform edits (gizmo drags + inspector widgets) and node
///    deletions (serialized-subtree snapshots), Ctrl+Z/Ctrl+Y, history cap.
///    Per-scene-tab since ED-3 (keyed by the tab's stable id; a tab's stack
///    is dropped when its tree is suspended/rebuilt or the tab closes).
///  - Scene files: Save Scene As... modal and New Scene (in-memory untitled
///    tab; Save Scene As points it at a file).
///  - Play/Stop transport (ED-2): ▶ Play / ⏸ Pause / ⏹ Stop toolbar over the
///    viewport. Play captures the active scene into a snapshot; Stop rebuilds
///    the tree from it — play-session edits are discarded.
///  - Scene tabs (ED-3): an ImGui TabBar at the top of the host window — one
///    tab per open scene (unsaved dot, middle-click/X close with a
///    Save / Don't Save / Cancel prompt). Only the ACTIVE tab's tree is
///    attached to the engine root (simulated + rendered); switching suspends
///    the previous tab (its state is serialized into the tab and its tree
///    destroyed) and attaches the new one. Switching tabs while playing
///    stops playback first.
///  - Asset browser + script tabs (ED-4): an "Assets" panel docked
///    bottom-left (below Hierarchy) browsing Paths::base()/assets/
///    recursively (filter box, refresh button, 2 Hz mtime-polling rescan).
///    Double-click actions: .scene opens a scene tab; .lua opens a SCRIPT
///    EDIT TAB (full multiline editing, Ctrl+S/button save to disk, dirty
///    tracking, shared unsaved-changes close prompt); .png/.jpg opens a
///    texture preview popup (the texture resolved through
///    Renderer::getTextureView); .gltf/... opens a read-only mesh info
///    popup; anything else does nothing. Saving a script does NOT
///    hot-reload running LuaScripts (they re-read their source on scene
///    reload/play).
///  - Project save/load (ED-5): File > New/Open/Save/Save As Project manage a
///    `.vproj` file (ProjectData: name, open scene files in tab order, the
///    active scene, recent projects — JSON through the engine Serializer).
///    Opening or creating a project closes the open tabs first (ONE shared
///    Save / Don't Save / Cancel prompt when unsaved work exists — the answer
///    applies to all tabs), then restores the stored scene tabs and activates
///    the stored active scene. The project title ("name — file.vproj", an
///    asterisk while unsaved) shows right-aligned in the menu bar row; the
///    Assets panel pre-filtered on ".vproj" is the Open Project picker; a
///    File > Open Recent Project submenu lists the persisted recents.
///    File > Quit prompts over unsaved scenes/scripts/project shape.
///  - Script tabs in the Viewport (ED-7): scripts are NOT top-level tabs —
///    the Viewport window is a tab container ([Scene] [Script: foo.lua] ...)
///    whose inner tab bar holds the Scene tab (preview + picking + gizmos +
///    fly — the ONLY selection keeping scene input live) and one tab per open
///    script (its editing surface INSIDE the tab). A "Scripts" dropdown in
///    the Viewport's toolbar row lists open scripts (check mark + dirty
///    asterisk), opens one via the Assets panel ("Open Script...") and closes
///    the current one (shared unsaved prompt). The top tab bar is scenes-only
///    again.
///  - Editor icons (ED-9): a hot-swappable icon set for the editor UI —
///    manifest `app/assets/editor/icons.json` (semantic name -> asset-
///    relative PNG + display size) through the engine serializer, textures
///    via the shared registry (Renderer::getTextureView) wrapped per the
///    ED-4 epoch pattern, replaced sets freed deferred (the ED-8 rule).
///    Applied to the transport buttons (icon + tooltip), the browser rows
///    (folder/file-type icons replacing the "[D]"/"[F]" prefixes), the
///    Scripts menu items, the mesh info panel and the browser Refresh /
///    script Save buttons. Any unavailable icon (no entry, missing file,
///    failed decode, headless) falls back to its pre-ED-9 text glyph;
///    Help > Reload Icons re-reads the manifest + re-decodes the PNGs.
///    Tab labels cannot take inline images (ImGui limitation) — they stay
///    text.
class VLK_API Editor {
public:
    Editor();
    ~Editor();
    Editor(const Editor&) = delete;
    Editor& operator=(const Editor&) = delete;

    /// Creates the ImGui context and the GLFW + Vulkan backends against
    /// `renderer`'s device/swapchain. False on failure (details are logged).
    bool init(Window& window, Renderer& renderer);

    /// Backend shutdown + ImGui::DestroyContext. Must run while the window
    /// and renderer are still alive (Application calls it before both shut
    /// down). Safe to call twice.
    void shutdown();

    /// Runs one ImGui frame: NewFrame -> panels -> Render. Call between
    /// beginFrame() and endFrame() with the acquired command buffer; a null
    /// command buffer (skipped frame) is a no-op. The frame's draw data is
    /// handed to the renderer and recorded into the final swapchain pass by
    /// endFrame().
    void render(CommandBuffer* cmd);

    // -- Scene & selection -----------------------------------------------------
    /// Hierarchy root to display (the engine root node). Must stay valid
    /// until the next setScene/shutdown; stale selections clear themselves.
    void setScene(Node* sceneRoot);
    Node* selectedNode() const;
    void selectNode(Node* node);

    // -- Input gating ----------------------------------------------------------
    /// ImGui::GetIO().WantCaptureKeyboard / WantCaptureMouse — the
    /// application feeds these into InputManager::setUIWantsInput() so game
    /// actions don't fire while the editor UI has focus.
    bool wantsKeyboard() const;
    bool wantsMouse() const;

    // -- Simulation control ------------------------------------------------------
    /// Editor transport state; the application loop steps physics + node
    /// updates only while this is Playing (rendering and editing run in
    /// every state).
    PlayState playState() const;
    /// ▶ Play: from Stopped, captures the active scene into the pre-play
    /// snapshot ({scenePath, rootType, tree}) and enables simulation; from
    /// Paused, resumes the frozen simulation. No-op while Playing. Rejected
    /// (logged) when no scene is loaded.
    void play();
    /// ⏸ Pause: freezes simulation ticks (rendering + editing continue; the
    /// application's accumulator resets so resuming starts a fresh fixed
    /// step). No-op unless Playing.
    void pause();
    /// ⏹ Stop: restores the pre-play snapshot — the live (possibly edited)
    /// scene tree is destroyed and rebuilt from the capture, so play-session
    /// edits are discarded. Queued here and applied at the frame boundary by
    /// applyPendingNodeDestruction() (the outgoing tree's GPU resources must
    /// outlive the frame being recorded). No-op when Stopped.
    void stop();

    // -- Scene tabs (ED-3) -----------------------------------------------------
    /// Queues activating the scene tab at `index` (applied at the frame
    /// boundary): the previous active tab's tree is suspended (serialized
    /// into the tab, then destroyed) and the target tab's tree is attached
    /// + started. While playing, the stop restore is queued first — switching
    /// tabs stops playback (applied before the switch). Selection and the
    /// outgoing tab's undo stack do not survive the switch. No-op when the
    /// tab is already active. Safe to call headless (no ImGui required).
    void activateTab(int index);
    /// Queues closing the tab at `index` at the frame boundary. A DIRTY tab
    /// opens the Save / Don't Save / Cancel prompt instead (the modal or the
    /// verification hook resolves it); closing the active tab while playing
    /// stops playback first. Without an initialized editor (headless) a
    /// dirty tab closes immediately (there is no prompt UI).
    void requestCloseTab(int index);

    // -- Project (ED-5) ---------------------------------------------------------
    /// The live project session (name + recents; the open scenes and the
    /// active index live in the SceneManager's tabs). Default-constructed
    /// until a project is created/opened.
    const ProjectData& projectData() const;
    /// The current project file (empty = never saved — "Save Project" is
    /// unavailable until "Save Project As..." points it at a file).
    const std::filesystem::path& projectPath() const;
    /// True when a project is active and the live session shape (open scene
    /// tabs in tab order, active index, name) differs from the last
    /// saved/loaded state. Untitled in-memory scene tabs are not persisted —
    /// they never count toward the saved shape. A session without a project
    /// file is never project-dirty (unsaved scene/script CONTENT still prompts
    /// via the tab dirty flags).
    bool isProjectDirty() const;
    /// File > New Project: closes all open tabs (one shared unsaved-changes
    /// prompt when any is dirty; headless the tabs close directly) and resets
    /// to a fresh untitled project. Applied at the frame boundary like the
    /// tab operations.
    void requestNewProject();
    /// File > Open Project / recents / a .vproj double-click in the asset
    /// browser: closes all open tabs (one shared prompt when any is dirty),
    /// then reads the .vproj and restores its scene tabs, activating the
    /// stored active scene (missing scenes are skipped with a warning; the
    /// index clamps to the last tab that opened). An inert file is a logged
    /// no-op.
    void requestOpenProject(const std::filesystem::path& file);
    /// Writes the current session shape + recents to the project file (the
    /// File > Save Project path). No-op (logged) before the first
    /// saveProjectAs().
    void saveProject();
    /// File > Save Project As...: writes the session shape to `path`
    /// (asset-relative or absolute; ".vproj" appended when missing) and
    /// re-points saveProject() there. A still-default project name adopts the
    /// file stem so the title bar reflects the file.
    void saveProjectAs(std::string_view path);

    // -- Editor camera (ED-6.5) ---------------------------------------------------
    /// True while the editor-owned camera is the BOUND (active) one — the
    /// scene has no CameraNode, or playback is running. Internal state, not a
    /// user toggle: fly controls are always available while the viewport is
    /// hovered and move the ACTIVE camera (the scene camera when present,
    /// else the editor camera; the editor camera inherits the active camera's
    /// pose when it becomes bound). Gizmos are available either way (they use
    /// the active camera's matrices).
    bool useEditorCamera() const;

    /// Invoked on File -> Quit. Application::run wires this to quit().
    void setQuitCallback(std::function<void()> callback);

    /// Processes queued hierarchy operations (Delete, drag&drop reparenting)
    /// at a frame boundary, plus a queued Stop (ED-2: the pre-play snapshot
    /// restore). Destroying nodes mid-frame would free GPU resources the
    /// command buffer being recorded references, so the panels only queue
    /// the operations and the application loop calls this after
    /// SceneManager::applyPendingSceneChange().
    void applyPendingNodeDestruction();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    // -- Panel rendering (Editor.cpp) ------------------------------------------
    void drawMainWindow();
    void buildDefaultDockLayout(uint32_t dockspaceId, float width, float height);
    void drawHierarchyPanel();
    void drawHierarchyNode(Node* node);
    void drawNodeContextMenu(Node* node);
    void drawNodeDragDrop(Node* node);
    void addChild(Node* parent, const std::string& typeName);
    void drawInspectorPanel();
    bool drawInspectorValue(const char* label, SerializeNode& value, Node* node);
    void restartRigidBody(Node* node);

    // -- Viewport (milestone C) -------------------------------------------------
    /// Wraps the scene target's color view into an ImGui texture (cached per
    /// target generation). Returns false while no preview target exists; on
    /// success fills outRect = {x, y, width, height} of the displayed image.
    bool refreshViewportPreview(float outRect[4]);
    /// Per-frame fly-camera update + binding (ED-6.5): applies the fly
    /// gesture (RMB look + WASD/QE move + wheel dolly, live while the preview
    /// image is hovered) to `target` — the ACTIVE camera, chosen by the
    /// caller (the scene CameraNode when present and playback is off, else
    /// the editor-owned camera) — and binds it for the next frame's camera
    /// UBO.
    void updateFlyCamera(CameraNode* target);
    void drawViewportGizmo();
    void applyManipulatedWorld(TransformNode& node, const glm::mat4& manipulatedWorld);

    // -- Viewport picking (ED-1) -------------------------------------------------
    /// Per-frame click tracking over the preview image: a left press+release
    /// inside the image rect without exceeding the drag threshold and without
    /// an ImGuizmo drag in the gesture resolves a pick (gizmo/hierarchy
    /// drags are left alone).
    void updateViewportPicking();
    /// Maps `screenPos` = {x, y} (window coordinates) through the preview
    /// letterbox rect to an NDC ray from the active camera and resolves it:
    /// physics raycast first (hit bodyId -> RigidBodyNode in the tree), then
    /// CPU triangle picking over MeshNodes. A miss clears the selection
    /// unless `keepOnMiss` (Shift+click).
    void resolveViewportPick(const float screenPos[2], bool keepOnMiss);

    // -- Play/Stop transport (ED-2) ------------------------------------------------
    /// Toolbar row at the top of the Viewport panel: Play/Pause toggle +
    /// Stop, the state label and (while a play session is live) the
    /// discard-on-Stop hint.
    void drawPlayToolbar();
    /// Applies a stop queued by stop(): destroys the live scene tree and
    /// rebuilds it from the pre-play snapshot (registry-create + load +
    /// re-attach + resolve pending connections). Frame-boundary work — the
    /// outgoing tree's GPU resources must outlive the frame that referenced
    /// them.
    void applyStopRestore();
    /// Verification hook (inert without the env var): drives play/pause/
    /// stop, logs node world positions and quits from the semicolon-
    /// separated VLK_EDITOR_PLAY_DEBUG grammar (see the .cpp).
    void updatePlayDebugHook();

    // -- Scene tabs (ED-3) -------------------------------------------------------
    /// The scene tab bar at the top of the host window (one tab per open
    /// scene; unsaved dot, middle-click/X close) + the unsaved-changes
    /// prompt modal.
    void drawSceneTabBar();
    /// Resolves a click on the top scene tab bar (scenes only since ED-7 —
    /// script tabs are selected in the Viewport's inner tab group): the
    /// click activates the scene (queued) and shows the Viewport's Scene
    /// tab. Shared by the real bar clicks and the clicktab:N verification
    /// hook.
    void handleTabBarClick(int combinedIndex);
    /// The Save / Don't Save / Cancel modal for the tab pending a close.
    void drawClosePromptModal();
    /// Resolves the pending unsaved-changes prompt: 0 = Save (write the
    /// tab's scene, then close), 1 = Don't Save (close, discard), 2 =
    /// Cancel (abort the close). Shared by the modal and the verification
    /// hook.
    void resolveClosePrompt(int choice);
    /// Writes the tab's scene to its source path and clears the dirty flag.
    void saveTabScene(int index);
    /// Queued tab operations applied by applyPendingNodeDestruction().
    void queueActivateTab(int index);
    void queueCloseTab(int index);
    void applyPendingTabOps();
    /// Re-binds the renderer's camera when the bound node died with a tab
    /// switch/close or a stop restore (it is dereferenced in beginFrame,
    /// before the app's next per-frame re-bind).
    void rebindDanglingCamera();
    /// Verification hook (inert without the env var): drives tab create/
    /// open/activate/close/dirty and quits from the semicolon-separated
    /// VLK_EDITOR_TAB_DEBUG grammar (see the .cpp).
    void updateTabDebugHook();

    // -- Asset browser + script tabs (ED-4) --------------------------------------
    /// The bottom-left Assets panel: filter box + Refresh button, recursive
    /// tree of Paths::base()/assets/ (folder/file glyphs + sizes), double-
    /// click/Enter dispatch via openBrowserEntry(), 2 Hz auto-refresh tick
    /// (listing only — no asset hot-reload).
    void drawBrowserPanel();
    /// Lazily points the browser at Paths::base()/assets/ (first use; the
    /// app's Paths are initialized before the editor renders).
    void ensureBrowserRoot();
    /// Runs a browser row's double-click action (AssetBrowser::actionFor):
    /// .scene -> openScene + queued activation; .lua -> script tab;
    /// .png/.jpg -> texture preview popup; .gltf/... -> mesh info popup;
    /// anything else logs a no-op. Folders do nothing.
    void openBrowserEntry(const BrowserRow& row);
    /// File > Open Project... (ED-6.3): raises + focuses the Assets panel
    /// pre-filtered on ".vproj" (the project picker).
    void openProjectPicker();
    /// ED-7: selects a tab of the Viewport's inner tab group (-1 = the Scene
    /// tab, else the script tab at that index). Shared by the inner tab-bar
    /// clicks (the ED-6.4 every-tab IsItemClicked rule), the Scripts menu's
    /// items and the browser hook's scripttab:N step.
    void selectViewportTab(int index);
    /// ED-7: the Scripts menu's browsable open action — the Assets panel
    /// raised + focused and pre-filtered on ".lua" (the File > Open
    /// Project... pattern, ED-6.3).
    void openScriptPicker();
    /// ED-7: the "Scripts" dropdown in the Viewport window's toolbar row
    /// (always visible, whatever inner tab is selected): open scripts as
    /// items (check mark on the active one, " *" when dirty), "Open
    /// Script..." and Close for the current script. The script editing
    /// surface is drawn INSIDE its Viewport tab (the ED-4 "Script Editor"
    /// window is gone) — see drawViewportPanel.
    void drawScriptsMenu();
    /// Opens (or focuses) the script tab for `path` and selects it. -1 when
    /// the file cannot be read.
    int openScriptTab(const std::filesystem::path& path);
    /// Writes the tab's buffer back to its file through
    /// AssetBrowser::writeScriptFile (the test-covered helper) and clears the
    /// dirty flag. Saving does NOT hot-reload running LuaScripts.
    void saveScriptTab(size_t index);
    /// Closes a script tab: a dirty tab opens the shared unsaved-changes
    /// prompt instead (the modal or the verification hook resolves it via
    /// resolveClosePrompt).
    void requestCloseScriptTab(size_t index);
    void queueScriptClose(size_t index);
    /// Queued script closes, applied by applyPendingNodeDestruction() (the
    /// top tab bar is mid-iteration when a close is requested).
    void applyPendingScriptOps();

    // -- Project (ED-5) -----------------------------------------------------------
    /// The texture preview popup (opened by a browser double-click or the
    /// verification hook): resolves the asset through
    /// Renderer::getTextureView and displays it via ImGui_ImplVulkan_AddTexture
    /// (cached per view + texture epoch, like the viewport preview).
    void drawTexturePreview();
    /// The read-only mesh info popup (file name + vertex/index counts).
    void drawMeshInfo();
    /// Verification hook (inert without the env var): drives the browser
    /// listing/filter and double-click equivalents + script editing/saving +
    /// the Viewport script-tab selection (scripttab:N, closescript) from the
    /// semicolon-separated VLK_EDITOR_BROWSER_DEBUG grammar (see the .cpp).
    void updateBrowserDebugHook();

    // -- Project (ED-5) -----------------------------------------------------------
    /// File > Quit: with unsaved work (dirty scene/script tabs, or an active
    /// project whose shape differs from its file) the shared unsaved-changes
    /// prompt runs first — Save writes every file-backed scene/script + the
    /// project, Don't Save discards everything, Cancel stays. Clean sessions
    /// quit directly; headless (no prompt UI) always quits directly.
    void requestQuit();
    /// The right-aligned menu-bar project title ("name — file.vproj", an
    /// asterisk while the session shape is unsaved). The OS window title is
    /// the app's (Window has no runtime retitle; the editor owns this row).
    void drawProjectTitle();
    /// Queues a close for every open scene + script tab (the project-switch /
    /// quit handoffs; the unsaved prompt resolves FIRST when work is dirty).
    void queueCloseAllTabs();
    /// Queued project switch applied by applyPendingNodeDestruction() AFTER
    /// the tab/script closes drained every tab: the actual New/Open (reads
    /// the .vproj, opens its scene tabs, activates the stored active scene).
    void applyPendingProjectOp();
    /// Verification hook (inert without the env var): drives new-project/
    /// open/save/add-scene/activate and logs the session from the
    /// semicolon-separated VLK_EDITOR_PROJECT_DEBUG grammar (see the .cpp).
    void updateProjectDebugHook();

    /// ED-7: the Viewport panel is a TAB CONTAINER — an inner tab bar with
    /// the Scene tab (preview + picking + gizmos, the ONLY tab whose
    /// selection keeps scene input live) and one tab per open script (the
    /// editing surface inside the tab, dirty dot + close prompt). The
    /// selection + scene-input-gate transition is logged.
    void drawViewportPanel();
    /// ED-7: the Scene tab's content — camera preview, camera binding/fly
    /// update, viewport picking, gizmo, selection summary. Only called while
    /// the Viewport's Scene tab is selected (the scene-input gate).
    void drawViewportSceneContent();
    /// ED-8.2: the popped-out Game window (a real OS window via ImGui
    /// multi-viewport while the viewport flags are on): letterboxed
    /// "game_color" view (the game camera's render), captioned with the
    /// camera it shows. Visible while a play session runs; closed on Stop
    /// (or by the user — reopened on the next Play). Wayland fallback: an
    /// in-editor panel docked beside the Viewport (see drawGameWindow).
    void drawGameWindow();
    /// ED-8.2: the Game window/panel's shared content (caption + the
    /// letterboxed game_color view).
    void drawGameWindowContent();
    /// ED-8.1: binds this frame's cameras — the preview camera to the
    /// editor view (setEditorCamera) and the session camera to the game view
    /// (setCamera: the scene camera while playing/paused, falling back to the
    /// editor camera when no scene camera exists; the same active camera as
    /// the preview while stopped). With the default single-view pipeline
    /// there is no separate editor view: the preview IS the game view, so
    /// only setCamera(previewCamera) runs.
    void bindCameras(CameraNode* previewCamera, CameraNode* sceneCamera);

    // -- Icons (ED-9) -------------------------------------------------------------
    /// Resolves one icon slot through the IconCache (lazily loads the
    /// manifest on first use). Ready -> the wrapped ImGui texture + display
    /// size; Missing/Fallback -> the caller draws its text glyph.
    IconCache::Resolved ensureIcon(const char* iconName);
    /// An icon-only button: when the icon resolves, the button IS the image
    /// (textless button with the icon drawn over its frame, vertically
    /// centered; the fixed `width` slot or content-sized at 0) + a hover
    /// tooltip. Not drawn when the icon is unavailable — the caller renders
    /// its pre-ED-9 text button as the text fallback instead.
    IconButtonResult iconButton(const char* id, const char* iconName,
                                const char* tooltip, float width = 0.0f);
    IconButtonResult iconButton(const char* id, const IconCache::Resolved& icon,
                                const char* tooltip, float width = 0.0f);
    /// The icon-image part of a slot (vertically centered on the current
    /// text line; `restoreTextY` puts the cursor back on the text baseline
    /// afterwards so following SameLine text stays aligned). Nothing drawn
    /// when the slot is not Ready.
    void drawIconImage(const IconCache::Resolved& icon, bool restoreTextY);
    /// Help > Reload Icons: re-reads the icon manifest + re-resolves every
    /// icon from disk (the hot-swap action — overwrite a PNG, then this;
    /// also lifts text fallbacks once missing files are restored).
    void reloadIcons();

    void drawStatsPanel();
    void requestNewScene();
    void saveCurrentScene();
    void saveSceneAs(std::string_view relativePath);
};

} // namespace vlk

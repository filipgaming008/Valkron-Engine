#pragma once

#include "vlk/Core/Defines.hpp"

#include <glm/glm.hpp>

#include <cstdint>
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
class SerializeNode;

/// Editor transport state (ED-2). Stopped: the scene shows its saved (pre-
/// play) state and the simulation is off. Playing: physics + node updates
/// step (the application's existing playing gate). Paused: the simulation is
/// frozen while rendering and editing continue; Play resumes it, Stop always
/// restores the pre-play snapshot.
enum class PlayState { Stopped, Playing, Paused };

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
///    image, gizmo operation toolbar and an optional editor fly camera.
///  - Editor camera: a standalone CameraNode owned by the editor (never
///    attached to the scene tree). While "Fly camera" is checked it replaces
///    the application's camera binding (right-mouse look, WASD+QE fly,
///    wheel dolly); releasing the toggle restores the scene camera.
///  - Gizmos: ImGuizmo translate/rotate/scale on the selected TransformNode
///    (world-space manipulation converted back to local space).
///  - Undo/redo: transform edits (gizmo drags + inspector widgets) and node
///    deletions (serialized-subtree snapshots), Ctrl+Z/Ctrl+Y, history cap.
///  - Scene files: Save Scene As... modal and New Scene (untitled.scene).
///  - Play/Stop transport (ED-2): ▶ Play / ⏸ Pause / ⏹ Stop toolbar over the
///    viewport. Play captures the active scene into a snapshot; Stop rebuilds
///    the tree from it — play-session edits are discarded.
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

    // -- Editor camera ---------------------------------------------------------
    /// The viewport's fly camera state. While on, the editor binds its own
    /// standalone CameraNode to the renderer every frame (overriding the
    /// application's camera); turning it off restores the scene's camera.
    /// Gizmos are available either way (they use the active camera's matrices).
    bool useEditorCamera() const;
    void setUseEditorCamera(bool enabled);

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
    void updateEditorCamera();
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

    void drawViewportPanel();
    void drawStatsPanel();
    void requestNewScene();
    void saveCurrentScene();
    void saveSceneAs(std::string_view relativePath);
};

} // namespace vlk

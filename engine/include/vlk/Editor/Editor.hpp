#pragma once

#include "vlk/Core/Defines.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace vlk {

class Window;
class Renderer;
class CommandBuffer;
class Node;
class SerializeNode;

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
/// simulation via playing().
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
    /// Bound to the editor's Play/Pause control; the application loop only
    /// steps physics + node updates while this is true (rendering continues).
    bool playing() const;
    void setPlaying(bool playing);

    /// Invoked on File -> Quit. Application::run wires this to quit().
    void setQuitCallback(std::function<void()> callback);

    /// Processes queued hierarchy operations (Delete, drag&drop reparenting)
    /// at a frame boundary. Destroying nodes mid-frame would free GPU
    /// resources the command buffer being recorded references, so the panels
    /// only queue the operations and the application loop calls this after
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
    bool drawInspectorValue(const char* label, SerializeNode& value);
    void restartRigidBody(Node* node);
    void drawViewportPanel();
    void drawStatsPanel();
    void requestNewScene();
    void saveCurrentScene();
};

} // namespace vlk

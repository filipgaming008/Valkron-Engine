#pragma once

#include "vlk/Core/Defines.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace vlk {

class Window;
class InputManager;
class Renderer;
class CommandBuffer;
class EventBus;
class Node;
class SceneManager;
class PhysicsWorld;
class Editor;
struct EngineContext;
struct WindowConfig;

struct VLK_API AppConfig {
    std::string title = "Valkron App";
    uint32_t width = 1280;
    uint32_t height = 720;
    bool resizable = true;
    bool maximized = false;
    bool vsync = true;
    /// Physics tick rate in Hz (default 60). The engine steps
    /// onPhysicsUpdate(fixedDt) with fixedDt = 1/fixedUpdateHz.
    float fixedUpdateHz = 60.0f;
};

/// Owns the game loop and system wiring. Applications subclass it and
/// override the lifecycle hooks:
///
///     class MyGame : public vlk::Application {
///         void onConfigure(vlk::AppConfig& cfg) override { cfg.title = "My Game"; }
///         void onInit() override { /* create nodes, load scenes */ }
///         void onEditorInit(vlk::Editor& editor) override { editor.setScene(&getRootNode()); }
///         void onUpdate(float dt) override { /* per-frame game logic */ }
///         void onPhysicsUpdate(float fixedDt) override { /* physics/world sim */ }
///         void onRender(vlk::CommandBuffer* cmd) override { /* submit draws */ }
///         void onShutdown() override { /* cleanup */ }
///     };
///
/// Loop order per frame:
///     poll events -> input actions -> queued event dispatch ->
///     physics steps (fixed, while the editor is playing) -> onUpdate ->
///     render -> editor overlay -> present
class VLK_API Application {
public:
    Application();
    virtual ~Application();

    /// Runs the loop until quit() or window close. Returns process exit code.
    int run();

protected:
    // -- Lifecycle hooks -----------------------------------------------------
    virtual void onConfigure(AppConfig&) {}
    /// Systems are ready (window, input, renderer, bus). Subscribe to events,
    /// create content here.
    virtual void onInit() {}
    virtual void onShutdown() {}
    /// The editor shell is ready (ImGui backends initialized against the
    /// renderer). Wire the scene root into it here:
    ///     editor.setScene(&getRootNode());
    virtual void onEditorInit(Editor&) {}

    // -- Per-frame hooks -----------------------------------------------------
    /// Called once per frame with the variable frame delta (clamped).
    virtual void onUpdate(float) {}
    /// Called at a fixed rate (fixedUpdateHz) with a fixed timestep. Runs zero
    /// or more times per frame depending on frame time.
    virtual void onPhysicsUpdate(float) {}
    /// Render submission point. Only called when a command buffer was acquired.
    virtual void onRender(CommandBuffer*) {}

    // -- System access -------------------------------------------------------
    Window& getWindow();
    const Window& getWindow() const;
    InputManager& getInput();
    Renderer& getRenderer();
    PhysicsWorld& getPhysicsWorld();
    EventBus& getBus();
    /// The editor shell (always created by run(); render output overlays the
    /// final swapchain pass).
    Editor& getEditor();

    /// Persistent tree root: loaded scenes attach here and tick every frame.
    Node& getRootNode();
    /// Scene manager bound to getRootNode() (loads/changeScene/instantiate).
    SceneManager& getSceneManager();

    /// Stops the loop after the current frame.
    void quit(std::string reason = {});

private:
    AppConfig config_;
    struct Systems;
    std::unique_ptr<Systems> systems_;
    std::shared_ptr<Node> rootNode_;
    std::unique_ptr<EngineContext> context_;
    bool running_ = false;
};

} // namespace vlk

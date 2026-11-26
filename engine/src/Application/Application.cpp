#include "vlk/Application/Application.hpp"

#include "vlk/Core/Assert.hpp"
#include "vlk/Core/EngineContext.hpp"
#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Editor/Editor.hpp"
#include "vlk/Event/EventBus.hpp"
#include "vlk/Event/EngineEvents.hpp"
#include "vlk/Input/InputManager.hpp"
#include "vlk/Lua/LuaScript.hpp"
#include "vlk/Lua/ScriptHost.hpp"
#include "vlk/Node/Node.hpp"
#include "vlk/Node/NodeTypeRegistry.hpp"
#include "vlk/Node/Signal.hpp"
#include "vlk/Node/TransformNode.hpp"
#include "vlk/Physics/PhysicsWorld.hpp"
#include "vlk/Physics/RigidBodyNode.hpp"
#include "vlk/Audio/AudioDevice.hpp"
#include "vlk/Audio/AudioSourceNode.hpp"
#include "vlk/UI/Widget.hpp"
#include "vlk/UI/Containers.hpp"
#include "vlk/UI/Menu.hpp"
#include "vlk/Render/Camera.hpp"
#include "vlk/Render/MeshNode.hpp"
#include "vlk/Render/Renderer.hpp"
#include "vlk/UI/UIRenderer.hpp"
#include "vlk/Scene/SceneManager.hpp"
#include "vlk/Window/Window.hpp"

#include <chrono>

namespace vlk {

struct Application::Systems {
    std::unique_ptr<Window> window;
    std::unique_ptr<InputManager> input;
    std::unique_ptr<Renderer> renderer;
    std::unique_ptr<PhysicsWorld> physics;
    std::unique_ptr<AudioDevice> audio;
    std::unique_ptr<Editor> editor;
    EventBus::Connection windowClosed;
    EventBus::Connection windowResized;
};

Application::Application()
    : systems_(std::make_unique<Systems>()) {}

Application::~Application() = default;

Window& Application::getWindow() { return *systems_->window; }
const Window& Application::getWindow() const { return *systems_->window; }
InputManager& Application::getInput() { return *systems_->input; }
Renderer& Application::getRenderer() { return *systems_->renderer; }
EventBus& Application::getBus() { return EventBus::get(); }
PhysicsWorld& Application::getPhysicsWorld() { return *systems_->physics; }
Editor& Application::getEditor() { return *systems_->editor; }
Node& Application::getRootNode() { return *rootNode_; }
SceneManager& Application::getSceneManager() { return SceneManager::get(); }

void Application::quit(std::string reason) {
    if (!running_)
        return;
    running_ = false;
    VLK_LOG_INFO("Shutdown requested: {}", reason.empty() ? "(no reason)" : reason);
}

int Application::run() {
    config_ = AppConfig{};
    onConfigure(config_);

    Log::init(LogLevel::Info);
    VLK_LOG_INFO("{} v{} initializing", VLK_ENGINE_NAME, VLK_VERSION_STRING);

    fs::Paths::initFromExecutable();

    if (!Window::initPlatformGLFW()) {
        VLK_LOG_ERROR("Failed to initialize GLFW");
        return 1;
    }

    WindowConfig windowConfig;
    windowConfig.title = config_.title;
    windowConfig.width = config_.width;
    windowConfig.height = config_.height;
    windowConfig.resizable = config_.resizable;
    windowConfig.maximized = config_.maximized;
    windowConfig.vsync = config_.vsync;

    systems_->window = std::make_unique<Window>();
    if (!systems_->window->init(windowConfig)) {
        VLK_LOG_ERROR("Failed to create window '{}'", config_.title);
        Window::shutdownPlatformGLFW();
        return 1;
    }

    systems_->input = std::make_unique<InputManager>();
    if (!systems_->input->init(*systems_->window)) {
        VLK_LOG_ERROR("Failed to initialize input");
        systems_->window->destroy();
        Window::shutdownPlatformGLFW();
        return 1;
    }

    // Persistent engine root: scenes attach here and are ticked every frame.
    rootNode_ = std::make_shared<Node>("engine-root");
    rootNode_->startTree(); // marks the tree active so attached scenes start
    SceneManager::get().init(rootNode_.get());

    // Fixed-timestep physics world (bodies are created by node onStart).
    systems_->physics = std::make_unique<PhysicsWorld>();
    systems_->physics->init();

    // Audio device (clips are registered by AudioSourceNode onStart).
    systems_->audio = std::make_unique<AudioDevice>();
    if (!systems_->audio->init())
        VLK_LOG_WARN("Audio device unavailable; audio nodes will be silent");

    // Register engine builtin node types for scene manifests.
    registerNodeType<TransformNode>();
    registerNodeType<RigidBodyNode>();
    registerNodeType<CameraNode>();
    registerNodeType<AudioSourceNode>();
    registerNodeType<MeshNode>();
    registerNodeType<WidgetNode>();
    registerNodeType<Panel>();
    registerNodeType<Button>();
    registerNodeType<CheckBox>();
    registerNodeType<Slider>();
    registerNodeType<ProgressBar>();
    registerNodeType<Label>();
    registerNodeType<VBox>();
    registerNodeType<HBox>();
    registerNodeType<Grid>();
    registerNodeType<TextInput>();
    registerNodeType<MenuItem>();
    registerNodeType<Menu>();
    registerNodeType<MenuBar>();
    registerNodeType<PopupMenu>();
    registerNodeType<Dialog>();
    registerScriptType<LuaScript>();

    // Scripts reach engine systems through the process-wide host context.
    ScriptHost::get().configure(systems_->input.get(), rootNode_.get());

    systems_->renderer = std::make_unique<Renderer>();
    if (!systems_->renderer->init(*systems_->window)) {
        VLK_LOG_ERROR("Failed to initialize renderer");
        systems_->input->shutdown();
        systems_->window->destroy();
        Window::shutdownPlatformGLFW();
        return 2;
    }

    // Game UI renderer (widget quads + text into the final pass).
    UIRenderer::get().init(*systems_->renderer);

    // Internal event wiring: window close + resize routing.
    systems_->windowClosed = getBus().subscribe<WindowClosed>(
        [this](const WindowClosed&) {
            quit("window closed");
            return false;
        });
    systems_->windowResized = getBus().subscribe<WindowResized>(
        [this](const WindowResized&) {
            systems_->renderer->handleResize();
            return false;
        });

    running_ = true;
    onInit();

    // Editor shell: created for every application (apps wire their scene into
    // it via onEditorInit). A failed init keeps the app running without UI.
    systems_->editor = std::make_unique<Editor>();
    if (systems_->editor->init(*systems_->window, *systems_->renderer)) {
        systems_->editor->setQuitCallback([this] { quit("editor menu"); });
        onEditorInit(*systems_->editor);
    } else {
        VLK_LOG_ERROR("Editor initialization failed; continuing without editor UI");
    }

    const float fixedDt = 1.0f / (config_.fixedUpdateHz > 0.0f ? config_.fixedUpdateHz : 60.0f);
    float accumulator = 0.0f;
    const float maxFrameDt = 0.25f;

    // The frame context: everything systems and nodes reach through
    // vlk::context() during the loop.
    context_ = std::make_unique<EngineContext>();
    context_->events = &getBus();
    context_->input = systems_->input.get();
    context_->window = systems_->window.get();
    context_->renderer = systems_->renderer.get();
    context_->physics = systems_->physics.get();
    context_->audio = systems_->audio.get();
    context_->scenes = &SceneManager::get();
    context_->scripts = &ScriptHost::get();
    context_->sceneRoot = rootNode_.get();
    context_->fixedDt = fixedDt;
    context_->playing = true;

    auto lastTime = std::chrono::steady_clock::now();

    while (running_ && !systems_->window->shouldClose()) {
        Window::pollEvents();

        const auto now = std::chrono::steady_clock::now();
        float dt = std::chrono::duration<float>(now - lastTime).count();
        lastTime = now;
        dt = std::min(dt, maxFrameDt);

        // Publish the frame context for everything the loop ticks.
        context_->sceneRoot = rootNode_.get();
        context_->fixedDt = fixedDt;
        context_->frameTime += dt;
        currentContext() = context_.get();

        // The editor's play state gates simulation (rendering continues):
        // physics + node updates step only while the transport is Playing
        // (Stopped and Paused keep the frame rendering + editing). Its input
        // capture gates game actions (InputManager).
        const bool playing = !systems_->editor ||
                             systems_->editor->playState() == PlayState::Playing;
        context_->playing = playing;
        systems_->input->setUIWantsInput(systems_->editor &&
                                         (systems_->editor->wantsMouse() ||
                                          systems_->editor->wantsKeyboard()));

        // Input transitions (action pressed/released events) + queued events.
        systems_->input->beginFrame();
        getBus().dispatch();

        // Fixed-timestep physics: simulate the world, then let nodes react
        // (bodies sync their transforms), then the app hook. Paused: no
        // accumulation, so resuming starts at a fresh fixed step.
        if (playing) {
            accumulator += dt;
            while (accumulator >= fixedDt && running_) {
                systems_->physics->step(fixedDt);
                rootNode_->physicsUpdate(fixedDt);
                onPhysicsUpdate(fixedDt);
                accumulator -= fixedDt;
            }
        } else {
            accumulator = 0.0f;
        }

        // Variable-rate update: scene tree, then app hook.
        if (playing) {
            rootNode_->update(dt);
            onUpdate(dt);
        }

        // Render (skip frames while the swapchain is recreating). The editor
        // UI records after the app's draws; endFrame() places its draw data
        // into the final swapchain pass.
        if (CommandBuffer* cmd = systems_->renderer->beginFrame()) {
            // Game UI batch build: widget quads + glyph text for this frame
            // (ring buffer is sliced per frame in flight — must run before
            // endFrame on every successful acquire).
            uint32_t uiWidth = 0;
            uint32_t uiHeight = 0;
            systems_->window->framebufferSize(uiWidth, uiHeight);
            UIRenderer::get().buildFrame(*rootNode_,
                                         {static_cast<float>(uiWidth),
                                          static_cast<float>(uiHeight)});

            onRender(cmd);
            MeshNode::renderTree(*systems_->renderer, cmd, *rootNode_);
            if (systems_->editor)
                systems_->editor->render(cmd);
            systems_->renderer->endFrame();
        }

        // Scene switches apply outside the update/render ticks; deferred
        // editor operations (Delete / reparent) follow at the same boundary.
        currentContext() = nullptr; // context is only valid inside the loop
        SceneManager::get().applyPendingSceneChange();
        if (systems_->editor)
            systems_->editor->applyPendingNodeDestruction();
    }

    currentContext() = nullptr;
    context_.reset();
    running_ = false;
    onShutdown();

    systems_->windowClosed.unsubscribe();
    systems_->windowResized.unsubscribe();
    getBus().clear();

    SceneManager::get().shutdown();
    ScriptHost::get().clear();
    rootNode_.reset();
    // Editor backends must release their device/window state while the
    // renderer and window are still alive.
    if (systems_->editor) {
        systems_->editor->shutdown();
        systems_->editor.reset();
    }
    systems_->physics->shutdown();
    systems_->audio->shutdown();
    // Game UI teardown precedes the renderer (owns Vulkan objects against it).
    UIRenderer::get().shutdown();
    systems_->renderer->shutdown();
    systems_->input->shutdown();
    systems_->window->destroy();
    Window::shutdownPlatformGLFW();

    Log::shutdown();
    return 0;
}

} // namespace vlk

#include <vlk/Application/Application.hpp>
#include <vlk/Core/FileSystem.hpp>
#include <vlk/Core/Hash.hpp>
#include <vlk/Core/Log.hpp>
#include <vlk/Event/EventBus.hpp>
#include <vlk/Event/EngineEvents.hpp>
#include <vlk/Input/InputManager.hpp>
#include <vlk/Input/KeyNames.hpp>
#include <vlk/Render/Renderer.hpp>
#include <vlk/Scene/SceneManager.hpp>
#include <vlk/Window/Window.hpp>

#include <cmath>

/// The sample app: a colored triangle rendered by Vulkan. Space shifts the
/// triangle color through a hue cycle (via the input action system), Escape
/// quits (also via actions), and the window close button quits via events.
class SandboxApp final : public vlk::Application {
protected:
    void onConfigure(vlk::AppConfig& config) override {
        config.title = "Valkron Sandbox";
        config.width = 1280;
        config.height = 720;
    }

    void onInit() override {
        // Input actions from a JSON manifest (remappable without recompiling).
        if (!getInput().loadActionMap(vlk::fs::Paths::assetPath("actions.json")))
            VLK_LOG_WARN("Sandbox: actions.json not loaded, action bindings empty");

        // Event-driven wiring: quit on the "quit" action or window close.
        quitAction_ = getBus().subscribe<vlk::ActionPressed>(
            [this](const vlk::ActionPressed& e) {
                if (e.id == vlk::fnv1a64("quit")) {
                    quit("quit action");
                    return true;
                }
                if (e.id == vlk::fnv1a64("next_color")) {
                    colorIndex_ = (colorIndex_ + 1) % colorCount;
                    VLK_LOG_INFO("Triangle color -> {}", colorIndex_);
                    return true;
                }
                return false;
            });

        windowClosed_ = getBus().subscribe<vlk::WindowClosed>(
            [this](const vlk::WindowClosed&) {
                quit("window closed");
                return true;
            });

        // Boot into the sandbox scene (data-driven: JSON node tree).
        if (getSceneManager().loadScene(vlk::fs::Paths::assetPath("scenes/sandbox.scene")))
            VLK_LOG_INFO("Sandbox scene loaded");
        else
            VLK_LOG_WARN("Sandbox scene failed to load; running without a scene");

        VLK_LOG_INFO("Sandbox initialized (Space = next color, Escape = quit)");
    }

    void onUpdate(float dt) override {
        hue_ = std::fmod(hue_ + dt * 0.05f, 1.0f);
    }

    void onRender(vlk::CommandBuffer* cmd) override {
        // Triangle geometry in NDC; slight hue drift keeps the frame loop visible.
        const float positions[3][4] = {
            {-0.6f, -0.6f, 0.0f, 1.0f},
            { 0.6f, -0.6f, 0.0f, 1.0f},
            { 0.0f,  0.6f, 0.0f, 1.0f},
        };

        static const vlk::ClearColor palette[colorCount] = {
            {0.9f, 0.3f, 0.15f, 1.0f},
            {0.2f, 0.75f, 0.4f, 1.0f},
            {0.3f, 0.45f, 0.95f, 1.0f},
        };
        vlk::ClearColor color = palette[colorIndex_];
        const float drift = 0.08f * std::sin(hue_ * 6.2831853f);
        color.r = std::clamp(color.r + drift, 0.0f, 1.0f);
        color.b = std::clamp(color.b - drift, 0.0f, 1.0f);

        getRenderer().drawDemoTriangle(cmd, positions, color);
    }

private:
    static constexpr int colorCount = 3;

    vlk::EventBus::Connection quitAction_;
    vlk::EventBus::Connection windowClosed_;
    int colorIndex_ = 0;
    float hue_ = 0.0f;
};

int main() {
    vlk::Log::init(vlk::LogLevel::Info);

    SandboxApp app;
    return app.run();
}

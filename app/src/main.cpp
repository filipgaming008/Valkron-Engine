#include <vlk/Application/Application.hpp>
#include <vlk/Core/FileSystem.hpp>
#include <vlk/Core/Hash.hpp>
#include <vlk/Core/Log.hpp>
#include <vlk/Event/EventBus.hpp>
#include <vlk/Event/EngineEvents.hpp>
#include <vlk/Input/InputManager.hpp>
#include <vlk/Input/KeyNames.hpp>
#include <vlk/Physics/RigidBodyNode.hpp>
#include <vlk/Render/Camera.hpp>
#include <vlk/Render/Mesh.hpp>
#include <vlk/Render/Renderer.hpp>
#include <vlk/Scene/SceneManager.hpp>
#include <vlk/Window/Window.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>

/// The sample app: a lit 3D mini-scene rendered by Vulkan. The physics crate
/// (box mesh) falls and comes to rest on the floor plane, a static sphere
/// marker sits beside it, and the scene's CameraNode feeds the renderer's
/// view/projection. Space cycles the crate color through a palette (via the
/// input action system), Escape quits (also via actions), and the window
/// close button quits via events.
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
                    VLK_LOG_INFO("Crate color -> {}", colorIndex_);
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

        // The scene's camera drives the renderer's view/projection.
        if (auto* camera = dynamic_cast<vlk::CameraNode*>(
                getRootNode().findChild("camera", /*recursive=*/true))) {
            getRenderer().setCamera(camera);
        } else {
            VLK_LOG_WARN("Sandbox: no CameraNode named 'camera' in the scene");
        }

        // Static demo geometry, uploaded once through the renderer's
        // allocator (create once, draw on many frames).
        crateMesh_ = vlk::GpuMesh::create(getRenderer(), vlk::makeBoxMesh({0.4f, 0.4f, 0.4f}));
        sphereMesh_ = vlk::GpuMesh::create(getRenderer(), vlk::makeSphereMesh(0.5f));
        floorMesh_ = vlk::GpuMesh::create(getRenderer(), vlk::makePlaneMesh({10.0f, 10.0f}));

        VLK_LOG_INFO("Sandbox initialized (Space = next color, Escape = quit)");
    }

    void onUpdate(float dt) override {
        hue_ = std::fmod(hue_ + dt * 0.05f, 1.0f);
    }

    void onRender(vlk::CommandBuffer* cmd) override {
        auto& renderer = getRenderer();

        // Crate tint cycles through the palette with a subtle hue drift so
        // the frame loop stays visible.
        static const vlk::ClearColor palette[colorCount] = {
            {0.9f, 0.3f, 0.15f, 1.0f},
            {0.2f, 0.75f, 0.4f, 1.0f},
            {0.3f, 0.45f, 0.95f, 1.0f},
        };
        vlk::ClearColor color = palette[colorIndex_];
        const float drift = 0.08f * std::sin(hue_ * 6.2831853f);
        color.r = std::clamp(color.r + drift, 0.0f, 1.0f);
        color.b = std::clamp(color.b - drift, 0.0f, 1.0f);
        const glm::vec4 crateTint{color.r, color.g, color.b, color.a};

        if (auto* crate = findBody("crate"))
            renderer.drawMesh(cmd, crateMesh_, crate->worldMatrix(), crateTint);
        if (auto* floor = findBody("floor"))
            renderer.drawMesh(cmd, floorMesh_, floor->worldMatrix(),
                              {0.55f, 0.57f, 0.60f, 1.0f});

        // Sphere marker floating beside the crate's drop zone (all three
        // primitive generators show up in the demo scene).
        static const glm::mat4 sphereModel =
            glm::translate(glm::mat4(1.0f), glm::vec3{-2.5f, 0.5f, 0.0f});
        renderer.drawMesh(cmd, sphereMesh_, sphereModel, {0.85f, 0.45f, 0.15f, 1.0f});
    }

    void onShutdown() override {
        // GPU buffers must go before the renderer shuts down; destroy() waits
        // for the device idle, so a frame still in flight is safe.
        crateMesh_.destroy();
        sphereMesh_.destroy();
        floorMesh_.destroy();
    }

private:
    static constexpr int colorCount = 3;

    vlk::RigidBodyNode* findBody(const char* name) {
        return dynamic_cast<vlk::RigidBodyNode*>(
            getRootNode().findChild(name, /*recursive=*/true));
    }

    vlk::EventBus::Connection quitAction_;
    vlk::EventBus::Connection windowClosed_;
    vlk::GpuMesh crateMesh_;
    vlk::GpuMesh sphereMesh_;
    vlk::GpuMesh floorMesh_;
    int colorIndex_ = 0;
    float hue_ = 0.0f;
};

int main() {
    vlk::Log::init(vlk::LogLevel::Info);

    SandboxApp app;
    return app.run();
}

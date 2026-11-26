#include <vlk/Application/Application.hpp>
#include <vlk/Core/FileSystem.hpp>
#include <vlk/Core/Hash.hpp>
#include <vlk/Core/Log.hpp>
#include <vlk/Editor/Editor.hpp>
#include <vlk/Event/EventBus.hpp>
#include <vlk/Event/EngineEvents.hpp>
#include <vlk/Input/InputManager.hpp>
#include <vlk/Render/Camera.hpp>
#include <vlk/Render/Renderer.hpp>
#include <vlk/Scene/SceneManager.hpp>
#include <vlk/Window/Window.hpp>

/// The sample app: everything visible is a NODE in app/assets/scenes/
/// sandbox.scene (ED-6.1 migrated the legacy direct-drawn demo geometry —
/// crate/floor MeshNodes under their RigidBodyNodes, the standalone
/// "mesh-crate" MeshNode; the old sphere marker was removed with its
/// main.cpp-only draw). The falling crate + floor are RigidBodyNodes whose
/// MeshNode children follow the body transforms, and every object is
/// pickable/editable through the editor (hierarchy, gizmos, inspector).
/// Materials are immutable snapshots edited live in the inspector — there is
/// no Space color-cycle anymore (the action map entry remains but nothing
/// subscribes to it). Escape quits (also via actions), and the window close
/// button quits via events.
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
                return false;
            });

        windowClosed_ = getBus().subscribe<vlk::WindowClosed>(
            [this](const vlk::WindowClosed&) {
                quit("window closed");
                return true;
            });

        // Boot into the sandbox scene (data-driven: JSON node tree). The
        // demo objects live in the scene file — see the class comment.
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

        VLK_LOG_INFO("Sandbox initialized (Escape = quit)");
    }

    void onEditorInit(vlk::Editor& editor) override {
        // The editor inspects the engine root: the loaded scene tree with all
        // its nodes (rigid bodies + mesh children + camera). The transport
        // toolbar (Play/Pause/Stop, ED-2) gates physics + node updates; the
        // sandbox boots STOPPED — the pre-play scene is the untouched loaded
        // state, and Play/Stop never permanently edits it (Stop restores the
        // snapshot).
        editor.setScene(&getRootNode());
        VLK_LOG_INFO("Sandbox editor attached (hierarchy/inspector over the engine root)");
    }

    void onRender(vlk::CommandBuffer*) override {
        // Re-bind the scene camera every frame: the renderer's camera UBO is
        // uploaded in beginFrame from the currently bound node, scene
        // switches invalidate the old node (an unbound/null camera renders
        // with an identity view), and the editor's fly camera temporarily
        // overrides this binding (see Editor::updateFlyCamera — it moves the
        // ACTIVE camera, the scene camera included, ED-6.5). MeshNodes are
        // drawn by Application's MeshNode::renderTree pass right after
        // onRender — there are no direct draws in the app anymore.
        getRenderer().setCamera(dynamic_cast<vlk::CameraNode*>(
            getRootNode().findChild("camera", /*recursive=*/true)));
    }

private:
    vlk::EventBus::Connection quitAction_;
    vlk::EventBus::Connection windowClosed_;
};

int main() {
    vlk::Log::init(vlk::LogLevel::Info);

    SandboxApp app;
    return app.run();
}

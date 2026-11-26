#include <vlk/Application/Application.hpp>
#include <vlk/Core/FileSystem.hpp>
#include <vlk/Core/Hash.hpp>
#include <vlk/Core/Log.hpp>
#include <vlk/Editor/Editor.hpp>
#include <vlk/Event/EventBus.hpp>
#include <vlk/Event/EngineEvents.hpp>
#include <vlk/Input/InputManager.hpp>
#include <vlk/Input/KeyNames.hpp>
#include <vlk/Node/Node.hpp>
#include <vlk/Physics/RigidBodyNode.hpp>
#include <vlk/Render/Camera.hpp>
#include <vlk/Render/Material.hpp>
#include <vlk/Render/Mesh.hpp>
#include <vlk/Render/MeshNode.hpp>
#include <vlk/Render/Renderer.hpp>
#include <vlk/Render/Texture.hpp>
#include <vlk/Scene/SceneManager.hpp>
#include <vlk/Window/Window.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <memory>

/// The sample app: a lit, textured 3D mini-scene rendered by Vulkan. The
/// physics crate (box mesh) falls and comes to rest on the floor plane, a
/// static sphere marker sits beside it, and a glTF-loaded box sits in front —
/// drawn by a MeshNode (the engine's renderTree pass). Materials are
/// immutable snapshots (texture + tint + shininess): the floor samples a
/// procedural checker texture, the crate cycles through three pre-created
/// materials on the "next_color" action (Space), and the sphere keeps using
/// the legacy tint-based drawMesh overload. Escape quits (also via actions),
/// and the window close button quits via events.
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
                    crateColorIndex_ = (crateColorIndex_ + 1) % crateColorCount;
                    VLK_LOG_INFO("Crate material -> {}", crateColorIndex_);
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

        // Procedural checker texture (8x8 tiles at 1px = an 8x8 checkerboard
        // across the 20m plane -> 2.5m tiles), generated in code — no asset
        // file needed.
        constexpr uint32_t checkerSize = 8;
        std::array<uint8_t, checkerSize * checkerSize * 4> checkerPixels{};
        for (uint32_t y = 0; y < checkerSize; ++y) {
            for (uint32_t x = 0; x < checkerSize; ++x) {
                const bool dark = (x + y) % 2 == 0;
                const uint8_t shade = dark ? 120 : 235;
                const size_t offset = (y * checkerSize + x) * 4;
                checkerPixels[offset + 0] = shade;
                checkerPixels[offset + 1] = shade;
                checkerPixels[offset + 2] = shade;
                checkerPixels[offset + 3] = 255;
            }
        }
        checkerTexture_ = vlk::Texture::createFromPixels(
            getRenderer(), checkerSize, checkerSize, checkerPixels.data());

        // Materials: immutable snapshots (texture + tint + shininess). The
        // floor samples the procedural checker texture, the crate cycles
        // through three pre-created tinted variants of the checker.png asset.
        const glm::vec4 crateTints[crateColorCount] = {
            {0.9f, 0.3f, 0.15f, 1.0f},
            {0.2f, 0.75f, 0.4f, 1.0f},
            {0.3f, 0.45f, 0.95f, 1.0f},
        };
        for (int i = 0; i < crateColorCount; ++i) {
            vlk::MaterialData data;
            data.albedoTint = crateTints[i];
            data.texturePath = "textures/checker.png"; // asset texture for the crate
            data.shininess = 32.0f;
            crateMaterials_[i] = vlk::Material::create(getRenderer(), data);
        }
        {
            vlk::MaterialData data;
            data.albedoTint = {1.0f, 1.0f, 1.0f, 1.0f};
            data.texturePath = ""; // no path: use the procedural texture handle
            data.textureId = checkerTexture_.id();
            data.shininess = 8.0f;
            floorMaterial_ = vlk::Material::create(getRenderer(), data);
        }
        if (!checkerTexture_.valid() || !floorMaterial_.valid())
            VLK_LOG_WARN("Sandbox: textured materials unavailable; drawing with defaults");

        // A glTF-loaded box in front, drawn by a MeshNode (exercises the
        // node-based render path: lazy load + material + world matrix).
        gltfCrate_ = std::make_shared<vlk::MeshNode>("gltf-crate");
        gltfCrate_->meshPath = "meshes/unit_box.gltf";
        gltfCrate_->material.albedoTint = {0.95f, 0.6f, 0.2f, 1.0f};
        gltfCrate_->material.shininess = 64.0f;
        gltfCrate_->setScale({0.8f, 0.8f, 0.8f});
        gltfCrate_->setPosition({-0.2f, 0.4f, 1.8f});
        getRootNode().addChild(gltfCrate_);

        VLK_LOG_INFO("Sandbox initialized (Space = next crate material, Escape = quit)");
    }

    void onEditorInit(vlk::Editor& editor) override {
        // The editor inspects the engine root: the loaded scene tree plus any
        // standalone nodes (the glTF crate). The transport toolbar (Play/
        // Pause/Stop, ED-2) gates physics + node updates; the sandbox boots
        // STOPPED — the pre-play scene is the untouched loaded state, and
        // Play/Stop never permanently edits it (Stop restores the snapshot).
        editor.setScene(&getRootNode());
        VLK_LOG_INFO("Sandbox editor attached (hierarchy/inspector over the engine root)");
    }

    void onRender(vlk::CommandBuffer* cmd) override {
        auto& renderer = getRenderer();

        // Re-bind the scene camera every frame: the renderer's camera UBO is
        // uploaded in beginFrame from the currently bound node, scene
        // switches invalidate the old node (an unbound/null camera renders
        // with an identity view), and the editor's fly camera temporarily
        // overrides this binding in its own render pass (see
        // Editor::updateEditorCamera).
        renderer.setCamera(dynamic_cast<vlk::CameraNode*>(
            getRootNode().findChild("camera", /*recursive=*/true)));

        if (auto* crate = findBody("crate"))
            renderer.drawMesh(cmd, crateMesh_, crate->worldMatrix(),
                              crateMaterials_[crateColorIndex_]);
        if (auto* floor = findBody("floor"))
            renderer.drawMesh(cmd, floorMesh_, floor->worldMatrix(), floorMaterial_);

        // Sphere marker floating beside the crate's drop zone (all three
        // primitive generators show up in the demo scene). Uses the legacy
        // tint-based drawMesh overload (white fallback material internally).
        static const glm::mat4 sphereModel =
            glm::translate(glm::mat4(1.0f), glm::vec3{-2.5f, 0.5f, 0.0f});
        renderer.drawMesh(cmd, sphereMesh_, sphereModel, {0.85f, 0.45f, 0.15f, 1.0f});

        // The MeshNode crate is drawn by Application's MeshNode::renderTree
        // pass right after onRender.
    }

    void onShutdown() override {
        // GPU buffers/materials must go before the renderer shuts down;
        // destroy() waits for the device idle, so a frame still in flight is
        // safe. The MeshNode cleans up its own material in onDestroy.
        crateMesh_.destroy();
        sphereMesh_.destroy();
        floorMesh_.destroy();
        for (auto& material : crateMaterials_)
            material.destroy();
        floorMaterial_.destroy();
        checkerTexture_.destroy();
    }

private:
    static constexpr int crateColorCount = 3;

    vlk::RigidBodyNode* findBody(const char* name) {
        return dynamic_cast<vlk::RigidBodyNode*>(
            getRootNode().findChild(name, /*recursive=*/true));
    }

    vlk::EventBus::Connection quitAction_;
    vlk::EventBus::Connection windowClosed_;
    vlk::GpuMesh crateMesh_;
    vlk::GpuMesh sphereMesh_;
    vlk::GpuMesh floorMesh_;
    vlk::Texture checkerTexture_;
    vlk::Material floorMaterial_;
    vlk::Material crateMaterials_[crateColorCount];
    std::shared_ptr<vlk::MeshNode> gltfCrate_;
    int crateColorIndex_ = 0;
};

int main() {
    vlk::Log::init(vlk::LogLevel::Info);

    SandboxApp app;
    return app.run();
}

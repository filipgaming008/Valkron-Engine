#include "Valkron.hpp"
#include "SampleScene.hpp"
#include "SampleEntities.hpp"

namespace Valkron {

    class SandboxApp : public Application {
        public:
            void onInit() override {
                SceneManager& scenes = getSceneManager();
                scenes.getRegistry().registerType<Sample::CubeEntity>("Cube");
                scenes.getRegistry().registerType<Sample::DirectionalLightEntity>("DirectionalLight");
                scenes.getRegistry().registerType<Sample::CameraEntity>("Camera");

                if (!scenes.loadFromManifest("scenes/sample.scene", scenes.getRegistry())) {
                    LOG_WARN("Manifest load failed; falling back to programmatic scene");
                    auto& scene = scenes.loadEmpty("FallbackScene");
                    scene.createEntity<Sample::CameraEntity>("MainCamera");
                    scene.createEntity<Sample::CubeEntity>("CubeOne");
                    scene.createEntity<Sample::DirectionalLightEntity>("SunLight");
                }
            }
    };

}

int main() {
    Valkron::SandboxApp app;
    return app.run();
}
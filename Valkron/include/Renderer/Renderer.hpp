#pragma once

#include "Core/Core.hpp"
#include "Renderer/RenderItem.hpp"
#include "glm/glm.hpp"

#include <functional>
#include <memory>
#include <vector>

namespace Valkron {

    class Camera;
    class CameraUniformBuffer;
    class LightUniformBuffer;

    struct LightData;

    class VALKRON_API Renderer {
        public:
            static void init();
            static void shutdown();
            static void beginFrame();
            static void endFrame();
            static void onWindowResize(int width, int height);

            static int getViewportWidth();
            static int getViewportHeight();
            static float getAspectRatio();

            static void setActiveCamera(const Camera& camera, const glm::vec3& position);
            static void clearActiveCamera();

            static void setActiveLight(const LightData& lightData);
            static void clearActiveLight();

            static void submit(const RenderItem& item);
            static void clearQueue();
            static void renderQueue();

        private:
            struct RendererData;
            static RendererData& data();
    };

}

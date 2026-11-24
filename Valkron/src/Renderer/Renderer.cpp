#include "Renderer/Renderer.hpp"
#include "Renderer/RenderCommand.hpp"
#include "Renderer/CameraUniforms.hpp"
#include "Renderer/LightUniforms.hpp"
#include "Renderer/Camera.hpp"
#include "Renderer/Material.hpp"
#include "Renderer/GpuMesh.hpp"
#include "Core/Log.hpp"

#include <algorithm>

namespace Valkron {

    struct Renderer::RendererData {
        int viewportWidth = 0;
        int viewportHeight = 0;
        bool initialized = false;
        std::vector<RenderItem> renderQueue;
        std::unique_ptr<CameraUniformBuffer> cameraUbo;
        std::unique_ptr<LightUniformBuffer> lightUbo;
        bool hasActiveCamera = false;
        const Camera* activeCamera = nullptr;
        glm::vec3 activeCameraPosition{0.0f};
        bool hasActiveLight = false;
        LightData activeLightData{};
    };

    Renderer::RendererData& Renderer::data() {
        static RendererData s_data;
        return s_data;
    }

    void Renderer::init() {
        RendererData& d = data();
        if (d.initialized) {
            LOG_WARN("Renderer::init called more than once. Ignoring duplicate initialization.");
            return;
        }

        RenderCommand::init();
        d.cameraUbo = std::make_unique<CameraUniformBuffer>();
        d.lightUbo = std::make_unique<LightUniformBuffer>();
        d.initialized = true;
    }

    void Renderer::shutdown() {
        RendererData& d = data();
        clearQueue();
        d.cameraUbo.reset();
        d.lightUbo.reset();
        d.activeCamera = nullptr;
        d.hasActiveCamera = false;
        d.hasActiveLight = false;
        d.viewportWidth = 0;
        d.viewportHeight = 0;
        d.initialized = false;
    }

    void Renderer::beginFrame() {
        RendererData& d = data();
        if (!d.initialized || d.viewportWidth <= 0 || d.viewportHeight <= 0) {
            if (!d.initialized) {
                LOG_ERROR("Renderer::beginFrame called before Renderer::init");
            }
            return;
        }

        RenderCommand::setViewport(0, 0, d.viewportWidth, d.viewportHeight);
        RenderCommand::setDepthTest(true);
        RenderCommand::setClearColor(0.08f, 0.08f, 0.12f, 1.0f);
        RenderCommand::clear();

        if (d.hasActiveCamera && d.activeCamera && d.cameraUbo) {
            d.cameraUbo->update(*d.activeCamera, d.activeCameraPosition, getAspectRatio());
        }

        if (d.lightUbo) {
            if (d.hasActiveLight) {
                d.lightUbo->update(d.activeLightData);
            } else {
                d.lightUbo->clear();
            }
        }
    }

    void Renderer::endFrame() {
        renderQueue();
    }

    void Renderer::onWindowResize(int width, int height) {
        RendererData& d = data();
        if (width <= 0 || height <= 0) {
            LOG_WARN("Ignoring window resize with non-positive size: " + std::to_string(width) + "x" + std::to_string(height));
            return;
        }

        d.viewportWidth = width;
        d.viewportHeight = height;
        RenderCommand::setViewport(0, 0, width, height);
    }

    int Renderer::getViewportWidth() {
        return data().viewportWidth;
    }

    int Renderer::getViewportHeight() {
        return data().viewportHeight;
    }

    float Renderer::getAspectRatio() {
        RendererData& d = data();
        if (d.viewportHeight <= 0) {
            return 1.0f;
        }
        return static_cast<float>(d.viewportWidth) / static_cast<float>(d.viewportHeight);
    }

    void Renderer::setActiveCamera(const Camera& camera, const glm::vec3& position) {
        RendererData& d = data();
        d.activeCamera = &camera;
        d.activeCameraPosition = position;
        d.hasActiveCamera = true;
    }

    void Renderer::clearActiveCamera() {
        RendererData& d = data();
        d.activeCamera = nullptr;
        d.hasActiveCamera = false;
    }

    void Renderer::setActiveLight(const LightData& lightData) {
        RendererData& d = data();
        d.activeLightData = lightData;
        d.hasActiveLight = true;
    }

    void Renderer::clearActiveLight() {
        RendererData& d = data();
        d.hasActiveLight = false;
        d.activeLightData = LightData{};
    }

    void Renderer::submit(const RenderItem& item) {
        if (item.material != nullptr && item.mesh != nullptr) {
            data().renderQueue.push_back(item);
        }
    }

    void Renderer::clearQueue() {
        data().renderQueue.clear();
    }

    void Renderer::renderQueue() {
        RendererData& d = data();

        std::sort(d.renderQueue.begin(), d.renderQueue.end(),
            [](const RenderItem& a, const RenderItem& b) {
                uint64_t keyA = a.material ? a.material->getSortKey() : 0;
                uint64_t keyB = b.material ? b.material->getSortKey() : 0;
                return keyA < keyB;
            });

        for (const auto& item : d.renderQueue) {
            if (!item.material || !item.mesh) {
                continue;
            }

            item.material->setMat4("u_model", item.model);
            item.material->bind();
            item.mesh->draw();
            item.material->unbind();
        }

        d.renderQueue.clear();
    }

}

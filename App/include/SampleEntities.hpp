#pragma once

#include "Valkron.hpp"

namespace Valkron::Sample {

    class RenderableEntity : public Entity {
        public:
            explicit RenderableEntity(const std::string& name = "RenderableEntity");

            void setShaderAsset(const std::string& shaderId) { m_shaderId = shaderId; }
            void setTextureAsset(const std::string& textureId) { m_textureId = textureId; }

            TransformComponent& getTransform();
            Shader* getShader() const { return m_shader.get(); }
            Texture* getTexture() const { return m_texture.get(); }

        protected:
            void onEntityAwake() override;
            void onEntityRender() override;

            virtual void drawGeometry() = 0;

            std::string m_shaderId  = "shaders/textured";
            std::string m_textureId;

            AssetHandle<Shader>  m_shader;
            AssetHandle<Texture> m_texture;
    };

    class TriangleEntity : public RenderableEntity {
        public:
            using RenderableEntity::RenderableEntity;

        protected:
            void onEntityAwake() override;
            void onEntityDestroy() override;
            void drawGeometry() override;

        private:
            std::unique_ptr<VertexArray>   m_vertexArray;
            std::unique_ptr<VertexBuffer>  m_vertexBuffer;
            std::unique_ptr<IndexBuffer>   m_indexBuffer;
    };

    class CameraEntity : public Entity {
        public:
            explicit CameraEntity(const std::string& name = "CameraEntity");

            Camera& getCamera();
            const Camera& getCamera() const;
            CameraControllerComponent& getController();
            CameraControllerMode getMode() const;
            void setMode(CameraControllerMode mode);

        private:
            CameraControllerComponent* m_controller = nullptr;
    };

    class PlayerEntity : public Entity {
        public:
            explicit PlayerEntity(const std::string& name = "PlayerEntity");

            TransformComponent& getTransform();

        protected:
            void onEntityAwake() override;
            void onEntityUpdate(float deltaTime) override;
            void onEntityEvent(Event& event) override;

        private:
            float m_moveSpeed = 1.0f;
            float m_targetX = 0.0f;
    };

    class CubeEntity : public Entity {
        public:
            explicit CubeEntity(const std::string& name = "CubeEntity");

        protected:
            void onEntityAwake() override;
            void onEntityUpdate(float deltaTime) override;

        private:
            std::shared_ptr<GpuMesh> m_gpuMesh;
            AssetHandle<Material> m_material;
            float m_rotationSpeed = 30.0f;
    };

    class DirectionalLightEntity : public Entity {
        public:
            explicit DirectionalLightEntity(const std::string& name = "DirectionalLight");

        protected:
            void onEntityAwake() override;
    };

}

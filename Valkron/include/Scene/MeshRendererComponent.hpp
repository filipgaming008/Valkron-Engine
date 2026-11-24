#pragma once

#include "Scene/RenderableComponent.hpp"
#include "Renderer/GpuMesh.hpp"
#include "Renderer/Material.hpp"
#include "Asset/AssetHandle.hpp"

#include <memory>
#include <string>

namespace Valkron {

    class VALKRON_API MeshRendererComponent : public RenderableComponent {
        public:
            MeshRendererComponent() = default;

            void onRender() override;

            void setGpuMesh(std::shared_ptr<GpuMesh> mesh) { m_gpuMesh = std::move(mesh); }
            std::shared_ptr<GpuMesh> getGpuMesh() const { return m_gpuMesh; }

            void setMaterial(AssetHandle<Material> material) { m_material = std::move(material); }
            AssetHandle<Material> getMaterial() const { return m_material; }

            void setMeshName(const std::string& name) { m_meshName = name; }
            const std::string& getMeshName() const { return m_meshName; }

            void setMaterialName(const std::string& name) { m_materialName = name; }
            const std::string& getMaterialName() const { return m_materialName; }

        private:
            std::shared_ptr<GpuMesh> m_gpuMesh;
            AssetHandle<Material> m_material;
            std::string m_meshName;
            std::string m_materialName;
    };

}

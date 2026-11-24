#pragma once

#include "Scene/RenderableComponent.hpp"
#include "Renderer/Mesh.hpp"

#include <memory>
#include <string>

namespace Valkron {

    class VALKRON_API MeshComponent : public RenderableComponent {
        public:
            MeshComponent() = default;

            explicit MeshComponent(std::shared_ptr<Mesh> mesh)
                : m_mesh(std::move(mesh)) {}

            void onAwake() override {}

            void setMesh(std::shared_ptr<Mesh> mesh) { m_mesh = std::move(mesh); }
            std::shared_ptr<Mesh> getMesh() const { return m_mesh; }

            void setMeshName(const std::string& name) { m_meshName = name; }
            const std::string& getMeshName() const { return m_meshName; }

        private:
            std::shared_ptr<Mesh> m_mesh;
            std::string m_meshName;
    };

}

#include "Scene/MeshRendererComponent.hpp"
#include "Scene/Entity.hpp"
#include "Scene/TransformComponent.hpp"
#include "Renderer/Renderer.hpp"

namespace Valkron {

    void MeshRendererComponent::onRender() {
        if (!m_visible || !m_gpuMesh || !m_gpuMesh->isUploaded()) {
            return;
        }

        if (!m_material || !m_material.valid()) {
            return;
        }

        RenderItem item;
        item.material = m_material.get();
        item.mesh = m_gpuMesh.get();

        Entity* owner = getOwner();
        if (owner != nullptr) {
            auto* transform = owner->getComponent<TransformComponent>();
            if (transform != nullptr) {
                item.model = transform->getModelMatrix();
            }
        }

        Renderer::submit(item);
    }

}

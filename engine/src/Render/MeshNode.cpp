#include "vlk/Render/MeshNode.hpp"

#include "vlk/Core/Log.hpp"
#include "vlk/Render/Renderer.hpp"
#include "vlk/Serialize/Serialize.hpp"

namespace vlk {

void MeshNode::vlkSerializeProperties(Serializer& s) {
    TransformNode::vlkSerializeProperties(s);
    s.field("meshPath", meshPath);
    s.field("material", material);
}

void MeshNode::onDestroy() {
    material_.destroy();
}

void MeshNode::renderTree(Renderer& renderer, CommandBuffer* cmd, Node& root) {
    if (cmd == nullptr || cmd->native() == nullptr)
        return;

    const auto visit = [&](Node& node, auto&& visit) -> void {
        if (node.isEnabled()) {
            if (MeshNode* meshNode = dynamic_cast<MeshNode*>(&node)) {
                // Lazy mesh load from the renderer's path cache (once; a
                // failed load is not retried every frame).
                if (!meshNode->loadFailed_ && !meshNode->meshPath.empty() &&
                    !meshNode->mesh_.valid()) {
                    meshNode->mesh_ = renderer.createOrGetMeshFromAsset(meshNode->meshPath);
                    if (!meshNode->mesh_.valid()) {
                        VLK_LOG_WARN("MeshNode '{}': mesh '{}' failed to load; the node will "
                                     "not draw",
                                     meshNode->name(), meshNode->meshPath);
                        meshNode->loadFailed_ = true;
                    }
                }
                if (meshNode->mesh_.valid()) {
                    if (!meshNode->material_.valid())
                        meshNode->material_ = Material::create(renderer, meshNode->material);
                    renderer.drawMesh(cmd, meshNode->mesh_, meshNode->worldMatrix(),
                                      meshNode->material_);
                }
            }
            for (const auto& child : node.children())
                visit(*child, visit);
        }
    };
    visit(root, visit);
}

} // namespace vlk

#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Node/TransformNode.hpp"
#include "vlk/Render/Material.hpp"
#include "vlk/Render/Mesh.hpp"

#include <string>

namespace vlk {

class CommandBuffer;
class Renderer;
class Serializer;

/// A transform node that draws a mesh asset (glTF/.glb, OBJ, STL, PLY) with a
/// material. The mesh is loaded lazily on the first rendered frame and cached
/// inside the renderer by path (the renderer owns cached meshes — nodes never
/// destroy them); the material descriptor is created once per node.
///
/// Rendering happens through renderTree(): the application loop calls it
/// after onRender() with the renderer and the tree root; MeshNodes do not
/// draw themselves from inside their own tick.
class VLK_API MeshNode : public TransformNode {
public:
    VLK_NODE_TYPE(MeshNode, "MeshNode")

    MeshNode() = default;
    explicit MeshNode(std::string_view name) : TransformNode(name) {}

    /// Asset path of the mesh (relative to the asset base by convention).
    std::string meshPath;

    /// Material snapshot used to draw the mesh (texture path + tint +
    /// shininess). Edited after the first render has no effect — the
    /// material is an immutable snapshot created once.
    MaterialData material;

    void vlkSerializeProperties(Serializer& s) override;

    // Mesh loading is deferred to the first renderTree pass (nodes have no
    // renderer reference during start; the renderer's path cache makes the
    // lazy load free for every node after the first).
    void onStart() override {}

    /// Releases the node-owned material handle (the cached mesh is
    /// renderer-owned and intentionally not destroyed here).
    void onDestroy() override;

    /// Walks `root` depth-first and draws every enabled MeshNode with its
    /// world matrix + material into the open scene pass. Must be called
    /// between beginFrame() and endFrame().
    static void renderTree(Renderer& renderer, CommandBuffer* cmd, Node& root);

private:
    GpuMesh mesh_;       // renderer-owned (path cache); never destroyed here
    Material material_;  // node-owned
    bool loadFailed_ = false; // stops retrying a missing/broken mesh every frame
};

} // namespace vlk

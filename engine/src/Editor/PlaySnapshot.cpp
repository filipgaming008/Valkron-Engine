#include "vlk/Editor/PlaySnapshot.hpp"

#include "vlk/Core/Log.hpp"
#include "vlk/Node/Node.hpp"
#include "vlk/Node/NodeTypeRegistry.hpp"

namespace vlk {

PlaySnapshot capturePlaySnapshot(Node& sceneRoot,
                                 const std::filesystem::path& scenePath) {
    PlaySnapshot snapshot;
    snapshot.scenePath = scenePath;
    snapshot.rootType = sceneRoot.vlkTypeName();

    SerializeNode tree;
    tree.makeObject();
    {
        Serializer saver(tree, true);
        sceneRoot.vlkSerialize(saver);
    }
    snapshot.tree = std::move(tree);
    return snapshot;
}

std::shared_ptr<Node> restorePlaySnapshot(const PlaySnapshot& snapshot) {
    if (snapshot.rootType.empty() || snapshot.tree.isNull()) {
        VLK_LOG_ERROR("Editor: cannot restore play snapshot (empty tree or root type)");
        return nullptr;
    }

    // The registry drives re-creation — the root type and every child/script
    // type in the tree must be registered (Application::run registers the
    // builtins before any scene loads).
    std::shared_ptr<Node> root = NodeTypeRegistry::get().createNode(snapshot.rootType);
    if (!root) {
        VLK_LOG_ERROR("Editor: play snapshot restore failed: unknown node type '{}'",
                      snapshot.rootType);
        return nullptr;
    }

    Serializer loader(const_cast<SerializeNode&>(snapshot.tree), false);
    root->vlkSerialize(loader);
    return root;
}

} // namespace vlk

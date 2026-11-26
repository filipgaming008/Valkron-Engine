#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Core/FileSystem.hpp"
#include "vlk/Node/Node.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vlk {

/// Owns the currently active scene and loads scene/prefab files.
///
/// A scene file is a JSON node tree (the same format Node::vlkSerialize
/// writes): an object with a "type" field plus "name"/"children"/"scripts"
/// and any node-specific properties. The root may also be wrapped in a
/// { "scene": {...} } object.
///
/// Usage:
///     scenes.init(engineRootNode);
///     scenes.changeScene("scenes/main_menu.scene");  // deferred
///     scenes.applyPendingSceneChange();              // end of frame
///
/// Prefabs are regular scene files instanced via instantiate(); the returned
/// tree starts when added to an active parent.
class VLK_API SceneManager {
public:
    static SceneManager& get();

    /// Initializes with the tree root scenes attach to.
    void init(Node* root);
    void shutdown();

    /// Immediate load: destroys the current scene (onDestroy cascades) and
    /// builds/starts the new one. False on parse/registry errors.
    bool loadScene(const std::filesystem::path& path);

    /// Deferred load: applies on the next applyPendingSceneChange() call so
    /// scenes never switch mid-update. Succeeds immediately (validation
    /// happens at apply time).
    void changeScene(const std::filesystem::path& path);

    /// Applies a pending deferred scene change (called by the app loop).
    void applyPendingSceneChange();

    /// Builds a scene file's node tree without attaching/starting it
    /// (prefab instancing). Null on failure.
    std::shared_ptr<Node> instantiate(const std::filesystem::path& path) const;

    Node* currentScene() const { return currentScene_.get(); }
    Node* root() const { return root_; }
    bool hasPendingChange() const { return pendingPath_.has_value(); }
    const std::filesystem::path& pendingScenePath() const { return *pendingPath_; }
    /// Source path of the currently loaded scene (empty when none was loaded
    /// or the app built its tree directly). Save Scene writes back here.
    const std::filesystem::path& currentScenePath() const { return currentScenePath_; }
    /// Re-points Save Scene after an editor "Save Scene As...".
    void setCurrentScenePath(const std::filesystem::path& path) {
        currentScenePath_ = fs::normalized(path.string());
    }

    /// Installs an already-built node tree as the current scene (the editor's
    /// play/stop restore path — the tree is rebuilt from the pre-play
    /// snapshot, not from disk). Destroys the previous scene, attaches and
    /// starts `scene` under the root, and resolves its pending connections.
    /// False when not initialized or the tree is null. An empty `path` marks
    /// the adopted scene untitled.
    bool adoptScene(std::shared_ptr<Node> scene,
                    const std::filesystem::path& path = {});

private:
    SceneManager() = default;

    Node* root_ = nullptr;
    std::shared_ptr<Node> currentScene_;
    std::filesystem::path currentScenePath_;
    std::optional<std::filesystem::path> pendingPath_;
};

} // namespace vlk

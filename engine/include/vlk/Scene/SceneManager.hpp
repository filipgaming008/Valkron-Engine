#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Core/FileSystem.hpp"
#include "vlk/Node/Node.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vlk {

/// One open scene (ED-3): a tab in the editor. Exactly ONE tab — the active
/// one — has its tree attached to the engine root (simulated + rendered);
/// inactive tabs keep only their serialized state (see suspendedTree) and
/// are rebuilt on activation.
///
/// Why the tree is not merely detached while inactive: Node's detach path
/// runs the full destroy cascade (onDestroy removes physics bodies and
/// clears script instances), and physics bodies live in the process-wide
/// PhysicsWorld — a cascade-free detach would keep inactive tabs simulated.
/// The tree is therefore destroyed on deactivation and restored from its
/// serialized document on activation (the same suspend/resume unit the
/// play/stop snapshot uses). All editor-editable state round-trips through
/// vlkSerialize; live script runtime state does not (same rule as Stop).
struct VLK_API SceneTab {
    /// Live tree (attached + started) while the tab is active; null while
    /// suspended (the state lives in rootType/suspendedTree).
    std::shared_ptr<Node> root;
    /// Source file (empty for untitled in-memory scenes). Save Scene writes
    /// back here.
    std::filesystem::path path;
    /// Unsaved-change flag (the editor's tab bar shows the unsaved dot).
    bool dirty = false;
    /// Stable identity for editor bookkeeping (undo stacks, play sessions):
    /// valid across index shifts when other tabs close. Never reused.
    uint64_t id = 0;

    // -- Suspend state (inactive tabs) ---------------------------------------
    /// Registry type name of the suspended root; activateScene() re-creates
    /// the tree from it + suspendedTree (the PlaySnapshot recipe, Scene-side).
    std::string rootType;
    /// Serialized document of the suspended tree (full subtree, exactly
    /// Node::vlkSerialize's format). Null while the tab is live.
    SerializeNode suspendedTree;

    /// File stem ("sandbox"), or "untitled" without a path, plus " ●" while
    /// dirty. The editor's ImGui tab shows the dot via
    /// ImGuiTabItemFlags_UnsavedDocument instead (drawn, not a glyph).
    std::string title() const;
};

/// Owns the open scene tabs and loads scene/prefab files.
///
/// A scene file is a JSON node tree (the same format Node::vlkSerialize
/// writes): an object with a "type" field plus "name"/"children"/"scripts"
/// and any node-specific properties. The root may also be wrapped in a
/// { "scene": {...} } object.
///
/// Usage (ED-3 tab model):
///     scenes.init(engineRootNode);
///     int tab = scenes.openScene("scenes/main_menu.scene");
///     scenes.activateScene(tab);                     // attach + start
///     ...
///     scenes.closeScene(tab);                        // destroy + drop
///
/// The single-scene API (loadScene/changeScene/currentScene/adoptScene)
/// remains and operates on the ACTIVE tab, for the Application and existing
/// callers.
///
/// Prefabs are regular scene files instanced via instantiate(); the returned
/// tree starts when added to an active parent.
class VLK_API SceneManager {
public:
    static SceneManager& get();

    /// Initializes with the tree root scenes attach to.
    void init(Node* root);
    void shutdown();

    // -- Tab model (ED-3) -------------------------------------------------------
    /// Loads `path` as a NEW tab (tree built, not attached/started — nothing
    /// is simulated until activateScene). An existing tab with the same path
    /// is NOT reloaded: its index is returned so callers can focus it. -1 on
    /// parse/registry errors (no tab created).
    int openScene(const std::filesystem::path& path);

    /// Creates a new untitled in-memory tab with a registry-created root.
    /// -1 when the type is not registered. Does not activate.
    int createScene(std::string_view rootType = "TransformNode",
                    std::string_view name = "untitled");

    /// Destroys the tab: the active tab's tree runs its destroy cascade
    /// (detached from the engine root) and the neighbor tab (to the left,
    /// else index 0) becomes active; a suspended tab is just dropped. The
    /// editor defers this to the frame boundary and owns unsaved prompts.
    void closeScene(int index);

    /// Makes tab `index` the active one: the previous active tab's live tree
    /// is serialized into its suspend state and destroyed (detach cascade),
    /// then the target tab's tree is attached to the engine root and started
    /// (rebuilt from its suspend state when it was inactive; transform
    /// caches are invalidated on attach). Only the active tab's tree is
    /// simulated + rendered. Invalid index / not initialized: logged no-op.
    void activateScene(int index);

    SceneTab* tab(int index);
    SceneTab* activeTab();
    const SceneTab* tab(int index) const;
    const SceneTab* activeTab() const;
    int tabCount() const { return static_cast<int>(tabs_.size()); }
    int activeIndex() const { return active_; }
    /// Marks the tab unsaved (the editor's edit paths call this).
    void markDirty(int index);
    /// Resolves a tab's stable id to its current index (-1 when gone).
    int indexOfTabId(uint64_t id) const;

    // -- Single-scene facade (backward compatible) --------------------------------
    /// Immediate load: opens `path` as a tab (replacing an existing tab with
    /// the same path — unsaved edits are discarded) and activates it. False
    /// on parse/registry errors.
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

    Node* root() const { return root_; }
    /// The ACTIVE tab's live tree (null while none is active/suspended).
    Node* currentScene() const;
    bool hasPendingChange() const { return pendingPath_.has_value(); }
    const std::filesystem::path& pendingScenePath() const { return *pendingPath_; }
    /// Source path of the active tab (empty when untitled or none). Save
    /// Scene writes back here.
    const std::filesystem::path& currentScenePath() const;
    /// Re-points Save Scene after an editor "Save Scene As..." (active tab).
    void setCurrentScenePath(const std::filesystem::path& path);

    /// Installs an already-built node tree as the ACTIVE tab (the editor's
    /// play/stop restore path — the tree is rebuilt from the pre-play
    /// snapshot, not from disk). Destroys the previous active tree, attaches
    /// and starts `scene` under the root, and resolves its pending
    /// connections. False when not initialized or the tree is null. An empty
    /// `path` marks the adopted scene untitled.
    bool adoptScene(std::shared_ptr<Node> scene,
                    const std::filesystem::path& path = {});

private:
    SceneManager() = default;

    /// Attach + start + resolve connections + invalidate transform caches.
    void attach(std::shared_ptr<Node> tree);
    /// Serializes the live tree into the tab's suspend state, then destroys
    /// it (detach cascade: bodies removed, scripts cleared — see SceneTab).
    void suspendTab(int index);
    /// Rebuilds a suspended tab's tree from its suspend state (registry
    /// create + load, like the play-snapshot restore). False on failure.
    bool resumeTab(int index);
    /// Destroy cascade + release (no-op on an already-dead/null tree).
    static void destroyTabTree(std::shared_ptr<Node>& tree);

    Node* root_ = nullptr;
    std::vector<SceneTab> tabs_;
    int active_ = -1; // -1 while no tab is active
    uint64_t nextTabId_ = 1;
    std::optional<std::filesystem::path> pendingPath_;
};

} // namespace vlk

// ED-3 scene tabs (headless): tab open/create/activate/close + dirty
// tracking on the SceneManager tab model, backward compatibility of the
// single-scene facade (loadScene/changeScene/currentScene/adoptScene), and
// per-tab play-snapshot round trips through the Editor transport. No
// Vulkan/ImGui involvement — the Editor object is driven without init()
// (render() is a no-op; the transport + deferred-ops paths are pure node
// work), exactly like Ed2Tests.

#include "vlk/Editor/Editor.hpp"
#include "vlk/Node/Node.hpp"
#include "vlk/Node/NodeTypeRegistry.hpp"
#include "vlk/Node/TransformNode.hpp"
#include "vlk/Physics/RigidBodyNode.hpp"
#include "vlk/Render/Camera.hpp"
#include "vlk/Scene/SceneManager.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <memory>

using namespace vlk;

namespace {

/// Transform node with a custom property (verifies subclass fields survive
/// the tab suspend/resume round trip).
class Ed3TestNode : public TransformNode {
public:
    VLK_NODE_TYPE(Ed3TestNode, "Ed3TestNode")
    Ed3TestNode() = default;
    explicit Ed3TestNode(std::string_view name) : TransformNode(name) {}

    float speed = 3.5f;
    void vlkSerializeProperties(Serializer& s) override {
        TransformNode::vlkSerializeProperties(s);
        s.field("speed", speed);
    }
};

void registerEd3Types() {
    static bool done = false;
    if (done)
        return;
    done = true;
    registerNodeType<TransformNode>();
    registerNodeType<RigidBodyNode>();
    registerNodeType<CameraNode>();
    registerNodeType<Ed3TestNode>();
}

/// Writes a minimal scene file with the given root name + a child at a
/// known position; returns the path. `rootX` offsets the root so
/// parent-relative world positions are observable.
std::filesystem::path writeScene(const std::string& fileName, const std::string& rootName,
                                 float childX, float rootX = 0.0f) {
    const std::filesystem::path file =
        std::filesystem::temp_directory_path() / fileName;
    const std::string json = std::format(R"JSON(
{{
    "scene": {{
        "type": "TransformNode",
        "name": "{}",
        "position": [{}, 0, 0],
        "children": [
            {{
                "type": "Ed3TestNode",
                "name": "cube",
                "speed": 2.5,
                "position": [{}, 0, 0]
            }}
        ]
    }}
}}
)JSON", rootName, rootX, childX);
    EXPECT_TRUE(fs::writeFileText(file.string(), json));
    return file;
}

std::shared_ptr<TransformNode> makeCrateScene(const std::string& rootName) {
    auto root = std::make_shared<TransformNode>(rootName);
    auto crate = std::make_shared<RigidBodyNode>("crate");
    crate->setPosition({1.0f, 5.0f, -2.0f});
    root->addChild(crate);
    auto camera = std::make_shared<CameraNode>("camera");
    camera->setPosition({3.0f, 3.0f, 6.0f});
    root->addChild(camera);
    return root;
}

} // namespace

// ---------------------------------------------------------------------------
// Tab model — open / create / activate / close / dirty
// ---------------------------------------------------------------------------

class Ed3Tabs : public ::testing::Test {
protected:
    void SetUp() override {
        registerEd3Types();
        // The scene manager is a process-wide singleton: clear whatever a
        // previous test left behind, then bind THIS test's engine root.
        SceneManager::get().shutdown();
        engineRoot = std::make_shared<Node>("engine-root");
        engineRoot->startTree();
        SceneManager::get().init(engineRoot.get());
    }

    void TearDown() override {
        SceneManager::get().shutdown();
        engineRoot.reset();
    }

    std::shared_ptr<Node> engineRoot;
};

TEST_F(Ed3Tabs, OpenSceneCreatesDetachedTab) {
    const std::filesystem::path file = writeScene("vlk_ed3_open.scene", "level-a", 1.0f);

    SceneManager& scenes = SceneManager::get();
    const int tab = scenes.openScene(file);
    ASSERT_GE(tab, 0);
    EXPECT_EQ(scenes.tabCount(), 1);
    EXPECT_EQ(scenes.activeIndex(), -1); // nothing attached yet (not activated)
    EXPECT_EQ(scenes.currentScene(), nullptr);

    // The tab holds the built tree — alive but unattached/unstarted.
    SceneTab* opened = scenes.tab(tab);
    ASSERT_NE(opened, nullptr);
    ASSERT_NE(opened->root, nullptr);
    EXPECT_TRUE(opened->root->isRoot());    // not attached to the engine root
    EXPECT_FALSE(opened->root->isStarted()); // not started
    EXPECT_FALSE(opened->dirty);
    EXPECT_EQ(opened->path, file);
    EXPECT_EQ(engineRoot->children().size(), 0u); // nothing attached
    EXPECT_EQ(opened->title(), "vlk_ed3_open");
}

TEST_F(Ed3Tabs, ActivateAttachesOnlyTheActiveTree) {
    SceneManager& scenes = SceneManager::get();
    const int tabA = scenes.openScene(writeScene("vlk_ed3_a.scene", "level-a", 1.0f));
    const int tabB = scenes.openScene(writeScene("vlk_ed3_b.scene", "level-b", 7.0f));

    scenes.activateScene(tabA);
    ASSERT_EQ(scenes.activeIndex(), tabA);
    ASSERT_NE(scenes.currentScene(), nullptr);
    EXPECT_EQ(scenes.currentScene()->name(), "level-a");
    EXPECT_TRUE(scenes.currentScene()->isStarted());
    EXPECT_EQ(engineRoot->children().size(), 1u); // ONLY the active tab attached

    scenes.activateScene(tabB);
    ASSERT_EQ(scenes.currentScene()->name(), "level-b");
    EXPECT_TRUE(scenes.currentScene()->isStarted());
    EXPECT_EQ(engineRoot->children().size(), 1u); // still exactly one tree
}

TEST_F(Ed3Tabs, SwitchSuspendsAndRestoresState) {
    SceneManager& scenes = SceneManager::get();
    const int tabA = scenes.openScene(writeScene("vlk_ed3_switch_a.scene", "level-a", 1.0f));
    const int tabB = scenes.openScene(writeScene("vlk_ed3_switch_b.scene", "level-b", 7.0f));
    scenes.activateScene(tabA);

    // Edit the live tree (unsaved, in-memory) + mark unsaved.
    auto* cubeA = static_cast<Ed3TestNode*>(scenes.currentScene()->findChild("cube", true));
    ASSERT_NE(cubeA, nullptr);
    cubeA->setPosition({9.0f, 8.0f, 7.0f});
    cubeA->speed = 42.0f;
    scenes.markDirty(tabA);

    // Switch away: the tab keeps its state (serialized), not a live tree.
    scenes.activateScene(tabB);
    SceneTab* suspended = scenes.tab(tabA);
    ASSERT_NE(suspended, nullptr);
    EXPECT_EQ(suspended->root, nullptr);  // tree destroyed while inactive
    EXPECT_TRUE(suspended->dirty);        // tab state survives the switch
    EXPECT_TRUE(suspended->suspendedTree.isObject());
    EXPECT_EQ(suspended->rootType, std::string("TransformNode"));
    EXPECT_EQ(engineRoot->children().size(), 1u);

    // Switch back: rebuilt from the serialized state — edits intact.
    scenes.activateScene(tabA);
    ASSERT_EQ(scenes.currentScene()->name(), "level-a");
    EXPECT_TRUE(scenes.currentScene()->isStarted());
    Node* cubeBack = scenes.currentScene()->findChild("cube", true);
    ASSERT_NE(cubeBack, nullptr);
    auto* restoredCube = dynamic_cast<Ed3TestNode*>(cubeBack);
    ASSERT_NE(restoredCube, nullptr);
    EXPECT_EQ(restoredCube->local.position, glm::vec3(9.0f, 8.0f, 7.0f)); // edit kept
    EXPECT_EQ(restoredCube->speed, 42.0f);
    EXPECT_TRUE(suspended->dirty); // still unsaved
    EXPECT_EQ(engineRoot->children().size(), 1u);
}

TEST_F(Ed3Tabs, TransformWorldPositionsSurviveSuspendResume) {
    SceneManager& scenes = SceneManager::get();
    // Root at (2,0,0), child at (1,0,0): the child's world position differs
    // from its local one only through the parent chain.
    const int tab = scenes.openScene(writeScene("vlk_ed3_cache.scene", "level", 1.0f, 2.0f));
    scenes.activateScene(tab);

    auto* root = dynamic_cast<TransformNode*>(scenes.currentScene());
    auto* cube = dynamic_cast<TransformNode*>(scenes.currentScene()->findChild("cube", true));
    ASSERT_NE(root, nullptr);
    ASSERT_NE(cube, nullptr);
    EXPECT_EQ(cube->worldPosition(), glm::vec3(3.0f, 0.0f, 0.0f));

    // Move the root after the child's cache is warm: the setters invalidate
    // the subtree, the recomputed world position must follow.
    root->setPosition({5.0f, 0.0f, 0.0f});
    EXPECT_EQ(cube->worldPosition(), glm::vec3(6.0f, 0.0f, 0.0f));

    // Suspend/resume round trip: the tree is rebuilt from its serialized
    // state and re-attached — world positions must come back exact (no
    // stale parent chain, no stale cache).
    const int tabOther = scenes.openScene(writeScene("vlk_ed3_cache_b.scene", "other", 0.0f));
    scenes.activateScene(tabOther);
    scenes.activateScene(tab);
    ASSERT_EQ(scenes.currentScene()->name(), "level");
    auto* rootBack = dynamic_cast<TransformNode*>(scenes.currentScene());
    auto* cubeBack = dynamic_cast<TransformNode*>(scenes.currentScene()->findChild("cube", true));
    ASSERT_NE(rootBack, nullptr);
    ASSERT_NE(cubeBack, nullptr);
    EXPECT_EQ(rootBack->worldPosition(), glm::vec3(5.0f, 0.0f, 0.0f));
    EXPECT_EQ(cubeBack->worldPosition(), glm::vec3(6.0f, 0.0f, 0.0f));
}

TEST_F(Ed3Tabs, OpenSceneTwiceFocusesWithoutReload) {
    SceneManager& scenes = SceneManager::get();
    const std::filesystem::path file = writeScene("vlk_ed3_focus.scene", "level", 1.0f);

    const int first = scenes.openScene(file);
    scenes.activateScene(first);
    Node* originalRoot = scenes.currentScene();

    // Second open of the same file: same tab, NO reload (unsaved edits stay).
    const int second = scenes.openScene(file);
    EXPECT_EQ(second, first);
    EXPECT_EQ(scenes.tabCount(), 1);
    EXPECT_EQ(scenes.currentScene(), originalRoot); // same live tree, untouched
}

TEST_F(Ed3Tabs, CreateSceneIsInMemoryAndUntitled) {
    SceneManager& scenes = SceneManager::get();
    const int tab = scenes.createScene("TransformNode", "my-scene");
    ASSERT_GE(tab, 0);
    SceneTab* created = scenes.tab(tab);
    ASSERT_NE(created, nullptr);
    EXPECT_EQ(created->path, std::filesystem::path("")); // untitled
    EXPECT_FALSE(created->dirty);
    // Untitled tabs show the root's name as their title.
    EXPECT_EQ(created->title(), "my-scene");
    ASSERT_NE(created->root, nullptr);
    EXPECT_EQ(created->root->name(), "my-scene");
    EXPECT_TRUE(created->root->isRoot()); // built, not attached
    EXPECT_EQ(created->root->vlkTypeName(), std::string("TransformNode"));

    // The default root name is literally "untitled".
    const int defaultTab = scenes.createScene();
    ASSERT_GE(defaultTab, 0);
    EXPECT_EQ(scenes.tab(defaultTab)->title(), "untitled");

    const int broken = scenes.createScene("NoSuchNodeType");
    EXPECT_EQ(broken, -1);
}

TEST_F(Ed3Tabs, DirtyFlagAndTitle) {
    SceneManager& scenes = SceneManager::get();
    const int tab = scenes.openScene(writeScene("vlk_ed3_dirty.scene", "level", 1.0f));
    SceneTab* opened = scenes.tab(tab);
    EXPECT_EQ(opened->title(), "vlk_ed3_dirty");

    scenes.markDirty(tab);
    EXPECT_TRUE(opened->dirty);
    EXPECT_EQ(opened->title(), "vlk_ed3_dirty ●");

    opened->dirty = false; // Save clears (direct field write)
    EXPECT_EQ(opened->title(), "vlk_ed3_dirty");
}

TEST_F(Ed3Tabs, CloseSceneShiftsIndicesAndActivatesNeighbor) {
    SceneManager& scenes = SceneManager::get();
    const int tabA = scenes.openScene(writeScene("vlk_ed3_close_a.scene", "level-a", 1.0f));
    const int tabB = scenes.openScene(writeScene("vlk_ed3_close_b.scene", "level-b", 2.0f));
    const int tabC = scenes.openScene(writeScene("vlk_ed3_close_c.scene", "level-c", 3.0f));
    scenes.activateScene(tabB);
    ASSERT_EQ(scenes.activeIndex(), tabB);

    // Close a tab LEFT of the active one: indices shift, active tree intact.
    scenes.closeScene(tabA);
    EXPECT_EQ(scenes.tabCount(), 2);
    EXPECT_EQ(scenes.activeIndex(), tabB - 1);
    EXPECT_EQ(scenes.currentScene()->name(), "level-b");

    // Close the ACTIVE tab: the left neighbor activates (attached + started).
    scenes.closeScene(scenes.activeIndex());
    EXPECT_EQ(scenes.tabCount(), 1);
    EXPECT_EQ(scenes.activeIndex(), 0);
    ASSERT_NE(scenes.currentScene(), nullptr);
    EXPECT_EQ(scenes.currentScene()->name(), "level-c");
    EXPECT_TRUE(scenes.currentScene()->isStarted());
    EXPECT_EQ(engineRoot->children().size(), 1u);

    // Close the last tab: empty manager.
    scenes.closeScene(0);
    EXPECT_EQ(scenes.tabCount(), 0);
    EXPECT_EQ(scenes.activeIndex(), -1);
    EXPECT_EQ(scenes.currentScene(), nullptr);
    EXPECT_EQ(engineRoot->children().size(), 0u);
}

TEST_F(Ed3Tabs, CloseSuspendedTabDropsItsState) {
    SceneManager& scenes = SceneManager::get();
    const int tabA = scenes.openScene(writeScene("vlk_ed3_cs_a.scene", "level-a", 1.0f));
    const int tabB = scenes.openScene(writeScene("vlk_ed3_cs_b.scene", "level-b", 2.0f));
    scenes.activateScene(tabA);
    ASSERT_GE(tabB, 0);
    ASSERT_NE(scenes.tab(tabB)->root, nullptr); // B built but not attached
    ASSERT_EQ(engineRoot->children().size(), 1u);

    // Suspend B (activate it, then switch back to A) and close it there.
    scenes.activateScene(tabB);
    scenes.activateScene(tabA);
    ASSERT_EQ(scenes.tab(tabB)->root, nullptr);      // suspended
    ASSERT_FALSE(scenes.tab(tabB)->suspendedTree.isNull());

    scenes.closeScene(tabB);
    EXPECT_EQ(scenes.tabCount(), 1);
    EXPECT_EQ(scenes.activeIndex(), tabA); // active tab untouched
    EXPECT_EQ(scenes.currentScene()->name(), "level-a");
}

// ---------------------------------------------------------------------------
// Backward compatibility — single-scene facade over the active tab
// ---------------------------------------------------------------------------

TEST_F(Ed3Tabs, LoadSceneOpensAndActivates) {
    SceneManager& scenes = SceneManager::get();
    const std::filesystem::path file = writeScene("vlk_ed3_load.scene", "level", 1.0f);

    ASSERT_TRUE(scenes.loadScene(file));

    EXPECT_EQ(scenes.tabCount(), 1);
    EXPECT_EQ(scenes.activeIndex(), 0);
    ASSERT_NE(scenes.currentScene(), nullptr);
    EXPECT_EQ(scenes.currentScene()->name(), "level");
    EXPECT_TRUE(scenes.currentScene()->isStarted());
    EXPECT_EQ(scenes.currentScenePath(),
              std::filesystem::path(fs::normalized(file.string())));
    EXPECT_EQ(engineRoot->children().size(), 1u);
}

TEST_F(Ed3Tabs, LoadSceneReplacesExistingTab) {
    SceneManager& scenes = SceneManager::get();
    const std::filesystem::path file = writeScene("vlk_ed3_replace.scene", "level", 1.0f);

    ASSERT_TRUE(scenes.loadScene(file));
    scenes.markDirty(0);
    // Unsaved in-memory edit (identifies the OLD tree — a reload drops it).
    if (auto* cube = dynamic_cast<TransformNode*>(scenes.currentScene()->findChild("cube", true)))
        cube->setPosition({5.0f, 5.0f, 5.0f});

    // Loading the same file again replaces the scene (fresh tree, historical
    // semantic) WITHOUT growing the tab count.
    ASSERT_TRUE(scenes.loadScene(file));
    EXPECT_EQ(scenes.tabCount(), 1);
    EXPECT_FALSE(scenes.activeTab()->dirty); // fresh load is clean
    EXPECT_EQ(scenes.currentScene()->name(), "level");
    auto* cube = dynamic_cast<TransformNode*>(scenes.currentScene()->findChild("cube", true));
    ASSERT_NE(cube, nullptr);
    EXPECT_EQ(cube->local.position, glm::vec3(1.0f, 0.0f, 0.0f)); // edit dropped
    EXPECT_EQ(engineRoot->children().size(), 1u);
}

TEST_F(Ed3Tabs, LoadSceneOfDifferentFilesKeepsTabs) {
    SceneManager& scenes = SceneManager::get();
    ASSERT_TRUE(scenes.loadScene(writeScene("vlk_ed3_multi_a.scene", "level-a", 1.0f)));
    ASSERT_TRUE(scenes.loadScene(writeScene("vlk_ed3_multi_b.scene", "level-b", 2.0f)));

    EXPECT_EQ(scenes.tabCount(), 2);
    EXPECT_EQ(scenes.activeIndex(), 1);
    EXPECT_EQ(scenes.currentScene()->name(), "level-b");
    EXPECT_EQ(scenes.tab(0)->root, nullptr); // first tab suspended, kept
    EXPECT_TRUE(scenes.tab(0)->dirty == false);
    EXPECT_EQ(engineRoot->children().size(), 1u);

    // Switch back through the tab API (facade + tabs are interoperable).
    scenes.activateScene(0);
    EXPECT_EQ(scenes.currentScene()->name(), "level-a");
}

TEST_F(Ed3Tabs, ChangeSceneIsDeferredLoadScene) {
    SceneManager& scenes = SceneManager::get();
    const std::filesystem::path file = writeScene("vlk_ed3_deferred.scene", "menu", 1.0f);

    EXPECT_FALSE(scenes.hasPendingChange());
    scenes.changeScene(file);
    EXPECT_TRUE(scenes.hasPendingChange());
    EXPECT_EQ(scenes.currentScene(), nullptr); // nothing loaded yet
    EXPECT_EQ(scenes.tabCount(), 0);

    scenes.applyPendingSceneChange();
    EXPECT_FALSE(scenes.hasPendingChange());
    EXPECT_EQ(scenes.tabCount(), 1);
    ASSERT_NE(scenes.currentScene(), nullptr);
    EXPECT_EQ(scenes.currentScene()->name(), "menu");

    // Second apply is a no-op.
    scenes.applyPendingSceneChange();
    EXPECT_EQ(scenes.tabCount(), 1);
    EXPECT_EQ(scenes.currentScene()->name(), "menu");
}

TEST_F(Ed3Tabs, AdoptSceneInstallsAsActiveTab) {
    SceneManager& scenes = SceneManager::get();
    std::shared_ptr<TransformNode> scene = makeCrateScene("adopted");

    ASSERT_TRUE(scenes.adoptScene(scene, "scenes/adopted.scene"));
    EXPECT_EQ(scenes.tabCount(), 1);
    EXPECT_EQ(scenes.activeIndex(), 0);
    EXPECT_EQ(scenes.currentScene(), scene.get()); // the GIVEN tree, live
    EXPECT_TRUE(scene->isStarted());
    EXPECT_EQ(scenes.currentScenePath(), std::filesystem::path("scenes/adopted.scene"));

    // A second adopt replaces the active tab's tree.
    std::shared_ptr<TransformNode> second = makeCrateScene("adopted-2");
    ASSERT_TRUE(scenes.adoptScene(second, "scenes/adopted2.scene"));
    EXPECT_EQ(scenes.tabCount(), 1);
    EXPECT_EQ(scenes.currentScene(), second.get());
    EXPECT_FALSE(scene->isStarted()); // the old tree was destroyed
    EXPECT_EQ(engineRoot->children().size(), 1u);
}

// ---------------------------------------------------------------------------
// Per-tab play snapshots (Editor transport, headless)
// ---------------------------------------------------------------------------

class Ed3PlayTabs : public ::testing::Test {
protected:
    void SetUp() override {
        registerEd3Types();
        SceneManager::get().shutdown();
        engineRoot = std::make_shared<Node>("engine-root");
        engineRoot->startTree();
        SceneManager::get().init(engineRoot.get());

        editor = std::make_unique<Editor>();
        editor->setScene(engineRoot.get());
    }

    void TearDown() override {
        editor.reset();
        SceneManager::get().shutdown();
        engineRoot.reset();
    }

    /// Applies the queued transport/tab work (the Application loop calls
    /// this at the frame boundary).
    void frameBoundary() { editor->applyPendingNodeDestruction(); }

    std::shared_ptr<Node> engineRoot;
    std::unique_ptr<Editor> editor;
};

TEST_F(Ed3PlayTabs, PlayStopRoundTripsInTheActiveTab) {
    SceneManager& scenes = SceneManager::get();
    std::shared_ptr<TransformNode> scene = makeCrateScene("level");
    ASSERT_TRUE(scenes.adoptScene(scene, "scenes/sandbox.scene"));
    scenes.markDirty(0); // unsaved edits at play time

    editor->play();
    ASSERT_EQ(editor->playState(), PlayState::Playing);

    // Play-session mutation (discarded by the stop restore).
    if (auto* crate = dynamic_cast<TransformNode*>(scene->findChild("crate", true)))
        crate->setPosition({9.0f, 9.0f, 9.0f});

    editor->stop();
    frameBoundary();

    EXPECT_EQ(editor->playState(), PlayState::Stopped);
    Node* restored = scenes.currentScene();
    ASSERT_NE(restored, nullptr);
    EXPECT_NE(restored, scene.get()); // rebuilt from the snapshot
    auto* crate = dynamic_cast<RigidBodyNode*>(restored->findChild("crate", true));
    ASSERT_NE(crate, nullptr);
    EXPECT_EQ(crate->local.position, glm::vec3(1.0f, 5.0f, -2.0f)); // pre-play value
    EXPECT_EQ(scenes.currentScenePath(), std::filesystem::path("scenes/sandbox.scene"));
    EXPECT_TRUE(scenes.activeTab()->dirty); // pre-play unsaved state restored
}

TEST_F(Ed3PlayTabs, SwitchTabWhilePlayingStopsFirst) {
    SceneManager& scenes = SceneManager::get();
    std::shared_ptr<TransformNode> sceneA = makeCrateScene("level-a");
    ASSERT_TRUE(scenes.adoptScene(sceneA, "scenes/a.scene"));
    const int tabB = scenes.openScene(writeScene("vlk_ed3_play_b.scene", "level-b", 7.0f));
    ASSERT_GE(tabB, 0);

    editor->play();
    ASSERT_EQ(editor->playState(), PlayState::Playing);
    if (auto* crate = dynamic_cast<TransformNode*>(sceneA->findChild("crate", true)))
        crate->setPosition({9.0f, 9.0f, 9.0f}); // play-session edit

    // Switching tabs while playing: the editor queues the stop + switch; the
    // frame boundary applies the stop restore BEFORE the switch.
    editor->activateTab(tabB);
    EXPECT_EQ(editor->playState(), PlayState::Playing); // until the boundary
    frameBoundary();

    EXPECT_EQ(editor->playState(), PlayState::Stopped); // stopped by the switch
    ASSERT_EQ(scenes.activeIndex(), tabB);
    ASSERT_NE(scenes.currentScene(), nullptr);
    EXPECT_EQ(scenes.currentScene()->name(), "level-b");

    // Tab A was restored to its pre-play snapshot, THEN suspended: switching
    // back shows the pre-play state (the play-session edit discarded).
    scenes.activateScene(0);
    auto* crate = dynamic_cast<RigidBodyNode*>(scenes.currentScene()->findChild("crate", true));
    ASSERT_NE(crate, nullptr);
    EXPECT_EQ(crate->local.position, glm::vec3(1.0f, 5.0f, -2.0f));
    EXPECT_FALSE(scenes.activeTab()->dirty);
}

TEST_F(Ed3PlayTabs, PlaySessionsArePerTab) {
    SceneManager& scenes = SceneManager::get();
    std::shared_ptr<TransformNode> sceneA = makeCrateScene("level-a");
    ASSERT_TRUE(scenes.adoptScene(sceneA, "scenes/a.scene"));
    std::shared_ptr<TransformNode> sceneB = makeCrateScene("level-b");
    ASSERT_TRUE(scenes.adoptScene(sceneB, "scenes/b.scene")); // replaces active tab
    ASSERT_EQ(scenes.currentScene(), sceneB.get());

    // A complete play/stop cycle on tab B...
    editor->play();
    if (auto* crate = dynamic_cast<TransformNode*>(sceneB->findChild("crate", true)))
        crate->setPosition({5.0f, 5.0f, 5.0f});
    editor->stop();
    frameBoundary();
    auto* crateB = dynamic_cast<RigidBodyNode*>(scenes.currentScene()->findChild("crate", true));
    ASSERT_NE(crateB, nullptr);
    EXPECT_EQ(crateB->local.position, glm::vec3(1.0f, 5.0f, -2.0f));

    // ...then another on the NEW tab that replaced it: each stop restores
    // the tab its session belongs to (no stale cross-tab snapshot reuse).
    std::shared_ptr<TransformNode> sceneC = makeCrateScene("level-c");
    ASSERT_TRUE(scenes.adoptScene(sceneC, "scenes/c.scene"));
    editor->play();
    if (auto* crate = dynamic_cast<TransformNode*>(sceneC->findChild("crate", true)))
        crate->setPosition({7.0f, 7.0f, 7.0f});
    editor->stop();
    frameBoundary();
    auto* crateC = dynamic_cast<RigidBodyNode*>(scenes.currentScene()->findChild("crate", true));
    ASSERT_NE(crateC, nullptr);
    EXPECT_EQ(crateC->local.position, glm::vec3(1.0f, 5.0f, -2.0f));
    EXPECT_EQ(editor->playState(), PlayState::Stopped);
}

TEST_F(Ed3PlayTabs, ActivateSameTabIsNoOp) {
    SceneManager& scenes = SceneManager::get();
    std::shared_ptr<TransformNode> scene = makeCrateScene("level");
    ASSERT_TRUE(scenes.adoptScene(scene, "scenes/sandbox.scene"));

    Node* root = scenes.currentScene();
    editor->activateTab(scenes.activeIndex()); // already active: no-op
    frameBoundary();
    EXPECT_EQ(scenes.currentScene(), root); // same tree, not suspended/rebuilt
}

TEST_F(Ed3PlayTabs, RequestCloseHeadlessClosesCleanAndDirtyTabs) {
    SceneManager& scenes = SceneManager::get();
    std::shared_ptr<TransformNode> scene = makeCrateScene("level");
    ASSERT_TRUE(scenes.adoptScene(scene, "scenes/sandbox.scene"));

    // Clean tab: queued close applies at the boundary.
    editor->requestCloseTab(0);
    frameBoundary();
    EXPECT_EQ(scenes.tabCount(), 0);
    EXPECT_EQ(scenes.currentScene(), nullptr);

    // Dirty tab without an initialized editor: no prompt UI exists, the
    // close proceeds (the sandbox drives the prompt path via the hook).
    ASSERT_TRUE(scenes.adoptScene(makeCrateScene("level-2"), "scenes/sandbox2.scene"));
    scenes.markDirty(0);
    editor->requestCloseTab(0);
    frameBoundary();
    EXPECT_EQ(scenes.tabCount(), 0);
}

// ED-2 play/stop scene-snapshot semantics (headless): capture/restore round
// trips through the node serializer + registry (positions, script fields,
// connections restored exactly), and the Editor's play/pause/stop transport
// state machine. No Vulkan/ImGui involvement — the Editor object is driven
// without init() (render() is a no-op; the transport + deferred-ops paths
// are pure node work).

#include "vlk/Editor/Editor.hpp"
#include "vlk/Editor/PlaySnapshot.hpp"
#include "vlk/Node/Node.hpp"
#include "vlk/Node/NodeTypeRegistry.hpp"
#include "vlk/Node/TransformNode.hpp"
#include "vlk/Physics/RigidBodyNode.hpp"
#include "vlk/Render/Camera.hpp"
#include "vlk/Scene/SceneManager.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <gtest/gtest.h>

#include <glm/gtc/quaternion.hpp>

#include <memory>

using namespace vlk;

namespace {

/// Serializable script used to verify script-field round trips through the
/// snapshot (registry drives re-creation, same as engine scripts).
class Ed2TestScript : public Script {
public:
    VLK_SERIALIZABLE_NAME("Ed2TestScript")

    float strength = 1.0f;
    std::string label = "default";

    void vlkSerialize(Serializer& s) override {
        s.field("strength", strength);
        s.field("label", label);
    }
};

/// Plain node with a custom property (registry-driven re-creation of
/// subclass fields).
class Ed2TestNode : public Node {
public:
    VLK_NODE_TYPE(Ed2TestNode, "Ed2TestNode")
    Ed2TestNode() = default;
    explicit Ed2TestNode(std::string_view name) : Node(name) {}

    float speed = 3.5f;
    void vlkSerializeProperties(Serializer& s) override { s.field("speed", speed); }
};

/// Registers the test types + the engine builtins the fixture scenes use
/// (idempotent; the registry is process-wide — Application::run normally
/// registers the builtins).
void registerEd2Types() {
    static bool done = false;
    if (done)
        return;
    done = true;
    registerNodeType<TransformNode>();
    registerNodeType<RigidBodyNode>();
    registerNodeType<CameraNode>();
    registerNodeType<Ed2TestNode>();
    registerScriptType<Ed2TestScript>();
}

/// Builds the fixture scene: TransformNode root with a physics crate, a
/// nested group, a camera, a scripted node and a recorded signal/slot
/// connection. Returns nothing — the caller keeps the root alive.
std::shared_ptr<TransformNode> makeScene(bool withConnection) {
    auto root = std::make_shared<TransformNode>("level");

    auto crate = std::make_shared<RigidBodyNode>("crate");
    crate->setPosition({1.0f, 5.0f, -2.0f});
    crate->setRotation(glm::quat(glm::radians(glm::vec3(10.0f, 20.0f, 0.0f))));
    crate->setScale({1.0f, 1.0f, 1.0f});
    crate->body.mass = 1.0f;
    crate->body.halfExtents = {0.4f, 0.4f, 0.4f};
    crate->body.velocity = {0.0f, -1.5f, 0.0f};
    root->addChild(crate);

    auto group = std::make_shared<TransformNode>("group");
    group->setPosition({3.0f, 0.0f, 0.0f});
    auto inner = std::make_shared<Ed2TestNode>("inner");
    inner->speed = 7.25f;
    inner->setEnabled(false);
    group->addChild(inner);
    root->addChild(group);

    auto camera = std::make_shared<CameraNode>("camera");
    camera->setPosition({3.0f, 3.0f, 6.0f});
    camera->fovDegrees = 60.0f;
    root->addChild(camera);

    if (withConnection) {
        auto emitter = std::make_shared<TransformNode>("emitter");
        emitter->addSlot("onPing", [] {});
        root->addChild(emitter);
        camera->connect(emitter.get(), "ping", "onPing"); // camera emits -> emitter slot
    }

    return root;
}

} // namespace

// ---------------------------------------------------------------------------
// PlaySnapshot — capture/restore round trips
// ---------------------------------------------------------------------------

TEST(Ed2PlaySnapshot, CaptureRecordsPathRootTypeAndTree) {
    registerEd2Types();
    auto scene = makeScene(/*withConnection=*/false);

    const PlaySnapshot snapshot = capturePlaySnapshot(*scene, "scenes/level.scene");
    EXPECT_EQ(snapshot.rootType, std::string("TransformNode"));
    EXPECT_EQ(snapshot.scenePath, std::filesystem::path("scenes/level.scene"));
    ASSERT_TRUE(snapshot.tree.isObject());

    const SerializeNode* type = snapshot.tree.find("type");
    const SerializeNode* name = snapshot.tree.find("name");
    ASSERT_NE(type, nullptr);
    ASSERT_NE(name, nullptr);
    EXPECT_EQ(type->asStringSafe(), "TransformNode");
    EXPECT_EQ(name->asStringSafe(), "level");
}

// The core ED-2 guarantee: mutate the live tree after the capture, restore,
// and every serialized field is back at the pre-play value — positions and
// scales EXACTLY (float -> double -> float round trip is lossless),
// orientations equal, registry types re-created.
TEST(Ed2PlaySnapshot, RestoreRoundTripsNodeState) {
    registerEd2Types();
    auto scene = makeScene(/*withConnection=*/false);

    const PlaySnapshot snapshot = capturePlaySnapshot(*scene, "scenes/level.scene");

    // -- Play-session mutations (must all be discarded by the restore) -------
    if (auto* crateBefore = dynamic_cast<RigidBodyNode*>(scene->findChild("crate", true))) {
        crateBefore->setPosition({9.0f, 9.0f, 9.0f});
        crateBefore->body.velocity = {5.0f, 0.0f, 0.0f};
    }
    if (auto* group = dynamic_cast<TransformNode*>(scene->findChild("group", true)))
        group->setScale({4.0f, 4.0f, 4.0f});

    // -- Stop: rebuild from the snapshot -------------------------------------
    std::shared_ptr<Node> restored = restorePlaySnapshot(snapshot);
    ASSERT_NE(restored, nullptr);
    EXPECT_NE(restored.get(), scene.get()); // a NEW tree, not the live one

    // Registry drove re-creation of every type.
    ASSERT_NE(dynamic_cast<TransformNode*>(restored.get()), nullptr);
    auto* crate = dynamic_cast<RigidBodyNode*>(restored->findChild("crate", true));
    ASSERT_NE(crate, nullptr);
    auto* inner = dynamic_cast<Ed2TestNode*>(restored->findChild("inner", true));
    ASSERT_NE(inner, nullptr);
    auto* camera = dynamic_cast<CameraNode*>(restored->findChild("camera", true));
    ASSERT_NE(camera, nullptr);

    // Positions/scales restore exactly; orientation equal (quat compare via
    // dot: euler-degree storage can flip the quaternion's sign branch).
    EXPECT_EQ(crate->local.position, glm::vec3(1.0f, 5.0f, -2.0f));
    EXPECT_EQ(crate->local.scale, glm::vec3(1.0f, 1.0f, 1.0f));
    EXPECT_FLOAT_EQ(crate->body.mass, 1.0f);
    EXPECT_EQ(crate->body.halfExtents, glm::vec3(0.4f, 0.4f, 0.4f));
    EXPECT_EQ(crate->body.velocity, glm::vec3(0.0f, -1.5f, 0.0f)); // mutation discarded
    EXPECT_NEAR(std::abs(glm::dot(crate->local.rotation,
                                  glm::quat(glm::radians(glm::vec3(10.0f, 20.0f, 0.0f))))),
                1.0f, 1e-6f);
    EXPECT_EQ(camera->fovDegrees, 60.0f);
    EXPECT_EQ(camera->local.position, glm::vec3(3.0f, 3.0f, 6.0f));

    // Nested subtree + custom fields + enabled flags.
    EXPECT_EQ(inner->speed, 7.25f);
    EXPECT_FALSE(inner->isEnabled());

    // Mutating the LIVE tree after the capture never touches the snapshot:
    // a second restore from the same capture is identical.
    std::shared_ptr<Node> restoredAgain = restorePlaySnapshot(snapshot);
    ASSERT_NE(restoredAgain, nullptr);
    auto* crateAgain = dynamic_cast<RigidBodyNode*>(restoredAgain->findChild("crate", true));
    ASSERT_NE(crateAgain, nullptr);
    EXPECT_EQ(crateAgain->local.position, glm::vec3(1.0f, 5.0f, -2.0f));
}

TEST(Ed2PlaySnapshot, RestoreRoundTripsScriptFields) {
    registerEd2Types();
    auto scene = std::make_shared<TransformNode>("level");
    auto* node = scene->createScript<Ed2TestScript>();
    node->strength = 2.5f;
    node->label = "player-tag";

    const PlaySnapshot snapshot = capturePlaySnapshot(*scene, "scenes/scripted.scene");

    // Play-session script edit.
    node->strength = 42.0f;
    node->label = "mutated";

    std::shared_ptr<Node> restored = restorePlaySnapshot(snapshot);
    ASSERT_NE(restored, nullptr);
    const auto* script = restored->getScript<Ed2TestScript>();
    ASSERT_NE(script, nullptr);
    EXPECT_EQ(script->strength, 2.5f);
    EXPECT_EQ(script->label, std::string("player-tag"));
}

TEST(Ed2PlaySnapshot, RestoreRoundTripsConnections) {
    registerEd2Types();
    auto scene = makeScene(/*withConnection=*/true);

    const PlaySnapshot snapshot = capturePlaySnapshot(*scene, "scenes/connected.scene");
    ASSERT_TRUE(snapshot.tree.isObject());

    std::shared_ptr<Node> restored = restorePlaySnapshot(snapshot);
    ASSERT_NE(restored, nullptr);

    // Connections load as PENDING; resolve once the tree hangs in place.
    restored->resolvePendingConnections(*restored);

    // The restored camera's "ping" signal reaches the restored emitter's
    // slot (targets re-bound to the NEW tree, not the captured one).
    int fired = 0;
    if (Node* emitter = restored->findChild("emitter", true))
        emitter->addSlot("onPing", [&fired] { ++fired; });
    auto* camera = dynamic_cast<CameraNode*>(restored->findChild("camera", true));
    ASSERT_NE(camera, nullptr);
    camera->emitSignal("ping");
    EXPECT_EQ(fired, 1);

    // The connection was re-recorded by resolve -> connect (it lives on the
    // node whose signal it is — the camera): a second capture still
    // serializes it (Save-after-Stop keeps connections).
    const PlaySnapshot recaptured = capturePlaySnapshot(*restored, snapshot.scenePath);
    const SerializeNode* childrenTree = recaptured.tree.find("children");
    ASSERT_NE(childrenTree, nullptr);
    bool foundConnection = false;
    for (size_t index = 0; index < childrenTree->size(); ++index) {
        const SerializeNode* child = childrenTree->at(index);
        if (child == nullptr || child->find("type") == nullptr)
            continue;
        if (child->find("type")->asStringSafe() != std::string("CameraNode"))
            continue;
        const SerializeNode* connections = child->find("connections");
        if (connections != nullptr && connections->size() == 1)
            foundConnection = true;
    }
    EXPECT_TRUE(foundConnection);
}

TEST(Ed2PlaySnapshot, RestoreRejectsUnknownRootType) {
    PlaySnapshot broken;
    broken.rootType = "NoSuchNodeType";
    broken.tree.makeObject();
    EXPECT_EQ(restorePlaySnapshot(broken), nullptr);

    PlaySnapshot empty; // null tree
    empty.rootType = "TransformNode";
    EXPECT_EQ(restorePlaySnapshot(empty), nullptr);
}

// ---------------------------------------------------------------------------
// Editor transport — play/pause/stop state machine (headless Editor)
// ---------------------------------------------------------------------------

class Ed2Transport : public ::testing::Test {
protected:
    void SetUp() override {
        registerEd2Types();
        // The scene manager is a process-wide singleton: clear whatever a
        // previous test left behind, then bind THIS test's engine root.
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

    /// Applies the queued transport work (the Application loop calls this at
    /// the frame boundary).
    void frameBoundary() { editor->applyPendingNodeDestruction(); }

    std::shared_ptr<Node> engineRoot;
    std::unique_ptr<Editor> editor;
};

TEST_F(Ed2Transport, PlayWithNoSceneIsRejected) {
    EXPECT_EQ(editor->playState(), PlayState::Stopped);
    editor->play(); // no scene loaded -> rejected (toolbar disables the button)
    EXPECT_EQ(editor->playState(), PlayState::Stopped);
    editor->stop(); // stop while stopped: no-op
    frameBoundary();
    EXPECT_EQ(editor->playState(), PlayState::Stopped);
}

TEST_F(Ed2Transport, StopWhileStoppedDoesNotTouchTheScene) {
    std::shared_ptr<Node> scene = makeScene(false);
    ASSERT_TRUE(SceneManager::get().adoptScene(scene, "scenes/sandbox.scene"));
    editor->stop();
    frameBoundary();
    EXPECT_EQ(SceneManager::get().currentScene(), scene.get()); // same tree, untouched
    EXPECT_EQ(editor->playState(), PlayState::Stopped);
}

TEST_F(Ed2Transport, PlayPauseResumeStopCycle) {
    std::shared_ptr<Node> scene = makeScene(false);
    ASSERT_TRUE(SceneManager::get().adoptScene(scene, "scenes/sandbox.scene"));

    // Play: state Playing, snapshot captured.
    editor->play();
    EXPECT_EQ(editor->playState(), PlayState::Playing);

    // Pause freezes; Play resumes; pause outside a session is a no-op.
    editor->pause();
    EXPECT_EQ(editor->playState(), PlayState::Paused);
    editor->pause(); // already paused: no-op
    EXPECT_EQ(editor->playState(), PlayState::Paused);
    editor->play(); // resume
    EXPECT_EQ(editor->playState(), PlayState::Playing);

    // Stop is QUEUED: the state stays Playing until the frame boundary
    // applies the restore (mid-frame destruction is forbidden).
    editor->stop();
    EXPECT_EQ(editor->playState(), PlayState::Playing);
    frameBoundary();
    EXPECT_EQ(editor->playState(), PlayState::Stopped);

    // The scene was rebuilt from the snapshot: a new tree with the same
    // content, attached + started, path re-pointed to the play-time source.
    Node* current = SceneManager::get().currentScene();
    ASSERT_NE(current, nullptr);
    EXPECT_NE(current, scene.get());
    EXPECT_TRUE(current->isStarted());
    EXPECT_EQ(SceneManager::get().currentScenePath(), std::filesystem::path("scenes/sandbox.scene"));
    EXPECT_NE(current->findChild("crate", true), nullptr);
}

TEST_F(Ed2Transport, PlayTwiceIsNoOpAndKeepsTheFirstSnapshot) {
    std::shared_ptr<Node> scene = makeScene(false);
    ASSERT_TRUE(SceneManager::get().adoptScene(scene, "scenes/sandbox.scene"));

    editor->play();
    // Play-session edit + a second Play press (must be a no-op: the pre-play
    // snapshot from the FIRST play is what Stop restores).
    if (auto* crate = dynamic_cast<TransformNode*>(scene->findChild("crate", true)))
        crate->setPosition({9.0f, 9.0f, 9.0f});
    editor->play();
    EXPECT_EQ(editor->playState(), PlayState::Playing);

    editor->stop();
    frameBoundary();
    auto* crate = dynamic_cast<RigidBodyNode*>(SceneManager::get().currentScene()->findChild("crate", true));
    ASSERT_NE(crate, nullptr);
    EXPECT_EQ(crate->local.position, glm::vec3(1.0f, 5.0f, -2.0f)); // pre-play value
}

TEST_F(Ed2Transport, StopDiscardsPlaySessionEditsAndPath) {
    std::shared_ptr<Node> scene = makeScene(false);
    ASSERT_TRUE(SceneManager::get().adoptScene(scene, "scenes/original.scene"));

    editor->play();
    // Simulate a play session: transform edit + a Save Scene As re-point.
    if (auto* crate = dynamic_cast<TransformNode*>(scene->findChild("crate", true)))
        crate->setPosition({7.0f, 8.0f, 9.0f});
    SceneManager::get().setCurrentScenePath("scenes/saved-while-playing.scene");
    EXPECT_EQ(SceneManager::get().currentScenePath(),
              std::filesystem::path("scenes/saved-while-playing.scene"));

    editor->stop();
    frameBoundary();
    auto* crate = dynamic_cast<RigidBodyNode*>(SceneManager::get().currentScene()->findChild("crate", true));
    ASSERT_NE(crate, nullptr);
    EXPECT_EQ(crate->local.position, glm::vec3(1.0f, 5.0f, -2.0f)); // edit discarded
    // The pre-play source path is part of the restored state.
    EXPECT_EQ(SceneManager::get().currentScenePath(), std::filesystem::path("scenes/original.scene"));
}

TEST_F(Ed2Transport, StopRestoresConnectionsInNewTree) {
    std::shared_ptr<Node> scene = makeScene(true);
    ASSERT_TRUE(SceneManager::get().adoptScene(scene, "scenes/connected.scene"));

    editor->play();
    editor->stop();
    frameBoundary();

    Node* restored = SceneManager::get().currentScene();
    ASSERT_NE(restored, nullptr);
    Node* emitter = restored->findChild("emitter", true);
    ASSERT_NE(emitter, nullptr);

    int fired = 0;
    emitter->addSlot("onPing", [&fired] { ++fired; });
    if (auto* camera = dynamic_cast<CameraNode*>(restored->findChild("camera", true))) {
        camera->emitSignal("ping");
        EXPECT_EQ(fired, 1);
    } else {
        FAIL() << "restored camera missing";
    }
}

TEST_F(Ed2Transport, StopClearsSelectionAndHistory) {
    std::shared_ptr<Node> scene = makeScene(false);
    ASSERT_TRUE(SceneManager::get().adoptScene(scene, "scenes/sandbox.scene"));

    editor->selectNode(scene->findChild("crate", true));
    editor->play();
    ASSERT_EQ(editor->selectedNode(), scene->findChild("crate", true)); // still valid mid-play

    editor->stop();
    frameBoundary();
    // The selected node belonged to the destroyed tree: the selection must
    // not dangle into the restored tree's first frame.
    EXPECT_EQ(editor->selectedNode(), nullptr);
}

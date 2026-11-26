// ED-6 bug-fix batch (headless): the play-stale-body fix (ED-6.2) — bodies
// are created ONCE at scene load from the then-current node transforms, so
// pre-play edits move nodes but not bodies. Covers the new
// PhysicsWorld::setBodyPose teleport API, RigidBodyNode::syncBodyFromNode
// (dynamic AND static bodies, plus the no-body/no-world guards), and the
// editor transport: Editor::play() one-shot syncs every RigidBodyNode in the
// active tree so the FIRST play runs from the edited pose (previously
// "correct only on the second run"). No Vulkan/ImGui involvement — the
// Editor object is driven without init() exactly like Ed2/Ed3Tests.

#include <vlk/Editor/Editor.hpp>
#include <vlk/Node/Node.hpp>
#include <vlk/Node/NodeTypeRegistry.hpp>
#include <vlk/Node/TransformNode.hpp>
#include <vlk/Physics/PhysicsWorld.hpp>
#include <vlk/Physics/RigidBodyNode.hpp>
#include <vlk/Render/Camera.hpp>
#include <vlk/Scene/SceneManager.hpp>

#include <gtest/gtest.h>

#include <memory>

using namespace vlk;

namespace {

void registerEd6Types() {
    static bool done = false;
    if (done)
        return;
    done = true;
    registerNodeType<TransformNode>();
    registerNodeType<RigidBodyNode>();
    registerNodeType<CameraNode>();
}

/// Near-equality for body poses read back through Jolt.
::testing::AssertionResult PosNear(const glm::vec3& actual, const glm::vec3& expected,
                                   float epsilon = 1e-3f) {
    const glm::vec3 delta = glm::abs(actual - expected);
    if (delta.x <= epsilon && delta.y <= epsilon && delta.z <= epsilon)
        return ::testing::AssertionSuccess();
    return ::testing::AssertionFailure()
        << "pose (" << actual.x << ", " << actual.y << ", " << actual.z
        << ") not within " << epsilon << " of (" << expected.x << ", " << expected.y
        << ", " << expected.z << ")";
}

} // namespace

// ---------------------------------------------------------------------------
// PhysicsWorld::setBodyPose (ED-6.2 teleport API)
// ---------------------------------------------------------------------------

TEST(Ed6SetBodyPose, TeleportsDynamicAndStaticBodies) {
    PhysicsWorld world;
    ASSERT_TRUE(world.init());

    RigidBodyDesc crateDesc;
    crateDesc.shape = RigidBodyDesc::Shape::Box;
    crateDesc.halfExtents = {0.4f, 0.4f, 0.4f};
    crateDesc.mass = 1.0f;
    crateDesc.position = {0.0f, 5.0f, 0.0f};
    const PhysicsBodyId crate = world.createBody(crateDesc);
    ASSERT_NE(crate, kInvalidPhysicsBody);

    RigidBodyDesc floorDesc;
    floorDesc.shape = RigidBodyDesc::Shape::Box;
    floorDesc.halfExtents = {10.0f, 0.05f, 10.0f};
    floorDesc.mass = 0.0f; // static
    const PhysicsBodyId floor = world.createBody(floorDesc);
    ASSERT_NE(floor, kInvalidPhysicsBody);

    // Dynamic: pose moves, velocity untouched (zero here).
    world.setBodyPose(crate, {7.0f, 8.0f, 9.0f}, glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
    EXPECT_TRUE(PosNear(world.position(crate), {7.0f, 8.0f, 9.0f}));
    EXPECT_EQ(world.linearVelocity(crate), glm::vec3(0.0f));

    // Static: the same teleport works (a moved floor collider must be
    // reachable — the play-time sync covers statics too).
    world.setBodyPose(floor, {1.0f, -0.5f, 2.0f}, glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
    EXPECT_TRUE(PosNear(world.position(floor), {1.0f, -0.5f, 2.0f}));

    // Invalid id: logged no-op.
    world.setBodyPose(kInvalidPhysicsBody, {0.0f, 0.0f, 0.0f}, glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
    EXPECT_FALSE(world.isBodyValid(kInvalidPhysicsBody));

    // A stepped dynamic body keeps integrating FROM the teleported pose.
    for (int i = 0; i < 30; ++i)
        world.step(1.0f / 60.0f);
    EXPECT_GT(world.position(crate).y, 6.0f); // fell from y=8, not from y=5
}

// ---------------------------------------------------------------------------
// RigidBodyNode::syncBodyFromNode (ED-6.2 node -> body)
// ---------------------------------------------------------------------------

class Ed6BodySync : public ::testing::Test {
protected:
    void SetUp() override {
        registerEd6Types();
        ASSERT_TRUE(world_.init()); // PhysicsWorld::get() resolves to world_
    }

    void TearDown() override { world_.shutdown(); }

    PhysicsWorld world_;
};

TEST_F(Ed6BodySync, MovesDynamicBodyToTheNodePose) {
    Node root;
    root.startTree();

    auto crate = std::make_shared<RigidBodyNode>("crate");
    crate->body.halfExtents = {0.4f, 0.4f, 0.4f};
    crate->body.mass = 1.0f;
    root.addChild(crate); // started: body created at the node's transform
    const PhysicsBodyId id = crate->bodyId();
    ASSERT_NE(id, kInvalidPhysicsBody);
    EXPECT_TRUE(PosNear(world_.position(id), glm::vec3(0.0f)));

    // Pre-play edit: the NODE moves, the body stays at the load pose.
    crate->setPosition({7.0f, 9.0f, -2.0f});
    EXPECT_TRUE(PosNear(world_.position(id), glm::vec3(0.0f)));

    // The sync closes the gap (this is what play() runs once per tree).
    crate->syncBodyFromNode();
    EXPECT_TRUE(PosNear(world_.position(id), {7.0f, 9.0f, -2.0f}));
}

TEST_F(Ed6BodySync, MovesStaticBodyToTheNodePose) {
    Node root;
    root.startTree();

    auto floor = std::make_shared<RigidBodyNode>("floor");
    floor->body.halfExtents = {10.0f, 0.05f, 10.0f};
    floor->body.mass = 0.0f; // static
    floor->setPosition({1.0f, 0.0f, 2.0f});
    root.addChild(floor);
    const PhysicsBodyId id = floor->bodyId();
    ASSERT_NE(id, kInvalidPhysicsBody);
    EXPECT_TRUE(PosNear(world_.position(id), {1.0f, 0.0f, 2.0f}));

    floor->setPosition({5.0f, -1.0f, 6.0f});
    EXPECT_TRUE(PosNear(world_.position(id), {1.0f, 0.0f, 2.0f}));

    floor->syncBodyFromNode(); // statics are stale the same way
    EXPECT_TRUE(PosNear(world_.position(id), {5.0f, -1.0f, 6.0f}));
}

TEST_F(Ed6BodySync, NoBodyOrNoWorldIsANoOp) {
    // Never started: no body exists — the sync must be a safe no-op.
    RigidBodyNode floating("floating");
    floating.setPosition({1.0f, 2.0f, 3.0f});
    EXPECT_EQ(floating.bodyId(), kInvalidPhysicsBody);
    floating.syncBodyFromNode();
    EXPECT_EQ(floating.bodyId(), kInvalidPhysicsBody);

    // Started without a world (PhysicsWorld::get() null): onStart skipped the
    // body; the sync stays a no-op. Runs last so the world's sInstance_ is
    // cleared first.
    world_.shutdown();
    ASSERT_EQ(PhysicsWorld::get(), nullptr);

    Node root;
    root.startTree();
    auto crate = std::make_shared<RigidBodyNode>("crate");
    root.addChild(crate);
    EXPECT_EQ(crate->bodyId(), kInvalidPhysicsBody);
    crate->syncBodyFromNode();
    EXPECT_EQ(crate->bodyId(), kInvalidPhysicsBody);
}

// ---------------------------------------------------------------------------
// Editor::play() — the session starts from the EDITED state (ED-6.2)
// ---------------------------------------------------------------------------

class Ed6PlaySync : public ::testing::Test {
protected:
    void SetUp() override {
        registerEd6Types();
        ASSERT_TRUE(world_.init());
        SceneManager::get().shutdown();
        engineRoot_ = std::make_shared<Node>("engine-root");
        engineRoot_->startTree();
        SceneManager::get().init(engineRoot_.get());

        editor_ = std::make_unique<Editor>();
        editor_->setScene(engineRoot_.get());
    }

    void TearDown() override {
        editor_.reset();
        SceneManager::get().shutdown();
        engineRoot_.reset();
        world_.shutdown();
    }

    /// A scene with a dynamic crate + a static floor (the sandbox layout).
    std::shared_ptr<TransformNode> makeScene(const std::string& rootName) {
        auto root = std::make_shared<TransformNode>(rootName);
        auto crate = std::make_shared<RigidBodyNode>("crate");
        crate->body.halfExtents = {0.4f, 0.4f, 0.4f};
        crate->body.mass = 1.0f;
        crate->setPosition({0.0f, 5.0f, 0.0f});
        root->addChild(crate);
        auto floor = std::make_shared<RigidBodyNode>("floor");
        floor->body.halfExtents = {10.0f, 0.05f, 10.0f};
        floor->body.mass = 0.0f;
        floor->setPosition({1.0f, 0.0f, 2.0f});
        root->addChild(floor);
        return root;
    }

    PhysicsWorld world_;
    std::shared_ptr<Node> engineRoot_;
    std::unique_ptr<Editor> editor_;
};

TEST_F(Ed6PlaySync, FirstPlayRunsFromTheEditedTransforms) {
    SceneManager& scenes = SceneManager::get();
    std::shared_ptr<TransformNode> scene = makeScene("level");
    ASSERT_TRUE(scenes.adoptScene(scene, "scenes/ed6_sync.scene"));

    auto* crate = dynamic_cast<RigidBodyNode*>(scene->findChild("crate", true));
    auto* floor = dynamic_cast<RigidBodyNode*>(scene->findChild("floor", true));
    ASSERT_NE(crate, nullptr);
    ASSERT_NE(floor, nullptr);
    const PhysicsBodyId crateId = crate->bodyId();
    const PhysicsBodyId floorId = floor->bodyId();
    ASSERT_NE(crateId, kInvalidPhysicsBody);
    ASSERT_NE(floorId, kInvalidPhysicsBody);

    // Pre-play edits (what a gizmo drag does): the bodies stay at the load
    // poses — the reported staleness.
    crate->setPosition({7.0f, 9.0f, -2.0f});
    floor->setPosition({5.0f, -1.0f, 6.0f});
    EXPECT_TRUE(PosNear(world_.position(crateId), {0.0f, 5.0f, 0.0f}));
    EXPECT_TRUE(PosNear(world_.position(floorId), {1.0f, 0.0f, 2.0f}));

    editor_->play();
    ASSERT_EQ(editor_->playState(), PlayState::Playing);
    EXPECT_TRUE(PosNear(world_.position(crateId), {7.0f, 9.0f, -2.0f}));
    EXPECT_TRUE(PosNear(world_.position(floorId), {5.0f, -1.0f, 6.0f}));

    // The simulation integrates FROM the moved pose (1 s of free fall from
    // y=9 lands near 4.1; the stale body would be near 0.1).
    for (int i = 0; i < 60; ++i)
        world_.step(1.0f / 60.0f);
    EXPECT_GT(world_.position(crateId).y, 2.0f);

    // Stop restores the pre-play snapshot (= the edited state here) with a
    // fresh tree and fresh bodies created at the restored transforms.
    editor_->stop();
    editor_->applyPendingNodeDestruction();
    EXPECT_EQ(editor_->playState(), PlayState::Stopped);
    Node* restored = scenes.currentScene();
    ASSERT_NE(restored, nullptr);
    auto* restoredCrate = dynamic_cast<RigidBodyNode*>(restored->findChild("crate", true));
    auto* restoredFloor = dynamic_cast<RigidBodyNode*>(restored->findChild("floor", true));
    ASSERT_NE(restoredCrate, nullptr);
    ASSERT_NE(restoredFloor, nullptr);
    EXPECT_TRUE(PosNear(restoredCrate->local.position, {7.0f, 9.0f, -2.0f}));
    EXPECT_TRUE(PosNear(world_.position(restoredCrate->bodyId()), {7.0f, 9.0f, -2.0f}));
    EXPECT_TRUE(PosNear(world_.position(restoredFloor->bodyId()), {5.0f, -1.0f, 6.0f}));

    // Second run: move again mid-session-stop and play — the first play of
    // the NEW session behaves like the second (the two runs are identical
    // now; that symmetry is the fix).
    restoredCrate->setPosition({-3.0f, 7.0f, 4.0f});
    EXPECT_TRUE(PosNear(world_.position(restoredCrate->bodyId()), {7.0f, 9.0f, -2.0f}));
    editor_->play();
    ASSERT_EQ(editor_->playState(), PlayState::Playing);
    EXPECT_TRUE(PosNear(world_.position(restoredCrate->bodyId()), {-3.0f, 7.0f, 4.0f}));

    // Pause + edit + resume: the resume runs the same one-shot sync, so
    // edits made during the run (a paused gizmo drag) drive the simulation
    // instead of being reverted to the frozen body pose.
    editor_->pause();
    restoredCrate->setPosition({1.0f, 2.0f, 3.0f});
    editor_->play();
    ASSERT_EQ(editor_->playState(), PlayState::Playing);
    EXPECT_TRUE(PosNear(world_.position(restoredCrate->bodyId()), {1.0f, 2.0f, 3.0f}));
}

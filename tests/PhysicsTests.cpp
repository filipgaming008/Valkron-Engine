#include <vlk/Node/Node.hpp>
#include <vlk/Physics/PhysicsWorld.hpp>
#include <vlk/Physics/RigidBodyNode.hpp>
#include <vlk/Serialize/Serialize.hpp>

#include <gtest/gtest.h>
#include <glm/gtc/matrix_access.hpp>

using namespace vlk;

namespace {
constexpr float kDt = 1.0f / 60.0f;

glm::vec3 translationOf(const glm::mat4& m) {
    return glm::vec3(m[3]);
}
} // namespace

TEST(PhysicsWorld, InitShutdownLifecycle) {
    PhysicsWorld world;
    EXPECT_FALSE(world.isInitialized());
    EXPECT_TRUE(world.init());
    EXPECT_TRUE(world.isInitialized());
    EXPECT_EQ(PhysicsWorld::get(), &world);
    world.shutdown();
    EXPECT_FALSE(world.isInitialized());
    EXPECT_EQ(PhysicsWorld::get(), nullptr);
}

TEST(PhysicsWorld, GravityIntegratesFreeFall) {
    PhysicsWorld world;
    ASSERT_TRUE(world.init());

    RigidBodyDesc desc;
    desc.shape = RigidBodyDesc::Shape::Sphere;
    desc.radius = 0.5f;
    desc.mass = 1.0f;
    desc.position = {0.0f, 10.0f, 0.0f};

    const PhysicsBodyId id = world.createBody(desc);
    ASSERT_NE(id, kInvalidPhysicsBody);
    EXPECT_EQ(world.position(id), glm::vec3(0.0f, 10.0f, 0.0f));

    for (int i = 0; i < 60; ++i)
        world.step(kDt);

    // Free fall for ~1 s from 10 m: roughly 10 - 4.9 = 5.1 m. Allow Jolt's
    // discrete integration slop.
    const float y = world.position(id).y;
    EXPECT_GT(y, 3.5f);
    EXPECT_LT(y, 6.5f);
}

TEST(PhysicsWorld, StaticFloorStopsTheBody) {
    PhysicsWorld world;
    ASSERT_TRUE(world.init());

    RigidBodyDesc floorDesc;
    floorDesc.shape = RigidBodyDesc::Shape::Box;
    floorDesc.halfExtents = {10.0f, 0.5f, 10.0f};
    floorDesc.mass = 0.0f; // static
    floorDesc.position = {0.0f, 0.0f, 0.0f};
    const PhysicsBodyId floorId = world.createBody(floorDesc);
    ASSERT_NE(floorId, kInvalidPhysicsBody);

    RigidBodyDesc ballDesc;
    ballDesc.shape = RigidBodyDesc::Shape::Sphere;
    ballDesc.radius = 0.5f;
    ballDesc.mass = 1.0f;
    ballDesc.position = {0.0f, 5.0f, 0.0f};
    const PhysicsBodyId ballId = world.createBody(ballDesc);
    ASSERT_NE(ballId, kInvalidPhysicsBody);

    for (int i = 0; i < 300; ++i) // ~5 s: plenty of time to settle
        world.step(kDt);

    // Sphere rests on the box top (y = 0.5 + small penetration slop).
    const float y = world.position(ballId).y;
    EXPECT_GT(y, 0.3f);
    EXPECT_LT(y, 1.2f);
    EXPECT_FLOAT_EQ(world.position(floorId).y, 0.0f); // static never moves
}

TEST(PhysicsWorld, VelocityAndDestroy) {
    PhysicsWorld world;
    ASSERT_TRUE(world.init());

    RigidBodyDesc desc;
    desc.shape = RigidBodyDesc::Shape::Box;
    desc.mass = 1.0f;
    desc.kinematic = false;
    desc.position = {0.0f, 5.0f, 0.0f};
    desc.velocity = {2.0f, 0.0f, 0.0f};
    const PhysicsBodyId id = world.createBody(desc);
    ASSERT_NE(id, kInvalidPhysicsBody);
    EXPECT_TRUE(world.isBodyValid(id));
    EXPECT_EQ(world.linearVelocity(id), glm::vec3(2.0f, 0.0f, 0.0f));

    for (int i = 0; i < 30; ++i) // half a second
        world.step(kDt);

    // No gravity resistance horizontally; expect ~1 m traveled.
    EXPECT_NEAR(world.position(id).x, 1.0f, 0.5f);

    world.setLinearVelocity(id, {0.0f, 0.0f, 0.0f});
    EXPECT_EQ(world.linearVelocity(id), glm::vec3(0.0f));

    world.destroyBody(id);
    EXPECT_FALSE(world.isBodyValid(id));
    world.step(kDt); // must not crash with the body gone
}

TEST(PhysicsWorld, KinematicBodiesMoveThroughApi) {
    PhysicsWorld world;
    ASSERT_TRUE(world.init());

    RigidBodyDesc desc;
    desc.shape = RigidBodyDesc::Shape::Box;
    desc.mass = 1.0f;
    desc.kinematic = true;
    desc.position = {0.0f, 0.0f, 0.0f};
    const PhysicsBodyId id = world.createBody(desc);
    ASSERT_NE(id, kInvalidPhysicsBody);

    world.setKinematicTransform(id, {3.0f, 4.0f, 5.0f}, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    EXPECT_EQ(world.position(id), glm::vec3(3.0f, 4.0f, 5.0f));

    // Kinematic bodies ignore gravity.
    for (int i = 0; i < 60; ++i)
        world.step(kDt);
    EXPECT_EQ(world.position(id), glm::vec3(3.0f, 4.0f, 5.0f));
}

TEST(PhysicsWorld, InvalidHandlesAreSafe) {
    PhysicsWorld world;
    ASSERT_TRUE(world.init());
    EXPECT_EQ(world.position(kInvalidPhysicsBody), glm::vec3(0.0f));
    EXPECT_EQ(world.linearVelocity(kInvalidPhysicsBody), glm::vec3(0.0f));
    world.destroyBody(kInvalidPhysicsBody); // no crash
    world.step(kDt);
}

TEST(PhysicsWorld, RaycastFindsBodies) {
    PhysicsWorld world;
    ASSERT_TRUE(world.init());

    // Static floor + a sphere floating above it.
    RigidBodyDesc floorDesc;
    floorDesc.halfExtents = {10, 0.5f, 10};
    floorDesc.mass = 0.0f;
    floorDesc.position = {0, 0, 0};
    const PhysicsBodyId floorId = world.createBody(floorDesc);

    RigidBodyDesc ballDesc;
    ballDesc.shape = RigidBodyDesc::Shape::Sphere;
    ballDesc.radius = 0.5f;
    ballDesc.position = {0, 5, 0};
    ballDesc.mass = 1.0f;
    const PhysicsBodyId ballId = world.createBody(ballDesc);

    // Ray straight down from above the sphere: hits the sphere first.
    auto hit = world.raycast({0, 10, 0}, {0, -10, 0});
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->bodyId, ballId);
    EXPECT_NEAR(hit->position.y, 5.5f, 0.01f); // sphere top
    EXPECT_NEAR(hit->normal.y, 1.0f, 0.01f);

    // Ray that misses everything.
    EXPECT_FALSE(world.raycast({50, 10, 0}, {50, -10, 0}).has_value());

    // Remove the sphere: the same ray now reaches the floor.
    world.destroyBody(ballId);
    hit = world.raycast({0, 10, 0}, {0, -10, 0});
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->bodyId, floorId);
    EXPECT_NEAR(hit->position.y, 0.5f, 0.01f); // box top
}

TEST(RigidBodyNode, SyncsBodyTransformIntoNode) {
    registerNodeType<RigidBodyNode>();

    PhysicsWorld world;
    ASSERT_TRUE(world.init());

    auto node = std::make_shared<RigidBodyNode>("ball");
    node->body.shape = RigidBodyDesc::Shape::Sphere;
    node->body.radius = 0.5f;
    node->body.mass = 1.0f;
    node->local.position = {0.0f, 10.0f, 0.0f};

    auto root = std::make_shared<Node>("root");
    root->addChild(node);
    root->startTree();

    // Step the world, then tick the node: its transform must follow the body.
    for (int i = 0; i < 60; ++i) {
        world.step(kDt);
        node->physicsUpdate(kDt);
    }
    const float y = node->local.position.y;
    EXPECT_GT(y, 3.5f);
    EXPECT_LT(y, 6.5f);
    EXPECT_EQ(translationOf(node->worldMatrix()), node->local.position);

    root->destroyTree();
    world.shutdown();
}

TEST(RigidBodyNode, SkipsBodyWhenNoWorld) {
    auto node = std::make_shared<RigidBodyNode>("orphan");
    auto root = std::make_shared<Node>("root");
    root->addChild(node);
    root->startTree(); // no PhysicsWorld::get() instance -> must not crash
    EXPECT_EQ(translationOf(node->worldMatrix()), glm::vec3(0.0f));
    node->physicsUpdate(kDt);
    root->destroyTree();
}

TEST(RigidBodyNode, SerializationRoundTrip) {
    registerNodeType<RigidBodyNode>();

    auto node = std::make_shared<RigidBodyNode>("rb");
    node->local.position = {1.0f, 2.0f, 3.0f};
    node->body.shape = RigidBodyDesc::Shape::Sphere;
    node->body.radius = 0.75f;
    node->body.mass = 2.5f;
    node->body.kinematic = true;
    node->body.velocity = {0.0f, 1.0f, 0.0f};

    SerializeNode tree;
    tree.makeObject();
    Serializer s(tree, true);
    node->vlkSerialize(s);

    auto loaded = std::static_pointer_cast<RigidBodyNode>(
        NodeTypeRegistry::get().createNode("RigidBodyNode"));
    ASSERT_NE(loaded, nullptr);
    Serializer load(tree, false);
    loaded->vlkSerialize(load);

    EXPECT_EQ(loaded->name(), "rb");
    EXPECT_EQ(loaded->local.position, glm::vec3(1.0f, 2.0f, 3.0f));
    EXPECT_EQ(loaded->body.shape, RigidBodyDesc::Shape::Sphere);
    EXPECT_FLOAT_EQ(loaded->body.radius, 0.75f);
    EXPECT_FLOAT_EQ(loaded->body.mass, 2.5f);
    EXPECT_TRUE(loaded->body.kinematic);
    EXPECT_EQ(loaded->body.velocity, glm::vec3(0.0f, 1.0f, 0.0f));
}

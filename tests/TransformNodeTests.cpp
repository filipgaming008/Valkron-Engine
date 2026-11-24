#include <vlk/Core/Hash.hpp>
#include <vlk/Node/TransformNode.hpp>
#include <vlk/Serialize/JsonSerializer.hpp>

#include <gtest/gtest.h>
#include <glm/gtc/matrix_access.hpp>

using namespace vlk;

namespace {

class SpatialTestNode : public TransformNode {
public:
    VLK_NODE_TYPE(SpatialTestNode, "SpatialTestNode")
    SpatialTestNode() = default;
    explicit SpatialTestNode(std::string_view name) : TransformNode(name) {}
};

glm::vec3 extractTranslation(const glm::mat4& m) {
    return glm::vec3(m[3]);
}

} // namespace

TEST(TransformNode, DefaultIdentity) {
    SpatialTestNode node;
    const glm::mat4& world = node.worldMatrix();
    EXPECT_FLOAT_EQ(world[0][0], 1.0f);
    EXPECT_FLOAT_EQ(world[1][1], 1.0f);
    EXPECT_FLOAT_EQ(world[2][2], 1.0f);
    EXPECT_FLOAT_EQ(world[3][3], 1.0f);
    EXPECT_EQ(node.worldPosition(), glm::vec3(0.0f));
    EXPECT_EQ(node.worldScale(), glm::vec3(1.0f));
}

TEST(TransformNode, LocalMatrixFromTransform) {
    SpatialTestNode node;
    node.setPosition({1, 2, 3});
    node.setScale({2, 2, 2});
    node.setRotation(glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0)));

    EXPECT_EQ(extractTranslation(node.worldMatrix()), glm::vec3(1, 2, 3));
    // Rotation introduces tiny float error in the matrix basis vectors.
    EXPECT_FLOAT_EQ(node.worldScale().x, 2.0f);
    EXPECT_FLOAT_EQ(node.worldScale().y, 2.0f);
    EXPECT_FLOAT_EQ(node.worldScale().z, 2.0f);
    // Forward (-Z) rotated 90 deg around Y becomes -X... in GLM: (0,1,0) yaw
    // rotates -Z toward -X; verify against right-handed convention.
    const glm::vec3 fwd = node.forward();
    EXPECT_NEAR(fwd.x, -1.0f, 1e-4f);
    EXPECT_NEAR(fwd.z, 0.0f, 1e-4f);
}

TEST(TransformNode, ParentWorldInheritance) {
    auto parent = std::make_shared<SpatialTestNode>();
    parent->setPosition({10, 0, 0});
    auto child = std::make_shared<SpatialTestNode>();
    child->setPosition({1, 0, 0});
    parent->addChild(child);

    EXPECT_EQ(child->worldPosition(), glm::vec3(11, 0, 0));

    parent->setPosition({100, 0, 0}); // invalidation must propagate
    EXPECT_EQ(child->worldPosition(), glm::vec3(101, 0, 0));
}

TEST(TransformNode, PlainGroupNodesPreserveInheritance) {
    auto spatial = std::make_shared<SpatialTestNode>();
    spatial->setPosition({5, 5, 5});
    auto plain = std::make_shared<Node>("plain"); // grouping node, no transform
    auto leaf = std::make_shared<SpatialTestNode>();
    leaf->setPosition({1, 1, 1});
    plain->addChild(leaf);
    spatial->addChild(plain);

    // Plain nodes are pure grouping: the transform chain passes through them,
    // so the leaf inherits spatial's world transform.
    EXPECT_EQ(leaf->worldPosition(), glm::vec3(6, 6, 6));

    // Moving the ancestor must propagate through the group node.
    spatial->setPosition({10, 10, 10});
    EXPECT_EQ(leaf->worldPosition(), glm::vec3(11, 11, 11));
}

TEST(TransformSerialization, VecAndQuatRoundTrip) {
    SpatialTestNode node("spatial");
    node.setPosition({1.5f, -2.0f, 3.25f});
    node.setScale({2, 1, 0.5f});
    node.setRotation(glm::angleAxis(glm::radians(45.0f), glm::vec3(0, 1, 0)));

    SerializeNode tree;
    tree.makeObject();
    Serializer s(tree, true);
    node.vlkSerialize(s);
    const std::string json = JsonSerializer::toJson(tree);
    EXPECT_NE(json.find("\"position\""), std::string::npos);

    SpatialTestNode loaded("loaded");
    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(json, parsed));
    Serializer load(parsed, false);
    loaded.vlkSerialize(load);

    EXPECT_EQ(loaded.name(), "spatial");
    EXPECT_EQ(loaded.local.position, glm::vec3(1.5f, -2.0f, 3.25f));
    EXPECT_EQ(loaded.local.scale, glm::vec3(2, 1, 0.5f));
    // Rotation round-trips through euler; allow small drift.
    const glm::quat delta = loaded.local.rotation * glm::inverse(node.local.rotation);
    EXPECT_NEAR(std::abs(delta.w), 1.0f, 1e-4f);
    // Loading marks the world matrix dirty.
    EXPECT_EQ(extractTranslation(loaded.worldMatrix()), glm::vec3(1.5f, -2.0f, 3.25f));
}

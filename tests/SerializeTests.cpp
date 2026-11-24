#include <vlk/Serialize/JsonSerializer.hpp>
#include <vlk/Serialize/Serialize.hpp>

#include <gtest/gtest.h>

using namespace vlk;

namespace {

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
    VLK_SERIALIZABLE_FIELDS(x, y)
};

enum class Mode : int { Idle = 0, Walk = 1, Sprint = 2 };

struct Player {
    int hp = 100;
    float speed = 4.5f;
    std::string name = "hero";
    bool alive = true;
    Mode mode = Mode::Idle;
    std::vector<int> inventory = {1, 2, 3};
    std::optional<std::string> nickname;
    Vec2 position;
    VLK_SERIALIZABLE_FIELDS(hp, speed, name, alive, mode, inventory, nickname, position)
};

} // namespace

TEST(Serialize, ScalarRoundTrip) {
    Player original;
    original.hp = 42;
    original.speed = 9.75f;
    original.name = "knight";
    original.alive = false;
    original.mode = Mode::Sprint;
    original.position = {1.5f, -2.25f};
    original.nickname = "nick";

    SerializeNode tree = serializeToTree(original);

    Player loaded;
    EXPECT_TRUE(deserializeFromTree(tree, loaded));
    EXPECT_EQ(loaded.hp, 42);
    EXPECT_FLOAT_EQ(loaded.speed, 9.75f);
    EXPECT_EQ(loaded.name, "knight");
    EXPECT_FALSE(loaded.alive);
    EXPECT_EQ(loaded.mode, Mode::Sprint);
    EXPECT_EQ(loaded.position.x, 1.5f);
    EXPECT_EQ(loaded.position.y, -2.25f);
    ASSERT_TRUE(loaded.nickname.has_value());
    EXPECT_EQ(*loaded.nickname, "nick");
}

TEST(Serialize, MissingKeysLeaveDefaults) {
    SerializeNode tree;
    tree.makeObject();
    tree.findOrCreate("hp") = 7; // only hp present

    Player loaded; // defaults: hp=100, speed=4.5 ...
    EXPECT_TRUE(deserializeFromTree(tree, loaded));
    EXPECT_EQ(loaded.hp, 7);
    EXPECT_FLOAT_EQ(loaded.speed, 4.5f);
    EXPECT_EQ(loaded.name, "hero");
}

TEST(Serialize, VectorRoundTrip) {
    Player p;
    p.inventory = {9, 8, 7, 6};

    SerializeNode tree = serializeToTree(p);
    Player loaded;
    EXPECT_TRUE(deserializeFromTree(tree, loaded));
    ASSERT_EQ(loaded.inventory.size(), 4u);
    EXPECT_EQ(loaded.inventory[0], 9);
    EXPECT_EQ(loaded.inventory[3], 6);
}

TEST(Serialize, JsonRoundTrip) {
    Player original;
    original.hp = 3;
    original.name = "json-test";
    original.mode = Mode::Walk;
    original.nickname = std::nullopt;

    SerializeNode tree = serializeToTree(original);
    std::string json = JsonSerializer::toJson(tree, 2);
    EXPECT_NE(json.find("\"json-test\""), std::string::npos);

    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(json, parsed));

    Player loaded;
    EXPECT_TRUE(deserializeFromTree(parsed, loaded));
    EXPECT_EQ(loaded.hp, 3);
    EXPECT_EQ(loaded.name, "json-test");
    EXPECT_EQ(loaded.mode, Mode::Walk);
    EXPECT_FALSE(loaded.nickname.has_value());
}

TEST(Serialize, JsonInvalidFails) {
    SerializeNode tree;
    EXPECT_FALSE(JsonSerializer::fromJson("{not valid json", tree));
    EXPECT_FALSE(JsonSerializer::fromJson("[1, 2,", tree));
}

TEST(Serialize, NodeAccess) {
    SerializeNode node;
    node["a"] = 1;
    node["b"] = std::string("two");
    node["nested"]["deep"] = 3.0;

    ASSERT_TRUE(node.isObject());
    ASSERT_NE(node.find("a"), nullptr);
    EXPECT_EQ(node.find("a")->asInt(), 1);
    EXPECT_EQ(node.find("b")->asString(), "two");
    ASSERT_NE(node.find("nested"), nullptr);
    EXPECT_EQ(node["nested"]["deep"].asFloat(), 3.0);
    EXPECT_EQ(node.find("missing"), nullptr);
    EXPECT_EQ(node.size(), 3u);
}

TEST(Serialize, ArrayNodes) {
    SerializeNode node(SerializeNode::Array{});
    node.push(1);
    node.push(2);
    node.push(std::string("three"));
    EXPECT_EQ(node.size(), 3u);
    EXPECT_EQ(node.asArray()[0].asInt(), 1);
    EXPECT_EQ(node.asArray()[2].asString(), "three");
}

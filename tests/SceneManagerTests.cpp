#include <vlk/Core/FileSystem.hpp>
#include <vlk/Node/Node.hpp>
#include <vlk/Node/NodeTypeRegistry.hpp>
#include <vlk/Scene/SceneManager.hpp>
#include <vlk/Serialize/Serialize.hpp>

#include <gtest/gtest.h>

using namespace vlk;

namespace {

class SceneTestNode : public Node {
public:
    VLK_NODE_TYPE(SceneTestNode, "SceneTestNode")
    SceneTestNode() = default;
    explicit SceneTestNode(std::string_view name) : Node(name) {}

    float speed = 3.5f;
    bool active = true;
    std::vector<std::string> tags = {"default"};

    void vlkSerializeProperties(Serializer& s) override {
        s.field("speed", speed);
        s.field("active", active);
        s.field("tags", tags);
    }
};

std::filesystem::path writeScene(const std::string& name, const std::string& json) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path();
    const std::filesystem::path file = dir / name;
    EXPECT_TRUE(fs::writeFileText(file.string(), json));
    return file;
}

} // namespace

TEST(SceneManager, LoadBuildsTreeFromManifest) {
    registerNodeType<SceneTestNode>();

    const std::filesystem::path file = writeScene("vlk_test_scene.scene", R"JSON(
{
    "scene": {
        "type": "SceneTestNode",
        "name": "level",
        "speed": 8.0,
        "children": [
            {
                "type": "SceneTestNode",
                "name": "cube",
                "speed": 1.0,
                "active": false,
                "tags": ["pickups"]
            }
        ]
    }
}
)JSON");

    auto engineRoot = std::make_shared<Node>("engine-root");
    SceneManager& scenes = SceneManager::get();
    scenes.init(engineRoot.get());
    engineRoot->startTree();

    ASSERT_TRUE(scenes.loadScene(file));
    ASSERT_NE(scenes.currentScene(), nullptr);
    EXPECT_EQ(scenes.currentScene()->name(), "level");
    EXPECT_TRUE(scenes.currentScene()->isStarted()); // started on attach

    auto* level = static_cast<SceneTestNode*>(scenes.currentScene());
    EXPECT_FLOAT_EQ(level->speed, 8.0f);
    EXPECT_EQ(level->children().size(), 1u);

    auto* cube = static_cast<SceneTestNode*>(level->children()[0].get());
    EXPECT_EQ(cube->name(), "cube");
    EXPECT_FLOAT_EQ(cube->speed, 1.0f);
    EXPECT_FALSE(cube->active);
    ASSERT_EQ(cube->tags.size(), 1u);
    EXPECT_EQ(cube->tags[0], "pickups");
    EXPECT_TRUE(cube->isStarted());

    // Loading again replaces the scene.
    ASSERT_TRUE(scenes.loadScene(file));
    EXPECT_EQ(scenes.currentScene()->children().size(), 1u);
    EXPECT_EQ(engineRoot->children().size(), 1u);

    scenes.shutdown();
    EXPECT_EQ(scenes.currentScene(), nullptr);
}

TEST(SceneManager, DeferredChangeAppliesOnce) {
    registerNodeType<SceneTestNode>();

    const std::filesystem::path file = writeScene("vlk_test_scene2.scene", R"JSON(
{ "type": "SceneTestNode", "name": "menu" }
)JSON");

    auto engineRoot = std::make_shared<Node>("engine-root");
    SceneManager& scenes = SceneManager::get();
    scenes.init(engineRoot.get());
    engineRoot->startTree();

    EXPECT_FALSE(scenes.hasPendingChange());
    scenes.changeScene(file);
    EXPECT_TRUE(scenes.hasPendingChange());
    EXPECT_EQ(scenes.currentScene(), nullptr); // nothing loaded yet

    scenes.applyPendingSceneChange();
    ASSERT_NE(scenes.currentScene(), nullptr);
    EXPECT_EQ(scenes.currentScene()->name(), "menu");
    EXPECT_FALSE(scenes.hasPendingChange());

    // Second apply is a no-op.
    scenes.applyPendingSceneChange();
    EXPECT_EQ(scenes.currentScene()->name(), "menu");

    scenes.shutdown();
}

TEST(SceneManager, InstantiateIsDetachedPrefab) {
    registerNodeType<SceneTestNode>();

    const std::filesystem::path file = writeScene("vlk_test_prefab.scene", R"JSON(
{ "type": "SceneTestNode", "name": "enemy", "speed": 5.0 }
)JSON");

    auto engineRoot = std::make_shared<Node>("engine-root");
    SceneManager& scenes = SceneManager::get();
    scenes.init(engineRoot.get());
    engineRoot->startTree();

    std::shared_ptr<Node> prefab = scenes.instantiate(file);
    ASSERT_NE(prefab, nullptr);
    EXPECT_TRUE(prefab->isRoot());       // not attached
    EXPECT_FALSE(prefab->isStarted());   // not started
    EXPECT_EQ(engineRoot->children().size(), 0u);

    auto* enemy = static_cast<SceneTestNode*>(prefab.get());
    EXPECT_FLOAT_EQ(enemy->speed, 5.0f);

    // Attaching starts it.
    engineRoot->addChild(prefab);
    EXPECT_TRUE(prefab->isStarted());

    // Multiple instances are independent.
    std::shared_ptr<Node> second = scenes.instantiate(file);
    EXPECT_NE(second, prefab);
    engineRoot->addChild(second);
    EXPECT_EQ(engineRoot->children().size(), 2u);

    prefab->destroyTree();
    second->destroyTree();
    scenes.shutdown();
}

TEST(SceneManager, ErrorPathsAreCleanFailures) {
    registerNodeType<SceneTestNode>();

    auto engineRoot = std::make_shared<Node>("engine-root");
    SceneManager& scenes = SceneManager::get();
    scenes.init(engineRoot.get());
    engineRoot->startTree();

    EXPECT_FALSE(scenes.loadScene("/definitely/missing/scene.file"));

    const std::filesystem::path bad = writeScene("vlk_bad_scene.scene", "{not json");
    EXPECT_FALSE(scenes.loadScene(bad));

    const std::filesystem::path noType = writeScene("vlk_notype_scene.scene", R"JSON(
{ "name": "no type field" }
)JSON");
    EXPECT_FALSE(scenes.loadScene(noType));

    const std::filesystem::path unknownType = writeScene("vlk_unknown_scene.scene", R"JSON(
{ "type": "DoesNotExist", "name": "x" }
)JSON");
    EXPECT_FALSE(scenes.loadScene(unknownType));

    EXPECT_EQ(scenes.currentScene(), nullptr);
    scenes.shutdown();
}

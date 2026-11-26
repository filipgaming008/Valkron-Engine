// ED-8 named camera views (headless): the render-pipeline manifest's "view"
// pass field — parse defaults ("game" when the key is absent), explicit
// "editor" mapping, and the save-side serialization of the field. The
// renderer-side view runtime (camera UBO slices, per-view descriptor sets,
// the second scene pass) is Vulkan work — exercised in the sandbox through
// the VLK_EDITOR_PLAY_DEBUG camlog:N step; nothing testable here needs a GPU.

#include "vlk/Render/RenderPipeline.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

using namespace vlk;

namespace {

class Ed8Views : public ::testing::Test {
protected:
    void SetUp() override {
        root_ = std::filesystem::temp_directory_path() / "vlk_ed8_views";
        std::filesystem::remove_all(root_);
        std::filesystem::create_directories(root_);
    }
    void TearDown() override { std::filesystem::remove_all(root_); }

    std::optional<RenderPipeline> load(const std::string& json) {
        const auto path = root_ / "pipeline.json";
        std::ofstream file(path, std::ios::binary);
        file << json;
        file.close();
        return RenderPipeline::loadManifest(path);
    }

    std::filesystem::path root_;
};

} // namespace

// The ED-8 sample manifest shape: two scene passes with distinct views into
// distinct targets, composited from the editor view. The "view" key must
// survive the load on both passes.
TEST_F(Ed8Views, ManifestParsesBothViews) {
    const auto pipeline = load(R"({
        "pipeline": {
            "passes": [
                {"name": "game", "kind": "scene", "view": "game", "target": "game_color",
                 "clear": [0.0, 0.0, 0.0, 1.0],
                 "vertexShader": "shaders/triangle.vert",
                 "fragmentShader": "shaders/triangle.frag"},
                {"name": "editor", "kind": "scene", "view": "editor", "target": "scene_color",
                 "clear": [0.0, 0.0, 0.0, 1.0],
                 "vertexShader": "shaders/triangle.vert",
                 "fragmentShader": "shaders/triangle.frag"},
                {"name": "post", "kind": "post", "target": "swapchain",
                 "vertexShader": "shaders/post.vert",
                 "fragmentShader": "shaders/post.frag",
                 "inputs": ["scene_color"]}
            ]
        }
    })");
    ASSERT_TRUE(pipeline.has_value());
    ASSERT_EQ(pipeline->passes().size(), 3u);
    EXPECT_EQ(pipeline->passes()[0].view, "game");
    EXPECT_EQ(pipeline->passes()[0].target, "game_color");
    EXPECT_EQ(pipeline->passes()[1].view, "editor");
    EXPECT_EQ(pipeline->passes()[1].target, "scene_color");
    // Post passes ignore the field but serialize the default ("game") — the
    // renderer's view routing only consults scene passes.
    EXPECT_EQ(pipeline->passes()[2].kind, "post");
}

// A pre-ED-8 manifest (no "view" keys at all) keeps loading — every pass
// defaults to the game view, so the single-scene-pass behavior is unchanged.
TEST_F(Ed8Views, MissingViewKeyDefaultsToGame) {
    const auto pipeline = load(R"({
        "pipeline": {
            "passes": [
                {"name": "scene", "kind": "scene", "target": "scene_color",
                 "vertexShader": "shaders/triangle.vert",
                 "fragmentShader": "shaders/triangle.frag"},
                {"name": "post", "kind": "post", "target": "swapchain",
                 "vertexShader": "shaders/post.vert",
                 "fragmentShader": "shaders/post.frag",
                 "inputs": ["scene_color"]}
            ]
        }
    })");
    ASSERT_TRUE(pipeline.has_value());
    ASSERT_EQ(pipeline->passes().size(), 2u);
    EXPECT_EQ(pipeline->passes()[0].view, "game");
}

// Save-side: the builder-carried "view" field round-trips through
// vlkSerialize (the manifest writer path).
TEST_F(Ed8Views, ViewFieldRoundTripsThroughSerializer) {
    RenderPassDesc editorPass;
    editorPass.name = "editor";
    editorPass.kind = "scene";
    editorPass.target = "scene_color";
    editorPass.view = "editor";

    SerializeNode tree;
    tree.makeObject();
    {
        Serializer saver(tree, true);
        editorPass.vlkSerialize(saver);
    }

    RenderPassDesc loaded;
    Serializer loader(tree, false);
    loaded.vlkSerialize(loader);
    EXPECT_EQ(loaded.view, "editor");
    EXPECT_EQ(loaded.target, "scene_color");
}

// Builder default: a pass built in code without touching the field targets
// the game view (the default-pipeline shape stays valid).
TEST_F(Ed8Views, BuilderDefaultViewIsGame) {
    RenderPassDesc pass;
    EXPECT_EQ(pass.view, "game");
    const auto pipeline = RenderPipelineBuilder().addPass(pass).build();
    ASSERT_EQ(pipeline.passes().size(), 1u);
    EXPECT_EQ(pipeline.passes()[0].view, "game");
}

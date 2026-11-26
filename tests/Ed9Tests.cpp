// ED-9 editor icon placeholders (headless): the IconCache's manifest
// load/fallback logic — JSON parsing (wrapper tolerance, malformed entries
// skipped, previous manifest kept on failure), the missing-file / headless
// fallback decisions, the reload (re-read manifest, hot-swap semantics at
// the logic level), and the extension -> icon mapping. No Vulkan/ImGui —
// the texture wrapping (Renderer::getTextureView +
// ImGui_ImplVulkan_AddTexture, epoch-invalidated re-wrap, deferred frees)
// is exercised in the sandbox through the VLK_EDITOR_BROWSER_DEBUG
// 'iconinfo'/'icons:reload' hook steps.

#include "vlk/Editor/IconCache.hpp"

#include "vlk/Core/FileSystem.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

using namespace vlk;

namespace {

class Ed9Icons : public ::testing::Test {
protected:
    void SetUp() override {
        previousBase_ = fs::Paths::base();
        root_ = std::filesystem::temp_directory_path() / "vlk_ed9_icons";
        std::filesystem::remove_all(root_);
        std::filesystem::create_directories(root_ / "assets/editor/icons");
        fs::Paths::setBase(root_);
        // A "PNG" (existence is all the headless logic checks — the decode
        // itself is renderer work). Asset-relative: <base>/assets/editor/...
        writeFile("assets/editor/icons/play.png", "png-bytes");
    }

    void TearDown() override {
        fs::Paths::setBase(previousBase_);
        std::filesystem::remove_all(root_);
    }

    void writeFile(const std::string& rel, const std::string& content) {
        const auto path = root_ / rel;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream file(path, std::ios::binary);
        file << content;
    }

    bool writeManifest(const std::string& json) {
        writeFile("editor/icons.json", json);
        return cache_.loadManifest(root_ / "editor/icons.json");
    }

    std::filesystem::path base() const { return root_; } // readability in asserts

    std::filesystem::path previousBase_;
    std::filesystem::path root_;
    IconCache cache_;
};

// ---------------------------------------------------------------------------
// Manifest parsing
// ---------------------------------------------------------------------------

// The shipped shape: a top-level "icons" object of name -> {path, size}.
TEST_F(Ed9Icons, ManifestParsesWrappedEntries) {
    ASSERT_TRUE(writeManifest(R"({
        "icons": {
            "play":  { "path": "editor/icons/play.png", "size": 16 },
            "folder": { "path": "editor/icons/folder.png", "size": 24 }
        }
    })"));
    EXPECT_EQ(cache_.manifestSize(), 2u);

    const IconInfo* play = cache_.find("play");
    ASSERT_NE(play, nullptr);
    EXPECT_EQ(play->assetPath, "editor/icons/play.png");
    EXPECT_EQ(play->displaySize, 16);
    EXPECT_EQ(cache_.resolvedPath("play"), base() / "assets/editor/icons/play.png");

    const IconInfo* folder = cache_.find("folder");
    ASSERT_NE(folder, nullptr);
    EXPECT_EQ(folder->displaySize, 24); // per-entry display size honored

    EXPECT_TRUE(cache_.fileAvailable("play"));
    EXPECT_FALSE(cache_.fileAvailable("folder")); // not written in the fixture
    EXPECT_TRUE(cache_.find("absent") == nullptr);
    EXPECT_EQ(cache_.manifestNames(), (std::vector<std::string>{"folder", "play"}));
}

// A bare object of name -> entry (no "icons" wrapper) is tolerated, the same
// wrapper tolerance the project loader applies.
TEST_F(Ed9Icons, ManifestParsesBareObject) {
    ASSERT_TRUE(writeManifest(R"({
        "stop": { "path": "editor/icons/stop.png", "size": 16 }
    })"));
    EXPECT_EQ(cache_.manifestSize(), 1u);
    EXPECT_NE(cache_.find("stop"), nullptr);
}

// Unreadable / unparsable manifests fail and keep the PREVIOUS manifest
// active (a half-read manifest must not strand slots mid-frame).
TEST_F(Ed9Icons, ManifestFailureKeepsPrevious) {
    ASSERT_TRUE(writeManifest(R"({ "icons": { "play": { "path": "editor/icons/play.png", "size": 16 } } })"));

    EXPECT_FALSE(cache_.loadManifest(base() / "editor/missing.json"));
    EXPECT_FALSE(writeManifest("{ this is not json"));
    EXPECT_EQ(cache_.manifestSize(), 1u);
    EXPECT_NE(cache_.find("play"), nullptr);

    // An empty object defines no usable icons either.
    EXPECT_FALSE(writeManifest("{}"));
    EXPECT_EQ(cache_.manifestSize(), 1u);
}

// Malformed entries are skipped individually; defaults apply for absent
// sizes.
TEST_F(Ed9Icons, ManifestSkipsBadEntries) {
    ASSERT_TRUE(writeManifest(R"({
        "icons": {
            "nopath":  { "size": 16 },
            "notobj":  "editor/icons/x.png",
            "defaulted": { "path": "editor/icons/defaulted.png" },
            "weirdsize": { "path": "editor/icons/weird.png", "size": 0 },
            "ok":      { "path": "editor/icons/play.png", "size": 32 }
        }
    })"));
    EXPECT_EQ(cache_.manifestSize(), 3u); // nopath + notobj dropped
    EXPECT_EQ(cache_.find("defaulted")->displaySize, 16); // default
    EXPECT_EQ(cache_.find("weirdsize")->displaySize, 16); // size < 1 rejected
    EXPECT_EQ(cache_.find("ok")->displaySize, 32);
}

// ---------------------------------------------------------------------------
// Fallback decisions (headless: ensure() with a null renderer)
// ---------------------------------------------------------------------------

TEST_F(Ed9Icons, FallbackDecisionsHeadless) {
    ASSERT_TRUE(writeManifest(R"({
        "icons": {
            "play":    { "path": "editor/icons/play.png", "size": 16 },
            "missing": { "path": "editor/icons/nothere.png", "size": 16 }
        }
    })"));

    // Unknown name.
    const IconCache::Resolved unknown = cache_.ensure("absent", nullptr);
    EXPECT_EQ(unknown.state, IconCache::State::Missing);
    EXPECT_EQ(unknown.descriptorSet, nullptr);

    // Known name, missing PNG file.
    const IconCache::Resolved gone = cache_.ensure("missing", nullptr);
    EXPECT_EQ(gone.state, IconCache::State::Fallback);
    EXPECT_EQ(gone.descriptorSet, nullptr);
    EXPECT_EQ(gone.displaySize, 16);

    // Known name, file present, but no renderer: headless can't wrap —
    // text fallback (and no set).
    const IconCache::Resolved headless = cache_.ensure("play", nullptr);
    EXPECT_EQ(headless.state, IconCache::State::Fallback);
    EXPECT_EQ(headless.descriptorSet, nullptr);

    // Fallback decisions are stable per frame (no state churn).
    EXPECT_EQ(cache_.ensure("missing", nullptr).state, IconCache::State::Fallback);
    EXPECT_EQ(cache_.ensure("play", nullptr).state, IconCache::State::Fallback);
}

// ---------------------------------------------------------------------------
// Reload (the hot-swap action's logic side)
// ---------------------------------------------------------------------------

// Reload re-reads the manifest: icons that left it become Missing, icons
// that entered it resolve (to the headless fallback here), and the entry
// count follows the file. (The texture-side half — re-decoded pixels after
// a file overwrite — is the sandbox's icons:reload/iconinfo log proof.)
TEST_F(Ed9Icons, ReloadReReadsManifest) {
    ASSERT_TRUE(writeManifest(R"({
        "icons": {
            "play": { "path": "editor/icons/play.png", "size": 16 }
        }
    })"));
    ASSERT_EQ(cache_.ensure("play", nullptr).state, IconCache::State::Fallback);

    writeFile("editor/icons.json", R"({
        "icons": {
            "stop": { "path": "editor/icons/stop.png", "size": 24 }
        }
    })");
    // "Reload Icons" passes an empty path: re-read the LAST manifest.
    ASSERT_EQ(cache_.reload({}, nullptr), 1u);
    EXPECT_EQ(cache_.manifestSize(), 1u);
    EXPECT_EQ(cache_.find("play"), nullptr); // left the manifest
    EXPECT_EQ(cache_.ensure("play", nullptr).state, IconCache::State::Missing);
    EXPECT_EQ(cache_.find("stop")->displaySize, 24);
    EXPECT_EQ(cache_.ensure("stop", nullptr).state, IconCache::State::Fallback);
}

// A failed reload (unparsable file) keeps the old manifest + entries.
TEST_F(Ed9Icons, FailedReloadKeepsManifest) {
    ASSERT_TRUE(writeManifest(R"({
        "icons": { "play": { "path": "editor/icons/play.png", "size": 16 } }
    })"));
    writeFile("editor/icons.json", "not json at all");
    EXPECT_EQ(cache_.reload({}, nullptr), 0u);
    EXPECT_EQ(cache_.manifestSize(), 1u);
    EXPECT_NE(cache_.find("play"), nullptr);
}

// ---------------------------------------------------------------------------
// Naming policies
// ---------------------------------------------------------------------------

TEST_F(Ed9Icons, FallbackGlyphs) {
    EXPECT_EQ(IconCache::fallbackGlyph("folder"), "[D]");
    EXPECT_EQ(IconCache::fallbackGlyph("folder_open"), "[D]");
    EXPECT_EQ(IconCache::fallbackGlyph("file_lua"), "[F]");
    EXPECT_EQ(IconCache::fallbackGlyph("file"), "[F]");
    EXPECT_EQ(IconCache::fallbackGlyph("play"), "[?]");
    EXPECT_EQ(IconCache::fallbackGlyph("anything"), "[?]");
}

TEST_F(Ed9Icons, FileIconMapping) {
    EXPECT_EQ(IconCache::fileIconFor(".scene"), "file_scene");
    EXPECT_EQ(IconCache::fileIconFor(".lua"), "file_lua");
    EXPECT_EQ(IconCache::fileIconFor(".png"), "file_texture");
    EXPECT_EQ(IconCache::fileIconFor(".jpg"), "file_texture");
    EXPECT_EQ(IconCache::fileIconFor(".gltf"), "file_mesh");
    EXPECT_EQ(IconCache::fileIconFor(".glb"), "file_mesh");
    EXPECT_EQ(IconCache::fileIconFor(".obj"), "file_mesh");
    EXPECT_EQ(IconCache::fileIconFor(".wav"), "file_audio");
    EXPECT_EQ(IconCache::fileIconFor(".ttf"), "file_font");
    EXPECT_EQ(IconCache::fileIconFor(".vproj"), "file_project");
    // case-insensitive, leading dot optional, unknown/empty -> generic file
    EXPECT_EQ(IconCache::fileIconFor("LUA"), "file_lua");
    EXPECT_EQ(IconCache::fileIconFor("lua"), "file_lua");
    EXPECT_EQ(IconCache::fileIconFor(".unknown"), "file");
    EXPECT_EQ(IconCache::fileIconFor(""), "file");
}

} // namespace

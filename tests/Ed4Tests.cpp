// ED-4 asset browser + script tabs (headless): the browser listing model
// over a temp directory (nested folders, filter, 2 Hz auto-refresh tick),
// the double-click action mapping, and the script-tab file I/O helpers
// (save/load round trip). No Vulkan/ImGui — the panels/tabs themselves are
// exercised in the sandbox through the VLK_EDITOR_BROWSER_DEBUG hook; the
// model + helpers here are the headless surface (same split as Ed1..Ed3).

#include "vlk/Editor/AssetBrowser.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

using namespace vlk;

namespace {

class Ed4Browser : public ::testing::Test {
protected:
    void SetUp() override {
        root_ = std::filesystem::temp_directory_path() / "vlk_ed4_browser";
        std::filesystem::remove_all(root_);
        std::filesystem::create_directories(root_ / "alpha/nested");
        std::filesystem::create_directories(root_ / "beta");
        writeFile("beta/main.scene", "{}\n");
        writeFile("alpha/patrol.lua", "-- demo\nprint(1)\n");
        writeFile("alpha/nested/deep.lua", "return 1\n");
        writeFile("alpha/notes.txt", "hello");
        writeFile("alpha/pic.png", "fakepng");
        writeFile("beta/unit_box.gltf", "{}\n");
    }

    void TearDown() override { std::filesystem::remove_all(root_); }

    void writeFile(const std::string& rel, const std::string& content) {
        const auto path = root_ / rel;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream file(path, std::ios::binary);
        file << content;
    }

    const BrowserRow* findRow(const AssetBrowser& browser, const std::string& rel) const {
        for (const BrowserRow& row : browser.rows())
            if (row.relPath == rel)
                return &row;
        return nullptr;
    }

    std::filesystem::path root_;
};

} // namespace

// ---------------------------------------------------------------------------
// Listing: depth-first order, metadata, nested folders
// ---------------------------------------------------------------------------

TEST_F(Ed4Browser, RecursiveListingDepthFirst) {
    AssetBrowser browser;
    browser.setRoot(root_);

    // Folders before their children, both name-sorted per directory.
    // alpha/, alpha/nested/, alpha/nested/deep.lua, alpha/notes.txt,
    // alpha/patrol.lua, alpha/pic.png, beta/, beta/main.scene, beta/unit_box.gltf.
    ASSERT_EQ(browser.rows().size(), 9u);

    struct Expected {
        const char* rel;
        int depth;
        bool dir;
    };
    const Expected expected[9] = {
        {"alpha", 0, true},
        {"alpha/nested", 1, true},
        {"alpha/nested/deep.lua", 2, false},
        {"alpha/notes.txt", 1, false},
        {"alpha/patrol.lua", 1, false},
        {"alpha/pic.png", 1, false},
        {"beta", 0, true},
        {"beta/main.scene", 1, false},
        {"beta/unit_box.gltf", 1, false},
    };
    for (size_t i = 0; i < 9; ++i) {
        const BrowserRow& row = browser.rows()[i];
        EXPECT_EQ(row.relPath, expected[i].rel) << "row " << i;
        EXPECT_EQ(row.depth, expected[i].depth) << "row " << i;
        EXPECT_EQ(row.isDirectory, expected[i].dir) << "row " << i;
        EXPECT_EQ(row.path, root_ / expected[i].rel) << "row " << i;
        EXPECT_EQ(row.name, std::filesystem::path(expected[i].rel).filename().string())
            << "row " << i;
    }

    // File sizes come from the disk (folders report 0).
    const BrowserRow* lua = findRow(browser, "alpha/patrol.lua");
    ASSERT_NE(lua, nullptr);
    EXPECT_EQ(lua->sizeBytes, std::string("-- demo\nprint(1)\n").size());
    const BrowserRow* folder = findRow(browser, "alpha");
    ASSERT_NE(folder, nullptr);
    EXPECT_EQ(folder->sizeBytes, 0u);
}

TEST_F(Ed4Browser, FilterKeepsMatchesAndAncestors) {
    AssetBrowser browser;
    browser.setRoot(root_);

    // "deep" matches only the nested file; its ancestor folders stay
    // visible so the tree remains navigable.
    browser.setFilter("deep");
    ASSERT_EQ(browser.rows().size(), 3u);
    EXPECT_EQ(browser.rows()[0].relPath, "alpha");
    EXPECT_EQ(browser.rows()[1].relPath, "alpha/nested");
    EXPECT_EQ(browser.rows()[2].relPath, "alpha/nested/deep.lua");

    // Case-insensitive substring over the root-relative path.
    browser.setFilter("SCENE");
    ASSERT_EQ(browser.rows().size(), 2u);
    EXPECT_EQ(browser.rows()[0].relPath, "beta");
    EXPECT_EQ(browser.rows()[1].relPath, "beta/main.scene");

    // No matches -> empty listing (clearing restores everything).
    browser.setFilter("does-not-exist");
    EXPECT_TRUE(browser.rows().empty());
    browser.setFilter("");
    EXPECT_EQ(browser.rows().size(), 9u);
}

TEST_F(Ed4Browser, AutoRefreshTickRescansAt2Hz) {
    AssetBrowser browser;
    browser.setRoot(root_);
    ASSERT_EQ(browser.rows().size(), 9u);

    // Within the 0.5 s budget the listing is NOT rescanned.
    writeFile("beta/late.scene", "{}\n");
    browser.tick(0.4);
    EXPECT_EQ(browser.rows().size(), 9u);

    // The poll crosses the budget on the next tick: rescan -> new row.
    browser.tick(0.2);
    EXPECT_EQ(browser.rows().size(), 10u);
    EXPECT_NE(findRow(browser, "beta/late.scene"), nullptr);

    // The explicit refresh (button) always rescans immediately.
    writeFile("beta/refreshed.scene", "{}\n");
    browser.tick(0.1); // still inside the fresh budget
    EXPECT_EQ(browser.rows().size(), 10u);
    browser.refresh();
    EXPECT_EQ(browser.rows().size(), 11u);
}

// ---------------------------------------------------------------------------
// Double-click action mapping
// ---------------------------------------------------------------------------

TEST_F(Ed4Browser, ActionMapping) {
    const std::filesystem::path base = root_;
    EXPECT_EQ(AssetBrowser::actionFor(base / "main.scene"),
              AssetBrowser::FileAction::OpenScene);
    EXPECT_EQ(AssetBrowser::actionFor(base / "script.lua"),
              AssetBrowser::FileAction::EditScript);
    EXPECT_EQ(AssetBrowser::actionFor(base / "pic.png"),
              AssetBrowser::FileAction::PreviewTexture);
    EXPECT_EQ(AssetBrowser::actionFor(base / "pic.jpg"),
              AssetBrowser::FileAction::PreviewTexture);
    EXPECT_EQ(AssetBrowser::actionFor(base / "pic.jpeg"),
              AssetBrowser::FileAction::PreviewTexture);
    EXPECT_EQ(AssetBrowser::actionFor(base / "unit_box.gltf"),
              AssetBrowser::FileAction::MeshInfo);
    EXPECT_EQ(AssetBrowser::actionFor(base / "unit_box.obj"),
              AssetBrowser::FileAction::MeshInfo);
    EXPECT_EQ(AssetBrowser::actionFor(base / "model.stl"),
              AssetBrowser::FileAction::MeshInfo);
    EXPECT_EQ(AssetBrowser::actionFor(base / "cloud.ply"),
              AssetBrowser::FileAction::MeshInfo);

    // Anything else does nothing.
    EXPECT_EQ(AssetBrowser::actionFor(base / "notes.txt"), AssetBrowser::FileAction::None);
    EXPECT_EQ(AssetBrowser::actionFor(base / "actions.json"),
              AssetBrowser::FileAction::None);
    EXPECT_EQ(AssetBrowser::actionFor(base / "noextension"),
              AssetBrowser::FileAction::None);
    EXPECT_EQ(AssetBrowser::actionFor(base / "archive.tar.gz"),
              AssetBrowser::FileAction::None);

    // Extension case does not matter.
    EXPECT_EQ(AssetBrowser::actionFor(base / "MAIN.SCENE"),
              AssetBrowser::FileAction::OpenScene);
    EXPECT_EQ(AssetBrowser::actionFor(base / "Script.LUA"),
              AssetBrowser::FileAction::EditScript);
}

// ---------------------------------------------------------------------------
// Script tab file I/O (the editor's save path)
// ---------------------------------------------------------------------------

TEST(Ed4ScriptIO, SaveLoadRoundTrip) {
    const auto path = std::filesystem::temp_directory_path() / "vlk_ed4_script_roundtrip.lua";
    std::filesystem::remove(path);

    // Missing file: read fails.
    std::string content;
    EXPECT_FALSE(AssetBrowser::readScriptFile(path, content));

    // Write (creating parents as needed) -> read back identical.
    const std::string script = "-- edited in the sandbox run\n"
                               "function on_update(self, dt)\n"
                               "    print('round trip')\n"
                               "end\n";
    ASSERT_TRUE(AssetBrowser::writeScriptFile(path, script));
    content.clear();
    ASSERT_TRUE(AssetBrowser::readScriptFile(path, content));
    EXPECT_EQ(content, script);

    // Overwrite -> second read reflects the new content (save twice works).
    const std::string updated = "-- rewritten\n";
    ASSERT_TRUE(AssetBrowser::writeScriptFile(path, updated));
    content.clear();
    ASSERT_TRUE(AssetBrowser::readScriptFile(path, content));
    EXPECT_EQ(content, updated);

    std::filesystem::remove(path);
}

TEST(Ed4ScriptIO, NestedWriteCreatesParents) {
    const auto dir = std::filesystem::temp_directory_path() / "vlk_ed4_nested";
    std::filesystem::remove_all(dir);
    const auto path = dir / "a/b/c.lua";

    ASSERT_TRUE(AssetBrowser::writeScriptFile(path, "x = 1\n"));
    std::string content;
    EXPECT_TRUE(AssetBrowser::readScriptFile(path, content));
    EXPECT_EQ(content, "x = 1\n");
    EXPECT_TRUE(std::filesystem::remove_all(dir) > 0);
}

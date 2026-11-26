// ED-5 project save/load (headless): ProjectData <-> .vproj round trips
// through the engine Serializer (Project::save/load, wrapper tolerance,
// recents bookkeeping), plus the editor-level session restore sequencing
// against a temp directory with two scene files — opening a project closes
// the current tabs, restores the stored scene tabs in order and activates
// the stored active scene; saving captures the live session shape. The
// Editor object runs without init() (headless: render() is a no-op, prompts
// are skipped and dirty tabs close directly — same split as Ed1..Ed4; the
// prompt UI itself is exercised in the sandbox through the
// VLK_EDITOR_PROJECT_DEBUG hook).

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Editor/Editor.hpp"
#include "vlk/Editor/Project.hpp"
#include "vlk/Node/Node.hpp"
#include "vlk/Node/NodeTypeRegistry.hpp"
#include "vlk/Node/TransformNode.hpp"
#include "vlk/Scene/SceneManager.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using namespace vlk;

namespace {

/// Registers the node types the test scenes reference (idempotent — the
/// registry is process-wide).
void registerEd5Types() {
    static bool done = false;
    if (done)
        return;
    done = true;
    registerNodeType<TransformNode>();
}

/// A temp asset root with two scene files + a project subdirectory; Paths is
/// re-pointed at it for the test (restored in TearDown) and the scene
/// manager is bound to a fresh engine root (the singleton is process-wide —
/// see SceneManagerTests / Ed3Tests).
class Ed5Project : public ::testing::Test {
protected:
    void SetUp() override {
        registerEd5Types();
        previousBase_ = fs::Paths::base();
        root_ = std::filesystem::temp_directory_path() / "vlk_ed5_project";
        std::filesystem::remove_all(root_);
        std::filesystem::create_directories(root_ / "assets/scenes");
        std::filesystem::create_directories(root_ / "assets/proj");
        writeSceneFile("a.scene", "level-a");
        writeSceneFile("b.scene", "level-b");

        fs::Paths::setBase(root_);

        SceneManager::get().shutdown();
        engineRoot_ = std::make_shared<Node>("engine-root");
        engineRoot_->startTree();
        SceneManager::get().init(engineRoot_.get());
    }

    void TearDown() override {
        SceneManager::get().shutdown();
        engineRoot_.reset();
        fs::Paths::setBase(previousBase_);
        std::filesystem::remove_all(root_);
    }

    void writeSceneFile(const std::string& name, const std::string& rootName) {
        const std::string content = std::format(
            R"JSON({{ "scene": {{ "type": "TransformNode", "name": "{}" }} }})JSON",
            rootName);
        ASSERT_TRUE(fs::writeFileText((root_ / "assets/scenes" / name).string(), content));
    }

    std::filesystem::path sceneAbs(const std::string& name) const {
        return root_ / "assets/scenes" / name;
    }

    std::filesystem::path previousBase_;
    std::filesystem::path root_;
    std::shared_ptr<Node> engineRoot_;
};

} // namespace

// ---------------------------------------------------------------------------
// ProjectData <-> .vproj round trip
// ---------------------------------------------------------------------------

TEST(Ed5ProjectFile, RoundTrip) {
    ProjectData data;
    data.name = "Demo Project";
    data.openScenes = {"scenes/a.scene", "scenes/b.scene"};
    data.activeScene = 1;
    data.recentProjects = {"proj/demo.vproj"};

    const auto file = std::filesystem::temp_directory_path() / "vlk_ed5_roundtrip.vproj";
    std::filesystem::remove(file);
    ASSERT_TRUE(Project::save(file, data));

    // The document holds the ProjectData fields at its root (JSON written
    // through the engine serializer — the only persistence path).
    const std::string text = fs::readFileTextOrThrow(file.string());
    EXPECT_NE(text.find("\"name\""), std::string::npos);
    EXPECT_NE(text.find("\"openScenes\""), std::string::npos);
    EXPECT_NE(text.find("\"activeScene\""), std::string::npos);
    EXPECT_NE(text.find("\"recentProjects\""), std::string::npos);

    ProjectData loaded; // defaults
    ASSERT_TRUE(Project::load(file, loaded));
    EXPECT_EQ(loaded.name, "Demo Project");
    ASSERT_EQ(loaded.openScenes.size(), 2u);
    EXPECT_EQ(loaded.openScenes[0], "scenes/a.scene");
    EXPECT_EQ(loaded.openScenes[1], "scenes/b.scene");
    EXPECT_EQ(loaded.activeScene, 1);
    ASSERT_EQ(loaded.recentProjects.size(), 1u);
    EXPECT_EQ(loaded.recentProjects[0], "proj/demo.vproj");

    // Overwrite -> reload reflects the new content (save twice works).
    data.activeScene = 0;
    data.openScenes.clear();
    ASSERT_TRUE(Project::save(file, data));
    ProjectData reloaded;
    ASSERT_TRUE(Project::load(file, reloaded));
    EXPECT_TRUE(reloaded.openScenes.empty());
    EXPECT_EQ(reloaded.activeScene, 0);
    EXPECT_EQ(reloaded.name, "Demo Project");

    std::filesystem::remove(file);
}

TEST(Ed5ProjectFile, WrapperDocumentAccepted) {
    // The scene format wraps its root in {"scene": ...}; a project written
    // as {"project": {...}} loads the same (tolerance mirrors the loader).
    const auto file = std::filesystem::temp_directory_path() / "vlk_ed5_wrapped.vproj";
    ASSERT_TRUE(fs::writeFileText(file.string(), R"JSON({
    "project": { "name": "Wrapped", "openScenes": ["scenes/x.scene"], "activeScene": 0 }
})JSON"));
    ProjectData loaded;
    ASSERT_TRUE(Project::load(file, loaded));
    EXPECT_EQ(loaded.name, "Wrapped");
    ASSERT_EQ(loaded.openScenes.size(), 1u);
    EXPECT_EQ(loaded.openScenes[0], "scenes/x.scene");
    std::filesystem::remove(file);
}

TEST(Ed5ProjectFile, MissingKeysKeepDefaults) {
    const auto file = std::filesystem::temp_directory_path() / "vlk_ed5_partial.vproj";
    ASSERT_TRUE(fs::writeFileText(file.string(), "{ \"name\": \"Only A Name\" }"));
    ProjectData loaded; // defaults
    ASSERT_TRUE(Project::load(file, loaded));
    EXPECT_EQ(loaded.name, "Only A Name");
    EXPECT_TRUE(loaded.openScenes.empty());
    EXPECT_EQ(loaded.activeScene, 0);
    std::filesystem::remove(file);
}

TEST(Ed5ProjectFile, FailurePathsAreClean) {
    ProjectData loaded;
    // Missing file.
    EXPECT_FALSE(Project::load(std::filesystem::temp_directory_path() /
                                   "vlk_ed5_does_not_exist.vproj",
                               loaded));
    // Garbage JSON.
    const auto bad = std::filesystem::temp_directory_path() / "vlk_ed5_bad.vproj";
    ASSERT_TRUE(fs::writeFileText(bad.string(), "{ not json"));
    EXPECT_FALSE(Project::load(bad, loaded));
    std::filesystem::remove(bad);
}

TEST(Ed5ProjectFile, TouchRecentDedupesFrontAndCaps) {
    ProjectData data;
    const auto a = std::filesystem::temp_directory_path() / "a.vproj";
    const auto b = std::filesystem::temp_directory_path() / "b.vproj";
    Project::touchRecent(data, a);
    Project::touchRecent(data, b);
    Project::touchRecent(data, a); // dedupe: moves back to the front
    ASSERT_EQ(data.recentProjects.size(), 2u);
    EXPECT_EQ(data.recentProjects[0], Project::pathKey(a));
    EXPECT_EQ(data.recentProjects[1], Project::pathKey(b));

    // Cap (10): the oldest entries fall off, the newest stays first.
    for (int i = 0; i < 15; ++i) {
        const auto generated = std::filesystem::temp_directory_path() /
                               (std::string("gen") + std::to_string(i) + ".vproj");
        Project::touchRecent(data, generated);
    }
    ASSERT_EQ(data.recentProjects.size(), 10u);
    const auto newest = std::filesystem::temp_directory_path() / "gen14.vproj";
    EXPECT_EQ(data.recentProjects[0], Project::pathKey(newest));
}

// ---------------------------------------------------------------------------
// Session restore: open project closes tabs, restores scenes, activates
// ---------------------------------------------------------------------------

TEST_F(Ed5Project, OpenProjectRestoresTabsAndActiveScene) {
    // A project file: two scenes, the SECOND active.
    ProjectData data;
    data.name = "Restored Project";
    data.openScenes = {"scenes/a.scene", "scenes/b.scene"};
    data.activeScene = 1;
    const auto file = root_ / "assets/proj/restore.vproj";
    ASSERT_TRUE(Project::save(file, data));

    // An unrelated tab is open first (the sandbox boots with one): the
    // project open closes it.
    SceneManager& scenes = SceneManager::get();
    const int stale = scenes.openScene(sceneAbs("a.scene"));
    ASSERT_GE(stale, 0);

    Editor editor;
    editor.requestOpenProject(file);
    editor.applyPendingNodeDestruction(); // the frame boundary (app loop role)

    ASSERT_EQ(scenes.tabCount(), 2);
    ASSERT_EQ(scenes.activeIndex(), 1);
    ASSERT_NE(scenes.tab(0), nullptr);
    EXPECT_EQ(scenes.tab(0)->path, fs::Paths::assetPath("scenes/a.scene"));
    ASSERT_NE(scenes.tab(1), nullptr);
    EXPECT_EQ(scenes.tab(1)->path, fs::Paths::assetPath("scenes/b.scene"));

    // The stored active scene is attached + started; tab 0's tree was built
    // but never activated (alive-detached — it suspends when switched away
    // from). ONLY the active tab is attached to the engine root.
    ASSERT_NE(scenes.currentScene(), nullptr);
    EXPECT_EQ(scenes.currentScene()->name(), "level-b");
    EXPECT_TRUE(scenes.currentScene()->isStarted());
    EXPECT_EQ(engineRoot_->children().size(), 1u);
    ASSERT_NE(scenes.tab(0)->root, nullptr);
    EXPECT_TRUE(scenes.tab(0)->root->isRoot());  // built, not attached
    EXPECT_FALSE(scenes.tab(0)->root->isStarted());

    EXPECT_EQ(editor.projectPath(), file);
    EXPECT_EQ(editor.projectData().name, "Restored Project");
    EXPECT_FALSE(editor.isProjectDirty());
    // The project file landed in the recents (persisted with the session).
    ASSERT_GE(editor.projectData().recentProjects.size(), 1u);
    EXPECT_EQ(editor.projectData().recentProjects.front(), "proj/restore.vproj");
}

TEST_F(Ed5Project, MissingScenesAreSkippedAndIndexClamped) {
    ProjectData data;
    data.openScenes = {"scenes/a.scene", "scenes/gone.scene", "scenes/b.scene"};
    data.activeScene = 9; // far out of range after the skip
    const auto file = root_ / "assets/proj/missing.vproj";
    ASSERT_TRUE(Project::save(file, data));

    Editor editor;
    editor.requestOpenProject(file);
    editor.applyPendingNodeDestruction();

    SceneManager& scenes = SceneManager::get();
    ASSERT_EQ(scenes.tabCount(), 2); // a.scene + b.scene
    ASSERT_EQ(scenes.activeIndex(), 1); // clamped to the last tab that opened
    ASSERT_NE(scenes.currentScene(), nullptr);
    EXPECT_EQ(scenes.currentScene()->name(), "level-b");
}

TEST_F(Ed5Project, SaveProjectCapturesSessionShape) {
    Editor editor;
    SceneManager& scenes = SceneManager::get();
    const int tabA = scenes.openScene(sceneAbs("a.scene"));
    const int tabB = scenes.openScene(sceneAbs("b.scene"));
    ASSERT_GE(tabA, 0);
    ASSERT_GE(tabB, 0);
    editor.activateTab(tabB);
    editor.applyPendingNodeDestruction();
    ASSERT_EQ(scenes.activeIndex(), tabB);

    // Never saved: Save Project alone is a no-op (no file to write to).
    editor.saveProject();
    EXPECT_TRUE(editor.projectPath().empty());

    editor.saveProjectAs("proj/session.vproj");
    const auto file = root_ / "assets/proj/session.vproj";
    ASSERT_TRUE(fs::fileExists(file.string()));
    EXPECT_EQ(editor.projectPath(), file);
    EXPECT_FALSE(editor.isProjectDirty());

    ProjectData saved;
    ASSERT_TRUE(Project::load(file, saved));
    // Asset-relative, tab order, active index, recents.
    ASSERT_EQ(saved.openScenes.size(), 2u);
    EXPECT_EQ(saved.openScenes[0], "scenes/a.scene");
    EXPECT_EQ(saved.openScenes[1], "scenes/b.scene");
    EXPECT_EQ(saved.activeScene, 1);
    ASSERT_GE(saved.recentProjects.size(), 1u);
    EXPECT_EQ(saved.recentProjects.front(), "proj/session.vproj");
    // A default-name project adopts the file stem (title-bar identity).
    EXPECT_EQ(saved.name, "session");
    EXPECT_EQ(editor.projectData().name, "session");

    // Re-opening a scene that is already a tab only focuses it — the shape
    // (and the dirty flag) does not change.
    ASSERT_GE(scenes.openScene(sceneAbs("b.scene")), 0);
    EXPECT_FALSE(editor.isProjectDirty());

    // Closing a tab changes the shape -> dirty again; saveProject() persists
    // the new shape to the SAME file (no new recents entry).
    scenes.closeScene(tabB);
    EXPECT_TRUE(editor.isProjectDirty());
    editor.saveProject();
    EXPECT_FALSE(editor.isProjectDirty());
    ProjectData updated;
    ASSERT_TRUE(Project::load(file, updated));
    ASSERT_EQ(updated.openScenes.size(), 1u);
    EXPECT_EQ(updated.openScenes[0], "scenes/a.scene");
    EXPECT_EQ(updated.activeScene, 0);
}

TEST_F(Ed5Project, NewProjectClosesTabsAndResets) {
    SceneManager& scenes = SceneManager::get();
    ASSERT_GE(scenes.openScene(sceneAbs("a.scene")), 0);

    Editor editor;
    editor.requestNewProject();
    editor.applyPendingNodeDestruction();

    EXPECT_EQ(scenes.tabCount(), 0);
    EXPECT_TRUE(editor.projectPath().empty());
    EXPECT_EQ(editor.projectData().name, "Untitled Project"); // default restored
    EXPECT_FALSE(editor.isProjectDirty());
}

TEST_F(Ed5Project, DirtyTabsDiscardedHeadlessWithoutPrompt) {
    // Headless (no ImGui) there is no prompt: a dirty tab closes directly
    // when a project opens over it (the prompt UI is exercised in the
    // sandbox through the VLK_EDITOR_PROJECT_DEBUG hook).
    SceneManager& scenes = SceneManager::get();
    const int tab = scenes.openScene(sceneAbs("a.scene"));
    ASSERT_GE(tab, 0);
    scenes.activateScene(tab);
    scenes.markDirty(tab);

    ProjectData data;
    data.openScenes = {"scenes/b.scene"};
    data.activeScene = 0;
    const auto file = root_ / "assets/proj/over.vproj";
    ASSERT_TRUE(Project::save(file, data));

    Editor editor;
    editor.requestOpenProject(file);
    editor.applyPendingNodeDestruction();

    ASSERT_EQ(scenes.tabCount(), 1);
    EXPECT_EQ(scenes.tab(0)->path, fs::Paths::assetPath("scenes/b.scene"));
    ASSERT_NE(scenes.currentScene(), nullptr);
    EXPECT_EQ(scenes.currentScene()->name(), "level-b");
}

TEST_F(Ed5Project, SaveThenFreshEditorRestoresSession) {
    // Run 1: build a two-tab session, save the project (a real quit would
    // end the process here — the file is the handoff to the next run).
    Editor editor;
    SceneManager& scenes = SceneManager::get();
    ASSERT_GE(scenes.openScene(sceneAbs("a.scene")), 0);
    ASSERT_GE(scenes.openScene(sceneAbs("b.scene")), 0);
    editor.activateTab(1);
    editor.applyPendingNodeDestruction();
    editor.saveProjectAs("proj/loop.vproj");
    EXPECT_FALSE(editor.isProjectDirty());

    // Run 2: a fresh editor + scene manager (the relaunch), restore.
    SceneManager::get().shutdown();
    engineRoot_ = std::make_shared<Node>("engine-root-2");
    engineRoot_->startTree();
    SceneManager::get().init(engineRoot_.get());

    Editor relaunched;
    relaunched.requestOpenProject(root_ / "assets/proj/loop.vproj");
    relaunched.applyPendingNodeDestruction();

    ASSERT_EQ(scenes.tabCount(), 2);
    ASSERT_EQ(scenes.activeIndex(), 1);
    ASSERT_NE(scenes.currentScene(), nullptr);
    EXPECT_EQ(scenes.currentScene()->name(), "level-b");
    EXPECT_EQ(relaunched.projectData().name, "loop");
    EXPECT_FALSE(relaunched.isProjectDirty());
}

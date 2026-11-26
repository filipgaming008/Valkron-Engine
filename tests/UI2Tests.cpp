// UI-2 theming: WidgetStyle zero-inherit conventions, Theme load/save
// round-trips (including minimal delta entries), the resolution order
// styleOverride > theme > member defaults (resolved directly AND through
// painted batch colors via the fake UIBatch sink), theme hints on scene
// widgets (first-loaded-wins), the ui_demo.scene theme wiring, and the
// VLK_UI_THEME_WATCH debug hook — all headless (UIRenderer's theme lives
// outside the GPU Impl; tests never init a renderer).
//
// NOTE: tests/CMakeLists.txt is outside this milestone's ownership — the
// integrator must add `UI2Tests.cpp` to the ValkronTests source list.

#include <vlk/Node/Node.hpp>
#include <vlk/Node/NodeTypeRegistry.hpp>
#include <vlk/Scene/SceneManager.hpp>
#include <vlk/Serialize/JsonSerializer.hpp>
#include <vlk/Serialize/Serialize.hpp>
#include <vlk/UI/Containers.hpp>
#include <vlk/UI/Text.hpp>
#include <vlk/UI/UIRenderer.hpp>
#include <vlk/UI/Widget.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace vlk;

namespace {

namespace stdfs = std::filesystem;

// -- Helpers ------------------------------------------------------------------

/// Portable env-var mutation: setenv/unsetenv are POSIX-only; MSVC uses
/// _putenv_s (read back through getenv, same as the engine does).
static void setEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}
static void unsetEnv(const char* name) {
#ifdef _WIN32
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

/// Force the watched file's mtime strictly later. Back-to-back writes within
/// microseconds can land on the same timestamp (CI VMs have coarse clocks),
/// which the watch hook correctly reports as "unchanged".
static void bumpMTime(const std::filesystem::path& file, const std::chrono::seconds offset) {
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(file, ec);
    if (!ec)
        std::filesystem::last_write_time(file, t + offset, ec);
}


/// Recording UIBatch: keeps quad AND glyph vertices so tests can assert the
/// exact painted colors, headless.
struct FakeBatch final : UIBatch {
    std::vector<UIVertex> quads;
    std::vector<UIVertex> glyphs;
    std::vector<std::pair<Font*, size_t>> runs;
    Font* fontOverride = nullptr;

    void addQuad(std::array<UIVertex, 6> quad) override {
        quads.insert(quads.end(), quad.begin(), quad.end());
    }
    void addGlyphRun(Font& font, std::span<const UIVertex> vertices) override {
        runs.emplace_back(&font, vertices.size());
        glyphs.insert(glyphs.end(), vertices.begin(), vertices.end());
    }
    Font* font() const override { return fontOverride; }

    /// Top-left vertex color of quad `index` (6 vertices per quad).
    glm::vec4 quadColor(size_t index) const { return quads[index * 6].color; }
};

/// Walks up from the working directory to find a repo-relative path.
std::optional<stdfs::path> findUpward(const stdfs::path& relative) {
    stdfs::path dir = stdfs::current_path();
    for (int depth = 0; depth < 6; ++depth) {
        const auto candidate = dir / relative;
        if (stdfs::exists(candidate))
            return candidate;
        if (!dir.has_parent_path())
            break;
        dir = dir.parent_path();
    }
    return std::nullopt;
}

std::optional<stdfs::path> findDejaVuFont() {
    return findUpward(stdfs::path("engine") / "assets" / "fonts" / "DejaVuSans.ttf");
}

std::optional<stdfs::path> findUiDemoScene() {
    return findUpward(stdfs::path("app") / "assets" / "scenes" / "ui_demo.scene");
}

/// Writes a minimal but valid theme file with the given theme name.
void writeThemeFile(const stdfs::path& path, const std::string& name) {
    std::ofstream out(path);
    ASSERT_TRUE(out.good());
    out << "{\n";
    out << "  \"name\": \"" << name << "\",\n";
    out << "  \"theme\": {\n";
    out << "    \"Panel\": { \"background\": [0.5, 0.5, 0.5, 1.0] }\n";
    out << "  }\n";
    out << "}\n";
}

} // namespace

// -----------------------------------------------------------------------------

class UI2 : public ::testing::Test {
protected:
    void SetUp() override {
        // The theme is UIRenderer singleton state: every test starts from the
        // stock look (empty theme = widget member defaults).
        UIRenderer::get().setTheme(Theme{});
        root = std::make_shared<Node>("ui2-root");
        root->startTree();
    }
    void TearDown() override {
        root->destroyTree();
        UIRenderer::get().setTheme(Theme{});
        if (baseSaved)
            fs::Paths::setBase(*baseSaved);
    }

    /// Points fs::Paths at a temp asset base for the test (restored in
    /// TearDown).
    void useTempBase(const stdfs::path& base) {
        if (!baseSaved)
            baseSaved = fs::Paths::base();
        fs::Paths::setBase(base);
    }

    std::shared_ptr<Node> root;
    std::optional<stdfs::path> baseSaved;
};

// -- WidgetStyle conventions ------------------------------------------------------

/// blend/zeroed/anySet/stateBackground: zeroed fields inherit, set fields win;
/// pressed > hovered > focused > background.
TEST_F(UI2, WidgetStyleZeroInheritAndStateColors) {
    WidgetStyle style;
    style.background = {1.0f, 1.0f, 1.0f, 1.0f};
    style.backgroundHover = {0.0f, 1.0f, 0.0f, 1.0f};
    style.backgroundPressed = {0.0f, 0.0f, 1.0f, 1.0f};
    // backgroundFocused left zeroed: focus paints the plain background.

    EXPECT_EQ(style.stateBackground(false, false, false), glm::vec4(1, 1, 1, 1));
    EXPECT_EQ(style.stateBackground(true, false, false), glm::vec4(0, 1, 0, 1));
    EXPECT_EQ(style.stateBackground(false, true, false), glm::vec4(0, 0, 1, 1));
    EXPECT_EQ(style.stateBackground(false, false, true), glm::vec4(1, 1, 1, 1));
    // Precedence: pressed beats hovered.
    EXPECT_EQ(style.stateBackground(true, true, false), glm::vec4(0, 0, 1, 1));

    // All state colors zeroed: every state paints the plain background.
    const WidgetStyle plain;
    EXPECT_EQ(plain.stateBackground(true, true, true), plain.background);

    // anySet/zeroed.
    EXPECT_TRUE(WidgetStyle::anySet(style));
    EXPECT_FALSE(WidgetStyle::anySet(WidgetStyle::zeroed()));

    // blend: a zeroed override keeps the base entirely; a partial override
    // replaces only the fields it sets.
    EXPECT_EQ(WidgetStyle::blend(style, WidgetStyle::zeroed()), style);
    WidgetStyle partial = WidgetStyle::zeroed();
    partial.accent = {1.0f, 0.0f, 1.0f, 1.0f};
    partial.fontSize = 10.0f;
    const WidgetStyle merged = WidgetStyle::blend(style, partial);
    EXPECT_EQ(merged.accent, glm::vec4(1, 0, 1, 1));
    EXPECT_FLOAT_EQ(merged.fontSize, 10.0f);
    EXPECT_EQ(merged.background, style.background);
    EXPECT_EQ(merged.backgroundHover, style.backgroundHover);
}

// -- Theme map ---------------------------------------------------------------------

TEST_F(UI2, ThemeStyleGetOrDefaultAndFind) {
    Theme theme;
    EXPECT_EQ(theme.find("Button"), nullptr); // no entry yet (resolution skips)

    WidgetStyle& button = theme.style("Button"); // get-or-default inserts
    EXPECT_EQ(button, WidgetStyle{});
    EXPECT_NE(theme.find("Button"), nullptr);
    EXPECT_EQ(&theme.style("Button"), &button); // stable
    EXPECT_EQ(theme.widgetStyles.size(), 1u);
}

// -- Theme files ---------------------------------------------------------------------

TEST_F(UI2, ThemeFileRoundTrip) {
    Theme theme;
    theme.name = "round-trip";
    WidgetStyle& button = theme.style("Button");
    button.background = {1.0f, 0.0f, 0.0f, 1.0f};
    button.backgroundHover = {1.0f, 1.0f, 0.0f, 1.0f};
    button.backgroundPressed = {0.0f, 0.0f, 1.0f, 1.0f};
    button.text = {0.0f, 0.0f, 0.0f, 1.0f};
    button.fontSize = 30.0f;
    button.cornerRadius = 4.0f;
    button.borderWidth = 2.0f;

    const stdfs::path dir = "/tmp/opencode/UI2";
    stdfs::create_directories(dir);
    const stdfs::path file = dir / "round-trip.json";
    theme.save(file);

    const Theme loaded = Theme::loadOrDefault(file);
    EXPECT_EQ(loaded.name, "round-trip");
    const WidgetStyle* loadedButton = loaded.find("Button");
    ASSERT_NE(loadedButton, nullptr);
    EXPECT_EQ(*loadedButton, button);

    // A missing/unreadable file falls back to the shipped defaults.
    const Theme fallback = Theme::loadOrDefault(dir / "does-not-exist.json");
    EXPECT_EQ(fallback.name, "default");
    EXPECT_TRUE(fallback.widgetStyles.empty());
}

/// Theme entries may list only the fields they change: entries load onto a
/// zeroed style, missing fields stay inherited (deltas over member defaults).
TEST_F(UI2, ThemeMinimalEntriesLoadAsDeltas) {
    const stdfs::path dir = "/tmp/opencode/UI2";
    stdfs::create_directories(dir);
    const stdfs::path file = dir / "minimal.json";
    {
        std::ofstream out(file);
        ASSERT_TRUE(out.good());
        out << "{\n";
        out << "  \"name\": \"minimal\",\n";
        out << "  \"theme\": {\n";
        out << "    \"Button\": { \"background\": [1.0, 0.0, 0.0, 1.0] }\n";
        out << "  }\n";
        out << "}\n";
    }

    const Theme loaded = Theme::loadOrDefault(file);
    EXPECT_EQ(loaded.name, "minimal");
    const WidgetStyle* button = loaded.find("Button");
    ASSERT_NE(button, nullptr);
    EXPECT_EQ(button->background, glm::vec4(1, 0, 0, 1));
    // Fields the entry omits stay zeroed = inherited at resolution time.
    EXPECT_FALSE(WidgetStyle::isSet(button->backgroundHover));
    EXPECT_FALSE(WidgetStyle::isSet(button->accent));
    EXPECT_FLOAT_EQ(button->fontSize, 0.0f);
}

// -- Resolution order -----------------------------------------------------------------

/// resolvedStyle: styleOverride (non-zeroed fields win) > the theme entry for
/// vlkTypeName() > the widget's member defaults. A type absent from the theme
/// resolves entirely from members; entries are keyed by type (no leaking).
TEST_F(UI2, ResolutionOrderOverrideBeatsThemeBeatsMember) {
    auto button = std::make_shared<Button>("b");

    // 1. Empty theme + no override -> the member defaults (stock look).
    Theme empty;
    const WidgetStyle stock = button->resolvedStyle(empty);
    EXPECT_EQ(stock.background, button->normalColor);
    EXPECT_EQ(stock.backgroundHover, button->hoverColor);
    EXPECT_EQ(stock.backgroundPressed, button->pressedColor);
    EXPECT_FLOAT_EQ(stock.fontSize, 24.0f); // shipped WidgetStyle default

    // 2. Theme entry wins over members, per field.
    Theme themed;
    themed.style("Button").background = {1.0f, 0.0f, 0.0f, 1.0f};
    themed.style("Button").fontSize = 40.0f;
    WidgetStyle resolved = button->resolvedStyle(themed);
    EXPECT_EQ(resolved.background, glm::vec4(1, 0, 0, 1));
    EXPECT_FLOAT_EQ(resolved.fontSize, 40.0f);
    // Fields the theme leaves zeroed keep the member values.
    EXPECT_EQ(resolved.backgroundHover, button->hoverColor);
    EXPECT_EQ(resolved.accent, glm::vec4(0.31f, 0.60f, 0.93f, 1.0f));

    // 3. A partial override wins over the theme, field by field.
    button->styleOverride.emplace(WidgetStyle::zeroed());
    button->styleOverride->background = {0.0f, 1.0f, 0.0f, 1.0f};
    resolved = button->resolvedStyle(themed);
    EXPECT_EQ(resolved.background, glm::vec4(0, 1, 0, 1));
    EXPECT_FLOAT_EQ(resolved.fontSize, 40.0f); // still themed

    // 4. Missing type + keyed by type: the Button entry does not touch Panel.
    Panel panel("p");
    const WidgetStyle panelStyle = panel.resolvedStyle(themed);
    EXPECT_EQ(panelStyle.background, panel.color);
    EXPECT_NE(panelStyle.background, glm::vec4(1, 0, 0, 1));
}

// -- Painted colors through the fake sink -----------------------------------------------

/// Painted batch colors: stock member defaults with an empty theme, themed
/// colors after setTheme, and a per-node override winning in the paint.
TEST_F(UI2, PaintedWidgetsPickUpThemeColors) {
    auto panel = std::make_shared<Panel>("panel");
    panel->offsets = {0, 0, 100, 50};
    auto button = std::make_shared<Button>("b");
    button->offsets = {110, 0, 210, 50};
    auto checkbox = std::make_shared<CheckBox>("c");
    checkbox->offsets = {220, 0, 260, 40};
    checkbox->checked = true;
    auto slider = std::make_shared<Slider>("s");
    slider->offsets = {270, 0, 470, 20};
    slider->value = 0.5f;
    auto progress = std::make_shared<ProgressBar>("p");
    progress->offsets = {480, 0, 680, 20};
    progress->setValue(0.4f);
    root->addChild(panel);
    root->addChild(button);
    root->addChild(checkbox);
    root->addChild(slider);
    root->addChild(progress);

    // Quad order: panel | button border+fill | checkbox box+mark |
    // slider track+fill+thumb | progress track+fill = 10 quads.
    // Phase 1 — empty theme: the stock pre-theming look.
    FakeBatch stock;
    WidgetNode::paintWidgets(*root, {1280, 720}, stock);
    ASSERT_EQ(stock.quads.size(), 10u * 6u);
    EXPECT_EQ(stock.quadColor(0), glm::vec4(0.25f, 0.27f, 0.33f, 1.0f)); // panel member color
    EXPECT_EQ(stock.quadColor(2), button->normalColor);                  // button fill
    EXPECT_EQ(stock.quadColor(3), checkbox->checkedColor);               // checked accent
    EXPECT_EQ(stock.quadColor(4), glm::vec4(0.94f, 0.96f, 0.98f, 1.0f)); // mark fallback
    EXPECT_EQ(stock.quadColor(5), slider->trackColor);
    EXPECT_EQ(stock.quadColor(6), slider->fillColor);
    EXPECT_EQ(stock.quadColor(7), glm::vec4(0.92f, 0.94f, 0.97f, 1.0f)); // thumb fallback
    EXPECT_EQ(stock.quadColor(8), progress->color);                      // track = member
    EXPECT_EQ(stock.quadColor(9), progress->fillColor);

    // Phase 2 — themed: every painted color comes from the theme.
    Theme theme;
    theme.name = "test";
    theme.style("Panel").background = {0.9f, 0.9f, 0.9f, 1.0f};
    theme.style("Button").background = {1.0f, 0.0f, 0.0f, 1.0f};
    theme.style("CheckBox").accent = {1.0f, 0.0f, 1.0f, 1.0f};
    theme.style("CheckBox").text = {0.0f, 0.0f, 0.0f, 1.0f};
    theme.style("Slider").background = {0.2f, 0.2f, 0.2f, 1.0f};
    theme.style("Slider").accent = {1.0f, 1.0f, 0.0f, 1.0f};
    theme.style("Slider").text = {0.1f, 0.2f, 0.3f, 1.0f};
    theme.style("ProgressBar").background = {0.3f, 0.3f, 0.3f, 1.0f};
    theme.style("ProgressBar").accent = {0.0f, 1.0f, 1.0f, 1.0f};
    UIRenderer::get().setTheme(theme);

    FakeBatch themed;
    WidgetNode::paintWidgets(*root, {1280, 720}, themed);
    ASSERT_EQ(themed.quads.size(), 10u * 6u);
    EXPECT_EQ(themed.quadColor(0), glm::vec4(0.9f, 0.9f, 0.9f, 1.0f));
    EXPECT_EQ(themed.quadColor(2), glm::vec4(1, 0, 0, 1));
    EXPECT_EQ(themed.quadColor(3), glm::vec4(1, 0, 1, 1));
    EXPECT_EQ(themed.quadColor(4), glm::vec4(0, 0, 0, 1));
    EXPECT_EQ(themed.quadColor(5), glm::vec4(0.2f, 0.2f, 0.2f, 1.0f));
    EXPECT_EQ(themed.quadColor(6), glm::vec4(1, 1, 0, 1));
    EXPECT_EQ(themed.quadColor(7), glm::vec4(0.1f, 0.2f, 0.3f, 1.0f));
    EXPECT_EQ(themed.quadColor(8), glm::vec4(0.3f, 0.3f, 0.3f, 1.0f));
    EXPECT_EQ(themed.quadColor(9), glm::vec4(0, 1, 1, 1));

    // Phase 3 — per-node override beats the theme in the painted batch.
    button->styleOverride.emplace(WidgetStyle::zeroed());
    button->styleOverride->background = {0.0f, 1.0f, 0.0f, 1.0f};
    FakeBatch overridden;
    WidgetNode::paintWidgets(*root, {1280, 720}, overridden);
    ASSERT_EQ(overridden.quads.size(), 10u * 6u);
    EXPECT_EQ(overridden.quadColor(2), glm::vec4(0, 1, 0, 1));
}

/// Themed hover/pressed/focused colors reach the painted batch through the
/// widget's interaction state.
TEST_F(UI2, ThemedStateColorsDrivePaintedStates) {
    auto button = std::make_shared<Button>("b");
    button->offsets = {0, 0, 100, 40};
    root->addChild(button);

    Theme theme;
    theme.style("Button").background = {1.0f, 0.0f, 0.0f, 1.0f};
    theme.style("Button").backgroundHover = {0.0f, 1.0f, 0.0f, 1.0f};
    theme.style("Button").backgroundPressed = {0.0f, 0.0f, 1.0f, 1.0f};
    theme.style("Button").backgroundFocused = {1.0f, 1.0f, 0.0f, 1.0f};
    UIRenderer::get().setTheme(theme);

    const auto paintedFill = [&] {
        FakeBatch batch;
        WidgetNode::paintWidgets(*root, {1280, 720}, batch);
        EXPECT_EQ(batch.quads.size(), 2u * 6u);
        return batch.quadColor(1); // quad 0 = border, quad 1 = fill
    };

    EXPECT_EQ(paintedFill(), glm::vec4(1, 0, 0, 1)); // idle
    button->hovered = true;
    EXPECT_EQ(paintedFill(), glm::vec4(0, 1, 0, 1));
    button->hovered = false;
    button->pressed = true;
    EXPECT_EQ(paintedFill(), glm::vec4(0, 0, 1, 1));
    button->pressed = false;
    button->focused = true;
    EXPECT_EQ(paintedFill(), glm::vec4(1, 1, 0, 1));
}

/// The theme drives Label text color + fontSize — paint AND preferredSize
/// (Hug containers measure the themed size).
TEST_F(UI2, ThemeDrivesLabelTextAndSize) {
    const auto fontPath = findDejaVuFont();
    if (!fontPath)
        GTEST_SKIP() << "engine/assets/fonts/DejaVuSans.ttf not found";

    std::ifstream in(*fontPath, std::ios::binary);
    ASSERT_TRUE(in.good());
    std::vector<char> bytes{std::istreambuf_iterator<char>(in),
                            std::istreambuf_iterator<char>()};
    std::vector<uint8_t> fontData(reinterpret_cast<const uint8_t*>(bytes.data()),
                                  reinterpret_cast<const uint8_t*>(bytes.data()) +
                                      bytes.size());
    auto font = Font::loadFromMemory(fontData.data(), fontData.size(), 32.0f);
    ASSERT_NE(font, nullptr);
    ASSERT_TRUE(font->valid());

    auto label = std::make_shared<Label>("label");
    label->text = "Themed";
    label->font = font;
    label->fontSize = 32.0f; // member default layer
    root->addChild(label);

    Theme theme;
    theme.style("Label").fontSize = 40.0f;
    theme.style("Label").text = {1.0f, 0.0f, 0.0f, 1.0f};
    UIRenderer::get().setTheme(theme);

    // preferredSize honors the themed fontSize.
    const glm::vec2 sized = label->preferredSize();
    EXPECT_FLOAT_EQ(sized.y, 40.0f);
    EXPECT_FLOAT_EQ(sized.x, font->textWidth("Themed", 40.0f / font->pixelHeight()));

    // Painted glyphs carry the themed color.
    FakeBatch batch;
    batch.fontOverride = font.get();
    label->onPaint(batch);
    ASSERT_FALSE(batch.glyphs.empty());
    EXPECT_EQ(batch.glyphs[0].color, glm::vec4(1, 0, 0, 1));

    // A per-node override wins again.
    label->styleOverride.emplace(WidgetStyle::zeroed());
    label->styleOverride->text = {0.0f, 0.0f, 1.0f, 1.0f};
    label->styleOverride->fontSize = 20.0f;
    EXPECT_FLOAT_EQ(label->preferredSize().y, 20.0f);
    FakeBatch overridden;
    overridden.fontOverride = font.get();
    label->onPaint(overridden);
    ASSERT_FALSE(overridden.glyphs.empty());
    EXPECT_EQ(overridden.glyphs[0].color, glm::vec4(0, 0, 1, 1));
}

// -- Serialization ---------------------------------------------------------------------

/// A partial styleOverride serializes only its set fields and round-trips
/// (unset fields reload zeroed = inherit). Widgets without an override (or
/// with an all-zero one) write no "styleOverride" key.
TEST_F(UI2, StyleOverrideSerializationRoundTrip) {
    auto button = std::make_shared<Button>("b");
    button->styleOverride.emplace(WidgetStyle::zeroed());
    button->styleOverride->background = {0.1f, 0.2f, 0.3f, 0.4f};
    button->styleOverride->fontSize = 12.0f;

    SerializeNode tree;
    tree.makeObject();
    Serializer save(tree, true);
    button->vlkSerialize(save);

    const std::string json = JsonSerializer::toJson(tree);
    const SerializeNode* overNode = tree.find("styleOverride");
    ASSERT_NE(overNode, nullptr);
    EXPECT_NE(overNode->find("background"), nullptr);
    EXPECT_NE(overNode->find("fontSize"), nullptr);
    EXPECT_EQ(overNode->find("textColor"), nullptr); // unset: not written
    EXPECT_EQ(overNode->find("accent"), nullptr);

    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(json, parsed));
    auto loaded = std::make_shared<Button>();
    Serializer load(parsed, false);
    loaded->vlkSerialize(load);

    ASSERT_TRUE(loaded->styleOverride.has_value());
    EXPECT_EQ(loaded->styleOverride->background, glm::vec4(0.1f, 0.2f, 0.3f, 0.4f));
    EXPECT_FLOAT_EQ(loaded->styleOverride->fontSize, 12.0f);
    EXPECT_EQ(loaded->styleOverride->text, glm::vec4(0.0f)); // absent = inherit

    // An all-zero override writes no key at all.
    auto plain = std::make_shared<Button>("plain");
    plain->styleOverride.emplace(WidgetStyle::zeroed());
    SerializeNode plainTree;
    plainTree.makeObject();
    Serializer savePlain(plainTree, true);
    plain->vlkSerialize(savePlain);
    EXPECT_EQ(plainTree.find("styleOverride"), nullptr);
}

/// The "theme" scene hint: serialized only when set, applied through
/// UIRenderer::applyThemeHint on load, FIRST-LOADED-WINS until an explicit
/// setTheme re-arms hints.
TEST_F(UI2, ThemeHintAppliesFirstLoadedWins) {
    const stdfs::path base = "/tmp/opencode/UI2/hint-base";
    stdfs::create_directories(base / "assets" / "themes");
    writeThemeFile(base / "assets" / "themes" / "hinted.json", "hinted");
    writeThemeFile(base / "assets" / "themes" / "other.json", "other");
    useTempBase(base);

    // Save side: the hint serializes only when set.
    auto carrying = std::make_shared<Panel>("root-panel");
    carrying->themeHint = "themes/hinted.json";
    SerializeNode tree;
    tree.makeObject();
    Serializer save(tree, true);
    carrying->vlkSerialize(save);
    const std::string json = JsonSerializer::toJson(tree);
    EXPECT_NE(json.find("\"theme\""), std::string::npos);

    auto plain = std::make_shared<Panel>("plain");
    SerializeNode plainTree;
    plainTree.makeObject();
    Serializer savePlain(plainTree, true);
    plain->vlkSerialize(savePlain);
    EXPECT_EQ(plainTree.find("theme"), nullptr);

    // Load side: deserialization applies the hint (asset-relative path).
    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(json, parsed));
    auto loaded = std::make_shared<Panel>();
    Serializer load(parsed, false);
    loaded->vlkSerialize(load);
    EXPECT_EQ(loaded->themeHint, "themes/hinted.json");
    ASSERT_EQ(UIRenderer::get().theme().name, "hinted");

    // A second hint is ignored — first-loaded-wins.
    auto second = std::make_shared<Panel>("second");
    second->themeHint = "themes/other.json";
    SerializeNode secondTree;
    secondTree.makeObject();
    Serializer saveSecond(secondTree, true);
    second->vlkSerialize(saveSecond);
    SerializeNode secondParsed;
    ASSERT_TRUE(JsonSerializer::fromJson(JsonSerializer::toJson(secondTree), secondParsed));
    auto secondLoaded = std::make_shared<Panel>();
    Serializer loadSecond(secondParsed, false);
    secondLoaded->vlkSerialize(loadSecond);
    EXPECT_EQ(UIRenderer::get().theme().name, "hinted");

    // An explicit setTheme re-arms hints: the next hint applies.
    UIRenderer::get().setTheme(Theme{});
    auto third = std::make_shared<Panel>();
    third->themeHint = "themes/other.json";
    SerializeNode thirdTree;
    thirdTree.makeObject();
    Serializer saveThird(thirdTree, true);
    third->vlkSerialize(saveThird);
    SerializeNode thirdParsed;
    ASSERT_TRUE(JsonSerializer::fromJson(JsonSerializer::toJson(thirdTree), thirdParsed));
    auto thirdLoaded = std::make_shared<Panel>();
    Serializer loadThird(thirdParsed, false);
    thirdLoaded->vlkSerialize(loadThird);
    EXPECT_EQ(UIRenderer::get().theme().name, "other");
}

/// The shipped demo scene carries the root-panel theme hint and per-node
/// style overrides on the colored buttons (their member colors stay intact as
/// the no-theme fallback).
TEST_F(UI2, UiDemoSceneCarriesThemeHintAndOverrides) {
    registerNodeType<TransformNode>();
    registerNodeType<Panel>();
    registerNodeType<Button>();
    registerNodeType<CheckBox>();
    registerNodeType<Slider>();
    registerNodeType<ProgressBar>();
    registerNodeType<Label>();
    registerNodeType<VBox>();
    registerNodeType<HBox>();
    registerNodeType<Grid>();

    const auto path = findUiDemoScene();
    if (!path)
        GTEST_SKIP() << "app/assets/scenes/ui_demo.scene not found from the test working "
                        "directory";

    auto engineRoot = std::make_shared<Node>("engine-root");
    SceneManager& scenes = SceneManager::get();
    scenes.init(engineRoot.get());
    engineRoot->startTree();
    ASSERT_TRUE(scenes.loadScene(*path));

    auto* panel = dynamic_cast<Panel*>(scenes.currentScene()->findChild("hud-panel", true));
    ASSERT_NE(panel, nullptr);
    EXPECT_EQ(panel->themeHint, "themes/default.json");

    auto* red = dynamic_cast<Button*>(scenes.currentScene()->findChild("color-red", true));
    ASSERT_NE(red, nullptr);
    ASSERT_TRUE(red->styleOverride.has_value());
    EXPECT_EQ(red->styleOverride->background, glm::vec4(0.75f, 0.26f, 0.24f, 1.0f));
    // (The member `color` is NOT compared here: Button::onStart overwrites it
    // with the state-driven updateColor() — the styleOverride is the reliable
    // per-node authored color, which is exactly why the demo scene uses it.)

    scenes.shutdown();
    EXPECT_EQ(scenes.currentScene(), nullptr);
}

// -- VLK_UI_THEME_WATCH debug hook ------------------------------------------------------

/// The env-var-gated watch hook: arms on the first poll, then switches themes
/// live whenever the watched file's contents change (written fresh = new
/// write time).
TEST_F(UI2, ThemeWatchHookSwitchesThemes) {
    const stdfs::path base = "/tmp/opencode/UI2/watch-base";
    stdfs::create_directories(base / "assets" / "themes");
    writeThemeFile(base / "assets" / "themes" / "watch-light.json", "watch-light");
    useTempBase(base);

    const stdfs::path watchFile = "/tmp/opencode/UI2/next-theme.txt";
    {
        std::ofstream out(watchFile);
        ASSERT_TRUE(out.good());
        out << "themes/watch-light.json\n";
    }
    bumpMTime(watchFile, std::chrono::seconds(1));

    setEnv("VLK_UI_THEME_WATCH", watchFile.string().c_str());

    // First poll arms the hook: it records the file's write time and loads
    // nothing (the scene's own hint established the starting theme).
    UIRenderer::get().updateThemeWatch();
    EXPECT_EQ(UIRenderer::get().theme().name, "default");

    // Rewriting the file switches the theme live.
    {
        std::ofstream out(watchFile);
        out << "themes/watch-light.json  \n"; // trimmed on read
    }
    bumpMTime(watchFile, std::chrono::seconds(2));
    UIRenderer::get().updateThemeWatch();
    EXPECT_EQ(UIRenderer::get().theme().name, "watch-light");

    // A missing theme file leaves the current theme in place.
    {
        std::ofstream out(watchFile);
        out << "themes/does-not-exist.json\n";
    }
    UIRenderer::get().updateThemeWatch();
    EXPECT_EQ(UIRenderer::get().theme().name, "watch-light");

    unsetEnv("VLK_UI_THEME_WATCH");
    stdfs::remove(watchFile); // later polls of the armed hook become no-ops
}

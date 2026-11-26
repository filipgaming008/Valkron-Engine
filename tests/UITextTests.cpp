#include <vlk/Node/Node.hpp>
#include <vlk/Node/NodeTypeRegistry.hpp>
#include <vlk/Scene/SceneManager.hpp>
#include <vlk/Serialize/JsonSerializer.hpp>
#include <vlk/Serialize/Serialize.hpp>
#include <vlk/UI/UIRenderer.hpp>
#include <vlk/UI/Widget.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <vector>

using namespace vlk;

// Milestone D headless tests: everything here runs without a renderer. Font
// baking is CPU-only (stb_truetype rasterization into a coverage atlas), the
// widget paint traversal is renderer-free through the UIBatch interface, and
// UIRenderer itself no-ops safely when uninitialized.

namespace {

/// Locates engine/assets/fonts/DejaVuSans.ttf by walking up from the working
/// directory (tests run from the build tree; the asset lives in the source
/// tree a few levels up).
std::optional<std::filesystem::path> findDejaVuFont() {
    std::filesystem::path dir = std::filesystem::current_path();
    for (int depth = 0; depth < 6; ++depth) {
        const auto candidate = dir / "engine" / "assets" / "fonts" / "DejaVuSans.ttf";
        if (std::filesystem::exists(candidate))
            return candidate;
        if (!dir.has_parent_path())
            break;
        dir = dir.parent_path();
    }
    return std::nullopt;
}

/// Counting UIBatch: records quads and glyph runs without touching a GPU.
struct FakeBatch final : UIBatch {
    std::vector<UIVertex> quads;
    struct Run {
        Font* font = nullptr;
        size_t vertices = 0;
    };
    std::vector<Run> runs;
    std::shared_ptr<Font> providedFont;

    void addQuad(std::array<UIVertex, 6> quad) override {
        quads.insert(quads.end(), quad.begin(), quad.end());
    }
    void addGlyphRun(Font& font, std::span<const UIVertex> vertices) override {
        runs.push_back({&font, vertices.size()});
    }
    Font* font() const override { return providedFont.get(); }
};

} // namespace

// ---------------------------------------------------------------------------
// UIVertex layout
// ---------------------------------------------------------------------------

TEST(UIVertexLayout, Is32ByteInterleaved) {
    EXPECT_EQ(sizeof(UIVertex), 32u);
    EXPECT_EQ(offsetof(UIVertex, pos), 0u);
    EXPECT_EQ(offsetof(UIVertex, uv), sizeof(glm::vec2));
    EXPECT_EQ(offsetof(UIVertex, color), 2 * sizeof(glm::vec2));
}

TEST(UIVertexLayout, QuadsAreSixVertices) {
    FakeBatch batch;
    batch.addRect(UIRect{10.0f, 20.0f, 30.0f, 40.0f}, {1.0f, 0.5f, 0.25f, 1.0f});
    ASSERT_EQ(batch.quads.size(), 6u);
    for (const UIVertex& vertex : batch.quads) {
        // The white texel uv + the color must be carried per vertex.
        EXPECT_FLOAT_EQ(vertex.uv.x, 0.5f);
        EXPECT_FLOAT_EQ(vertex.uv.y, 0.5f);
        EXPECT_EQ(vertex.color, glm::vec4(1.0f, 0.5f, 0.25f, 1.0f));
    }
    // Degenerate rects are skipped entirely.
    FakeBatch empty;
    empty.addRect(UIRect{0.0f, 0.0f, 0.0f, 10.0f}, {1.0f, 1.0f, 1.0f, 1.0f});
    empty.addRect(UIRect{0.0f, 0.0f, 10.0f, -1.0f}, {1.0f, 1.0f, 1.0f, 1.0f});
    EXPECT_TRUE(empty.quads.empty());
}

// ---------------------------------------------------------------------------
// CPU-side font bake (no GPU)
// ---------------------------------------------------------------------------

class FontBaking : public ::testing::Test {
protected:
    void SetUp() override {
        const auto path = findDejaVuFont();
        if (!path)
            GTEST_SKIP() << "engine/assets/fonts/DejaVuSans.ttf not found from the test "
                            "working directory";
        std::ifstream in(*path, std::ios::binary);
        ASSERT_TRUE(in.good());
        std::vector<char> bytes{std::istreambuf_iterator<char>(in),
                                std::istreambuf_iterator<char>()};
        fontData_.assign(reinterpret_cast<const uint8_t*>(bytes.data()),
                         reinterpret_cast<const uint8_t*>(bytes.data()) + bytes.size());
        font_ = Font::loadFromMemory(fontData_.data(), fontData_.size(), 32.0f);
        ASSERT_NE(font_, nullptr);
        ASSERT_TRUE(font_->valid());
    }

    std::vector<uint8_t> fontData_;
    std::shared_ptr<Font> font_;
};

TEST_F(FontBaking, AtlasShapeAndGlyphCount) {
    EXPECT_FLOAT_EQ(font_->pixelHeight(), 32.0f);
    const FontBake& bake = font_->bake();
    EXPECT_GT(bake.width, 0u);
    EXPECT_GT(bake.height, 0u);
    EXPECT_EQ(bake.coverage.size(), static_cast<size_t>(bake.width) * bake.height);
    EXPECT_EQ(bake.glyphs.size(), 95u); // printable ASCII 32..126
    EXPECT_EQ(bake.firstChar, 32u);
    // Some baked glyph must have left visible coverage in the atlas.
    EXPECT_FALSE(std::all_of(bake.coverage.begin(), bake.coverage.end(),
                             [](uint8_t c) { return c == 0; }));
}

TEST_F(FontBaking, TextWidthMetrics) {
    EXPECT_FLOAT_EQ(font_->textWidth(""), 0.0f);
    EXPECT_GT(font_->textWidth(" "), 0.0f); // space advances without glyphs
    // DejaVu Sans: 'W' is much wider than 'i'.
    EXPECT_GT(font_->textWidth("WWWW"), font_->textWidth("iiii"));
    // Advances are additive: width(a + b) == width(a) + width(b).
    EXPECT_FLOAT_EQ(font_->textWidth("Hello"),
                    font_->textWidth("He") + font_->textWidth("llo"));
}

TEST_F(FontBaking, TextWidthScalesLinearly) {
    const float width = font_->textWidth("Valkron");
    EXPECT_GT(width, 0.0f);
    EXPECT_FLOAT_EQ(font_->textWidth("Valkron", 2.0f), width * 2.0f);
    EXPECT_FLOAT_EQ(font_->textWidth("Valkron", 0.5f), width * 0.5f);
}

TEST_F(FontBaking, GlyphMetricsCoverTheBakedRange) {
    const Font::GlyphMetrics space = font_->glyphMetrics(' ');
    EXPECT_GT(space.xadvance, 0.0f);
    const Font::GlyphMetrics missing = font_->glyphMetrics('\x7F'); // DEL: not baked
    EXPECT_FLOAT_EQ(missing.xadvance, 0.0f);
}

TEST_F(FontBaking, AppendTextQuadsBuildsOneQuadPerGlyph) {
    std::vector<UIVertex> vertices;
    const glm::vec4 color{0.2f, 0.4f, 0.9f, 1.0f};
    font_->appendTextQuads("Hi!", {100.0f, 50.0f}, color, vertices);
    ASSERT_EQ(vertices.size(), 3u * 6u); // one glyph -> 6 vertices

    for (const UIVertex& vertex : vertices) {
        EXPECT_EQ(vertex.color, color);
        EXPECT_GE(vertex.uv.x, 0.0f);
        EXPECT_LE(vertex.uv.x, 1.0f);
        EXPECT_GE(vertex.uv.y, 0.0f);
        EXPECT_LE(vertex.uv.y, 1.0f);
    }
    // The first glyph starts at the requested top-left (possibly nudged up
    // by the font's ascent offset from the baseline cursor).
    EXPECT_NEAR(vertices.front().pos.x, 100.0f, 4.0f);

    // Empty input produces no vertices.
    std::vector<UIVertex> none;
    font_->appendTextQuads("", {0.0f, 0.0f}, color, none);
    EXPECT_TRUE(none.empty());
}

TEST_F(FontBaking, UnmappedCharactersAreSkipped) {
    // UTF-8 multi-byte characters are outside the ASCII bake range.
    EXPECT_FLOAT_EQ(font_->textWidth("a\xC3\xA9" "b"), font_->textWidth("ab"));
    std::vector<UIVertex> vertices;
    font_->appendTextQuads("\xC3\xA9", {0.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}, vertices);
    EXPECT_TRUE(vertices.empty());
}

TEST_F(FontBaking, ScaledQuadsMatchScaledAdvances) {
    std::vector<UIVertex> small;
    font_->appendTextQuads("Hi", {0.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}, small);
    std::vector<UIVertex> big;
    font_->appendTextQuads("Hi", {0.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}, big, 2.0f);
    ASSERT_EQ(small.size(), big.size());

    const auto bounds = [](const std::vector<UIVertex>& vertices) {
        glm::vec2 minCorner{vertices.front().pos};
        glm::vec2 maxCorner{vertices.front().pos};
        for (const UIVertex& vertex : vertices) {
            minCorner = glm::min(minCorner, vertex.pos);
            maxCorner = glm::max(maxCorner, vertex.pos);
        }
        return std::pair{minCorner, maxCorner};
    };
    const auto [smallMin, smallMax] = bounds(small);
    const auto [bigMin, bigMax] = bounds(big);

    // Advances and glyph heights grow with the scale (glyph boxes resting on
    // the baseline cursor keep pos.y == 0 at every scale, hence bbox math).
    EXPECT_GT(bigMax.x, smallMax.x);
    EXPECT_GT(bigMax.y - bigMin.y, smallMax.y - smallMin.y);
}

// ---------------------------------------------------------------------------
// Label serialization
// ---------------------------------------------------------------------------

TEST(LabelSerialization, RoundTrip) {
    registerNodeType<Label>();

    auto label = std::make_shared<Label>("title");
    label->text = "Valkron UI";
    label->fontSize = 36.0f;
    label->textColor = {1.0f, 0.5f, 0.25f, 0.75f};
    label->anchors = {0.5f, 0.0f, 0.5f, 0.0f};
    label->offsets = {-100.0f, 24.0f, 100.0f, 60.0f};

    SerializeNode tree;
    tree.makeObject();
    Serializer save(tree, true);
    label->vlkSerialize(save);

    auto loaded = std::static_pointer_cast<Label>(NodeTypeRegistry::get().createNode("Label"));
    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(JsonSerializer::toJson(tree), parsed));
    Serializer load(parsed, false);
    loaded->vlkSerialize(load);

    EXPECT_EQ(loaded->name(), "title");
    EXPECT_EQ(loaded->vlkTypeName(), std::string("Label"));
    EXPECT_EQ(loaded->text, "Valkron UI");
    EXPECT_FLOAT_EQ(loaded->fontSize, 36.0f);
    EXPECT_EQ(loaded->textColor, glm::vec4(1.0f, 0.5f, 0.25f, 0.75f));
    EXPECT_EQ(loaded->anchors, label->anchors);
    EXPECT_EQ(loaded->offsets, label->offsets);
}

// ---------------------------------------------------------------------------
// Paint traversal (renderer-free through the UIBatch interface)
// ---------------------------------------------------------------------------

TEST(PaintWidgets, LaysOutAndPaintsVisibleWidgets) {
    auto root = std::make_shared<Node>("ui-root");
    auto panel = std::make_shared<Panel>("panel");
    panel->anchors = {0, 0, 1, 1};
    panel->offsets = {0, 0, 0, 0};
    root->addChild(panel);
    auto button = std::make_shared<Button>("btn");
    button->anchors = {0, 0, 0, 0};
    button->offsets = {20, 20, 120, 60};
    panel->addChild(button);
    auto checkbox = std::make_shared<CheckBox>("check");
    checkbox->anchors = {0, 0, 0, 0};
    checkbox->offsets = {20, 80, 60, 120};
    panel->addChild(checkbox);
    auto slider = std::make_shared<Slider>("slider");
    slider->anchors = {0, 0, 0, 0};
    slider->offsets = {20, 140, 220, 160};
    panel->addChild(slider);
    auto progress = std::make_shared<ProgressBar>("progress");
    progress->anchors = {0, 0, 0, 0};
    progress->offsets = {20, 180, 220, 204};
    progress->setValue(0.4f);
    panel->addChild(progress);
    auto label = std::make_shared<Label>("label");
    label->anchors = {0, 0, 0, 0};
    label->offsets = {20, 220, 220, 250};
    panel->addChild(label);

    FakeBatch batch;
    WidgetNode::paintWidgets(*root, {1280, 720}, batch);

    // panel 1 + button 2 (border + fill) + checkbox 1 (unchecked) +
    // slider 3 (track + fill + thumb) + progress 2 (track + fill) = 9 quads.
    ASSERT_EQ(batch.quads.size(), 9u * 6u);
    // No font available to the fake batch: labels contribute nothing.
    EXPECT_TRUE(batch.runs.empty());

    // The panel's rect is laid out against the given framebuffer size and
    // its quad covers exactly that rect.
    EXPECT_EQ(panel->rect.x, 0.0f);
    EXPECT_EQ(panel->rect.width, 1280.0f);
    for (const UIVertex& vertex : batch.quads) {
        EXPECT_GE(vertex.pos.x, 0.0f);
        EXPECT_LE(vertex.pos.x, 1280.0f);
        EXPECT_GE(vertex.pos.y, 0.0f);
        EXPECT_LE(vertex.pos.y, 720.0f);
    }
}

TEST(PaintWidgets, CheckedBoxAndHiddenWidgetsAffectTheCounts) {
    auto root = std::make_shared<Node>("ui-root");
    auto checkbox = std::make_shared<CheckBox>("check");
    checkbox->anchors = {0, 0, 0, 0};
    checkbox->offsets = {0, 0, 40, 40};
    root->addChild(checkbox);
    auto button = std::make_shared<Button>("btn");
    button->anchors = {0, 0, 0, 0};
    button->offsets = {60, 0, 160, 40};
    root->addChild(button);

    FakeBatch unchecked;
    WidgetNode::paintWidgets(*root, {1280, 720}, unchecked);
    EXPECT_EQ(unchecked.quads.size(), 3u * 6u); // box + button border + button fill

    checkbox->checked = true;
    FakeBatch checked;
    WidgetNode::paintWidgets(*root, {1280, 720}, checked);
    EXPECT_EQ(checked.quads.size(), 4u * 6u); // + the inner check quad

    button->visible = false;
    FakeBatch hiddenButton;
    WidgetNode::paintWidgets(*root, {1280, 720}, hiddenButton);
    EXPECT_EQ(hiddenButton.quads.size(), 2u * 6u);
}

TEST(PaintWidgets, QuadsCoverTheWidgetRect) {
    auto root = std::make_shared<Node>("ui-root");
    auto panel = std::make_shared<Panel>("panel");
    panel->anchors = {0, 0, 0, 0};
    panel->offsets = {10, 20, 110, 70}; // absolute 10,20 100x50
    root->addChild(panel);

    FakeBatch batch;
    WidgetNode::paintWidgets(*root, {1280, 720}, batch);
    ASSERT_EQ(batch.quads.size(), 6u);
    for (const UIVertex& vertex : batch.quads) {
        EXPECT_GE(vertex.pos.x, 10.0f);
        EXPECT_LE(vertex.pos.x, 110.0f);
        EXPECT_GE(vertex.pos.y, 20.0f);
        EXPECT_LE(vertex.pos.y, 70.0f);
    }
    EXPECT_EQ(panel->rect.x, 10.0f);
    EXPECT_EQ(panel->rect.y, 20.0f);
    EXPECT_FLOAT_EQ(panel->rect.width, 100.0f);
    EXPECT_FLOAT_EQ(panel->rect.height, 50.0f);
}

TEST_F(FontBaking, PaintWidgetsRoutesLabelTextIntoGlyphRuns) {
    auto root = std::make_shared<Node>("ui-root");
    auto label = std::make_shared<Label>("label");
    label->text = "Hi";
    label->anchors = {0, 0, 0, 0};
    label->offsets = {0, 0, 200, 40};
    root->addChild(label);

    FakeBatch batch;
    batch.providedFont = font_;
    WidgetNode::paintWidgets(*root, {1280, 720}, batch);

    ASSERT_EQ(batch.runs.size(), 1u);
    EXPECT_EQ(batch.runs[0].font, font_.get());
    EXPECT_EQ(batch.runs[0].vertices, 2u * 6u); // "Hi" -> 2 glyphs
    // Labels are text-only: no background quads.
    EXPECT_TRUE(batch.quads.empty());

    // Without a font the label paints nothing at all.
    FakeBatch noFont;
    WidgetNode::paintWidgets(*root, {1280, 720}, noFont);
    EXPECT_TRUE(noFont.quads.empty());
    EXPECT_TRUE(noFont.runs.empty());
}

// ---------------------------------------------------------------------------
// ui_demo.scene — the milestone D demo scene through the real loader
// ---------------------------------------------------------------------------

TEST(UiDemoScene, LoadsThroughTheSceneManager) {
    registerNodeType<TransformNode>();
    registerNodeType<Panel>();
    registerNodeType<Button>();
    registerNodeType<CheckBox>();
    registerNodeType<Slider>();
    registerNodeType<ProgressBar>();
    registerNodeType<Label>();

    std::filesystem::path dir = std::filesystem::current_path();
    std::optional<std::filesystem::path> scenePath;
    for (int depth = 0; depth < 6 && !scenePath; ++depth) {
        const auto candidate = dir / "app" / "assets" / "scenes" / "ui_demo.scene";
        if (std::filesystem::exists(candidate))
            scenePath = candidate;
        else if (!dir.has_parent_path())
            break;
        else
            dir = dir.parent_path();
    }
    if (!scenePath)
        GTEST_SKIP() << "app/assets/scenes/ui_demo.scene not found from the test working "
                        "directory";

    auto engineRoot = std::make_shared<Node>("engine-root");
    SceneManager& scenes = SceneManager::get();
    scenes.init(engineRoot.get());
    engineRoot->startTree();

    ASSERT_TRUE(scenes.loadScene(*scenePath));
    ASSERT_NE(scenes.currentScene(), nullptr);

    // TransformNode root -> full-rect Panel hosting the six demo widgets.
    ASSERT_EQ(scenes.currentScene()->children().size(), 1u);
    auto* panel = dynamic_cast<Panel*>(scenes.currentScene()->children()[0].get());
    ASSERT_NE(panel, nullptr);
    EXPECT_EQ(panel->anchors, glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));
    ASSERT_EQ(panel->children().size(), 6u);

    auto* title = dynamic_cast<Label*>(panel->children()[0].get());
    ASSERT_NE(title, nullptr);
    EXPECT_EQ(title->text, "Valkron UI");
    EXPECT_FLOAT_EQ(title->fontSize, 36.0f);
    EXPECT_EQ(title->textColor, glm::vec4(1.0f, 1.0f, 1.0f, 1.0f));

    auto* button = dynamic_cast<Button*>(panel->children()[1].get());
    ASSERT_NE(button, nullptr);
    EXPECT_TRUE(button->focusable);

    auto* checkbox = dynamic_cast<CheckBox*>(panel->children()[2].get());
    ASSERT_NE(checkbox, nullptr);
    EXPECT_TRUE(checkbox->checked); // "checked": true round-trips

    auto* slider = dynamic_cast<Slider*>(panel->children()[3].get());
    ASSERT_NE(slider, nullptr);
    EXPECT_FLOAT_EQ(slider->value, 0.65f);

    auto* progress = dynamic_cast<ProgressBar*>(panel->children()[4].get());
    ASSERT_NE(progress, nullptr);
    EXPECT_FLOAT_EQ(progress->value, 0.4f);

    auto* hint = dynamic_cast<Label*>(panel->children()[5].get());
    ASSERT_NE(hint, nullptr);
    EXPECT_EQ(hint->text, "Click, toggle, drag.");

    scenes.shutdown();
    EXPECT_EQ(scenes.currentScene(), nullptr);
}

// ---------------------------------------------------------------------------
// UIRenderer headless safety
// ---------------------------------------------------------------------------

TEST(UIRendererHeadless, NoOpsWithoutInit) {
    UIRenderer& ui = UIRenderer::get();
    if (ui.initialized())
        GTEST_SKIP() << "a renderer in this process already initialized the UI renderer";

    EXPECT_FALSE(ui.initialized());
    EXPECT_EQ(ui.defaultFont(), nullptr); // no renderer -> no font

    auto root = std::make_shared<Node>("ui-root");
    root->addChild(std::make_shared<Panel>("panel"));
    ui.buildFrame(*root, {1280.0f, 720.0f}); // must not crash
    ui.record(nullptr);                      // must not crash
    ui.shutdown();                           // safe when uninitialized
    EXPECT_FALSE(ui.initialized());
}

TEST(UIRendererHeadless, UninitializedBatchInterfaceStaysUsable) {
    // A fake batch must be usable without any renderer involvement at all:
    // widget paint hooks never touch UIRenderer directly.
    FakeBatch batch;
    auto label = std::make_shared<Label>("l");
    label->text = "no font here";
    label->layout({0, 0, 100, 100});
    label->onPaint(batch); // batch.font() is null: no text, no crash
    EXPECT_TRUE(batch.quads.empty());
    EXPECT_TRUE(batch.runs.empty());
}

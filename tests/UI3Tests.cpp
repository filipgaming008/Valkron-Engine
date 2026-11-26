// UI-3 visual richness: nine-slice UV-quad math (NineSliceBrush::cells +
// appendQuads, plus the Panel texture path through a fake sink with texture
// support), SDF quad emission (shape = width/height/cornerRadius/borderWidth
// + border color + ring/fill masks carried OUTSIDE the 32-byte vertex), the
// hover/press linear fades (tick-driven, fade-at-rest == the resolved style),
// and opacity multiplication through the paint traversal — all headless.
//
// NOTE: tests/CMakeLists.txt is outside this milestone's ownership — the
// integrator must add `UI3Tests.cpp` to the ValkronTests source list.

#include <vlk/Node/Node.hpp>
#include <vlk/Node/NodeTypeRegistry.hpp>
#include <vlk/Scene/SceneManager.hpp>
#include <vlk/Serialize/JsonSerializer.hpp>
#include <vlk/Serialize/Serialize.hpp>
#include <vlk/UI/Containers.hpp>
#include <vlk/UI/NineSlice.hpp>
#include <vlk/UI/Text.hpp>
#include <vlk/UI/UIRenderer.hpp>
#include <vlk/UI/Widget.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace vlk;

namespace {

namespace stdfs = std::filesystem;

// -- Helpers ------------------------------------------------------------------

/// Recording UIBatch: separate streams for plain quads, SDF quads (with
/// their pushed shape/border/mask), and texture quads (with their asset
/// paths) so tests can assert the exact painted state, headless.
struct FakeBatch final : UIBatch {
    std::vector<UIVertex> quads;                        // plain (addRect) quads
    std::vector<UIVertex> sdfQuads;                     // SDF quads, raw vertices
    std::vector<glm::vec4> sdfShapes;                   // (w, h, radius, borderWidth)
    std::vector<glm::vec4> sdfBorders;                  // ring colors
    std::vector<bool> sdfRingOnly;                      // ring-only mask flag
    std::vector<std::string> texPaths;                  // per-texture-quad path
    std::vector<UIVertex> texQuads;                     // texture quads, raw vertices
    std::vector<std::pair<Font*, size_t>> runs;
    std::unordered_map<std::string, glm::vec2> textures; // resolvable texture sizes
    Font* fontOverride = nullptr;

    void addQuad(std::array<UIVertex, 6> quad) override {
        quads.insert(quads.end(), quad.begin(), quad.end());
    }
    void addSdfQuad(std::array<UIVertex, 6> quad, const glm::vec4& shape,
                    const glm::vec4& borderColor, bool ringOnly) override {
        sdfQuads.insert(sdfQuads.end(), quad.begin(), quad.end());
        sdfShapes.push_back(shape);
        sdfBorders.push_back(borderColor);
        sdfRingOnly.push_back(ringOnly);
    }
    glm::vec2 textureSize(std::string_view assetPath) override {
        const auto found = textures.find(std::string(assetPath));
        return found == textures.end() ? glm::vec2(0.0f) : found->second;
    }
    void addTextureQuad(std::string_view assetPath, std::array<UIVertex, 6> quad) override {
        texPaths.emplace_back(assetPath);
        texQuads.insert(texQuads.end(), quad.begin(), quad.end());
    }
    void addGlyphRun(Font& font, std::span<const UIVertex> vertices) override {
        runs.emplace_back(&font, vertices.size());
    }
    Font* font() const override { return fontOverride; }

    /// Top-left vertex color of quad `index` (6 vertices per quad) from the
    /// SDF stream.
    glm::vec4 sdfColor(const size_t index) const { return sdfQuads[index * 6].color; }
};

std::optional<stdfs::path> findUiDemoScene() {
    stdfs::path dir = stdfs::current_path();
    for (int depth = 0; depth < 6; ++depth) {
        const auto candidate = dir / "app" / "assets" / "scenes" / "ui_demo.scene";
        if (stdfs::exists(candidate))
            return candidate;
        if (!dir.has_parent_path())
            break;
        dir = dir.parent_path();
    }
    return std::nullopt;
}

} // namespace

// -----------------------------------------------------------------------------

class UI3 : public ::testing::Test {
protected:
    void SetUp() override {
        // The theme is UIRenderer singleton state: every test starts from the
        // stock look (empty theme = widget member defaults).
        UIRenderer::get().setTheme(Theme{});
        root = std::make_shared<Node>("ui3-root");
        root->startTree();
    }
    void TearDown() override {
        root->destroyTree();
        UIRenderer::get().setTheme(Theme{});
    }

    std::shared_ptr<Node> root;
};

// -- Nine-slice cell math ---------------------------------------------------------

/// The 9 cells (row-major TL->BR) of a 90x70 panel against a 48x48 texture
/// with 16px insets: corners keep their texel size, edges stretch along one
/// axis, the center stretches over the rest; UV regions mirror the panels.
TEST_F(UI3, NineSliceCellsSplitRectAndTexture) {
    UIRect cellRects[9];
    UIRect uvTexels[9];
    NineSliceBrush::cells(UIRect{10.0f, 20.0f, 90.0f, 70.0f}, {48.0f, 48.0f},
                          {16.0f, 16.0f, 16.0f, 16.0f}, cellRects, uvTexels);

    // Panel-space columns: [10..26], [26..84], [84..100]; rows: [20..36],
    // [36..74], [74..90]. Texture edges: 0/16/32/48 in both axes.
    const auto expectCell = [&](const int i, const float x, const float y, const float w,
                                const float h) {
        EXPECT_FLOAT_EQ(cellRects[i].x, x) << i;
        EXPECT_FLOAT_EQ(cellRects[i].y, y) << i;
        EXPECT_FLOAT_EQ(cellRects[i].width, w) << i;
        EXPECT_FLOAT_EQ(cellRects[i].height, h) << i;
    };
    expectCell(0, 10, 20, 16, 16); // TL corner
    expectCell(1, 26, 20, 58, 16); // top edge
    expectCell(2, 84, 20, 16, 16); // TR corner
    expectCell(3, 10, 36, 16, 38); // left edge
    expectCell(4, 26, 36, 58, 38); // center
    expectCell(5, 84, 36, 16, 38); // right edge
    expectCell(6, 10, 74, 16, 16); // BL corner
    expectCell(7, 26, 74, 58, 16); // bottom edge
    expectCell(8, 84, 74, 16, 16); // BR corner

    // Every cell's texel region: corners are the texture corners, edges the
    // corresponding strips, the center the middle 16x16.
    const auto expectUv = [&](const int i, const float u, const float v, const float w,
                              const float h) {
        EXPECT_FLOAT_EQ(uvTexels[i].x, u) << i;
        EXPECT_FLOAT_EQ(uvTexels[i].y, v) << i;
        EXPECT_FLOAT_EQ(uvTexels[i].width, w) << i;
        EXPECT_FLOAT_EQ(uvTexels[i].height, h) << i;
    };
    expectUv(0, 0, 0, 16, 16);
    expectUv(1, 16, 0, 16, 16);
    expectUv(2, 32, 0, 16, 16);
    expectUv(3, 0, 16, 16, 16);
    expectUv(4, 16, 16, 16, 16);
    expectUv(5, 32, 16, 16, 16);
    expectUv(6, 0, 32, 16, 16);
    expectUv(7, 16, 32, 16, 16);
    expectUv(8, 32, 32, 16, 16);
}

/// Degenerate panels: insets clamp to half the rect (never negative or
/// overlapping cells) and to half the texture.
TEST_F(UI3, NineSliceCellsClampDegenerateRects) {
    UIRect cellRects[9];
    UIRect uvTexels[9];

    // Panel narrower than twice the inset: the horizontal strips shrink to
    // half the rect; the vertical ones keep their insets.
    NineSliceBrush::cells(UIRect{0.0f, 0.0f, 20.0f, 70.0f}, {48.0f, 48.0f},
                          {16.0f, 16.0f, 16.0f, 16.0f}, cellRects, uvTexels);
    EXPECT_FLOAT_EQ(cellRects[0].width, 10.0f);  // TL corner: clamped to half
    EXPECT_FLOAT_EQ(cellRects[1].width, 0.0f);   // top edge: collapsed
    EXPECT_FLOAT_EQ(cellRects[0].height, 16.0f); // vertical strips unaffected
    // The sampled texel strip stays inset-sized (the cell squeezes it).
    EXPECT_FLOAT_EQ(uvTexels[0].width, 16.0f);

    // Insets beyond the texture size clamp to half the texture.
    NineSliceBrush::cells(UIRect{0.0f, 0.0f, 100.0f, 100.0f}, {48.0f, 48.0f},
                          {60.0f, 60.0f, 60.0f, 60.0f}, cellRects, uvTexels);
    EXPECT_FLOAT_EQ(uvTexels[0].width, 24.0f); // 48/2
    EXPECT_FLOAT_EQ(cellRects[0].width, 24.0f);
}

/// appendQuads: 54 vertices (9 quads, degenerate cells skipped), UIBatch
/// winding (TL, TR, BR / TL, BR, BL), normalized UVs, tint color on every
/// vertex.
TEST_F(UI3, NineSliceAppendQuadsBuildsNormalizedUvVertices) {
    const glm::vec4 tint{0.8f, 0.7f, 0.6f, 0.5f};
    const NineSliceBrush brush{"textures/ui_panel_slice.png", {16.0f, 16.0f, 16.0f, 16.0f}};

    std::vector<UIVertex> out;
    brush.appendQuads(UIRect{10.0f, 20.0f, 90.0f, 70.0f}, {48.0f, 48.0f}, tint, out);
    ASSERT_EQ(out.size(), 9u * 6u);

    for (size_t i = 0; i < out.size(); ++i)
        EXPECT_EQ(out[i].color, tint) << i;

    // First quad (TL corner): pixel rect (10,20)..(26,36); normalized UV
    // (0,0)..(1/3, 1/3).
    EXPECT_EQ(out[0].pos, glm::vec2(10.0f, 20.0f));
    EXPECT_EQ(out[0].uv, glm::vec2(0.0f, 0.0f));
    EXPECT_EQ(out[1].pos, glm::vec2(26.0f, 20.0f));
    EXPECT_EQ(out[1].uv.x, 1.0f / 3.0f);
    EXPECT_EQ(out[2].pos, glm::vec2(26.0f, 36.0f));
    EXPECT_EQ(out[2].uv, glm::vec2(1.0f / 3.0f, 1.0f / 3.0f));
    EXPECT_EQ(out[5].pos, glm::vec2(10.0f, 36.0f));
    EXPECT_EQ(out[5].uv, glm::vec2(0.0f, 1.0f / 3.0f));

    // The center quad samples the texture's middle.
    EXPECT_EQ(out[24].uv, glm::vec2(1.0f / 3.0f, 1.0f / 3.0f));
    EXPECT_EQ(out[26].uv, glm::vec2(2.0f / 3.0f, 2.0f / 3.0f));

    // A collapsed cell is skipped: the middle column collapses (one cell per
    // row), emitting the surviving 6.
    std::vector<UIVertex> slim;
    brush.appendQuads(UIRect{0.0f, 0.0f, 20.0f, 70.0f}, {48.0f, 48.0f}, tint, slim);
    EXPECT_EQ(slim.size(), 6u * 6u);
}

// -- Panel nine-slice through the fake sink --------------------------------------------

/// A Panel with styleOverride.texturePath paints 9 texture quads (the brush
/// math) when the sink resolves the texture, and falls back to the single
/// SDF quad when it does not (headless sinks without texture support).
TEST_F(UI3, PanelNineSliceFallsBackWithoutTextureSupport) {
    auto panel = std::make_shared<Panel>("slice-panel");
    panel->offsets = {10, 20, 100, 90}; // 90x70
    panel->styleOverride.emplace(WidgetStyle::zeroed());
    panel->styleOverride->texturePath = "textures/ui_panel_slice.png";
    panel->styleOverride->sliceInsets = {16.0f, 16.0f, 16.0f, 16.0f};
    root->addChild(panel);

    // Without the texture resolvable: the SDF fallback (one quad).
    FakeBatch fallback;
    WidgetNode::paintWidgets(*root, {1280, 720}, fallback);
    EXPECT_TRUE(fallback.texQuads.empty());
    ASSERT_EQ(fallback.sdfQuads.size(), 6u); // one SDF-shaped quad
    EXPECT_EQ(fallback.sdfColor(0), panel->color); // the member background

    // With the texture resolvable: 9 texture quads, no SDF quad.
    FakeBatch sliced;
    sliced.textures["textures/ui_panel_slice.png"] = {48.0f, 48.0f};
    WidgetNode::paintWidgets(*root, {1280, 720}, sliced);
    EXPECT_TRUE(sliced.sdfQuads.empty());
    EXPECT_TRUE(sliced.quads.empty());
    ASSERT_EQ(sliced.texQuads.size(), 9u * 6u);
    for (const std::string& path : sliced.texPaths)
        EXPECT_EQ(path, "textures/ui_panel_slice.png");

    // The first cell lands at the panel's top-left with the normalized
    // texture-space corner region (matches NineSliceBrush::appendQuads).
    EXPECT_EQ(sliced.texQuads[0].pos, glm::vec2(10.0f, 20.0f));
    EXPECT_EQ(sliced.texQuads[2].pos, glm::vec2(26.0f, 36.0f));
    EXPECT_EQ(sliced.texQuads[2].uv, glm::vec2(1.0f / 3.0f, 1.0f / 3.0f));

    // The tint is the resolved state background (at rest: the member
    // background — the texture multiplies it).
    EXPECT_EQ(sliced.texQuads[0].color, panel->color);
}

// -- SDF quad emission ---------------------------------------------------------------

/// Styled quads carry their shape (w, h, cornerRadius, borderWidth), border
/// color, and per-vertex local-pixel UVs; the default addSdfQuad flattening
/// keeps simple sinks seeing plain quads (UI-2 fake compatibility).
TEST_F(UI3, SdfQuadsCarryShapeBorderAndLocalUv) {
    auto panel = std::make_shared<Panel>("styled");
    panel->offsets = {10, 20, 110, 70}; // 100x50
    panel->styleOverride.emplace(WidgetStyle::zeroed());
    panel->styleOverride->cornerRadius = 12.0f;
    panel->styleOverride->borderWidth = 2.0f;
    panel->styleOverride->borderColor = {0.1f, 0.2f, 0.3f, 1.0f};
    root->addChild(panel);

    FakeBatch batch;
    WidgetNode::paintWidgets(*root, {1280, 720}, batch);
    ASSERT_EQ(batch.sdfQuads.size(), 6u);
    ASSERT_EQ(batch.sdfShapes.size(), 1u);

    // Clamped shape: nothing clamps at 100x50 (radius/border fit).
    EXPECT_EQ(batch.sdfShapes[0], glm::vec4(100.0f, 50.0f, 12.0f, 2.0f));
    EXPECT_EQ(batch.sdfBorders[0], glm::vec4(0.1f, 0.2f, 0.3f, 1.0f));
    EXPECT_FALSE(batch.sdfRingOnly[0]); // a filled panel renders ring + fill

    // The fill color is the resolved state background (at rest: the member
    // color), and the UVs are the pixel positions within the rect.
    EXPECT_EQ(batch.sdfColor(0), panel->color);
    EXPECT_EQ(batch.sdfQuads[0].pos, glm::vec2(10.0f, 20.0f));
    EXPECT_EQ(batch.sdfQuads[0].uv, glm::vec2(0.0f, 0.0f));
    EXPECT_EQ(batch.sdfQuads[2].pos, glm::vec2(110.0f, 70.0f));
    EXPECT_EQ(batch.sdfQuads[2].uv, glm::vec2(100.0f, 50.0f));

    // A sink WITHOUT the SDF override still receives the quad (flattened to
    // addQuad) — the UI-2 fake contract.
    struct PlainSink final : UIBatch {
        std::vector<UIVertex> quads;
        void addQuad(std::array<UIVertex, 6> quad) override {
            quads.insert(quads.end(), quad.begin(), quad.end());
        }
        void addGlyphRun(Font&, std::span<const UIVertex>) override {}
    } plain;
    WidgetNode::paintWidgets(*root, {1280, 720}, plain);
    ASSERT_EQ(plain.quads.size(), 6u);
    EXPECT_EQ(plain.quads[0].color, panel->color);
}

/// Radius and border clamp to the rect (degenerate sizes stay sane), and the
/// derived border color (zeroed borderColor) is 55% of the fill.
TEST_F(UI3, SdfShapeClampsAndDerivedBorderColor) {
    auto tiny = std::make_shared<Panel>("tiny");
    tiny->offsets = {0, 0, 8, 8}; // 8x8: radius clamps to 4, border to 3
    tiny->styleOverride.emplace(WidgetStyle::zeroed());
    tiny->styleOverride->cornerRadius = 50.0f;
    tiny->styleOverride->borderWidth = 9.0f;
    root->addChild(tiny);

    FakeBatch batch;
    WidgetNode::paintWidgets(*root, {1280, 720}, batch);
    ASSERT_EQ(batch.sdfShapes.size(), 1u);
    EXPECT_EQ(batch.sdfShapes[0], glm::vec4(8.0f, 8.0f, 4.0f, 3.0f));
    // Zeroed borderColor derives fill * 0.55.
    const glm::vec4 fill = tiny->color;
    EXPECT_EQ(batch.sdfBorders[0],
              glm::vec4(fill.r * 0.55f, fill.g * 0.55f, fill.b * 0.55f, fill.a));

    // A Button keeps its two-quad ring + fill structure: the ring quad masks
    // to the band; the fill quad is inset with the correspondingly smaller
    // radius and no border. (Quad 0 is the tiny panel from above; the
    // button's are quads 1 and 2.)
    auto button = std::make_shared<Button>("b");
    button->offsets = {100, 0, 200, 40};
    root->addChild(button);
    FakeBatch buttonBatch;
    WidgetNode::paintWidgets(*root, {1280, 720}, buttonBatch);
    ASSERT_EQ(buttonBatch.sdfQuads.size(), 3u * 6u);
    ASSERT_EQ(buttonBatch.sdfShapes.size(), 3u);
    EXPECT_EQ(buttonBatch.sdfShapes[1], glm::vec4(100.0f, 40.0f, 6.0f, 2.0f));
    EXPECT_TRUE(buttonBatch.sdfRingOnly[1]);
    EXPECT_EQ(buttonBatch.sdfShapes[2], glm::vec4(96.0f, 36.0f, 4.0f, 0.0f));
    EXPECT_FALSE(buttonBatch.sdfRingOnly[2]);
    // The fill quad's color is the state background; the ring's is the
    // derived darker edge.
    EXPECT_EQ(buttonBatch.sdfColor(2), button->normalColor);
    const glm::vec4 ring = button->normalColor * glm::vec4(0.55f, 0.55f, 0.55f, 1.0f);
    EXPECT_EQ(buttonBatch.sdfColor(1), ring);
}

// -- Opacity -----------------------------------------------------------------------

/// Opacity multiplies painted ALPHA down the tree: a widget's effective
/// opacity is its own (clamped 0..1) times its ancestors'.
TEST_F(UI3, OpacityMultipliesThroughTheTree) {
    auto parent = std::make_shared<Panel>("parent");
    parent->offsets = {0, 0, 300, 200};
    parent->opacity = 0.5f;
    auto child = std::make_shared<Panel>("child");
    child->offsets = {10, 10, 110, 60};
    child->opacity = 0.5f;
    auto grandchild = std::make_shared<Button>("grandchild");
    grandchild->offsets = {120, 10, 220, 50};
    root->addChild(parent);
    parent->addChild(child);
    child->addChild(grandchild);

    FakeBatch batch;
    WidgetNode::paintWidgets(*root, {1280, 720}, batch);

    // parent (opacity 0.5) | child (0.5 * 0.5) | grandchild fill (0.25).
    ASSERT_EQ(batch.sdfQuads.size(), 4u * 6u); // parent, child, ring, fill
    EXPECT_FLOAT_EQ(batch.sdfColor(0).a, 0.5f);
    EXPECT_FLOAT_EQ(batch.sdfColor(1).a, 0.25f);
    EXPECT_FLOAT_EQ(batch.sdfColor(3).a, 0.25f);

    // Colors otherwise pass through unmodified (alpha carries the opacity).
    EXPECT_EQ(glm::vec4(batch.sdfColor(0).r, batch.sdfColor(0).g, batch.sdfColor(0).b, 1.0f),
              parent->color);
    EXPECT_EQ(glm::vec4(batch.sdfColor(3).r, batch.sdfColor(3).g, batch.sdfColor(3).b, 1.0f),
              grandchild->normalColor);

    // Clamped: out-of-range opacities saturate at 1 (no over-bright) / 0.
    parent->opacity = 2.0f;
    child->opacity = -1.0f;
    FakeBatch clamped;
    WidgetNode::paintWidgets(*root, {1280, 720}, clamped);
    EXPECT_FLOAT_EQ(clamped.sdfColor(0).a, 1.0f);
    EXPECT_FLOAT_EQ(clamped.sdfColor(1).a, 0.0f);
}

// -- Hover/press fades -------------------------------------------------------------

/// Widgets painted without ticks snap to the resolved style (fade-at-rest ==
/// the resolved style) — the UI-2 contract; ticks drive the linear blend and
/// settle exactly on the target color.
TEST_F(UI3, HoverFadeTicksBlendAndSettle) {
    auto button = std::make_shared<Button>("b");
    button->offsets = {0, 0, 100, 40};
    root->addChild(button);

    const glm::vec4 normal = button->normalColor;
    const glm::vec4 hover = button->hoverColor;

    const auto fill = [&] {
        FakeBatch batch;
        WidgetNode::paintWidgets(*root, {1280, 720}, batch);
        EXPECT_EQ(batch.sdfQuads.size(), 2u * 6u);
        return batch.sdfColor(1);
    };

    // No ticks: hover snaps straight to the themed state color.
    button->hovered = true;
    EXPECT_EQ(fill(), hover);
    button->hovered = false;
    EXPECT_EQ(fill(), normal);

    // Tick-driven: the fade starts at the shown color and blends linearly.
    button->hovered = true;
    root->update(0.02f); // t = 0.25
    const glm::vec4 quarter = fill();
    EXPECT_EQ(quarter, glm::mix(normal, hover, 0.25f));
    root->update(0.02f); // t = 0.5
    EXPECT_EQ(fill(), glm::mix(normal, hover, 0.5f));
    root->update(0.02f); // t = 0.75
    EXPECT_EQ(fill(), glm::mix(normal, hover, 0.75f));
    root->update(0.02f); // elapsed >= hoverFadeSeconds: settled EXACTLY
    EXPECT_EQ(fill(), hover);

    // Un-hovering fades back from the shown color.
    button->hovered = false;
    root->update(0.04f); // t = 0.5 of the fade back
    EXPECT_EQ(fill(), glm::mix(hover, normal, 0.5f));
    root->update(0.04f);
    EXPECT_EQ(fill(), normal);
}

/// onStyleTransition receives the linear blend factor each tick; overrides
/// can react to it (the default stores the blended background).
TEST_F(UI3, StyleTransitionHookReceivesBlend) {
    struct HookWidget final : WidgetNode {
        VLK_NODE_TYPE(HookWidget, "HookWidget")
        using WidgetNode::WidgetNode;
        std::vector<float> seen;
        void onStyleTransition(float t) override {
            seen.push_back(t);
            WidgetNode::onStyleTransition(t);
        }
    };
    auto hook = std::make_shared<HookWidget>();
    hook->offsets = {0, 0, 50, 50};
    // A state color must actually differ for a transition to run (the base
    // WidgetNode paints the same background for every state).
    hook->styleOverride.emplace(WidgetStyle::zeroed());
    hook->styleOverride->background = {0.1f, 0.1f, 0.1f, 1.0f};
    hook->styleOverride->backgroundHover = {0.9f, 0.9f, 0.9f, 1.0f};
    root->addChild(hook);

    hook->hovered = true;
    root->update(0.04f);
    root->update(0.04f);
    root->update(0.04f); // settles: no further hook calls
    ASSERT_EQ(hook->seen.size(), 2u);
    EXPECT_FLOAT_EQ(hook->seen[0], 0.5f);
    EXPECT_FLOAT_EQ(hook->seen[1], 1.0f);
    // The default hook stored the settled color (the hover state's).
    FakeBatch batch;
    WidgetNode::paintWidgets(*root, {1280, 720}, batch);
    EXPECT_EQ(batch.sdfColor(0), glm::vec4(0.9f, 0.9f, 0.9f, 1.0f));
}

/// Pressed state fades too (pressed beats hovered at equal blend).
TEST_F(UI3, PressFadeBeatsHover) {
    auto button = std::make_shared<Button>("b");
    button->offsets = {0, 0, 100, 40};
    root->addChild(button);

    button->hovered = true;
    root->update(0.08f); // settle on hover
    button->pressed = true;
    root->update(0.08f); // settle on pressed
    FakeBatch batch;
    WidgetNode::paintWidgets(*root, {1280, 720}, batch);
    EXPECT_EQ(batch.sdfColor(1), button->pressedColor);

    // Release: back to the hovered color (faded through).
    button->pressed = false;
    root->update(0.08f);
    FakeBatch released;
    WidgetNode::paintWidgets(*root, {1280, 720}, released);
    EXPECT_EQ(released.sdfColor(1), button->hoverColor);
}

// -- Serialization -----------------------------------------------------------------

/// opacity/hoverFadeSeconds and the new style fields (borderColor,
/// texturePath, sliceInsets) round-trip; unset texture paths write no key.
TEST_F(UI3, VisualFieldsSerializationRoundTrip) {
    auto panel = std::make_shared<Panel>("p");
    panel->opacity = 0.7f;
    panel->hoverFadeSeconds = 0.25f;
    panel->styleOverride.emplace(WidgetStyle::zeroed());
    panel->styleOverride->borderColor = {0.2f, 0.4f, 0.6f, 1.0f};
    panel->styleOverride->texturePath = "textures/ui_panel_slice.png";
    panel->styleOverride->sliceInsets = {8.0f, 8.0f, 8.0f, 8.0f};

    SerializeNode tree;
    tree.makeObject();
    Serializer save(tree, true);
    panel->vlkSerialize(save);

    const std::string json = JsonSerializer::toJson(tree);
    EXPECT_NE(json.find("\"opacity\""), std::string::npos);
    EXPECT_NE(json.find("\"hoverFadeSeconds\""), std::string::npos);
    EXPECT_NE(json.find("\"texturePath\""), std::string::npos);

    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(json, parsed));
    auto loaded = std::make_shared<Panel>();
    Serializer load(parsed, false);
    loaded->vlkSerialize(load);

    EXPECT_FLOAT_EQ(loaded->opacity, 0.7f);
    EXPECT_FLOAT_EQ(loaded->hoverFadeSeconds, 0.25f);
    ASSERT_TRUE(loaded->styleOverride.has_value());
    EXPECT_EQ(loaded->styleOverride->borderColor, glm::vec4(0.2f, 0.4f, 0.6f, 1.0f));
    EXPECT_EQ(loaded->styleOverride->texturePath, "textures/ui_panel_slice.png");
    EXPECT_EQ(loaded->styleOverride->sliceInsets, glm::vec4(8.0f, 8.0f, 8.0f, 8.0f));

    // A widget without an override writes no styleOverride key at all.
    auto plain = std::make_shared<Button>("plain");
    SerializeNode plainTree;
    plainTree.makeObject();
    Serializer savePlain(plainTree, true);
    plain->vlkSerialize(savePlain);
    EXPECT_EQ(plainTree.find("styleOverride"), nullptr);
}

/// Theme entries carry the visual fields too (theme files round-trip them).
TEST_F(UI3, ThemeEntriesCarryVisualFields) {
    Theme theme;
    WidgetStyle& panel = theme.style("Panel");
    panel.cornerRadius = 10.0f;
    panel.borderWidth = 1.5f;
    panel.borderColor = {1.0f, 0.0f, 0.0f, 1.0f};
    panel.texturePath = "textures/ui_panel_slice.png";
    panel.sliceInsets = {8.0f, 10.0f, 8.0f, 10.0f};

    const stdfs::path dir = "/tmp/opencode/UI3";
    stdfs::create_directories(dir);
    const stdfs::path file = dir / "visuals.json";
    theme.save(file);

    const Theme loaded = Theme::loadOrDefault(file);
    const WidgetStyle* loadedPanel = loaded.find("Panel");
    ASSERT_NE(loadedPanel, nullptr);
    EXPECT_EQ(*loadedPanel, panel);

    // The themed fields drive the painted quads through resolution.
    auto widget = std::make_shared<Panel>("themed");
    widget->offsets = {0, 0, 80, 40};
    root->addChild(widget);
    UIRenderer::get().setTheme(loaded);

    FakeBatch batch;
    WidgetNode::paintWidgets(*root, {1280, 720}, batch);
    ASSERT_EQ(batch.sdfShapes.size(), 1u);
    EXPECT_EQ(batch.sdfShapes[0], glm::vec4(80.0f, 40.0f, 10.0f, 1.5f));
    EXPECT_EQ(batch.sdfBorders[0], glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));
}

// -- ui_demo.scene -----------------------------------------------------------------

/// The demo scene carries the UI-3 visual demos as siblings of the hud panel:
/// an SDF rounded/bordered panel, a nine-slice panel, and an opacity+fade
/// panel (the pinned hud-panel subtree is untouched).
TEST_F(UI3, UiDemoSceneCarriesVisualDemos) {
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

    auto* visuals = dynamic_cast<Panel*>(scenes.currentScene()->findChild("visuals-panel", true));
    ASSERT_NE(visuals, nullptr);
    ASSERT_TRUE(visuals->styleOverride.has_value());
    EXPECT_FLOAT_EQ(visuals->styleOverride->cornerRadius, 14.0f);
    EXPECT_FLOAT_EQ(visuals->styleOverride->borderWidth, 2.0f);
    EXPECT_EQ(visuals->styleOverride->borderColor, glm::vec4(0.42f, 0.65f, 0.87f, 1.0f));
    EXPECT_TRUE(visuals->styleOverride->texturePath.empty());

    auto* sliced = dynamic_cast<Panel*>(scenes.currentScene()->findChild("nineslice-panel", true));
    ASSERT_NE(sliced, nullptr);
    ASSERT_TRUE(sliced->styleOverride.has_value());
    EXPECT_EQ(sliced->styleOverride->texturePath, "textures/ui_panel_slice.png");
    EXPECT_EQ(sliced->styleOverride->sliceInsets, glm::vec4(16.0f, 16.0f, 16.0f, 16.0f));

    auto* faded = dynamic_cast<Panel*>(scenes.currentScene()->findChild("fade-panel", true));
    ASSERT_NE(faded, nullptr);
    EXPECT_FLOAT_EQ(faded->opacity, 0.65f);
    EXPECT_FLOAT_EQ(faded->hoverFadeSeconds, 0.3f);

    scenes.shutdown();
    EXPECT_EQ(scenes.currentScene(), nullptr);
}

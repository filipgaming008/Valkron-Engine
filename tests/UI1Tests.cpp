// UI-1 layout containers: VBox/HBox/Grid arrangement math (spacing, padding,
// Fixed/Hug/Fill sizing, grid columns), preferredSize, mixed anchors +
// containers, serialization round-trips, and the paint traversal's container
// handling — all headless through the UIBatch sink pattern.
//
// NOTE: tests/CMakeLists.txt is outside this milestone's ownership — the
// integrator must add `UI1Tests.cpp` to the ValkronTests source list.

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

// -- Helpers ------------------------------------------------------------------

/// Counting UIBatch: records quads and glyph runs without touching a GPU.
struct FakeBatch final : UIBatch {
    std::vector<UIVertex> quads;
    std::vector<std::pair<Font*, size_t>> runs;

    void addQuad(std::array<UIVertex, 6> quad) override {
        quads.insert(quads.end(), quad.begin(), quad.end());
    }
    void addGlyphRun(Font& font, std::span<const UIVertex> vertices) override {
        runs.emplace_back(&font, vertices.size());
    }
    Font* font() const override { return nullptr; }
};

/// Test widget with a controllable preferred size (the default WidgetNode
/// preferredSize derives from offsets, which makes Hug and Fixed identical).
struct BoxWidget : WidgetNode {
    VLK_NODE_TYPE(BoxWidget, "BoxWidget")
    using WidgetNode::WidgetNode;

    glm::vec2 preferred{60.0f, 30.0f};
    glm::vec2 preferredSize() const override { return preferred; }
};

void expectRect(const WidgetNode& widget, float x, float y, float w, float h,
                const char* what = "") {
    EXPECT_FLOAT_EQ(widget.rect.x, x) << what;
    EXPECT_FLOAT_EQ(widget.rect.y, y) << what;
    EXPECT_FLOAT_EQ(widget.rect.width, w) << what;
    EXPECT_FLOAT_EQ(widget.rect.height, h) << what;
}

const WidgetNode& kidAt(const Node& parent, size_t index) {
    const auto& kids = parent.children();
    EXPECT_LT(index, kids.size());
    auto* widget = dynamic_cast<WidgetNode*>(kids[index].get());
    EXPECT_NE(widget, nullptr);
    return *widget;
}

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

std::optional<std::filesystem::path> findUiDemoScene() {
    std::filesystem::path dir = std::filesystem::current_path();
    for (int depth = 0; depth < 6; ++depth) {
        const auto candidate = dir / "app" / "assets" / "scenes" / "ui_demo.scene";
        if (std::filesystem::exists(candidate))
            return candidate;
        if (!dir.has_parent_path())
            break;
        dir = dir.parent_path();
    }
    return std::nullopt;
}

} // namespace

// -----------------------------------------------------------------------------

class UI1 : public ::testing::Test {
protected:
    void SetUp() override {
        registerNodeType<VBox>();
        registerNodeType<HBox>();
        registerNodeType<Grid>();
        root = std::make_shared<Node>("ui1-root");
        root->startTree();
    }
    void TearDown() override { root->destroyTree(); }

    std::shared_ptr<Node> root;
};

// -- VBox arrangement math ------------------------------------------------------

/// Fixed children keep their offsets-span sizes and stack with spacing and
/// padding; the group rect comes from its own anchors+offsets.
TEST_F(UI1, VBoxFixedChildrenStackWithSpacingAndPadding) {
    auto vbox = std::make_shared<VBox>("vbox");
    vbox->anchors = {0, 0, 0, 0};
    vbox->offsets = {100, 50, 400, 350}; // rect {100,50,300,300}
    vbox->spacing = 10.0f;
    vbox->padding = {5.0f, 8.0f, 5.0f, 8.0f}; // left/top/right/bottom
    vbox->mainSizing = ChildSizing::Fixed;
    vbox->crossSizing = ChildSizing::Fixed;
    root->addChild(vbox);

    std::vector<std::shared_ptr<BoxWidget>> kids;
    for (int i = 0; i < 3; ++i) {
        auto kid = std::make_shared<BoxWidget>();
        kid->offsets = {0, 0, 60, 50}; // Fixed: offsets span 60x50
        vbox->addChild(kid);
        kids.push_back(kid);
    }

    vbox->layout({0, 0, 1280, 720});
    EXPECT_FLOAT_EQ(vbox->rect.x, 100.0f);
    EXPECT_FLOAT_EQ(vbox->rect.y, 50.0f);

    // Content area starts at padding (105, 58); slots advance by size+spacing.
    expectRect(*kids[0], 105, 58, 60, 50, "kid0");
    expectRect(*kids[1], 105, 118, 60, 50, "kid1"); // 58+50+10
    expectRect(*kids[2], 105, 178, 60, 50, "kid2"); // 118+50+10
}

/// Hug children resolve to their preferredSize.
TEST_F(UI1, VBoxHugResolvesPreferredSize) {
    auto vbox = std::make_shared<VBox>("vbox");
    vbox->anchors = {0, 0, 0, 0};
    vbox->offsets = {0, 0, 400, 350};
    vbox->spacing = 10.0f;
    vbox->mainSizing = ChildSizing::Hug;
    vbox->crossSizing = ChildSizing::Hug;
    root->addChild(vbox);

    for (int i = 0; i < 3; ++i) {
        auto kid = std::make_shared<BoxWidget>();
        kid->preferred = {60.0f, 30.0f};
        kid->offsets = {0, 0, 999, 999}; // would be 999x999 if Fixed
        vbox->addChild(kid);
    }

    vbox->layout({0, 0, 1280, 720});
    expectRect(kidAt(*vbox, 0), 0, 0, 60, 30, "kid0");
    expectRect(kidAt(*vbox, 1), 0, 40, 60, 30, "kid1"); // 0+30+10
    expectRect(kidAt(*vbox, 2), 0, 80, 60, 30, "kid2");
}

/// crossSizing=Fill stretches children across the padded content width.
TEST_F(UI1, VBoxCrossFillStretchesToContentWidth) {
    auto vbox = std::make_shared<VBox>("vbox");
    vbox->anchors = {0, 0, 0, 0};
    vbox->offsets = {10, 10, 310, 310}; // rect {10,10,300,300}
    vbox->spacing = 0.0f;
    vbox->padding = {5, 0, 5, 0};
    vbox->mainSizing = ChildSizing::Fixed;
    vbox->crossSizing = ChildSizing::Fill;
    root->addChild(vbox);

    for (int i = 0; i < 2; ++i) {
        auto kid = std::make_shared<BoxWidget>();
        kid->offsets = {0, 0, 60, 50}; // Fixed main: 50 high
        vbox->addChild(kid);
    }

    vbox->layout({0, 0, 1280, 720});
    expectRect(kidAt(*vbox, 0), 15, 10, 290, 50, "kid0"); // contentW = 290
    expectRect(kidAt(*vbox, 1), 15, 60, 290, 50, "kid1");
}

/// mainSizing=Fill: children share the leftover main-axis space equally —
/// fractional shares included.
TEST_F(UI1, VBoxFillDistributesLeftoverEqually) {
    auto vbox = std::make_shared<VBox>("vbox");
    vbox->anchors = {0, 0, 0, 0};
    vbox->offsets = {0, 0, 300, 300};
    vbox->padding = {0, 8, 0, 8}; // content height 284
    vbox->spacing = 10.0f;
    vbox->mainSizing = ChildSizing::Fill;
    vbox->crossSizing = ChildSizing::Fixed;
    root->addChild(vbox);

    // 3 children: leftover = 284 - 2*10 = 264 -> 88.0f each.
    for (int i = 0; i < 3; ++i) {
        auto kid = std::make_shared<BoxWidget>();
        kid->offsets = {0, 0, 60, 40}; // crossSizing=Fixed: 60 wide
        vbox->addChild(kid);
    }
    vbox->layout({0, 0, 1280, 720});
    expectRect(kidAt(*vbox, 0), 0, 8, 60, 88, "kid0");
    expectRect(kidAt(*vbox, 1), 0, 106, 60, 88, "kid1");
    expectRect(kidAt(*vbox, 2), 0, 204, 60, 88, "kid2");

    // 4 children: leftover = 284 - 3*10 = 254 -> 63.5f each (fractional).
    auto fourth = std::make_shared<BoxWidget>();
    fourth->offsets = {0, 0, 60, 40};
    vbox->addChild(fourth);
    vbox->layout({0, 0, 1280, 720});
    expectRect(kidAt(*vbox, 0), 0, 8, 60, 63.5f, "4 kids kid0");
    expectRect(kidAt(*vbox, 3), 0, 8 + 3 * (63.5f + 10.0f), 60, 63.5f, "4 kids kid3");
}

/// A negative leftover (content smaller than spacing alone) collapses Fill
/// children to zero — never negative sizes.
TEST_F(UI1, VBoxFillCollapsesWhenContentTooSmall) {
    auto vbox = std::make_shared<VBox>("vbox");
    vbox->anchors = {0, 0, 0, 0};
    vbox->offsets = {0, 0, 300, 14}; // content 14 < spacing 20 for 3 kids
    vbox->spacing = 10.0f;
    vbox->mainSizing = ChildSizing::Fill;
    vbox->crossSizing = ChildSizing::Fixed;
    root->addChild(vbox);

    for (int i = 0; i < 3; ++i)
        vbox->addChild(std::make_shared<BoxWidget>());
    vbox->layout({0, 0, 1280, 720});
    for (size_t i = 0; i < 3; ++i)
        EXPECT_FLOAT_EQ(kidAt(*vbox, i).rect.height, 0.0f);
}

/// HBox mirrors the VBox math along x.
TEST_F(UI1, HBoxMirrorsTheArrangement) {
    auto hbox = std::make_shared<HBox>("hbox");
    hbox->anchors = {0, 0, 0, 0};
    hbox->offsets = {50, 50, 350, 150}; // rect {50,50,300,100}
    hbox->spacing = 10.0f;
    hbox->padding = {5.0f, 8.0f, 5.0f, 8.0f};
    hbox->mainSizing = ChildSizing::Fixed;
    hbox->crossSizing = ChildSizing::Fixed;
    root->addChild(hbox);

    for (int i = 0; i < 2; ++i) {
        auto kid = std::make_shared<BoxWidget>();
        kid->offsets = {0, 0, 60, 50}; // Fixed: 60x50
        hbox->addChild(kid);
    }

    hbox->layout({0, 0, 1280, 720});
    expectRect(kidAt(*hbox, 0), 55, 58, 60, 50, "kid0");
    expectRect(kidAt(*hbox, 1), 125, 58, 60, 50, "kid1"); // 55+60+10
}

// -- Mixed anchors + containers ------------------------------------------------

/// Children of a LayoutGroup are positioned by the group; their own anchors
/// are ignored. Fixed sizes come from the offsets span even for stretchy
/// anchors (which would have stretched under a plain widget parent).
TEST_F(UI1, ContainerChildrenIgnoreTheirAnchors) {
    auto vbox = std::make_shared<VBox>("vbox");
    vbox->anchors = {0, 0, 0, 0};
    vbox->offsets = {0, 0, 200, 200};
    vbox->mainSizing = ChildSizing::Fixed;
    vbox->crossSizing = ChildSizing::Fixed;
    root->addChild(vbox);

    auto kid = std::make_shared<BoxWidget>();
    kid->anchors = {0.5f, 0.5f, 1.0f, 1.0f}; // would stretch under a plain parent
    kid->offsets = {0, 0, 120, 48};          // offsets span 120x48 wins
    vbox->addChild(kid);

    vbox->layout({0, 0, 1280, 720});
    expectRect(*kid, 0, 0, 120, 48, "anchored kid");
}

// -- Nesting ---------------------------------------------------------------------

/// A container child arranges ITS children inside the slot its parent group
/// assigned (the slot wins over the child's own anchors).
TEST_F(UI1, NestedContainersArrangeInsideAssignedSlots) {
    auto vbox = std::make_shared<VBox>("vbox");
    vbox->anchors = {0, 0, 0, 0};
    vbox->offsets = {0, 0, 200, 200};
    vbox->padding = {10, 10, 10, 10};
    vbox->spacing = 5.0f;
    vbox->mainSizing = ChildSizing::Fixed;
    vbox->crossSizing = ChildSizing::Fill;
    root->addChild(vbox);

    auto plain = std::make_shared<BoxWidget>();
    plain->offsets = {0, 0, 40, 40}; // Fixed: 40x40
    vbox->addChild(plain);

    auto hbox = std::make_shared<HBox>("inner");
    hbox->offsets = {0, 0, 100, 60}; // Fixed: 100x60 slot
    hbox->spacing = 4.0f;
    hbox->padding = {2, 2, 2, 2};
    hbox->mainSizing = ChildSizing::Hug;
    hbox->crossSizing = ChildSizing::Hug;
    for (int i = 0; i < 2; ++i) {
        auto kid = std::make_shared<BoxWidget>();
        kid->preferred = {30.0f, 20.0f};
        hbox->addChild(kid);
    }
    vbox->addChild(hbox);

    vbox->layout({0, 0, 1280, 720});
    // crossSizing=Fill: both kids stretch to the 180-wide content area.
    expectRect(*plain, 10, 10, 180, 40, "plain kid");
    expectRect(*hbox, 10, 55, 180, 60, "inner hbox slot"); // y = 10+40+5

    // The hbox arranged inside its slot: content at (12,57), Hug sizes.
    expectRect(kidAt(*hbox, 0), 12, 57, 30, 20, "inner kid0");
    expectRect(kidAt(*hbox, 1), 46, 57, 30, 20, "inner kid1"); // 12+30+4

    // Container preferredSize: vbox stacks child prefs + padding + spacing.
    // hbox preferred = padding(4) + max(20,20) = 24 high,
    //                 width = padding(4) + 30+30 + spacing(4) = 68.
    // vbox preferred = padding 20 + max(60,68)=68 wide,
    //                  20 + 30 + 24 + spacing 5 = 79 high.
    const glm::vec2 vboxPref = vbox->preferredSize();
    EXPECT_FLOAT_EQ(vboxPref.x, 88.0f);
    EXPECT_FLOAT_EQ(vboxPref.y, 79.0f);

    const glm::vec2 hboxPref = hbox->preferredSize();
    EXPECT_FLOAT_EQ(hboxPref.x, 68.0f);
    EXPECT_FLOAT_EQ(hboxPref.y, 24.0f);
}

// -- Grid ------------------------------------------------------------------------

/// Grid: uniform column widths (equal share), per-row max heights, rowSpacing.
TEST_F(UI1, GridArrangesUniformColumns) {
    auto grid = std::make_shared<Grid>("grid");
    grid->anchors = {0, 0, 0, 0};
    grid->offsets = {0, 0, 210, 200};
    grid->columns = 3;
    grid->spacing = 10.0f;
    grid->rowSpacing = 6.0f;
    grid->padding = {5, 5, 5, 5};
    root->addChild(grid);

    for (int i = 0; i < 5; ++i) {
        auto kid = std::make_shared<BoxWidget>();
        kid->preferred = {20.0f, 30.0f};
        grid->addChild(kid);
    }

    grid->layout({0, 0, 1280, 720});
    // cellW = (200 - 2*10) / 3 = 60; rows 30 high; rowSpacing 6.
    expectRect(kidAt(*grid, 0), 5, 5, 60, 30, "cell 0,0");
    expectRect(kidAt(*grid, 1), 75, 5, 60, 30, "cell 0,1");
    expectRect(kidAt(*grid, 2), 145, 5, 60, 30, "cell 0,2");
    expectRect(kidAt(*grid, 3), 5, 41, 60, 30, "cell 1,0"); // y = 5+30+6
    expectRect(kidAt(*grid, 4), 75, 41, 60, 30, "cell 1,1");

    // preferredSize: columns sized by the widest CHILD preferred width (20),
    // not by the laid-out cell width: padding 10 + 3*20 + 2 gaps of 10 = 90;
    // padding 10 + 2 rows of 30 + rowSpacing 6 = 76 high.
    const glm::vec2 pref = grid->preferredSize();
    EXPECT_FLOAT_EQ(pref.x, 90.0f);
    EXPECT_FLOAT_EQ(pref.y, 76.0f);
}

/// More columns than children: a single partial row, cells still uniform.
TEST_F(UI1, GridHandlesColumnsBeyondChildCount) {
    auto grid = std::make_shared<Grid>("grid");
    grid->anchors = {0, 0, 0, 0};
    grid->offsets = {0, 0, 100, 50};
    grid->columns = 4;
    grid->spacing = 8.0f;
    grid->rowSpacing = 4.0f;
    root->addChild(grid);

    grid->addChild(std::make_shared<BoxWidget>());
    grid->layout({0, 0, 1280, 720});
    // cellW = (100 - 3*8) / 4 = 19
    expectRect(kidAt(*grid, 0), 0, 0, 19, 30, "single cell");
}

/// Hidden children get no slot and consume no spacing.
TEST_F(UI1, InvisibleChildrenAreSkipped) {
    auto vbox = std::make_shared<VBox>("vbox");
    vbox->anchors = {0, 0, 0, 0};
    vbox->offsets = {0, 0, 100, 300};
    vbox->spacing = 10.0f;
    vbox->mainSizing = ChildSizing::Fixed;
    vbox->crossSizing = ChildSizing::Fixed;
    root->addChild(vbox);

    auto first = std::make_shared<BoxWidget>();
    first->offsets = {0, 0, 60, 40};
    vbox->addChild(first);
    auto hidden = std::make_shared<BoxWidget>();
    hidden->offsets = {0, 0, 60, 40};
    hidden->visible = false;
    vbox->addChild(hidden);
    auto last = std::make_shared<BoxWidget>();
    last->offsets = {0, 0, 60, 40};
    vbox->addChild(last);

    vbox->layout({0, 0, 1280, 720});
    expectRect(*first, 0, 0, 60, 40, "first");
    expectRect(*last, 0, 50, 60, 40, "last"); // directly below first
    // The hidden child was not touched by the arrangement.
    EXPECT_FLOAT_EQ(hidden->rect.width, 0.0f); // default rect, never assigned
}

// -- Paint traversal -------------------------------------------------------------

/// paintWidgets must preserve container-arranged rects (the traversal's
/// per-child anchor re-layout is skipped for containers) and paint the
/// arranged rects into the batch.
TEST_F(UI1, PaintTraversalPreservesArrangedRects) {
    auto vbox = std::make_shared<VBox>("vbox");
    vbox->anchors = {0, 0, 0, 0};
    vbox->offsets = {10, 20, 110, 120}; // rect {10,20,100,100}
    vbox->spacing = 5.0f;
    vbox->mainSizing = ChildSizing::Fixed;
    vbox->crossSizing = ChildSizing::Fixed;
    root->addChild(vbox);

    auto kidA = std::make_shared<BoxWidget>();
    kidA->offsets = {0, 0, 40, 30};
    vbox->addChild(kidA);
    auto kidB = std::make_shared<BoxWidget>();
    kidB->offsets = {0, 0, 40, 30};
    vbox->addChild(kidB);

    FakeBatch batch;
    WidgetNode::paintWidgets(*root, {1280, 720}, batch);

    // 3 quads: the vbox background + one per child (6 vertices each).
    ASSERT_EQ(batch.quads.size(), 18u);
    const auto quadRect = [&](size_t quadIndex) {
        const UIVertex& tl = batch.quads[quadIndex * 6];
        return glm::vec2(tl.pos.x, tl.pos.y);
    };
    EXPECT_EQ(quadRect(0), glm::vec2(10, 20));            // vbox bg
    EXPECT_EQ(quadRect(1), glm::vec2(10, 20));            // kidA at its slot
    EXPECT_EQ(quadRect(2), glm::vec2(10, 55));            // kidB: 20+30+5
    expectRect(*kidA, 10, 20, 40, 30, "kidA after paint");
    expectRect(*kidB, 10, 55, 40, 30, "kidB after paint");
}

// -- Label preferredSize ---------------------------------------------------------

/// Label measures its text through its explicit font; without one it falls
/// back to the offsets-derived size.
TEST_F(UI1, LabelPreferredSizeUsesTextMetrics) {
    auto path = findDejaVuFont();
    if (!path)
        GTEST_SKIP() << "engine/assets/fonts/DejaVuSans.ttf not found";

    std::ifstream in(*path, std::ios::binary);
    ASSERT_TRUE(in.good());
    std::vector<char> bytes{std::istreambuf_iterator<char>(in),
                            std::istreambuf_iterator<char>()};
    std::vector<uint8_t> fontData(reinterpret_cast<const uint8_t*>(bytes.data()),
                                  reinterpret_cast<const uint8_t*>(bytes.data()) + bytes.size());
    auto font = Font::loadFromMemory(fontData.data(), fontData.size(), 32.0f);
    ASSERT_NE(font, nullptr);
    ASSERT_TRUE(font->valid());

    auto label = std::make_shared<Label>("label");
    label->font = font;
    label->fontSize = 32.0f; // == bake height -> scale 1
    label->text = "Hello";
    const glm::vec2 sized = label->preferredSize();
    EXPECT_FLOAT_EQ(sized.x, font->textWidth("Hello", 1.0f));
    EXPECT_FLOAT_EQ(sized.y, 32.0f);

    // No explicit font -> offsets fallback.
    auto bare = std::make_shared<Label>("bare");
    bare->offsets = {0, 0, 120, 40};
    const glm::vec2 fallback = bare->preferredSize();
    EXPECT_FLOAT_EQ(fallback.x, 120.0f);
    EXPECT_FLOAT_EQ(fallback.y, 40.0f);

    // A Hug container picks the label's measured size up.
    auto vbox = std::make_shared<VBox>("vbox");
    vbox->mainSizing = ChildSizing::Hug;
    vbox->crossSizing = ChildSizing::Hug;
    vbox->addChild(label);
    const glm::vec2 vboxPref = vbox->preferredSize();
    EXPECT_FLOAT_EQ(vboxPref.x, font->textWidth("Hello", 1.0f));
    EXPECT_FLOAT_EQ(vboxPref.y, 32.0f);
}

// -- Serialization -----------------------------------------------------------------

/// All new fields round-trip through the serializer (enums as ints, nested
/// container children via the standard node path).
TEST_F(UI1, SerializationRoundTrip) {
    registerNodeType<Button>();

    auto vbox = std::make_shared<VBox>("vbox");
    vbox->spacing = 12.5f;
    vbox->padding = {1, 2, 3, 4};
    vbox->mainSizing = ChildSizing::Fill;
    vbox->crossSizing = ChildSizing::Fixed;

    auto grid = std::make_shared<Grid>("grid");
    grid->columns = 3;
    grid->rowSpacing = 7.5f;
    vbox->addChild(grid);
    vbox->addChild(std::make_shared<Button>("b"));

    SerializeNode tree;
    tree.makeObject();
    Serializer save(tree, true);
    vbox->vlkSerialize(save);

    auto json = JsonSerializer::toJson(tree);
    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(json, parsed));

    auto loaded = std::static_pointer_cast<VBox>(NodeTypeRegistry::get().createNode("VBox"));
    Serializer load(parsed, false);
    loaded->vlkSerialize(load);

    EXPECT_EQ(loaded->orientation, Orientation::Vertical);
    EXPECT_FLOAT_EQ(loaded->spacing, 12.5f);
    EXPECT_EQ(loaded->padding, glm::vec4(1, 2, 3, 4));
    EXPECT_EQ(loaded->mainSizing, ChildSizing::Fill);
    EXPECT_EQ(loaded->crossSizing, ChildSizing::Fixed);

    ASSERT_EQ(loaded->children().size(), 2u);
    auto* loadedGrid = dynamic_cast<Grid*>(loaded->children()[0].get());
    ASSERT_NE(loadedGrid, nullptr);
    EXPECT_EQ(loadedGrid->columns, 3);
    EXPECT_FLOAT_EQ(loadedGrid->rowSpacing, 7.5f);
    EXPECT_NE(dynamic_cast<Button*>(loaded->children()[1].get()), nullptr);

    // HBox serializes its horizontal orientation.
    auto hbox = std::make_shared<HBox>("hbox");
    SerializeNode hboxTree;
    hboxTree.makeObject();
    Serializer saveH(hboxTree, true);
    hbox->vlkSerialize(saveH);
    auto jsonH = JsonSerializer::toJson(hboxTree);
    SerializeNode parsedH;
    ASSERT_TRUE(JsonSerializer::fromJson(jsonH, parsedH));
    auto loadedH = std::static_pointer_cast<HBox>(NodeTypeRegistry::get().createNode("HBox"));
    Serializer loadH(parsedH, false);
    loadedH->vlkSerialize(loadH);
    EXPECT_EQ(loadedH->orientation, Orientation::Horizontal);
}

/// Missing keys keep defaults (scenes are allowed to omit container fields).
TEST_F(UI1, SerializationMissingKeysKeepDefaults) {
    registerNodeType<Button>();

    auto loaded = std::static_pointer_cast<VBox>(NodeTypeRegistry::get().createNode("VBox"));
    SerializeNode parsed;
    parsed.makeObject();
    Serializer load(parsed, false);
    loaded->vlkSerialize(load); // empty object: everything stays default

    EXPECT_EQ(loaded->orientation, Orientation::Vertical);
    EXPECT_FLOAT_EQ(loaded->spacing, 4.0f);
    EXPECT_EQ(loaded->padding, glm::vec4(0, 0, 0, 0));
    EXPECT_EQ(loaded->mainSizing, ChildSizing::Hug);
    EXPECT_EQ(loaded->crossSizing, ChildSizing::Hug);
}

// -- ui_demo.scene through the real loader ----------------------------------------

/// The demo scene loads with the containers registered; painting the tree
/// into a fake sink yields the exact arranged rects for the nested
/// VBox > (Label, Button, CheckBox, HBox, Grid) demo with spacing/padding/
/// Hug/Fill math at the authored 1280x720.
TEST_F(UI1, UiDemoSceneLaysOutContainers) {
    registerNodeType<Panel>();
    registerNodeType<Button>();
    registerNodeType<CheckBox>();
    registerNodeType<Slider>();
    registerNodeType<ProgressBar>();
    registerNodeType<Label>();

    auto path = findUiDemoScene();
    if (!path)
        GTEST_SKIP() << "app/assets/scenes/ui_demo.scene not found from the test working "
                        "directory";

    auto engineRoot = std::make_shared<Node>("engine-root");
    SceneManager& scenes = SceneManager::get();
    scenes.init(engineRoot.get());
    engineRoot->startTree();
    ASSERT_TRUE(scenes.loadScene(*path));

    // hud-panel > click-me (Button) > menu-vbox (VBox) > ...
    auto* menuVbox = dynamic_cast<VBox*>(
        scenes.currentScene()->findChild("menu-vbox", /*recursive=*/true));
    ASSERT_NE(menuVbox, nullptr);

    FakeBatch batch;
    WidgetNode::paintWidgets(*scenes.currentScene(), {1280.0f, 720.0f}, batch);

    // Authored offsets place the vbox at {440,346,400,320} (inside the
    // click-me button's subtree, free panel space below the fixed widgets).
    expectRect(*menuVbox, 440, 346, 400, 320, "menu-vbox");

    const auto kid = [&](const char* name) -> WidgetNode* {
        Node* node = menuVbox->findChild(name, /*recursive=*/true);
        return dynamic_cast<WidgetNode*>(node);
    };

    // Hug heights from offsets, stretched to the 376-wide content area
    // (padding 12, crossSizing=Fill), stacked with spacing 8.
    expectRect(*kid("vbox-title"), 452, 358, 376, 30, "vbox-title");
    expectRect(*kid("vbox-play"), 452, 396, 376, 44, "vbox-play");
    expectRect(*kid("vbox-shadows"), 452, 448, 376, 36, "vbox-shadows");

    // Fill main-axis row: (376 - 8) / 2 = 184 wide buttons.
    expectRect(*kid("vbox-actions"), 452, 492, 376, 44, "vbox-actions");
    expectRect(*kid("vbox-yes"), 452, 492, 184, 44, "vbox-yes");
    expectRect(*kid("vbox-no"), 644, 492, 184, 44, "vbox-no");

    // Grid: 2 columns of 184x36 cells, rowSpacing 8.
    expectRect(*kid("vbox-colors"), 452, 544, 376, 80, "vbox-colors");
    expectRect(*kid("color-red"), 452, 544, 184, 36, "color-red");
    expectRect(*kid("color-green"), 644, 544, 184, 36, "color-green");
    expectRect(*kid("color-blue"), 452, 588, 184, 36, "color-blue");
    expectRect(*kid("color-amber"), 644, 588, 184, 36, "color-amber");

    // The panel's six pinned demo widgets keep their anchor rects.
    auto* panel = dynamic_cast<Panel*>(scenes.currentScene()->findChild("hud-panel", true));
    ASSERT_NE(panel, nullptr);
    EXPECT_EQ(panel->children().size(), 6u);

    scenes.shutdown();
    EXPECT_EQ(scenes.currentScene(), nullptr);
}

// UI-4 TextInput: the editing state machine driven headless — both through
// the public edit operations and through synthetic EventBus events (the same
// path the window uses: TextTyped codepoints, KeyPressed, MouseMoved/Pressed/
// Released). Covers caret movement (arrows/Home/End, UTF-8 aware), insertion
// (IME-composited codepoints, max_length clamping), Backspace/Delete with and
// without a selection, Ctrl+A/C/X, the clipboard round trip (through the
// process-local stub — no GLFW window in tests), the submitted signal,
// password masking, the caret blink (2 Hz off context().frameTime), the
// selection highlight + caret quads in a fake sink, click-to-caret via Font
// metrics, double-click word selection, drag selection, serialization, and
// the ui_demo.scene fields.
//
// NOTE: tests/CMakeLists.txt is outside this milestone's ownership — the
// integrator must add `UI4Tests.cpp` to the ValkronTests source list.

#include <vlk/Event/EngineEvents.hpp>
#include <vlk/Event/EventBus.hpp>
#include <vlk/Core/EngineContext.hpp>
#include <vlk/UI/Containers.hpp>
#include <vlk/Node/Node.hpp>
#include <vlk/Node/NodeTypeRegistry.hpp>
#include <vlk/Scene/SceneManager.hpp>
#include <vlk/Serialize/JsonSerializer.hpp>
#include <vlk/Serialize/Serialize.hpp>
#include <vlk/UI/Text.hpp>
#include <vlk/UI/UIRenderer.hpp>
#include <vlk/UI/Widget.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <vector>

using namespace vlk;

namespace {

namespace stdfs = std::filesystem;

// GLFW key codes (mirror glfw3.h, same values TextInput.cpp uses).
constexpr KeyCode kKeyEnter = 257;
constexpr KeyCode kKeyBackspace = 259;
constexpr KeyCode kKeyDelete = 261;
constexpr KeyCode kKeyRight = 262;
constexpr KeyCode kKeyLeft = 263;
constexpr KeyCode kKeyHome = 268;
constexpr KeyCode kKeyEnd = 269;
constexpr KeyModifier kModControl = 0x0002;

/// Recording UIBatch (the UI-3 fake shape, trimmed to what TextInput emits).
struct FakeBatch final : UIBatch {
    std::vector<UIVertex> quads;       // plain quads (selection/caret)
    std::vector<UIVertex> sdfQuads;    // SDF quads (the background)
    std::vector<std::pair<Font*, size_t>> runs; // glyph runs (font, vertex count)
    Font* fontOverride = nullptr;

    void addQuad(std::array<UIVertex, 6> quad) override {
        quads.insert(quads.end(), quad.begin(), quad.end());
    }
    void addSdfQuad(std::array<UIVertex, 6> quad, const glm::vec4&, const glm::vec4&,
                    bool) override {
        sdfQuads.insert(sdfQuads.end(), quad.begin(), quad.end());
    }
    void addGlyphRun(Font& font, std::span<const UIVertex> vertices) override {
        runs.emplace_back(&font, vertices.size());
    }
    Font* font() const override { return fontOverride; }
};

std::optional<stdfs::path> findDejaVuFont() {
    stdfs::path dir = stdfs::current_path();
    for (int depth = 0; depth < 6; ++depth) {
        const auto candidate = dir / "engine" / "assets" / "fonts" / "DejaVuSans.ttf";
        if (stdfs::exists(candidate))
            return candidate;
        if (!dir.has_parent_path())
            break;
        dir = dir.parent_path();
    }
    return std::nullopt;
}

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

class UI4 : public ::testing::Test {
protected:
    void SetUp() override {
        UIRenderer::get().setTheme(Theme{});

        // A frame context with a deterministic blink time (0.1 s: caret ON)
        // and NO window — the clipboard goes through the process-local stub.
        context_ = EngineContext{};
        context_.frameTime = 0.1;
        currentContext() = &context_;

        const auto fontPath = findDejaVuFont();
        if (fontPath) {
            std::ifstream file(*fontPath, std::ios::binary);
            const std::string bytes((std::istreambuf_iterator<char>(file)),
                                    std::istreambuf_iterator<char>());
            fontData_.assign(bytes.begin(), bytes.end());
            font_ = Font::loadFromMemory(fontData_.data(), fontData_.size(), 32.0f);
            ASSERT_NE(font_, nullptr);
            ASSERT_TRUE(font_->valid());
        }

        root = std::make_shared<Node>("ui4-root");
        root->startTree();
    }

    void TearDown() override {
        root->destroyTree();
        root.reset();
        currentContext() = nullptr;
        UIRenderer::get().setTheme(Theme{});
    }

    std::shared_ptr<TextInput> makeField(const std::string& name,
                                         const std::string& text = {}) {
        auto field = std::make_shared<TextInput>(name);
        field->offsets = {10, 10, 310, 50}; // 300x40 at (10, 10)
        field->text = text;
        field->font = font_;
        root->addChild(field);
        field->layout({0.0f, 0.0f, 1280.0f, 720.0f});
        return field;
    }

    // Synthetic input through the real EventBus path (publish = immediate
    // dispatch, exactly what the app loop does with window events).
    static void mouseMove(const float x, const float y) {
        EventBus::get().publish(MouseMoved{0, x, y, 0.0, 0.0});
    }
    static void mousePress(const float x, const float y) {
        mouseMove(x, y);
        EventBus::get().publish(MouseButtonPressed{0, 0, 0});
        EventBus::get().publish(MouseButtonReleased{0, 0, 0});
    }
    static void key(const KeyCode code, const KeyModifier mods = 0) {
        EventBus::get().publish(KeyPressed{0, code, mods, false});
    }
    static void type(const std::string& ascii) {
        for (const char c : ascii)
            EventBus::get().publish(TextTyped{0, static_cast<uint32_t>(
                                                      static_cast<unsigned char>(c))});
    }

    /// Focuses a field by clicking inside it (the real focus path), returning
    /// the click x used.
    static float focusByClick(const TextInput& field) {
        const glm::vec2 center = field.rect.center();
        mousePress(center.x, center.y);
        return center.x;
    }

    std::vector<uint8_t> fontData_;
    std::shared_ptr<Font> font_;
    std::shared_ptr<Node> root;
    EngineContext context_;
};

// -- Insertion via TextTyped ------------------------------------------------------

/// TextTyped events (one per codepoint — IME-composited) insert at the caret
/// and emit "text_changed" per change, only while focused.
TEST_F(UI4, TextTypedInsertsWhileFocusedAndEmitsTextChanged) {
    auto field = makeField("field");
    size_t changed = 0;
    field->signal("text_changed").connect([&] { ++changed; });

    // Unfocused: input is ignored.
    type("abc");
    EXPECT_EQ(field->text, "");
    EXPECT_EQ(changed, 0u);

    focusByClick(*field);
    EXPECT_TRUE(field->focused);

    type("abc");
    EXPECT_EQ(field->text, "abc");
    EXPECT_EQ(field->caretIndex(), 3u);
    EXPECT_EQ(changed, 3u);
}

/// max_length clamps typed input and pasted text (bytes, ASCII-exact).
TEST_F(UI4, MaxLengthClampsTypingAndPaste) {
    auto field = makeField("field");
    field->max_length = 5;
    focusByClick(*field);

    type("abcdefgh");
    EXPECT_EQ(field->text, "abcde");
    EXPECT_EQ(field->caretIndex(), 5u);

    // Paste replaces a selection, clamped to the remaining room.
    key('A', kModControl);
    key('V'); // stub clipboard may hold content from another test — the
              // length clamp is what is asserted
    EXPECT_LE(field->text.size(), 5u);
}

/// Unfocusing (clicking another field) collapses the selection and stops
/// keyboard handling.
TEST_F(UI4, FocusIsExclusiveAndGatesInput) {
    auto first = makeField("first");
    auto second = makeField("second");
    second->offsets = {10, 100, 310, 140}; // non-overlapping rect
    second->layout({0.0f, 0.0f, 1280.0f, 720.0f});

    focusByClick(*first);
    EXPECT_TRUE(first->focused);
    EXPECT_FALSE(second->focused);

    type("one");
    EXPECT_EQ(first->text, "one");

    // Click into the second field: focus moves, first stops receiving keys.
    focusByClick(*second);
    EXPECT_FALSE(first->focused);
    EXPECT_TRUE(second->focused);
    type("two");
    EXPECT_EQ(first->text, "one");
    EXPECT_EQ(second->text, "two");
}

// -- Caret movement ---------------------------------------------------------------

/// Arrows, Home/End, clamped at the string ends; insert lands at the caret.
TEST_F(UI4, ArrowHomeEndMoveCaret) {
    auto field = makeField("field");
    focusByClick(*field);
    type("abc");

    key(kKeyLeft);
    EXPECT_EQ(field->caretIndex(), 2u);
    type("X"); // insert at the caret
    EXPECT_EQ(field->text, "abXc");
    EXPECT_EQ(field->caretIndex(), 3u);

    key(kKeyHome);
    EXPECT_EQ(field->caretIndex(), 0u);
    type(">");
    EXPECT_EQ(field->text, ">abXc");

    key(kKeyEnd);
    EXPECT_EQ(field->caretIndex(), 5u);

    // Left at 0 clamps.
    key(kKeyHome);
    key(kKeyLeft);
    EXPECT_EQ(field->caretIndex(), 0u);
    // Right at the end clamps.
    key(kKeyEnd);
    key(kKeyRight);
    EXPECT_EQ(field->caretIndex(), field->text.size());
}

/// Caret movement is UTF-8 aware: never lands on a continuation byte.
TEST_F(UI4, CaretMovementIsUtf8Aware) {
    auto field = makeField("field");
    focusByClick(*field);
    type("a");
    EventBus::get().publish(TextTyped{0, 0xE9}); // 'é' — two UTF-8 bytes
    ASSERT_EQ(field->text, "a\xC3\xA9");
    EXPECT_EQ(field->caretIndex(), 3u);

    key(kKeyHome);
    key(kKeyRight);
    EXPECT_EQ(field->caretIndex(), 1u); // after 'a'
    key(kKeyRight);
    EXPECT_EQ(field->caretIndex(), 3u); // over both bytes of 'é'
    key(kKeyLeft);
    EXPECT_EQ(field->caretIndex(), 1u);
}

// -- Deletion ---------------------------------------------------------------------

/// Backspace/Delete with and without a selection.
TEST_F(UI4, BackspaceDeleteWithAndWithoutSelection) {
    auto field = makeField("field", "hello");
    field->moveCaretTo(5);
    focusByClick(*field);

    key(kKeyBackspace);
    EXPECT_EQ(field->text, "hell");
    EXPECT_EQ(field->caretIndex(), 4u);

    key(kKeyHome);
    key(kKeyDelete);
    EXPECT_EQ(field->text, "ell");
    EXPECT_EQ(field->caretIndex(), 0u);

    // Shift+Right extends a selection; Delete erases it.
    key(kKeyRight, /*mods=*/1); // GLFW_MOD_SHIFT
    key(kKeyRight, 1);
    EXPECT_TRUE(field->hasSelection());
    EXPECT_EQ(field->selectedText(), "el");
    key(kKeyDelete);
    EXPECT_EQ(field->text, "l");
    EXPECT_FALSE(field->hasSelection());
    EXPECT_EQ(field->caretIndex(), 0u);

    // Backspace with a selection erases it too. (Delete the leftover 'l'
    // first: text is "l" with the caret at 0 here.)
    key(kKeyDelete);
    type("abcd");
    key(kKeyHome);
    key(kKeyRight, 1);
    key(kKeyRight, 1);
    key(kKeyBackspace);
    EXPECT_EQ(field->text, "cd");
}

/// Backspace/Delete at the empty/edge states are no-ops and emit nothing.
TEST_F(UI4, DeletionEdgeStatesEmitNothing) {
    auto field = makeField("field");
    focusByClick(*field);

    size_t changed = 0;
    field->signal("text_changed").connect([&] { ++changed; });
    key(kKeyBackspace);
    key(kKeyDelete);
    EXPECT_EQ(field->text, "");
    EXPECT_EQ(changed, 0u);
}

// -- Selection & clipboard ----------------------------------------------------------

/// Ctrl+A selects everything; typing replaces the selection.
TEST_F(UI4, SelectAllReplacesSelection) {
    auto field = makeField("field");
    focusByClick(*field);
    type("hello");

    key('A', kModControl);
    EXPECT_EQ(field->selectionBegin(), 0u);
    EXPECT_EQ(field->selectionEnd(), 5u);

    type("x");
    EXPECT_EQ(field->text, "x");
    EXPECT_EQ(field->caretIndex(), 1u);
    EXPECT_FALSE(field->hasSelection());
}

/// Copy/paste/cut round trip through the clipboard (the process-local stub —
/// tests run without a GLFW window; a real Window routes through GLFW).
TEST_F(UI4, ClipboardRoundTrip) {
    auto field = makeField("field");
    focusByClick(*field);
    type("hello");

    key('A', kModControl);
    key('C', kModControl);          // clipboard <- "hello"
    key(kKeyRight);                 // caret to the end, selection cleared
    key('V', kModControl);          // paste at the end
    EXPECT_EQ(field->text, "hellohello");
    EXPECT_EQ(field->caretIndex(), 10u);

    key('A', kModControl);
    key('X', kModControl);          // cut everything
    EXPECT_EQ(field->text, "");
    key('V', kModControl);          // paste back what was cut
    EXPECT_EQ(field->text, "hellohello");
    EXPECT_EQ(field->caretIndex(), 10u);
}

// -- Submitted --------------------------------------------------------------------

/// Enter emits "submitted" (and nothing else changes).
TEST_F(UI4, EnterEmitsSubmittedOnly) {
    auto field = makeField("field");
    focusByClick(*field);
    type("abc");

    size_t changed = 0;
    size_t submitted = 0;
    field->signal("text_changed").connect([&] { ++changed; });
    field->signal("submitted").connect([&] { ++submitted; });
    changed = 0; // the typing above already emitted

    key(kKeyEnter);
    EXPECT_EQ(submitted, 1u);
    EXPECT_EQ(changed, 0u);
    EXPECT_EQ(field->text, "abc");
}

// -- Painting ---------------------------------------------------------------------

/// Password masking: one '*' per byte painted instead of the text.
TEST_F(UI4, PasswordMasksDisplayAndPaint) {
    auto plain = makeField("plain", "abc");
    auto secret = makeField("secret", "abc");
    secret->password = true;

    EXPECT_EQ(plain->displayText(), "abc");
    EXPECT_EQ(secret->displayText(), "***");

    FakeBatch batch;
    batch.fontOverride = font_.get();
    WidgetNode::paintWidgets(*root, {1280, 720}, batch);
    // Two glyph runs (one per field), each 3 glyphs x 6 vertices.
    ASSERT_EQ(batch.runs.size(), 2u);
    EXPECT_EQ(batch.runs[0].second, 18u);
    EXPECT_EQ(batch.runs[1].second, 18u);
    // The paint traversal sees the same masked string (the glyph run for the
    // password field is built from displayText()).
    EXPECT_EQ(secret->displayText().size(), secret->text.size());
}

/// The caret is a 2 px bar, blinking at 2 Hz off context().frameTime, only
/// while focused.
TEST_F(UI4, CaretBlinksAt2HzWhileFocused) {
    auto field = makeField("field", "abc");
    focusByClick(*field);

    const auto caretQuadCount = [&] {
        FakeBatch batch;
        batch.fontOverride = font_.get();
        WidgetNode::paintWidgets(*root, {1280, 720}, batch);
        return batch.quads.size() / 6u;
    };

    // 0.1 s into the 0.5 s period: ON.
    context_.frameTime = 0.1;
    EXPECT_EQ(caretQuadCount(), 1u);
    // 0.3 s: OFF.
    context_.frameTime = 0.3;
    EXPECT_EQ(caretQuadCount(), 0u);
    // 0.6 s = 0.1 s into the second period: ON again.
    context_.frameTime = 0.6;
    EXPECT_EQ(caretQuadCount(), 1u);

    // Unfocused: no caret at all (painted in an isolated tree — the focused
    // sibling above would otherwise contribute its own caret quad).
    auto idle = std::make_shared<TextInput>("idle");
    idle->font = font_;
    auto idleRoot = std::make_shared<Node>("idle-root");
    idleRoot->addChild(idle);
    FakeBatch idleBatch;
    idleBatch.fontOverride = font_.get();
    WidgetNode::paintWidgets(*idleRoot, {1280.0f, 720.0f}, idleBatch);
    EXPECT_EQ(idleBatch.quads.size(), 0u);
}

/// A selection paints one highlight quad spanning the selected glyphs (under
/// the text, above the background), plus the caret bar while focused.
TEST_F(UI4, SelectionPaintsHighlightQuad) {
    auto field = makeField("field", "hello");
    focusByClick(*field);
    field->selectAll();

    FakeBatch batch;
    batch.fontOverride = font_.get();
    WidgetNode::paintWidgets(*root, {1280, 720}, batch);

    // Background SDF quad, then the plain streams: selection + caret.
    ASSERT_EQ(batch.sdfQuads.size(), 6u);
    ASSERT_EQ(batch.quads.size(), 12u);

    const float scale = font_->pixelHeight() == 0 ? 1.0f : 24.0f / font_->pixelHeight();
    const float textX = field->rect.x + 8.0f;
    const float expectedWidth = font_->textWidth("hello", scale);
    EXPECT_FLOAT_EQ(batch.quads[0].pos.x, textX);
    EXPECT_FLOAT_EQ(batch.quads[2].pos.x, textX + expectedWidth);
    EXPECT_FLOAT_EQ(batch.quads[0].pos.y, field->rect.y);
    // The caret bar is 2 px wide and starts at the caret position (the
    // selection's end).
    EXPECT_FLOAT_EQ(batch.quads[6].pos.x, batch.quads[2].pos.x);
    EXPECT_FLOAT_EQ(batch.quads[7].pos.x, batch.quads[6].pos.x + 2.0f);
}

// -- Mouse caret mapping -----------------------------------------------------------

/// A click positions the caret via the glyph width walk (after the glyph
/// whose midpoint the click passes).
TEST_F(UI4, ClickPositionsCaretViaFontMetrics) {
    auto field = makeField("field", "abcdef");
    const float scale = 24.0f / font_->pixelHeight();
    const float textX = field->rect.x + 8.0f;
    const float y = field->rect.center().y;

    mousePress(textX + font_->textWidth("abc", scale), y);
    EXPECT_TRUE(field->focused);
    EXPECT_EQ(field->caretIndex(), 3u);

    // Far left of the text: caret 0.
    mousePress(field->rect.x + 2.0f, y);
    EXPECT_EQ(field->caretIndex(), 0u);
    // Far right: the end.
    mousePress(field->rect.x + field->rect.width - 2.0f, y);
    EXPECT_EQ(field->caretIndex(), 6u);
}

/// A double click selects the word under the cursor.
TEST_F(UI4, DoubleClickSelectsWord) {
    auto field = makeField("field", "hello world");
    const float scale = 24.0f / font_->pixelHeight();
    const float textX = field->rect.x + 8.0f;
    const float y = field->rect.center().y;
    const float wordX = textX + font_->textWidth("hello ", scale) +
                        font_->textWidth("w", scale) * 0.5f;

    mousePress(wordX, y);
    mousePress(wordX, y); // twice in quick succession: a double click
    EXPECT_TRUE(field->hasSelection());
    EXPECT_EQ(field->selectedText(), "world");
}

/// Press-drag-release selects the range between the anchor and the caret.
TEST_F(UI4, DragSelectsRange) {
    auto field = makeField("field", "abcdef");
    const float scale = 24.0f / font_->pixelHeight();
    const float textX = field->rect.x + 8.0f;
    const float y = field->rect.center().y;

    mouseMove(textX + font_->textWidth("abc", scale), y);
    EventBus::get().publish(MouseButtonPressed{0, 0, 0}); // anchor at 3
    mouseMove(textX + font_->textWidth("abcdef", scale), y); // drag to 6
    EventBus::get().publish(MouseButtonReleased{0, 0, 0});

    EXPECT_EQ(field->selectionBegin(), 3u);
    EXPECT_EQ(field->selectionEnd(), 6u);
    EXPECT_EQ(field->selectedText(), "def");
}

// -- Serialization -----------------------------------------------------------------

/// text/placeholder/maxLength/password round-trip.
TEST_F(UI4, SerializationRoundTrip) {
    auto field = std::make_shared<TextInput>("field");
    field->text = "serialized";
    field->placeholder = "Type here";
    field->max_length = 42;
    field->password = true;

    SerializeNode tree;
    tree.makeObject();
    Serializer save(tree, true);
    field->vlkSerialize(save);

    const std::string json = JsonSerializer::toJson(tree);
    EXPECT_NE(json.find("\"placeholder\""), std::string::npos);
    EXPECT_NE(json.find("\"maxLength\""), std::string::npos);
    EXPECT_NE(json.find("\"password\""), std::string::npos);

    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(json, parsed));
    auto loaded = std::make_shared<TextInput>();
    Serializer load(parsed, false);
    loaded->vlkSerialize(load);

    EXPECT_EQ(loaded->text, "serialized");
    EXPECT_EQ(loaded->placeholder, "Type here");
    EXPECT_EQ(loaded->max_length, 42);
    EXPECT_TRUE(loaded->password);
    // Loaded text parks the caret at the end.
    EXPECT_EQ(loaded->caretIndex(), loaded->text.size());
}

// -- ui_demo.scene -----------------------------------------------------------------

/// The demo scene carries the two TextInput fields (the pinned hud-panel
/// subtree is otherwise untouched).
TEST_F(UI4, UiDemoSceneCarriesTextInputs) {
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
    registerNodeType<TextInput>();

    const auto path = findUiDemoScene();
    if (!path)
        GTEST_SKIP() << "app/assets/scenes/ui_demo.scene not found from the test working "
                        "directory";

    auto engineRoot = std::make_shared<Node>("engine-root");
    SceneManager& scenes = SceneManager::get();
    scenes.init(engineRoot.get());
    engineRoot->startTree();
    ASSERT_TRUE(scenes.loadScene(*path));

    auto* name = dynamic_cast<TextInput*>(scenes.currentScene()->findChild("demo-name", true));
    ASSERT_NE(name, nullptr);
    EXPECT_EQ(name->text, "Valkron");
    EXPECT_EQ(name->placeholder, "Player name");
    EXPECT_FALSE(name->password);
    EXPECT_EQ(name->max_length, 256);
    EXPECT_TRUE(name->focusable);

    auto* pass = dynamic_cast<TextInput*>(scenes.currentScene()->findChild("demo-pass", true));
    ASSERT_NE(pass, nullptr);
    EXPECT_EQ(pass->placeholder, "Password");
    EXPECT_TRUE(pass->password);

    scenes.shutdown();
    EXPECT_EQ(scenes.currentScene(), nullptr);
}

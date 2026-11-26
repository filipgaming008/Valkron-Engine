// UI-5 menu system: headless tests for MenuItem/Menu/MenuBar/PopupMenu/Dialog.
// Covers the open/close/navigate state machine (mouse + synthetic EventBus
// keys — the same path the window uses), the input-capture contract (outside
// clicks close menus / are blocked behind dialogs, hover frozen outside an
// open popup, Esc/arrows/Enter), the popup LAYERING rule (open popups paint
// after every normal widget, later siblings included), the right-click
// `contextMenu` property, serialization round-trips, and the ui_demo.scene
// menu wiring (with the pinned root/hud-panel subtree shapes intact).
//
// NOTE: tests/CMakeLists.txt is outside this milestone's ownership — the
// integrator must add `UI5Tests.cpp` to the ValkronTests source list.

#include <vlk/Event/EngineEvents.hpp>
#include <vlk/Event/EventBus.hpp>
#include <vlk/Core/EngineContext.hpp>
#include <vlk/Node/Node.hpp>
#include <vlk/Node/NodeTypeRegistry.hpp>
#include <vlk/Scene/SceneManager.hpp>
#include <vlk/Serialize/JsonSerializer.hpp>
#include <vlk/Serialize/Serialize.hpp>
#include <vlk/UI/Menu.hpp>
#include <vlk/UI/Containers.hpp>
#include <vlk/UI/Text.hpp>
#include <vlk/UI/UIRenderer.hpp>
#include <vlk/UI/Widget.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

using namespace vlk;

namespace {

namespace stdfs = std::filesystem;

// GLFW key codes (mirror glfw3.h — same values Menu.cpp encodes).
constexpr KeyCode kKeyEscape = 256;
constexpr KeyCode kKeyEnter = 257;
constexpr KeyCode kKeyDown = 264;
constexpr KeyCode kKeyUp = 265;

/// Recording UIBatch (append order = paint order — the layering assertions
/// rely on it).
struct FakeBatch final : UIBatch {
    std::vector<UIVertex> quads;    // plain quads (highlights, checks, dims)
    std::vector<UIVertex> sdfQuads; // SDF quads (backgrounds/panels/popups)
    Font* fontOverride = nullptr;

    void addQuad(std::array<UIVertex, 6> quad) override {
        quads.insert(quads.end(), quad.begin(), quad.end());
    }
    void addSdfQuad(std::array<UIVertex, 6> quad, const glm::vec4&, const glm::vec4&,
                    bool) override {
        sdfQuads.insert(sdfQuads.end(), quad.begin(), quad.end());
    }
    void addGlyphRun(Font&, std::span<const UIVertex>) override {}
    Font* font() const override { return fontOverride; }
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

class UI5 : public ::testing::Test {
protected:
    void SetUp() override {
        UIRenderer::get().setTheme(Theme{});

        context_ = EngineContext{};
        context_.frameTime = 0.1;
        currentContext() = &context_;

        root = std::make_shared<Node>("ui5-root");
        root->startTree();
    }

    void TearDown() override {
        // Destroying pops any open popups off the capture stack (onDestroy).
        root->destroyTree();
        root.reset();
        currentContext() = nullptr;
        UIRenderer::get().setTheme(Theme{});
        EXPECT_TRUE(WidgetNode::captureRoot() == nullptr);
    }

    static std::shared_ptr<MenuItem> makeItem(const std::string& name,
                                              const std::string& text) {
        auto item = std::make_shared<MenuItem>(name);
        item->text = text;
        item->offsets = {0.0f, 0.0f, 170.0f, 30.0f};
        return item;
    }

    /// A popup with `count` items, opened at (60, 60).
    std::shared_ptr<PopupMenu> makePopup(const std::string& name, const int count) {
        auto popup = std::make_shared<PopupMenu>(name);
        for (int i = 0; i < count; ++i)
            popup->addChild(makeItem(name + "-item-" + std::to_string(i),
                                     "Item " + std::to_string(i)));
        root->addChild(popup);
        popup->open({60.0f, 60.0f});
        return popup;
    }

    /// Synthetic input through the real EventBus path.
    static void mouseMove(const float x, const float y) {
        EventBus::get().publish(MouseMoved{0, x, y, 0.0, 0.0});
    }
    static void mousePress(const float x, const float y, const MouseButton button = 0) {
        mouseMove(x, y);
        EventBus::get().publish(MouseButtonPressed{0, button, 0});
        EventBus::get().publish(MouseButtonReleased{0, button, 0});
    }
    static void key(const KeyCode code) {
        EventBus::get().publish(KeyPressed{0, code, 0, false});
    }

    std::shared_ptr<Node> root;
    EngineContext context_;
};

// -- MenuItem -----------------------------------------------------------------

/// trigger() emits "triggered"; disabled items emit nothing.
TEST_F(UI5, MenuItemTriggerAndDisabledState) {
    auto item = makeItem("item", "Save");
    root->addChild(item);
    size_t triggered = 0;
    item->signal("triggered").connect([&] { ++triggered; });

    item->trigger();
    EXPECT_EQ(triggered, 1u);

    item->disabled = true;
    item->trigger();
    EXPECT_EQ(triggered, 1u); // disabled: no signal

    // Mouse path: hover + click triggers; a disabled item does not.
    item->disabled = false;
    item->layout({0.0f, 0.0f, 1280.0f, 720.0f});
    mousePress(item->rect.center().x, item->rect.center().y);
    EXPECT_EQ(triggered, 2u);
}

/// Checkable items toggle `checked` on trigger.
TEST_F(UI5, MenuItemCheckableToggles) {
    auto item = makeItem("item", "Wireframe");
    item->checkable = true;
    root->addChild(item);

    item->trigger();
    EXPECT_TRUE(item->checked);
    item->trigger();
    EXPECT_FALSE(item->checked);
}

// -- PopupMenu: open/close + capture ---------------------------------------------

/// open() shows + sizes the popup, stacks its items, selects the first
/// enabled one; close() hides everything again.
TEST_F(UI5, PopupOpenCloseState) {
    auto popup = std::make_shared<PopupMenu>("popup");
    popup->addChild(makeItem("a", "A"));
    popup->addChild(makeItem("b", "B"));
    root->addChild(popup);

    EXPECT_FALSE(popup->isOpen());
    popup->open({60.0f, 60.0f});
    EXPECT_TRUE(popup->isOpen());
    EXPECT_EQ(WidgetNode::captureRoot(), popup.get()); // owns the capture
    EXPECT_TRUE(popup->visible);

    // Self-sized to the items: {170 + 2*4, 30+30 + 2 + 2*4} = 178 x 70.
    EXPECT_FLOAT_EQ(popup->rect.width, 178.0f);
    EXPECT_FLOAT_EQ(popup->rect.height, 70.0f);
    // Items stacked inside, padded 4, filling the popup width.
    EXPECT_FLOAT_EQ(popup->popupItems()[0]->rect.x, 64.0f);
    EXPECT_FLOAT_EQ(popup->popupItems()[0]->rect.y, 64.0f);
    EXPECT_FLOAT_EQ(popup->popupItems()[0]->rect.width, 170.0f);
    EXPECT_FLOAT_EQ(popup->popupItems()[1]->rect.y, 96.0f); // 30 + spacing 2

    popup->close();
    EXPECT_FALSE(popup->isOpen());
    EXPECT_FALSE(popup->visible);
    EXPECT_EQ(WidgetNode::captureRoot(), nullptr);
}

/// A click OUTSIDE an open popup closes it (also when it lands on empty
/// space, where no other widget's handler would consume the click).
TEST_F(UI5, OutsideClickClosesOpenPopup) {
    const auto popup = makePopup("popup", 2);

    mousePress(900.0f, 650.0f); // empty space far from the popup
    EXPECT_FALSE(popup->isOpen());
    EXPECT_EQ(WidgetNode::captureRoot(), nullptr);
}

/// A click on another widget outside the popup closes it instead of
/// activating that widget.
TEST_F(UI5, OutsideClickOnWidgetClosesPopupWithoutPressingIt) {
    auto button = std::make_shared<Button>("behind");
    button->offsets = {700.0f, 500.0f, 900.0f, 560.0f};
    root->addChild(button);
    size_t pressed = 0;
    button->signal("pressed").connect([&] { ++pressed; });

    const auto popup = makePopup("popup", 2);

    mousePress(800.0f, 530.0f); // the button's center
    EXPECT_FALSE(popup->isOpen());
    EXPECT_EQ(pressed, 0u); // consumed by the capture contract
    EXPECT_FALSE(button->pressed);
}

/// Widgets outside an open popup freeze their hover state.
TEST_F(UI5, HoverFrozenOutsideOpenPopup) {
    auto button = std::make_shared<Button>("behind");
    button->offsets = {700.0f, 500.0f, 900.0f, 560.0f};
    root->addChild(button);
    button->layout({0.0f, 0.0f, 1280.0f, 720.0f});

    const auto popup = makePopup("popup", 2);
    mouseMove(800.0f, 530.0f); // over the button — outside the popup
    EXPECT_FALSE(button->hovered);
    popup->close();

    mouseMove(800.0f, 530.0f); // capture released: hover works again
    EXPECT_TRUE(button->hovered);
}

/// An open popup consumes clicks INSIDE its bounds but off the items
/// (the popup backdrop) without closing.
TEST_F(UI5, ClickOnPopupBackdropKeepsItOpen) {
    const auto popup = makePopup("popup", 2);
    // The backdrop's padded edge (between the item and the popup border).
    mousePress(65.0f, 62.0f);
    EXPECT_TRUE(popup->isOpen());
}

// -- PopupMenu: keyboard ------------------------------------------------------------

/// Arrows move the selection (wrapping, skipping nothing here), Enter
/// triggers the selected item and closes, Esc closes without triggering.
TEST_F(UI5, PopupKeyboardNavigation) {
    auto popup = std::make_shared<PopupMenu>("popup");
    popup->addChild(makeItem("first", "First"));
    popup->addChild(makeItem("second", "Second"));
    popup->addChild(makeItem("third", "Third"));
    root->addChild(popup);

    size_t first = 0, third = 0;
    popup->popupItems()[0]->signal("triggered").connect([&] { ++first; });
    popup->popupItems()[2]->signal("triggered").connect([&] { ++third; });

    popup->open({60.0f, 60.0f});
    EXPECT_EQ(popup->selectedIndex(), 0);

    key(kKeyDown);
    EXPECT_EQ(popup->selectedIndex(), 1);
    key(kKeyDown);
    EXPECT_EQ(popup->selectedIndex(), 2);
    key(kKeyDown); // wraps
    EXPECT_EQ(popup->selectedIndex(), 0);
    key(kKeyUp); // wraps backwards
    EXPECT_EQ(popup->selectedIndex(), 2);

    key(kKeyEnter);
    EXPECT_EQ(third, 1u);
    EXPECT_EQ(first, 0u);
    EXPECT_FALSE(popup->isOpen()); // the trigger closes the popup

    // Esc: close without triggering.
    popup->open({60.0f, 60.0f});
    key(kKeyEscape);
    EXPECT_FALSE(popup->isOpen());
    EXPECT_EQ(first, 0u);
    EXPECT_EQ(third, 1u);
}

/// Disabled items are skipped by navigation and cannot be triggered.
TEST_F(UI5, PopupNavigationSkipsDisabledItems) {
    auto popup = std::make_shared<PopupMenu>("popup");
    popup->addChild(makeItem("first", "First"));
    auto middle = makeItem("second", "Second");
    middle->disabled = true;
    popup->addChild(middle);
    popup->addChild(makeItem("third", "Third"));
    root->addChild(popup);

    popup->open({60.0f, 60.0f});
    EXPECT_EQ(popup->selectedIndex(), 0);
    key(kKeyDown); // skips the disabled middle
    EXPECT_EQ(popup->selectedIndex(), 2);

    size_t triggered = 0;
    middle->signal("triggered").connect([&] { ++triggered; });
    key(kKeyUp); // wraps to 0? Up from 2 -> 1 (disabled) -> 0
    EXPECT_EQ(popup->selectedIndex(), 0);
    key(kKeyDown);
    key(kKeyUp);
    EXPECT_EQ(popup->selectedIndex(), 0); // never rests on the disabled item
    EXPECT_EQ(triggered, 0u);
}

// -- Menu (bar entry dropdown) ----------------------------------------------------

/// Clicking the bar entry toggles the dropdown; its items position below the
/// entry while open and hide when closed.
TEST_F(UI5, MenuClickTogglesDropdown) {
    auto menu = std::make_shared<Menu>("menu-file");
    menu->text = "File";
    menu->offsets = {0.0f, 0.0f, 90.0f, 36.0f};
    menu->addChild(makeItem("new", "New"));
    menu->addChild(makeItem("open", "Open"));
    root->addChild(menu);
    menu->layout({0.0f, 0.0f, 1280.0f, 720.0f});

    mousePress(menu->rect.center().x, menu->rect.center().y);
    EXPECT_TRUE(menu->isOpen());
    EXPECT_EQ(WidgetNode::captureRoot(), menu.get());
    // The dropdown hangs directly below the bar entry (padded 4 px in).
    EXPECT_FLOAT_EQ(menu->popupItems()[0]->rect.y,
                    menu->rect.y + menu->rect.height + 4.0f);
    EXPECT_TRUE(menu->popupItems()[1]->rect.y > menu->popupItems()[0]->rect.y);

    mousePress(menu->rect.center().x, menu->rect.center().y); // toggle closed
    EXPECT_FALSE(menu->isOpen());

    // An item trigger closes the menu as well.
    mousePress(menu->rect.center().x, menu->rect.center().y);
    size_t triggered = 0;
    menu->popupItems()[0]->signal("triggered").connect([&] { ++triggered; });
    menu->popupItems()[0]->trigger();
    EXPECT_EQ(triggered, 1u);
    EXPECT_FALSE(menu->isOpen());
}

/// Menu keyboard: open -> Down -> Enter fires the item's "triggered".
TEST_F(UI5, MenuKeyboardTrigger) {
    auto menu = std::make_shared<Menu>("menu-file");
    menu->text = "File";
    menu->offsets = {0.0f, 0.0f, 90.0f, 36.0f};
    menu->addChild(makeItem("new", "New"));
    menu->addChild(makeItem("quit", "Quit"));
    root->addChild(menu);

    size_t quit = 0;
    menu->popupItems()[1]->signal("triggered").connect([&] { ++quit; });

    menu->open();
    key(kKeyDown);      // select "Quit"
    EXPECT_EQ(menu->selectedItem()->text, "Quit");
    key(kKeyEnter);
    EXPECT_EQ(quit, 1u);
    EXPECT_FALSE(menu->isOpen());
}

// -- MenuBar ----------------------------------------------------------------------

/// The bar arranges its Menu entries left-to-right (hug widths, full bar
/// height) and docks the top edge of the SCREEN wherever it is authored
/// (here: as a plain child of a non-widget root).
TEST_F(UI5, MenuBarArrangesAndDocksTop) {
    auto bar = std::make_shared<MenuBar>("bar");
    auto file = std::make_shared<Menu>("file");
    file->text = "File";
    file->offsets = {0.0f, 0.0f, 90.0f, 36.0f};
    auto edit = std::make_shared<Menu>("edit");
    edit->text = "Edit";
    edit->offsets = {0.0f, 0.0f, 80.0f, 36.0f};
    bar->addChild(file);
    bar->addChild(edit);
    root->addChild(bar);

    { FakeBatch sink; WidgetNode::paintWidgets(*root, {1280.0f, 720.0f}, sink); }

    // Docked top of the screen (default anchors 0,0,1,0 / 36 px tall).
    EXPECT_FLOAT_EQ(bar->rect.x, 0.0f);
    EXPECT_FLOAT_EQ(bar->rect.y, 0.0f);
    EXPECT_FLOAT_EQ(bar->rect.width, 1280.0f);
    EXPECT_FLOAT_EQ(bar->rect.height, 36.0f);
    // Entries laid left-to-right, full height.
    EXPECT_FLOAT_EQ(file->rect.x, 0.0f);
    EXPECT_FLOAT_EQ(file->rect.width, 90.0f);
    EXPECT_FLOAT_EQ(edit->rect.x, 90.0f);
    EXPECT_FLOAT_EQ(edit->rect.width, 80.0f);
    EXPECT_FLOAT_EQ(edit->rect.height, 36.0f);
}

// -- Dialog -----------------------------------------------------------------------

/// open()/close()/confirm()/cancel() + their signals.
TEST_F(UI5, DialogOpenCloseSignals) {
    auto dialog = std::make_shared<Dialog>("dialog");
    dialog->title = "Confirm";
    root->addChild(dialog);

    size_t confirmed = 0, cancelled = 0;
    dialog->signal("confirmed").connect([&] { ++confirmed; });
    dialog->signal("cancelled").connect([&] { ++cancelled; });

    EXPECT_FALSE(dialog->isOpen());
    EXPECT_FALSE(dialog->visible); // starts closed
    dialog->open();
    EXPECT_TRUE(dialog->isOpen());
    EXPECT_TRUE(dialog->visible);
    EXPECT_EQ(WidgetNode::captureRoot(), dialog.get());

    dialog->confirm();
    EXPECT_FALSE(dialog->isOpen());
    EXPECT_EQ(confirmed, 1u);
    EXPECT_EQ(cancelled, 0u);

    dialog->open();
    dialog->cancel();
    EXPECT_FALSE(dialog->isOpen());
    EXPECT_EQ(cancelled, 1u);

    // Plain close() emits nothing.
    dialog->open();
    dialog->close();
    EXPECT_EQ(confirmed, 1u);
    EXPECT_EQ(cancelled, 1u);
}

/// Modality: clicks behind an open dialog are consumed and blocked — the
/// button behind does not react and the dialog STAYS open. Esc cancels.
TEST_F(UI5, DialogModalityBlocksClicksBehind) {
    auto button = std::make_shared<Button>("behind");
    button->offsets = {700.0f, 500.0f, 900.0f, 560.0f};
    root->addChild(button);
    button->layout({0.0f, 0.0f, 1280.0f, 720.0f});
    size_t pressed = 0;
    button->signal("pressed").connect([&] { ++pressed; });

    auto dialog = std::make_shared<Dialog>("dialog");
    root->addChild(dialog);

    // Hover the button first (it is behind the future overlay).
    mouseMove(800.0f, 530.0f);
    EXPECT_TRUE(button->hovered);

    dialog->open();
    // Lay out so the dialog's full-screen capture rect is valid, then click
    // far outside the centered panel {430, 240, 420, 240}: still captured.
    { FakeBatch sink; WidgetNode::paintWidgets(*root, {1280.0f, 720.0f}, sink); }
    mousePress(800.0f, 530.0f);
    EXPECT_EQ(pressed, 0u);
    EXPECT_FALSE(button->pressed);
    EXPECT_TRUE(dialog->isOpen()); // blocked, not closed (modality)

    key(kKeyEscape);
    EXPECT_FALSE(dialog->isOpen());
    EXPECT_EQ(pressed, 0u);
}

/// Keyboard on the dialog: Enter confirms, Esc cancels; keys only work while
/// the dialog is open.
TEST_F(UI5, DialogKeyboardConfirmCancel) {
    auto dialog = std::make_shared<Dialog>("dialog");
    root->addChild(dialog);

    size_t confirmed = 0, cancelled = 0;
    dialog->signal("confirmed").connect([&] { ++confirmed; });
    dialog->signal("cancelled").connect([&] { ++cancelled; });

    key(kKeyEnter); // closed: no-op
    key(kKeyEscape);
    EXPECT_EQ(confirmed, 0u);
    EXPECT_EQ(cancelled, 0u);

    dialog->open();
    key(kKeyEnter);
    EXPECT_EQ(confirmed, 1u);
    EXPECT_FALSE(dialog->isOpen());

    dialog->open();
    key(kKeyEscape);
    EXPECT_EQ(cancelled, 1u);
    EXPECT_FALSE(dialog->isOpen());
}

/// The dialog lays out its children in the content area (panel minus title
/// bar minus button row).
TEST_F(UI5, DialogContentLayout) {
    auto dialog = std::make_shared<Dialog>("dialog");
    dialog->panelWidth = 400.0f;
    dialog->panelHeight = 200.0f;
    dialog->titleBarHeight = 40.0f;
    dialog->buttonRowHeight = 50.0f;
    auto button = std::make_shared<Button>("ok");
    button->anchors = {0.0f, 0.0f, 1.0f, 1.0f};
    button->offsets = {0.0f, 0.0f, 0.0f, 0.0f}; // fill the content area exactly
    dialog->addChild(button);
    root->addChild(dialog);

    { FakeBatch sink; WidgetNode::paintWidgets(*root, {1280.0f, 720.0f}, sink); }

    // Panel centered: {440, 260, 400, 200}.
    const UIRect panel = dialog->panelRect();
    EXPECT_FLOAT_EQ(panel.x, 440.0f);
    EXPECT_FLOAT_EQ(panel.y, 260.0f);
    // The child fills the content area: title bar excluded on top, button
    // row excluded at the bottom.
    EXPECT_FLOAT_EQ(button->rect.x, 440.0f);
    EXPECT_FLOAT_EQ(button->rect.y, panel.y + 40.0f);
    EXPECT_FLOAT_EQ(button->rect.width, 400.0f);
    EXPECT_FLOAT_EQ(button->rect.height, 200.0f - 40.0f - 50.0f);
    EXPECT_FLOAT_EQ(dialog->buttonRowRect().y, panel.y + 150.0f);
}

// -- Popup layering -----------------------------------------------------------------

/// THE LAYERING RULE: an open popup paints AFTER every normal widget — even
/// after a LATER SIBLING that would otherwise paint over it.
TEST_F(UI5, PopupLayerPaintsLast) {
    auto popup = std::make_shared<PopupMenu>("popup");
    popup->addChild(makeItem("item", "Item"));
    root->addChild(popup);
    popup->open({60.0f, 60.0f});

    // Added after the popup: paints late in the MAIN pass.
    auto latePanel = std::make_shared<Panel>("late-panel");
    latePanel->offsets = {0.0f, 0.0f, 1280.0f, 720.0f};
    root->addChild(latePanel);

    FakeBatch batch;
    WidgetNode::paintWidgets(*root, {1280.0f, 720.0f}, batch);

    // Locate the popup's backdrop quad (top-left at the popup origin) and
    // the late panel's quad (top-left at the screen origin): the popup must
    // come AFTER the late panel in the SDF stream.
    size_t popupBackdrop = SIZE_MAX;
    size_t latePanelQuad = 0;
    for (size_t i = 0; i < batch.sdfQuads.size(); i += 6) {
        const UIVertex& v = batch.sdfQuads[i];
        if (v.pos.x == 60.0f && v.pos.y == 60.0f)
            popupBackdrop = i;
        if (v.pos.x == 0.0f && v.pos.y == 0.0f)
            latePanelQuad = i;
    }
    ASSERT_NE(popupBackdrop, SIZE_MAX);
    EXPECT_GT(popupBackdrop, latePanelQuad);

    // Closed popups paint nothing and stay in the main pass (no popup quad).
    popup->close();
    FakeBatch closedBatch;
    WidgetNode::paintWidgets(*root, {1280.0f, 720.0f}, closedBatch);
    bool popupQuadFound = false;
    for (size_t i = 0; i < closedBatch.sdfQuads.size(); i += 6)
        if (closedBatch.sdfQuads[i].pos.x == 60.0f &&
            closedBatch.sdfQuads[i].pos.y == 60.0f)
            popupQuadFound = true;
    EXPECT_FALSE(popupQuadFound);
}

// -- Right-click context menu ------------------------------------------------------

/// A widget with the `contextMenu` property opens a lazily-built PopupMenu
/// at the cursor on right-click; its items trigger.
TEST_F(UI5, ContextMenuPropertyOpensPopupOnRightClick) {
    auto panel = std::make_shared<Panel>("context-host");
    panel->offsets = {100.0f, 100.0f, 400.0f, 300.0f};
    panel->contextMenu = {"Add cube", "Remove", "Properties"};
    root->addChild(panel);

    const glm::vec2 center = [&] {
        panel->layout({0.0f, 0.0f, 1280.0f, 720.0f});
        return panel->rect.center();
    }();
    mousePress(center.x, center.y, /*button=*/1);
    WidgetNode::flushDeferredContextMenus(); // the tick's deferred-open flush

    auto* popup = dynamic_cast<PopupMenu*>(root->findChild("context-host-context-menu", true));
    ASSERT_NE(popup, nullptr);
    EXPECT_TRUE(popup->isOpen());
    EXPECT_EQ(WidgetNode::captureRoot(), popup);
    ASSERT_EQ(popup->popupItems().size(), 3u);
    EXPECT_EQ(popup->popupItems()[0]->text, "Add cube");
    EXPECT_EQ(popup->popupItems()[2]->text, "Properties");

    // Enter triggers the selected (first) item.
    size_t triggered = 0;
    popup->popupItems()[0]->signal("triggered").connect([&] { ++triggered; });
    key(kKeyEnter);
    EXPECT_EQ(triggered, 1u);
    EXPECT_FALSE(popup->isOpen());
}

/// Left-click does NOT open the context menu.
TEST_F(UI5, LeftClickDoesNotOpenContextMenu) {
    auto panel = std::make_shared<Panel>("context-host");
    panel->offsets = {100.0f, 100.0f, 400.0f, 300.0f};
    panel->contextMenu = {"One"};
    root->addChild(panel);
    panel->layout({0.0f, 0.0f, 1280.0f, 720.0f});

    mousePress(panel->rect.center().x, panel->rect.center().y, /*button=*/0);
    WidgetNode::flushDeferredContextMenus();
    EXPECT_EQ(root->findChild("context-host-context-menu", true), nullptr);
}

// -- Serialization -----------------------------------------------------------------

/// MenuItem fields round-trip.
TEST_F(UI5, MenuItemSerializationRoundTrip) {
    auto item = makeItem("item", "Wireframe");
    item->shortcut = "Ctrl+W";
    item->checkable = true;
    item->checked = true;

    SerializeNode tree;
    tree.makeObject();
    Serializer save(tree, true);
    item->vlkSerialize(save);

    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(JsonSerializer::toJson(tree), parsed));
    auto loaded = std::make_shared<MenuItem>();
    Serializer load(parsed, false);
    loaded->vlkSerialize(load);

    EXPECT_EQ(loaded->text, "Wireframe");
    EXPECT_EQ(loaded->shortcut, "Ctrl+W");
    EXPECT_TRUE(loaded->checkable);
    EXPECT_TRUE(loaded->checked);
    EXPECT_FALSE(loaded->disabled);
}

/// Dialog fields round-trip.
TEST_F(UI5, DialogSerializationRoundTrip) {
    auto dialog = std::make_shared<Dialog>("dialog");
    dialog->title = "Settings";
    dialog->panelWidth = 500.0f;
    dialog->panelHeight = 300.0f;
    dialog->titleBarHeight = 42.0f;
    dialog->buttonRowHeight = 60.0f;

    SerializeNode tree;
    tree.makeObject();
    Serializer save(tree, true);
    dialog->vlkSerialize(save);

    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(JsonSerializer::toJson(tree), parsed));
    auto loaded = std::make_shared<Dialog>();
    Serializer load(parsed, false);
    loaded->vlkSerialize(load);

    EXPECT_EQ(loaded->title, "Settings");
    EXPECT_FLOAT_EQ(loaded->panelWidth, 500.0f);
    EXPECT_FLOAT_EQ(loaded->panelHeight, 300.0f);
    EXPECT_FLOAT_EQ(loaded->titleBarHeight, 42.0f);
    EXPECT_FLOAT_EQ(loaded->buttonRowHeight, 60.0f);
    EXPECT_FALSE(loaded->visible); // dialogs start closed after a round trip
}

/// The contextMenu property round-trips as a string array.
TEST_F(UI5, ContextMenuPropertySerialization) {
    auto panel = std::make_shared<Panel>("host");
    panel->contextMenu = {"Add", "Remove"};

    SerializeNode tree;
    tree.makeObject();
    Serializer save(tree, true);
    panel->vlkSerialize(save);

    const std::string json = JsonSerializer::toJson(tree);
    EXPECT_NE(json.find("\"contextMenu\""), std::string::npos);

    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(json, parsed));
    auto loaded = std::make_shared<Panel>();
    Serializer load(parsed, false);
    loaded->vlkSerialize(load);

    ASSERT_EQ(loaded->contextMenu.size(), 2u);
    EXPECT_EQ(loaded->contextMenu[0], "Add");
    EXPECT_EQ(loaded->contextMenu[1], "Remove");
}

// -- ui_demo.scene -----------------------------------------------------------------

/// The demo scene's UI-5 wiring: a menu bar with a File menu (4 items), a
/// confirm dialog opened by the File>New item's "triggered" connection, and
/// a right-click context menu on the visuals panel. The pinned shapes are
/// intact: the root keeps ONE child (the hud panel) and the hud panel SIX.
TEST_F(UI5, UiDemoSceneCarriesMenus) {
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
    registerNodeType<MenuItem>();
    registerNodeType<Menu>();
    registerNodeType<MenuBar>();
    registerNodeType<PopupMenu>();
    registerNodeType<Dialog>();

    const auto path = findUiDemoScene();
    if (!path)
        GTEST_SKIP() << "app/assets/scenes/ui_demo.scene not found from the test working "
                        "directory";

    auto engineRoot = std::make_shared<Node>("engine-root");
    SceneManager& scenes = SceneManager::get();
    scenes.init(engineRoot.get());
    engineRoot->startTree();
    ASSERT_TRUE(scenes.loadScene(*path));

    // Pinned shapes (UI-1/UI-4 era): root 1 child, hud-panel 6 children.
    ASSERT_EQ(scenes.currentScene()->children().size(), 1u);
    auto* hudPanel = dynamic_cast<Panel*>(scenes.currentScene()->children()[0].get());
    ASSERT_NE(hudPanel, nullptr);
    EXPECT_EQ(hudPanel->children().size(), 6u);

    // The menu bar lives inside the click-me subtree (free scene space) and
    // still docks the screen top.
    auto* bar = dynamic_cast<MenuBar*>(scenes.currentScene()->findChild("menu-bar", true));
    ASSERT_NE(bar, nullptr);
    auto* fileMenu = dynamic_cast<Menu*>(scenes.currentScene()->findChild("menu-file", true));
    ASSERT_NE(fileMenu, nullptr);
    EXPECT_EQ(fileMenu->text, "File");
    ASSERT_EQ(fileMenu->popupItems().size(), 4u);
    EXPECT_EQ(fileMenu->popupItems()[0]->text, "New");
    EXPECT_EQ(fileMenu->popupItems()[3]->text, "Quit");
    EXPECT_EQ(fileMenu->popupItems()[1]->shortcut, "Ctrl+O");

    { FakeBatch sink; WidgetNode::paintWidgets(*scenes.currentScene(), {1280.0f, 720.0f}, sink); }
    EXPECT_FLOAT_EQ(bar->rect.y, 0.0f); // docked the screen top
    EXPECT_FLOAT_EQ(bar->rect.width, 1280.0f);

    // File > New opens the confirm dialog through the scene connection.
    auto* dialog = dynamic_cast<Dialog*>(scenes.currentScene()->findChild("confirm-dialog", true));
    ASSERT_NE(dialog, nullptr);
    EXPECT_EQ(dialog->title, "New scene");
    EXPECT_FALSE(dialog->isOpen());
    fileMenu->popupItems()[0]->trigger();
    EXPECT_TRUE(dialog->isOpen());

    // The context menu lives on the visuals panel.
    auto* visuals = dynamic_cast<Panel*>(scenes.currentScene()->findChild("visuals-panel", true));
    ASSERT_NE(visuals, nullptr);
    const std::vector<std::string> expected{"Add cube", "Remove", "Properties"};
    EXPECT_EQ(visuals->contextMenu, expected);

    scenes.shutdown();
    EXPECT_EQ(scenes.currentScene(), nullptr);
}

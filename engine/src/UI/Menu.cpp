// UI-5 menu system: MenuItem, the shared MenuPopup behavior (open/close,
// capture, keyboard navigation), Menu + MenuBar, PopupMenu (the right-click
// context menu builder) and Dialog (modal). Plus the VLK_UI_MENU_DEBUG
// sandbox verification driver (TextInput precedent).
#include "vlk/UI/Menu.hpp"

#include "vlk/Core/EngineContext.hpp"
#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Event/EngineEvents.hpp"
#include "vlk/Event/EventBus.hpp"
#include "vlk/Scene/SceneManager.hpp"
#include "vlk/UI/UIRenderer.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <utility>

namespace vlk {

namespace {

// GLFW key codes (mirror glfw3.h — same values TextInput.cpp encodes).
constexpr KeyCode kKeyEscape = 256;     // GLFW_KEY_ESCAPE
constexpr KeyCode kKeyEnter = 257;      // GLFW_KEY_ENTER
constexpr KeyCode kKeyUp = 265;         // GLFW_KEY_UP
constexpr KeyCode kKeyDown = 264;       // GLFW_KEY_DOWN
constexpr KeyCode kKeyKpEnter = 335;    // GLFW_KEY_KP_ENTER

/// The (width, height, cornerRadius, borderWidth) SDF shape for the popup/
/// dialog chrome (same clamp math as Widget.cpp's sdfShape — kept local so
/// this TU does not depend on Widget.cpp internals).
glm::vec4 popupShape(const UIRect& rect, const WidgetStyle& style) {
    const float minHalf = 0.5f * std::min(rect.width, rect.height);
    const float radius = std::clamp(style.cornerRadius, 0.0f, minHalf);
    const float border = std::clamp(style.borderWidth, 0.0f, std::max(0.0f, minHalf - 1.0f));
    return {rect.width, rect.height, radius, border};
}

/// Ring color: the authored borderColor, else the fill darkened 55% (the
/// classic darker-edge look — matches Widget.cpp's sdfBorderColor).
glm::vec4 popupBorderColor(const WidgetStyle& style, const glm::vec4& fill) {
    if (WidgetStyle::isSet(style.borderColor))
        return style.borderColor;
    return {fill.r * 0.55f, fill.g * 0.55f, fill.b * 0.55f, fill.a};
}

/// Defocuses every widget in the tree (one focused widget per tree — the
/// popup takes focus for its keyboard handling).
void defocusAllBut(WidgetNode* self) {
    if (Node* treeRoot = self->root()) {
        treeRoot->forEachChild(
            [&](Node& node) {
                if (auto* widget = dynamic_cast<WidgetNode*>(&node);
                    widget != nullptr && widget != self && widget->focused)
                    widget->setFocused(false);
            },
            /*recursive=*/true);
    }
}

bool menuDebugEnabled() {
    static const bool on = std::getenv("VLK_UI_MENU_DEBUG") != nullptr;
    return on;
}

double steadySeconds() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

void driverTick(); // defined at the bottom (sandbox verification driver)

} // namespace

// -- MenuItem -----------------------------------------------------------------

void MenuItem::trigger() {
    if (disabled)
        return;
    if (checkable)
        checked = !checked;
    emitSignal("triggered");
}

void MenuItem::onMouseUp(const glm::vec2) {
    pressed = false;
    if (hovered && !disabled)
        trigger(); // the owning popup closes through the signal
}

void MenuItem::onStart() {
    WidgetNode::onStart();
    signal("triggered"); // ensure it exists so emitSignal is never a no-op
}

WidgetStyle MenuItem::defaultStyle() const {
    WidgetStyle style;
    style.background = {0.0f, 0.0f, 0.0f, 0.0f}; // the popup backdrop shows through
    style.accent = {0.31f, 0.60f, 0.93f, 1.0f};  // row highlight + check fill
    style.text = {0.92f, 0.94f, 0.97f, 1.0f};
    style.fontSize = 20.0f;
    return style;
}

glm::vec2 MenuItem::preferredSize() const {
    const glm::vec2 span = WidgetNode::preferredSize(); // offsets fallback
    const Font* usedFont = font.get();
    if (usedFont == nullptr || !usedFont->valid() || text.empty())
        return span;
    const float scale = resolvedStyle(UIRenderer::get().theme()).fontSize /
                        usedFont->pixelHeight();
    float width = 12.0f + (checkable ? 18.0f : 0.0f) + usedFont->textWidth(text, scale);
    if (!shortcut.empty())
        width += 18.0f + usedFont->textWidth(shortcut, scale);
    width += 12.0f;
    return {width, std::max(span.y, resolvedStyle(UIRenderer::get().theme()).fontSize * 1.5f)};
}

void MenuItem::onPaint(UIBatch& batch) {
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());

    // Row highlight (keyboard selection or mouse hover) as a plain quad —
    // crisp rectangle, headless-fake-sink friendly.
    if (!disabled && (hovered || selected))
        batch.addRect(rect, applyOpacity({style.accent.r, style.accent.g, style.accent.b,
                                          style.accent.a * 0.30f}));

    // Check zone: a rounded accent square when checked, a faint box when not.
    if (checkable) {
        constexpr float checkSize = 12.0f;
        const UIRect box{rect.x + 10.0f, rect.y + (rect.height - checkSize) * 0.5f,
                         checkSize, checkSize};
        if (checked) {
            batch.addSdfRect(box, applyOpacity(style.accent),
                             {checkSize, checkSize, 3.0f, 0.0f}, glm::vec4(0.0f));
        } else {
            batch.addSdfRect(box,
                             applyOpacity({style.text.r, style.text.g, style.text.b,
                                           style.text.a * 0.25f}),
                             {checkSize, checkSize, 3.0f, 0.0f}, glm::vec4(0.0f));
        }
    }

    Font* usedFont = font.get();
    if (usedFont == nullptr)
        usedFont = batch.font(); // the batch's default font (null headless)
    if (usedFont == nullptr || !usedFont->valid())
        return;
    const float scale = style.fontSize / usedFont->pixelHeight();
    const float textY = rect.y + std::max(0.0f, (rect.height - style.fontSize) * 0.5f);
    const float textX = rect.x + (checkable ? 30.0f : 12.0f);
    const glm::vec4 textColor =
        disabled ? glm::vec4(style.text.r, style.text.g, style.text.b, style.text.a * 0.4f)
                 : style.text;
    if (!text.empty())
        batch.addText(*usedFont, text, {textX, textY}, applyOpacity(textColor), scale);
    if (!shortcut.empty()) {
        const float shortcutWidth = usedFont->textWidth(shortcut, scale);
        const float shortcutX = rect.x + rect.width - 12.0f - shortcutWidth;
        batch.addText(*usedFont, shortcut, {shortcutX, textY},
                      applyOpacity({textColor.r, textColor.g, textColor.b,
                                    textColor.a * 0.55f}),
                      scale);
    }
}

// -- MenuPopup (shared behavior) -------------------------------------------------

std::vector<MenuItem*> MenuPopup::popupItems() const {
    std::vector<MenuItem*> items;
    for (const auto& child : children())
        if (auto* item = dynamic_cast<MenuItem*>(child.get()))
            items.push_back(item);
    return items;
}

MenuItem* MenuPopup::selectedItem() const {
    if (selected_ < 0)
        return nullptr;
    const auto items = popupItems();
    if (selected_ >= static_cast<int>(items.size()))
        return nullptr;
    return items[static_cast<size_t>(selected_)];
}

void MenuPopup::navigate(const int delta) {
    const auto items = popupItems();
    if (items.empty())
        return;
    for (MenuItem* item : items)
        item->selected = false;
    int index = selected_;
    for (int step = 0; step < static_cast<int>(items.size()); ++step) {
        index += delta;
        if (index < 0)
            index = static_cast<int>(items.size()) - 1;
        if (index >= static_cast<int>(items.size()))
            index = 0;
        if (!items[static_cast<size_t>(index)]->disabled)
            break;
    }
    selected_ = index;
    items[static_cast<size_t>(index)]->selected = true;
}

bool MenuPopup::triggerSelected() {
    MenuItem* item = selectedItem();
    if (item == nullptr || item->disabled)
        return false;
    item->trigger(); // closes this popup through the item's signal
    return true;
}

bool MenuPopup::handlePopupKey(const KeyCode code) {
    if (!open_)
        return false;
    switch (code) {
        case kKeyEscape: closePopup(); return true;
        case kKeyUp: navigate(-1); return true;
        case kKeyDown: navigate(1); return true;
        case kKeyEnter:
        case kKeyKpEnter: return triggerSelected();
        default: return false;
    }
}

void MenuPopup::openPopup() {
    if (open_)
        return;
    open_ = true;
    visible = true; // a previously-closed standalone PopupMenu re-shows
    pushCapture(this);
    defocusAllBut(this); // the popup owns the keyboard while it owns capture
    if (!focused)
        setFocused(true);
    selected_ = -1;
    navigate(1); // select the first enabled item
    layoutChildren(); // item/popup rects NOW (not at the next paint pass) —
                      // the capture bounds and tests read them immediately
    if (menuDebugEnabled())
        VLK_LOG_INFO("UI5: [{}] popup open ({} item(s))", name(), popupItems().size());
}

void MenuPopup::close() {
    closePopup();
}

void MenuPopup::closePopup() {
    if (!open_)
        return;
    open_ = false;
    selected_ = -1;
    for (MenuItem* item : popupItems())
        item->selected = false;
    popCapture(this);
    if (focused)
        setFocused(false);
    if (menuDebugEnabled())
        VLK_LOG_INFO("UI5: [{}] popup closed", name());
}

void MenuPopup::connectItem(MenuItem* item) {
    item->signal("triggered").connect([this] { closePopup(); });
}

void MenuPopup::onCaptureOutsideClick() {
    closePopup();
}

void MenuPopup::onStart() {
    auto* self = this;
    // Subscribed BEFORE the base click routing (TextInput precedent): while
    // this popup owns the capture, clicks outside its bounds close it here —
    // they can land on empty space where no other widget's handler would
    // consume them. Inside clicks fall through to the normal routing.
    captureMouse_ = EventBus::get().subscribe<MouseButtonPressed>(
        [self](const MouseButtonPressed& e) {
            if (WidgetNode::captureRoot() != self || (e.button != 0 && e.button != 1))
                return false;
            if (!self->captureContains(WidgetNode::lastCursorPosition())) {
                if (menuDebugEnabled())
                    VLK_LOG_INFO("UI5: [{}] outside click at ({:.0f}, {:.0f}) -> close",
                                 self->name(), WidgetNode::lastCursorPosition().x,
                                 WidgetNode::lastCursorPosition().y);
                self->onCaptureOutsideClick();
                return true;
            }
            return false;
        });
    keyPressed_ = EventBus::get().subscribe<KeyPressed>([self](const KeyPressed& e) {
        if (WidgetNode::captureRoot() != self)
            return false;
        return self->handlePopupKey(e.code);
    });

    WidgetNode::onStart();
    for (MenuItem* item : popupItems())
        connectItem(item);
}

void MenuPopup::onDestroy() {
    if (open_)
        popCapture(this);
    keyPressed_.unsubscribe();
    captureMouse_.unsubscribe();
    WidgetNode::onDestroy();
}

// -- Menu ---------------------------------------------------------------------

void Menu::onMouseUp(const glm::vec2) {
    pressed = false;
    if (open_)
        closePopup();
    else
        openPopup();
}

bool Menu::captureContains(const glm::vec2 point) const {
    // The dropdown hangs below the bar button: the capture covers both.
    return hitTest(point) || popupRect_.contains(point);
}

void Menu::arrangeChildren(const UIRect&) {
    const auto items = popupItems();
    if (!open_) {
        for (MenuItem* item : items)
            item->visible = false; // hidden while closed (their anchors are
        popupRect_ = {};           // ignored either way — the popup positions them)
        return;
    }

    // Dropdown directly below the bar entry, at least as wide as it.
    float width = rect.width;
    float height = 0.0f;
    for (MenuItem* item : items) {
        const glm::vec2 pref = item->preferredSize();
        width = std::max(width, pref.x);
        height += pref.y;
    }
    if (items.size() > 1)
        height += itemSpacing_ * static_cast<float>(items.size() - 1);
    popupRect_ = {rect.x, rect.y + rect.height, width + popupPad_ * 2.0f,
                  height + popupPad_ * 2.0f};
    layoutItems();
}

void MenuPopup::layoutItems() {
    const auto items = popupItems();
    const float width = std::max(0.0f, popupRect_.width - popupPad_ * 2.0f);
    float y = popupRect_.y + popupPad_;
    for (MenuItem* item : items) {
        item->visible = true;
        item->rect = {popupRect_.x + popupPad_, y, width, item->preferredSize().y};
        item->layoutChildren();
        y += item->rect.height + itemSpacing_;
    }
}

void Menu::onPaint(UIBatch& batch) {
    // The bar button background (themed, fade-aware) — paints in the popup
    // layer while open, so the entry reads as active above everything.
    WidgetNode::onPaint(batch);

    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    if (open_) {
        // Popup backdrop: items (children) paint after it in the popup pass.
        batch.addSdfRect(popupRect_, applyOpacity(style.backgroundFocused),
                         popupShape(popupRect_, style),
                         applyOpacity(popupBorderColor(style, style.backgroundFocused)));
    }

    if (Font* usedFont = batch.font(); usedFont != nullptr && usedFont->valid()
                                       && !text.empty()) {
        const float scale = style.fontSize / usedFont->pixelHeight();
        const float textX = rect.x + 12.0f;
        const float textY = rect.y + std::max(0.0f, (rect.height - style.fontSize) * 0.5f);
        batch.addText(*usedFont, text, {textX, textY}, applyOpacity(style.text), scale);
    }
}

WidgetStyle Menu::defaultStyle() const {
    WidgetStyle style;
    style.background = {0.13f, 0.16f, 0.22f, 0.90f};
    style.backgroundHover = {0.18f, 0.22f, 0.30f, 0.95f};
    style.backgroundPressed = {0.16f, 0.19f, 0.27f, 0.95f};
    style.backgroundFocused = {0.17f, 0.20f, 0.28f, 0.98f}; // popup backdrop + open state
    style.text = {0.92f, 0.94f, 0.97f, 1.0f};
    style.fontSize = 22.0f;
    return style;
}

// -- MenuBar ------------------------------------------------------------------

void MenuBar::onPaint(UIBatch& batch) {
    if (menuDebugEnabled())
        driverTick(); // sandbox verification driver (env-gated, no-op otherwise)
    WidgetNode::onPaint(batch);
}

void MenuBar::arrangeChildren(const UIRect&) {
    // Left-to-right; each entry hugs its offsets width at full bar height.
    float cursor = rect.x;
    for (const auto& child : children()) {
        auto* menu = dynamic_cast<Menu*>(child.get());
        if (menu == nullptr || !menu->visible)
            continue;
        const float width = std::max(0.0f, menu->offsets.z - menu->offsets.x);
        menu->rect = {cursor, rect.y, width, rect.height};
        menu->layoutChildren();
        cursor += width;
    }
}

WidgetStyle MenuBar::defaultStyle() const {
    WidgetStyle style;
    style.background = {0.10f, 0.12f, 0.17f, 0.96f};
    style.borderWidth = 1.0f;
    return style;
}

UIRect MenuBar::layoutParentRect(const UIRect& parentRect) const {
    // Dock to the outermost ancestor widget's rect (the screen): the bar
    // spans the top edge wherever it is authored in the scene tree. With no
    // widget ancestor the parent rect IS the screen.
    const WidgetNode* outer = this;
    while (const auto* parentWidget = dynamic_cast<const WidgetNode*>(outer->parent()))
        outer = parentWidget;
    return outer == this ? parentRect : outer->rect;
}

// -- PopupMenu ------------------------------------------------------------------

MenuItem* PopupMenu::addItem(const std::string_view label) {
    auto item = std::make_shared<MenuItem>(std::string(label));
    item->text = std::string(label);
    item->offsets = {0.0f, 0.0f, 180.0f, 32.0f};
    addChild(item); // starts immediately inside a started tree
    MenuItem* raw = item.get();
    // Children present at start are wired by onStart; only late adds need
    // the explicit connect (avoids double-wiring the lazy context menu).
    if (isStarted())
        connectItem(raw);
    return raw;
}

void PopupMenu::open(const glm::vec2 screenPoint) {
    if (open_)
        return;
    // Self-size from the items; the popup rect is absolute screen-space, so
    // the offsets are relative to the parent widget's rect origin.
    const glm::vec2 size = preferredSize();
    glm::vec2 relative = screenPoint;
    if (auto* parentWidget = dynamic_cast<WidgetNode*>(parent()))
        relative -= glm::vec2{parentWidget->rect.x, parentWidget->rect.y};
    anchors = {0.0f, 0.0f, 0.0f, 0.0f};
    offsets = {relative.x, relative.y, relative.x + size.x, relative.y + size.y};
    rect = {screenPoint.x, screenPoint.y, size.x, size.y}; // valid immediately
    openPopup(); // (re-lays the items inside the rect)
}

glm::vec2 PopupMenu::preferredSize() const {
    const auto items = popupItems();
    float width = 0.0f;
    float height = 0.0f;
    for (const MenuItem* item : items) {
        const glm::vec2 pref = item->preferredSize();
        width = std::max(width, pref.x);
        height += pref.y;
    }
    if (items.size() > 1)
        height += itemSpacing_ * static_cast<float>(items.size() - 1);
    return {width + popupPad_ * 2.0f, height + popupPad_ * 2.0f};
}

void PopupMenu::arrangeChildren(const UIRect&) {
    if (!open_) {
        for (MenuItem* item : popupItems())
            item->visible = false;
        popupRect_ = {};
        return;
    }
    popupRect_ = rect; // the widget's own rect IS the popup area
    layoutItems();
}

void PopupMenu::closePopup() {
    MenuPopup::closePopup();
    if (!open_)
        visible = false; // no chrome of its own: closed = fully hidden
}

void PopupMenu::onPaint(UIBatch& batch) {
    if (!open_)
        return; // closed: nothing paints (open() shows + sizes the widget)
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    batch.addSdfRect(rect, applyOpacity(style.background), popupShape(rect, style),
                     applyOpacity(popupBorderColor(style, style.background)));
}

WidgetStyle PopupMenu::defaultStyle() const {
    WidgetStyle style;
    style.background = {0.16f, 0.18f, 0.24f, 0.98f};
    style.cornerRadius = 6.0f;
    style.borderWidth = 1.0f;
    return style;
}

// -- Dialog ---------------------------------------------------------------------

UIRect Dialog::panelRect() const {
    return {rect.x + (rect.width - panelWidth) * 0.5f,
            rect.y + (rect.height - panelHeight) * 0.5f, panelWidth, panelHeight};
}

UIRect Dialog::contentRect() const {
    const UIRect panel = panelRect();
    return {panel.x, panel.y + titleBarHeight, panel.width,
            std::max(0.0f, panel.height - titleBarHeight - buttonRowHeight)};
}

UIRect Dialog::buttonRowRect() const {
    const UIRect panel = panelRect();
    return {panel.x, panel.y + std::max(0.0f, panel.height - buttonRowHeight), panel.width,
            buttonRowHeight};
}

void Dialog::open() {
    if (open_)
        return;
    open_ = true;
    visible = true;
    pushCapture(this);
    defocusAllBut(this);
    if (!focused)
        setFocused(true);
    if (menuDebugEnabled())
        VLK_LOG_INFO("UI5: [{}] dialog open (modal: input behind blocked)", name());
}

void Dialog::close() {
    if (!open_)
        return;
    open_ = false;
    visible = false;
    popCapture(this);
    if (focused)
        setFocused(false);
    if (menuDebugEnabled())
        VLK_LOG_INFO("UI5: [{}] dialog closed", name());
}

void Dialog::confirm() {
    close();
    emitSignal("confirmed");
}

void Dialog::cancel() {
    close();
    emitSignal("cancelled");
}

void Dialog::onStart() {
    auto* self = this;
    // Subscribed BEFORE the base routing: while the dialog owns the capture,
    // Esc cancels and Enter confirms (clicks behind are handled by the base
    // routing's capture gate).
    keyPressed_ = EventBus::get().subscribe<KeyPressed>([self](const KeyPressed& e) {
        if (!self->open_ || WidgetNode::captureRoot() != self)
            return false;
        if (e.code == kKeyEscape) {
            if (menuDebugEnabled())
                VLK_LOG_INFO("UI5: [{}] Esc -> cancel", self->name());
            self->cancel();
            return true;
        }
        if (e.code == kKeyEnter || e.code == kKeyKpEnter) {
            if (menuDebugEnabled())
                VLK_LOG_INFO("UI5: [{}] Enter -> confirm", self->name());
            self->confirm();
            return true;
        }
        return false;
    });

    WidgetNode::onStart();

    // Scene wiring surface: connections resolve to named slots, so any node's
    // signal can drive the dialog (a menu item's "triggered", a button's
    // "pressed", ...).
    addSlot("open", [this] { open(); });
    addSlot("close", [this] { close(); });
    addSlot("confirm", [this] { confirm(); });
    addSlot("cancel", [this] { cancel(); });
}

void Dialog::onDestroy() {
    if (open_)
        popCapture(this);
    keyPressed_.unsubscribe();
    WidgetNode::onDestroy();
}

void Dialog::arrangeChildren(const UIRect&) {
    // Children anchor within the CONTENT area (panel minus title bar minus
    // button row) — their own anchors resolve against that rect.
    const UIRect content = contentRect();
    forEachChild([&content](Node& child) {
        if (auto* widget = dynamic_cast<WidgetNode*>(&child))
            widget->layout(content);
    }, /*recursive=*/false);
}

void Dialog::onPaint(UIBatch& batch) {
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());

    // Dim overlay over the whole dialog rect (full screen by default).
    batch.addRect(rect, applyOpacity(style.background));

    // Centered panel + ring.
    const UIRect panel = panelRect();
    batch.addSdfRect(panel, applyOpacity(style.backgroundFocused),
                     popupShape(panel, style),
                     applyOpacity(popupBorderColor(style, style.backgroundFocused)));

    // Title bar: text + a thin accent underline; a faint separator above the
    // button row.
    batch.addRect({panel.x, panel.y + titleBarHeight - 1.0f, panel.width, 1.0f},
                  applyOpacity({style.accent.r, style.accent.g, style.accent.b,
                                style.accent.a * 0.6f}));
    batch.addRect({panel.x, panel.y + panel.height - buttonRowHeight, panel.width, 1.0f},
                  applyOpacity({style.text.r, style.text.g, style.text.b,
                                style.text.a * 0.12f}));

    Font* usedFont = font.get();
    if (usedFont == nullptr || !usedFont->valid())
        usedFont = batch.font();
    if (usedFont != nullptr && usedFont->valid() && !title.empty()) {
        const float scale = style.fontSize / usedFont->pixelHeight();
        const float textY = panel.y + std::max(0.0f, (titleBarHeight - style.fontSize) * 0.5f);
        batch.addText(*usedFont, title, {panel.x + 14.0f, textY},
                      applyOpacity(style.text), scale);
    }
}

WidgetStyle Dialog::defaultStyle() const {
    WidgetStyle style;
    style.background = {0.0f, 0.0f, 0.0f, 0.55f};           // dim overlay
    style.backgroundFocused = {0.16f, 0.18f, 0.23f, 0.98f}; // panel fill
    style.text = {0.94f, 0.96f, 0.99f, 1.0f};               // title
    style.accent = {0.31f, 0.60f, 0.93f, 1.0f};             // title underline
    style.fontSize = 22.0f;
    style.cornerRadius = 8.0f;
    style.borderWidth = 1.0f;
    return style;
}

UIRect Dialog::layoutParentRect(const UIRect& parentRect) const {
    // Span the outermost ancestor widget's rect (the screen): the dim
    // overlay covers everything, wherever the dialog is authored. With no
    // widget ancestor the parent rect IS the screen.
    const WidgetNode* outer = this;
    while (const auto* parentWidget = dynamic_cast<const WidgetNode*>(outer->parent()))
        outer = parentWidget;
    return outer == this ? parentRect : outer->rect;
}

// -- Sandbox verification driver (temporary, UI-5) ---------------------------------
//
// With VLK_UI_MENU_DEBUG set, the FIRST MenuBar paint arms a scripted driver
// that exercises the ui_demo.scene menu bar, context menu and dialog through
// the SAME EventBus path the window uses (synthetic MouseMoved/MouseButton*/
// KeyPressed events, flushed by the app loop's dispatch()). Logs: menu open/
// close, arrow navigation, item "triggered" signals, dialog modality (a
// click behind is blocked), Esc-cancel. Inert without the env var. Run:
//
//   VLK_UI_MENU_DEBUG=1 \
//   VLK_EDITOR_BROWSER_DEBUG="open:scenes/ui_demo.scene;wait:600;quit" \
//   ./build/bin/Sandbox

namespace {

struct DriverStep {
    enum class Kind { Click, RightClick, Key, LogState, Finish } kind;
    std::string target; // node name (Click/RightClick)
    KeyCode key = 0;
};

struct DriverState {
    bool armed = false;
    size_t step = 0;
    double nextAt = 0.0;
    std::vector<DriverStep> script;
};

DriverState& driverState() {
    static DriverState state;
    return state;
}

Node* driverSceneRoot() {
    const EngineContext* ctx = currentContext();
    return ctx == nullptr ? nullptr : ctx->sceneRoot;
}

/// The demo node tree (after the editor activates ui_demo.scene).
Node* driverDemoRoot() {
    Node* sceneRoot = driverSceneRoot();
    if (sceneRoot == nullptr)
        return nullptr;
    if (sceneRoot->findChild("menu-bar", true) != nullptr)
        return sceneRoot;
    return nullptr;
}

/// Connects "triggered"/"confirmed"/"cancelled" logs onto the demo tree's
/// menu items + dialogs (context-menu items connect separately — they are
/// created lazily on the right-click).
void driverConnectLogs(Node& treeRoot) {
    treeRoot.forEachChild(
        [&](Node& node) {
            if (auto* item = dynamic_cast<MenuItem*>(&node)) {
                item->signal("triggered").connect([item] {
                    VLK_LOG_INFO("UI5: signal 'triggered' fired on [{}] '{}'", item->name(),
                                 item->text);
                });
            } else if (auto* dialog = dynamic_cast<Dialog*>(&node)) {
                dialog->signal("confirmed").connect([dialog] {
                    VLK_LOG_INFO("UI5: signal 'confirmed' fired on [{}]", dialog->name());
                });
                dialog->signal("cancelled").connect([dialog] {
                    VLK_LOG_INFO("UI5: signal 'cancelled' fired on [{}]", dialog->name());
                });
            }
        },
        /*recursive=*/true);
}

const WidgetNode* driverWidget(const std::string& name) {
    Node* sceneRoot = driverSceneRoot();
    if (sceneRoot == nullptr)
        return nullptr;
    return dynamic_cast<const WidgetNode*>(sceneRoot->findChild(name, true));
}

void driverPostClick(const glm::vec2& point, const MouseButton button = 0) {
    auto& bus = EventBus::get();
    bus.post(MouseMoved{0, point.x, point.y, 0.0, 0.0});
    bus.post(MouseButtonPressed{0, button, 0});
    bus.post(MouseButtonReleased{0, button, 0});
}

void driverPostKey(const KeyCode key) {
    EventBus::get().post(KeyPressed{0, key, 0, false});
}

void driverTick() {
    DriverState& d = driverState();
    if (!d.armed) {
        d.armed = true;
        d.nextAt = steadySeconds() + 2.0; // let the app finish booting
        d.script = {
            {DriverStep::Kind::Click, "menu-file"},   // File -> dropdown opens,
                                                      // first item selected
            {DriverStep::Kind::Key, "New", kKeyEnter}, // trigger "New" ->
                                                       // 'triggered' + the scene
                                                       // connection opens the dialog
            {DriverStep::Kind::Click, "click-me"},    // behind the dialog: blocked
            {DriverStep::Kind::LogState, "state"},    // dialog still open (modality)
            {DriverStep::Kind::Key, "Esc", kKeyEscape}, // Esc -> cancel
            {DriverStep::Kind::RightClick, "visuals-panel"}, // context menu opens
            {DriverStep::Kind::Key, "Down", kKeyDown},
            {DriverStep::Kind::Key, "Enter", kKeyEnter}, // context item triggers
            {DriverStep::Kind::Finish, "done"},
        };
        VLK_LOG_INFO("UI5: debug driver armed (VLK_UI_MENU_DEBUG)");
        if (Node* demoRoot = driverDemoRoot())
            driverConnectLogs(*demoRoot);
        else
            VLK_LOG_WARN("UI5: driver armed but no menu-bar found in the scene tree "
                         "(is ui_demo.scene active?)");
    }

    const double now = steadySeconds();
    while (d.step < d.script.size() && now >= d.nextAt) {
        d.nextAt = now + 0.6;
        const DriverStep& step = d.script[d.step++];
        switch (step.kind) {
            case DriverStep::Kind::Click:
            case DriverStep::Kind::RightClick: {
                if (const WidgetNode* widget = driverWidget(step.target)) {
                    VLK_LOG_INFO("UI5: driver step {}: {} '{}'", d.step - 1,
                                 step.kind == DriverStep::Kind::Click ? "click"
                                                                      : "right-click",
                                 step.target);
                    driverPostClick(widget->rect.center(),
                                    step.kind == DriverStep::Kind::Click ? 0 : 1);
                } else {
                    VLK_LOG_WARN("UI5: driver step {}: node '{}' not found", d.step - 1,
                                 step.target);
                }
                break;
            }
            case DriverStep::Kind::Key:
                VLK_LOG_INFO("UI5: driver step {}: key {}", d.step - 1,
                             static_cast<int>(step.key));
                driverPostKey(step.key);
                break;
            case DriverStep::Kind::LogState: {
                Node* sceneRoot = driverSceneRoot();
                if (sceneRoot != nullptr) {
                    if (const auto* dialog = dynamic_cast<const Dialog*>(
                            sceneRoot->findChild("confirm-dialog", true))) {
                        VLK_LOG_INFO("UI5: state: confirm-dialog open={} (click behind "
                                     "was blocked: modality)",
                                     dialog->isOpen());
                    }
                    if (const auto* menu = dynamic_cast<const Menu*>(
                            sceneRoot->findChild("menu-file", true))) {
                        VLK_LOG_INFO("UI5: state: menu-file open={} selected={}",
                                     menu->isOpen(), menu->selectedIndex());
                    }
                }
                break;
            }
            case DriverStep::Kind::Finish: {
                if (Node* sceneRoot = driverSceneRoot()) {
                    if (const auto* dialog =
                            dynamic_cast<const Dialog*>(sceneRoot->findChild("confirm-dialog", true))) {
                        VLK_LOG_INFO("UI5: final confirm-dialog open={} title='{}'",
                                     dialog->isOpen(), dialog->title);
                    }
                    if (const auto* menu =
                            dynamic_cast<const Menu*>(sceneRoot->findChild("menu-file", true))) {
                        VLK_LOG_INFO("UI5: final menu-file open={} items={} selected={}",
                                     menu->isOpen(), menu->popupItems().size(),
                                     menu->selectedIndex());
                    }
                }
                VLK_LOG_INFO("UI5: driver complete");
                break;
            }
        }
    }
}

} // namespace

// -- Type registration ----------------------------------------------------------
// Registered from the UI module itself (static init runs wherever the engine
// library is linked), so scenes deserialize menu/dialog nodes without an
// explicit per-widget line in Application.cpp's registration list (same
// pattern as TextInput — re-registration elsewhere is harmless). Also
// installs the lazy `contextMenu` PopupMenu builder used by the base
// WidgetNode right-click hook.

namespace {

void defaultContextMenuOpener(WidgetNode& owner, const glm::vec2 point) {
    auto popup = std::make_shared<PopupMenu>(owner.name() + "-context-menu");
    for (const std::string& label : owner.contextMenu)
        popup->addItem(label);
    owner.addChild(popup); // starts immediately inside a started tree
    popup->open(point);
    if (menuDebugEnabled())
        VLK_LOG_INFO("UI5: [{}] context menu opened at ({:.0f}, {:.0f}) with {} item(s)",
                     owner.name(), point.x, point.y, popup->popupItems().size());
}

const bool registeredMenuTypes = [] {
    registerNodeType<MenuItem>();
    registerNodeType<Menu>();
    registerNodeType<MenuBar>();
    registerNodeType<PopupMenu>();
    registerNodeType<Dialog>();
    WidgetNode::setContextMenuOpener(&defaultContextMenuOpener);
    return true;
}();

} // namespace

} // namespace vlk

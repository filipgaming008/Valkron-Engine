#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Event/EngineEvents.hpp"
#include "vlk/Event/EventBus.hpp"
#include "vlk/Node/TransformNode.hpp"
#include "vlk/Serialize/Serialize.hpp"
#include "vlk/UI/Theme.hpp"

#include <glm/glm.hpp>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vlk {

class Font;     // vlk/UI/Text.hpp
class UIBatch;  // vlk/UI/UIRenderer.hpp

/// 2D axis-aligned rectangle in pixels (UI space, origin top-left).
struct VLK_API UIRect {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;

    bool contains(glm::vec2 point) const {
        return point.x >= x && point.y >= y && point.x < x + width && point.y < y + height;
    }
    glm::vec2 center() const { return {x + width * 0.5f, y + height * 0.5f}; }
};

/// Anchor-based UI widget: the rect is defined by normalized anchors within
/// the parent's rect plus pixel offsets. Anchors default to absolute
/// positioning (top-left origin).
///
/// Widgets are TransformNodes so they nest inside scenes, serialize through
/// the same path, and can host scripts. Visual rendering (quads/text) is
/// rendered by the UI pass; state/logic is fully testable headless.
class VLK_API WidgetNode : public TransformNode {
public:
    VLK_NODE_TYPE(WidgetNode, "WidgetNode")

    WidgetNode() = default;
    explicit WidgetNode(std::string_view name) : TransformNode(name) {}

    // -- Layout (anchors + offsets) -------------------------------------------
    /// anchors: normalized (0..1) corners within the parent rect.
    /// offsets: pixel distances from the anchored corners (left, top, right, bottom).
    glm::vec4 anchors{0.0f, 0.0f, 0.0f, 0.0f};
    glm::vec4 offsets{0.0f, 0.0f, 100.0f, 40.0f};

    /// Computed pixel rect from the last layout pass (defaults to offsets
    /// until a parent size is known).
    UIRect rect;

    /// Recomputes rect from (parentRect or screen) then lays out children.
    /// Template method: the rect math above is fixed, and children are
    /// arranged through the virtual arrangeChildren hook (LayoutGroup
    /// overrides it — see Containers.hpp).
    void layout(const UIRect& parentRect);

    /// Arranges this widget's children within its CURRENT rect, without
    /// recomputing rect from anchors/offsets. LayoutGroup calls this after
    /// assigning a child's rect directly, so a nested container arranges
    /// inside its assigned slot instead of re-deriving its own rect.
    void layoutChildren();

    /// Natural content size in px. The default is the widget's offsets span
    /// (the size implied by its offsets, i.e. the absolute-positioning size).
    /// Widgets with intrinsic content override it — Label measures its text;
    /// containers sum/stack their children. LayoutGroup resolves Hug children
    /// to preferredSize and measures itself with it when IT is a Hug child.
    virtual glm::vec2 preferredSize() const;

    // -- State -----------------------------------------------------------------
    glm::vec4 color{0.25f, 0.27f, 0.33f, 1.0f};
    bool visible = true;
    bool focusable = false;
    bool focused = false; // set via focus management (one per focus group)

    bool hovered = false;
    bool pressed = false;

    // -- Visual richness (UI-3) --------------------------------------------------
    /// Multiplies this widget's painted alpha (clamped to 0..1 at paint time).
    /// The paint traversal multiplies it through to children, so a container
    /// at 0.5 fades its whole subtree. Serialized as "opacity".
    float opacity = 1.0f;

    /// Duration of the hover/press/focus background color fade, in seconds
    /// (linear fades only — no tweening). The fade advances in onUpdate
    /// ticks; widgets painted without ticks snap directly to the resolved
    /// style color (fade-at-rest == the resolved style). Serialized as
    /// "hoverFadeSeconds".
    float hoverFadeSeconds = 0.08f;

    /// Animation hook: called from the tick with the linear blend of the
    /// in-flight style transition — 0 = the color the fade started from, 1 =
    /// settled on the current interaction state's color. The default fades
    /// the painted background (see displayedBackground); subclasses may
    /// override for custom transitions.
    virtual void onStyleTransition(float t);

    /// Optional per-node PARTIAL style override (UI-2 theming): non-zeroed
    /// fields win over the theme (which itself wins over the member
    /// defaults — see resolvedStyle); zeroed fields inherit. Serialized as a
    /// "styleOverride" object when it carries any set field (only the
    /// non-zeroed fields are written).
    std::optional<WidgetStyle> styleOverride;

    /// Scene-level theme hint (UI-2): a scene may set
    /// "theme": "themes/dark.json" on a widget — by convention the ROOT
    /// panel. Applied through UIRenderer::applyThemeHint when deserialized;
    /// FIRST-LOADED-WINS (later hints in the same load are ignored until an
    /// explicit UIRenderer::setTheme/loadTheme re-arms them). Serialized only
    /// when non-empty. The theme is global per build — it styles the whole
    /// widget tree, not the subtree under the carrying node.
    std::string themeHint;

    /// Resolves this widget's effective style, per field with the zero-inherit
    /// convention (see WidgetStyle): styleOverride (non-zeroed fields win) ->
    /// the theme's entry for this widget's vlkTypeName() (non-zeroed fields
    /// win) -> the member defaults (defaultStyle()). A type absent from the
    /// theme resolves entirely from the member defaults.
    WidgetStyle resolvedStyle(const Theme& theme) const;

    bool hitTest(glm::vec2 point) const { return visible && rect.contains(point); }

    void setFocused(bool focus) {
        focused = focus;
        onFocusChanged();
    }

    // -- Popups, modality + input capture (UI-5) --------------------------------
    //
    // LAYERING RULE: widgets whose isPopupLayer() is true (an open Menu
    // dropdown, PopupMenu or Dialog) render ABOVE every normal widget — the
    // paint traversal (paintWidgets) runs a MAIN pass that skips popup
    // subtrees, then a POPUP pass that paints them last (in tree order).
    //
    // INPUT-CAPTURE CONTRACT: opening a popup/dialog pushes it onto the
    // capture stack (captureRoot() = top-most). While a root owns capture:
    //   - widgets OUTSIDE it freeze their hover state,
    //   - clicks outside are consumed (never delivered behind): the first
    //     outside widget in subscription order closes the popup when
    //     closesOnOutsideClick() (menus); dialogs block without closing
    //     (modality) — the popup's own pre-base subscription catches clicks
    //     landing on empty space,
    //   - the popup takes focus on open (defocusing everything else) and
    //     handles its keys while it is the capture root (Esc/arrows/Enter).
    //
    // The base mouse routing below implements the outside half of the
    // contract; MenuPopup/Dialog (vlk/UI/Menu.hpp) implement the popup half.

    /// True while this widget's subtree paints in the popup layer (an OPEN
    /// popup — closed ones paint nothing and stay in the main pass).
    virtual bool isPopupLayer() const { return false; }

    /// Called on the active capture root when a click lands outside it.
    /// Menus close; dialogs deliberately stay open (modality).
    virtual void onCaptureOutsideClick() {}

    /// Whether the capture root closes itself on an outside click (menus:
    /// yes; dialogs: no — they only consume the click).
    virtual bool closesOnOutsideClick() const { return true; }

    /// The region the capture covers (popups may extend past their widget's
    /// own rect — a Menu's dropdown hangs below its bar button).
    virtual bool captureContains(glm::vec2 point) const { return hitTest(point); }

    /// Right-click hook (button 1 on a hovered widget). The default opens
    /// this widget's `contextMenu` popup (when the property lists items and
    /// the menu module is linked — see setContextMenuOpener).
    ///
    /// DEFERRAL CONTRACT: opening builds + STARTS a PopupMenu subtree, which
    /// subscribes to the EventBus — and EventBus handlers run under the
    /// bus lock (subscribing inside one deadlocks). The open is therefore
    /// QUEUED here and executed by flushDeferredContextMenus(), called from
    /// the widget tick (the Application's frame) and from tests right after
    /// the synthetic right-click.
    virtual void onContextMenu(glm::vec2 point);

    /// Runs the queued context-menu opens (see onContextMenu). Idempotent.
    static void flushDeferredContextMenus();

    /// The active capture root (top-most open popup/dialog), or nullptr.
    static WidgetNode* captureRoot();
    static void pushCapture(WidgetNode* popupRoot);
    static void popCapture(WidgetNode* popupRoot);

    /// True when `widget` is this widget or a descendant of it — i.e. input
    /// that may pass through while THIS widget owns the capture.
    bool captures(const WidgetNode& widget) const {
        return &widget == this || widget.isDescendantOf(this);
    }

    /// Last cursor position seen by the base MouseMoved routing (MouseButton
    /// events carry no position — right-clicks/context menus use this).
    static glm::vec2 lastCursorPosition();
    static void trackCursorPosition(glm::vec2 position);

    /// Hook installed by the menu module (Menu.cpp static init): opens a
    /// PopupMenu with `owner`'s `contextMenu` items at the point. Null when
    /// no menu implementation is linked. Kept as a free function pointer so
    /// Widget.hpp stays decoupled from Menu.hpp.
    using ContextMenuOpener = void (*)(WidgetNode& owner, glm::vec2 point);
    static void setContextMenuOpener(ContextMenuOpener opener);

    /// Right-click context menu owned by this widget: the item LABELS. A
    /// right-click on the widget opens a PopupMenu listing them (created
    /// lazily as a child named "<name>-context-menu"). Serialized as the
    /// "contextMenu" string array when non-empty.
    std::vector<std::string> contextMenu;

    /// Programmatic interaction entry points (the UI event routing in
    /// onStart calls these; tests use them directly).
    virtual void onMouseEnter() {}
    virtual void onMouseExit() {}
    virtual void onMouseDown(glm::vec2) { pressed = true; }
    virtual void onMouseUp(glm::vec2) { pressed = false; }

    /// Keyboard/gamepad activation (ui_accept while focused): buttons emit
    /// "pressed", checkboxes toggle. No-op by default.
    virtual void accept() {}

    /// Serializes layout/appearance for subclasses (call from
    /// vlkSerializeProperties AFTER Node::vlkSerialize).
    void vlkSerializeWidget(Serializer& s);

    void vlkSerializeProperties(Serializer& s) override {
        TransformNode::vlkSerializeProperties(s);
        vlkSerializeWidget(s);
    }

    /// Paint hook (milestone D): appends this widget's visuals to `batch` in
    /// top-left pixel coordinates. The default paints one quad with `color`;
    /// subclasses extend or override it (text via batch.addText). Only
    /// called for visible widgets, in tree order (parents first).
    virtual void onPaint(UIBatch& batch);

    /// Renderer-free paint traversal: lays out every widget under (or equal
    /// to) `widgetRoot` against `framebufferSize` and paints the visible
    /// ones into `batch` in tree order. UIRenderer::buildFrame drives this
    /// with its GPU-bound batch; tests can pass any UIBatch fake.
    static void paintWidgets(Node& widgetRoot, glm::vec2 framebufferSize, UIBatch& batch);

protected:
    void onStart() override;
    void onDestroy() override;
    void onUpdate(float dt) override;

    /// The background color this widget paints right now: the resolved
    /// style's state background while no fade is in flight (the fade-at-rest
    /// contract: equal to the resolved style), otherwise the in-flight
    /// linear blend produced by onStyleTransition.
    glm::vec4 displayedBackground(const WidgetStyle& style) const;

    /// Scales `color`'s alpha by the paint traversal's effective opacity (rgb
    /// untouched — straight-alpha blending).
    glm::vec4 applyOpacity(const glm::vec4& paintColor) const {
        return {paintColor.r, paintColor.g, paintColor.b,
                paintColor.a * paintOpacity_};
    }

    /// The widget's member fields as a complete fallback style — the LAST
    /// resolution layer in resolvedStyle (the pre-theming hardcoded colors).
    /// Base: the generic `color` as the background. State widgets override
    /// (Button's hover/pressed/focused colors, CheckBox's checked accent,
    /// Slider's track/fill, Label's text color/size).
    virtual WidgetStyle defaultStyle() const;

    // Per-widget animation state for the hover/press fade (see
    // hoverFadeSeconds / onStyleTransition).
    glm::vec4 fadeFrom_{0.0f};   ///< color the in-flight fade started from
    glm::vec4 fadeTo_{0.0f};     ///< target color (the current state's background)
    float fadeElapsed_ = 1.0f;   ///< seconds since the fade started; >= duration = settled
    glm::vec4 fadeColor_{0.0f};  ///< the in-flight blend (onStyleTransition output)
    bool fadeStarted_ = false;   ///< false until the first tick anchored the fade state

    /// Effective opacity for the CURRENT paint pass (the product of this
    /// widget's opacity and its ancestors'; set by the paintWidgets
    /// traversal, 1 for direct onPaint calls).
    float paintOpacity_ = 1.0f;

    /// Arranges widget children within `contentRect` (this widget's rect
    /// after layout()). The default runs the anchors+offsets pass: children
    /// position themselves from their own anchors against this rect.
    /// LayoutGroup overrides it to position children sequentially — in that
    /// case the children's own anchors are ignored (documented in
    /// Containers.hpp).
    virtual void arrangeChildren(const UIRect& contentRect);

    /// True when this widget positions its widget children itself (their own
    /// anchors are ignored by the layout pass). The paint traversal skips the
    /// per-child anchor re-layout for such containers' children, so arranged
    /// rects survive the frame.
    virtual bool positionsChildren() const { return false; }

    /// The parent rect THIS widget lays out against (UI-5). The default is
    /// the caller's parent rect; chrome widgets override it to dock to the
    /// SCREEN (the outermost ancestor widget's rect) wherever they are
    /// authored in the tree — MenuBar docks the top edge, Dialog spans the
    /// whole screen for its dim overlay.
    virtual UIRect layoutParentRect(const UIRect& parentRect) const { return parentRect; }

    virtual void onFocusChanged() {}

private:
    /// One paint pass over `node`'s widget children. `popupLayer` selects the
    /// pass mode: false = the MAIN pass (popup subtrees are skipped — they
    /// paint in the popup pass below), true = the POPUP pass (everything
    /// paints inline, nested popups included).
    static void paintWidgetChildren(Node& node, const UIRect& parentRect, UIBatch& batch,
                                    float parentOpacity, bool popupLayer);

    /// The popup pass: walks the tree in order and paints every visible
    /// isPopupLayer() subtree AFTER all normal widgets (the UI-5 layering
    /// rule — popups render above everything).
    static void paintPopupLayer(Node& node, const UIRect& parentRect, UIBatch& batch,
                                float parentOpacity);

    EventBus::Connection mouseMoved_;
    EventBus::Connection mousePressed_;
    EventBus::Connection mouseReleased_;
};

/// A plain container widget (background color, groups children for layout).
/// Painting (UI-3): with `styleOverride.texturePath` set (and the batch able
/// to resolve that texture) the panel renders as a nine-slice brush — 9
/// quads with `sliceInsets`-sized corners; otherwise it falls back to the
/// SDF rounded-rect path shared by all widgets.
class VLK_API Panel final : public WidgetNode {
public:
    VLK_NODE_TYPE(Panel, "Panel")
    using WidgetNode::WidgetNode;

    void onPaint(UIBatch& batch) override;
};

/// Clickable button; emits "pressed" on click (mouse or ui_accept focus).
class VLK_API Button final : public WidgetNode {
public:
    VLK_NODE_TYPE(Button, "Button")
    using WidgetNode::WidgetNode;

    // UI-2: these state colors are the MEMBER-DEFAULT layer of style
    // resolution (fallbacks when no styleOverride/theme field wins).
    glm::vec4 normalColor{0.22f, 0.49f, 0.82f, 1.0f};
    glm::vec4 hoverColor{0.31f, 0.60f, 0.93f, 1.0f};
    glm::vec4 pressedColor{0.16f, 0.36f, 0.64f, 1.0f};

    void onMouseDown(glm::vec2 point) override;
    void onMouseUp(glm::vec2 point) override;
    void onFocusChanged() override;
    void accept() override;
    void onPaint(UIBatch& batch) override;

protected:
    WidgetStyle defaultStyle() const override;
    void onStart() override;
    void updateColor();
};

/// Toggle widget; emits "toggled" on click.
class VLK_API CheckBox final : public WidgetNode {
public:
    VLK_NODE_TYPE(CheckBox, "CheckBox")
    using WidgetNode::WidgetNode;

    bool checked = false;
    // Member-default layer (see Button): unchecked box fill, checked accent.
    glm::vec4 checkedColor{0.24f, 0.68f, 0.44f, 1.0f};
    glm::vec4 uncheckedColor{0.4f, 0.42f, 0.47f, 1.0f};

    void onMouseUp(glm::vec2 point) override;
    void accept() override;
    void onPaint(UIBatch& batch) override;

    void vlkSerializeProperties(Serializer& s) override {
        TransformNode::vlkSerializeProperties(s);
        vlkSerializeWidget(s);
        s.field("checked", checked);
    }

protected:
    WidgetStyle defaultStyle() const override;
    void onStart() override;

private:
    void syncColor();
};

/// Draggable 0..1 value widget; emits "value_changed" while dragging.
class VLK_API Slider final : public WidgetNode {
public:
    VLK_NODE_TYPE(Slider, "Slider")
    using WidgetNode::WidgetNode;

    float value = 0.5f; // 0..1
    // Member-default layer (see Button): track fill, value accent.
    glm::vec4 trackColor{0.18f, 0.19f, 0.24f, 1.0f};
    glm::vec4 fillColor{0.85f, 0.65f, 0.2f, 1.0f};

    void onMouseDown(glm::vec2 point) override;
    void onMouseUp(glm::vec2 point) override;
    /// Sets the value (clamped) and emits "value_changed".
    void setValue(float newValue, bool emit = true);
    /// Maps a point within the rect to a 0..1 value.
    float valueAtPoint(glm::vec2 point) const;
    void onPaint(UIBatch& batch) override;

    void vlkSerializeProperties(Serializer& s) override {
        TransformNode::vlkSerializeProperties(s);
        vlkSerializeWidget(s);
        s.field("value", value);
    }

protected:
    WidgetStyle defaultStyle() const override;
    void onStart() override;
    void onDestroy() override;

private:
    EventBus::Connection sliderMoved_;
    bool dragging_ = false;
};

/// Single-line editable text field (UI-4): caret, selection, clipboard and
/// IME-composited character entry.
///
/// Editing model: `caret`/`anchor` are BYTE indices into the UTF-8 `text`
/// (movement is UTF-8-aware — it never lands on a continuation byte; glyph
/// metrics are per-byte, exact for the ASCII the Font bakes). Editing ops are
/// public so tests drive the state machine headless; the EventBus
/// subscriptions (installed in onStart) route the window's raw events into
/// the same ops: TextTyped inserts (one event per codepoint, IME-composited),
/// KeyPressed handles arrows/Home/End/Backspace/Delete (Shift extends the
/// selection), Enter emits "submitted", Ctrl+A/C/X drive selection +
/// clipboard.
///
/// Focus: the widget reacts to keyboard only while `focused`. A click inside
/// focuses it and defocuses every other widget in the tree (one focused
/// widget per tree — the game UI has no separate focus groups yet). Click
/// positions the caret via Font metrics (glyph-width walk); double-click
/// selects the word under the cursor; press-drag-select extends the
/// selection from the press anchor.
///
/// Input-gating interplay with the editor (documented contract): Window
/// publishes raw GLFW events to the EventBus unconditionally — the editor's
/// ImGui consumes its own copy through its backend, and the
/// InputManager::setUIWantsInput gate applies only to game ACTIONS. So a
/// focused TextInput receives keys even while the editor viewport is
/// hovered; the game-UI widget only acts on them when focused, and apps that
/// must not react under the editor gate on context().playing.
///
/// Clipboard: goes through the Window facade (context().window). Headless
/// (no frame context / no window) a process-local string stands in — tests
/// round-trip through it without GLFW.
///
/// Rendering (riding the shared paint pipeline): the background is the
/// standard SDF path (base onPaint — themed, fade-aware, focused state
/// color); the text is a glyph run; the selection highlight and the caret
/// bar are PLAIN quads (crisp rectangles — SDF shaping adds nothing for
/// straight edges and keeps headless fake-sink assertions simple). The caret
/// blinks at 2 Hz off context().frameTime; while the frame context carries no
/// advancing time (see the Application integration note) it falls back to
/// paint-observed time so the blink still runs.
///
/// Verification hook: with VLK_UI_TEXTINPUT_DEBUG set, the FIRST TextInput
/// that starts arms a scripted driver (see TextInput.cpp) that exercises a
/// demo pair of fields through the real EventBus path and logs the resulting
/// text/caret/selection/signal/clipboard state. Inert without the env var.
class VLK_API TextInput final : public WidgetNode {
public:
    VLK_NODE_TYPE(TextInput, "TextInput")
    using WidgetNode::WidgetNode;

    // -- Content ---------------------------------------------------------------
    std::string text;
    std::string placeholder;  ///< painted (dimmed) while text is empty
    int max_length = 256;     ///< maximum UTF-8 byte length of `text`
    bool password = false;    ///< paints one '*' mask glyph per byte of `text`

    /// Explicit font override; nullptr defers to UIBatch::font() (the UI
    /// renderer's default font). Not serialized.
    std::shared_ptr<Font> font;

    // -- Editing state (byte indices into text) ---------------------------------
    size_t caretIndex() const { return caret_; }
    size_t anchorIndex() const { return anchor_; }
    bool hasSelection() const { return caret_ != anchor_; }
    size_t selectionBegin() const { return std::min(caret_, anchor_); }
    size_t selectionEnd() const { return std::max(caret_, anchor_); }
    /// The currently selected byte range as a string (empty without a selection).
    std::string selectedText() const {
        return text.substr(selectionBegin(), selectionEnd() - selectionBegin());
    }
    /// What paint draws: text, or one mask glyph per byte in password mode.
    std::string displayText() const;

    // -- Editing operations (the EventBus handlers and tests call these) --------
    /// Inserts at the caret, replacing any selection, clamped to max_length
    /// (never splitting a UTF-8 sequence). Emits "text_changed" when the
    /// text changed.
    void insert(std::string_view inserted);
    /// Deletes backwards: the selection, else the character before the caret.
    void backspace();
    /// Deletes forwards: the selection, else the character after the caret.
    void del();
    /// Caret movement; without `extend` the selection collapses (a plain
    /// Left with a selection jumps to the selection's begin end — see
    /// handleKeyPressed). Emits nothing (movement does not change the text).
    void moveLeft(bool extendSelection = false);
    void moveRight(bool extendSelection = false);
    void moveHome(bool extendSelection = false);
    void moveEnd(bool extendSelection = false);
    /// Moves the caret to a byte index (clamped, UTF-8-aligned backwards).
    void moveCaretTo(size_t byteIndex, bool extendSelection = false);
    void selectAll();
    /// Collapses the selection onto the caret.
    void clearSelection();
    void copyToClipboard() const;
    void cutToClipboard();
    void pasteFromClipboard();

    // -- Event entry points (public for headless tests) --------------------------
    /// Routes one key event; returns true when consumed (focused widgets
    /// consume handled keys so widgets below/behind don't react).
    bool handleKeyPressed(KeyCode code, KeyModifier modifiers);
    /// Inserts one IME-composited codepoint (ignored while unfocused).
    void handleTextTyped(uint32_t codepoint);

    // -- WidgetNode ---------------------------------------------------------------
    void onPaint(UIBatch& batch) override;
    glm::vec2 preferredSize() const override;

    void vlkSerializeProperties(Serializer& s) override {
        TransformNode::vlkSerializeProperties(s);
        vlkSerializeWidget(s);
        s.field("text", text);
        s.field("placeholder", placeholder);
        s.field("maxLength", max_length);
        s.field("password", password);
        if (!s.isSaving()) {
            // Loaded text: park the caret at the end (fresh editing state).
            caret_ = anchor_ = text.size();
        }
    }

protected:
    WidgetStyle defaultStyle() const override;
    void onStart() override;
    void onDestroy() override;
    void onMouseDown(glm::vec2 point) override;
    void onFocusChanged() override;

private:
    /// The font click-mapping/painting use: the explicit override, else the
    /// last font painted with (the batch's default is only known at paint
    /// time). Null until the first paint with any font available.
    const Font* effectiveFont() const;

    /// Byte index whose glyphs end nearest `x` (px, rect space) — the glyph
    /// width walk that maps clicks to carets. The click lands after a glyph
    /// once it passes the glyph's midpoint.
    size_t caretAtX(float x) const;
    /// Pen x offset (px, rect space) of byte index `byteIndex` within
    /// displayText() at the resolved fontSize.
    float displayOffsetX(size_t byteIndex) const;

    /// Focuses this widget and defocuses every other widget in the tree.
    void takeFocus();

    /// Blink clock: context().frameTime when the frame context advances it,
    /// else paint-observed time (see the class comment).
    double blinkTime() const;

    void emitTextChanged();

    size_t caret_ = 0;
    size_t anchor_ = 0;
    bool dragging_ = false;

    // Double-click detection (steady seconds, rect space x).
    double lastClickTime_ = -10.0;
    float lastClickX_ = 0.0f;

    // Last MouseMoved cursor position (MouseButtonPressed carries no
    // position — clicks use this).
    glm::vec2 lastCursorPosition_{};
    float textPaddingX_ = 8.0f; ///< text inset from the rect's left edge
    float caretWidth_ = 2.0f;

    // Blink fallback clock (paint-observed time; see blinkTime).
    double paintClock_ = 0.0;
    double lastPaintStamp_ = -1.0;
    int lastLoggedBlinkPhase_ = -1; ///< VLK_UI_TEXTINPUT_DEBUG phase-flip logs

    const Font* lastPaintFont_ = nullptr;

    EventBus::Connection keyPressed_;
    EventBus::Connection textTyped_;
    // Own mouse subscriptions, installed BEFORE the base routing (which
    // consumes clicks and passes the rect center — TextInput needs the real
    // cursor position for caret mapping).
    EventBus::Connection mouseMoved_;
    EventBus::Connection mousePressed_;
    EventBus::Connection mouseReleased_;
};

/// Read-only fill indicator (0..1).
class VLK_API ProgressBar final : public WidgetNode {
public:
    VLK_NODE_TYPE(ProgressBar, "ProgressBar")
    using WidgetNode::WidgetNode;

    float value = 0.0f; // 0..1
    // Member-default layer (see Button): the value accent (the track is the
    // widget `color`).
    glm::vec4 fillColor{0.36f, 0.72f, 0.42f, 1.0f};

    void setValue(float newValue) { value = std::clamp(newValue, 0.0f, 1.0f); }
    void onPaint(UIBatch& batch) override;

    void vlkSerializeProperties(Serializer& s) override {
        TransformNode::vlkSerializeProperties(s);
        vlkSerializeWidget(s);
        s.field("value", value);
    }

protected:
    WidgetStyle defaultStyle() const override;
};

/// Text widget: draws `text` with its top-left at the rect origin, scaled
/// from the font's baked pixel height to `fontSize`. Uses the UI renderer's
/// default font unless `font` is set. Labels paint no background; `color`
/// only affects them when a subclass/custom paint draws it.
class VLK_API Label final : public WidgetNode {
public:
    VLK_NODE_TYPE(Label, "Label")
    using WidgetNode::WidgetNode;

    std::string text = "Label";
    // Member-default layer (see Button): text color + size.
    float fontSize = 24.0f;
    glm::vec4 textColor{1.0f, 1.0f, 1.0f, 1.0f};
    /// Explicit font override; nullptr defers to UIBatch::font() (the UI
    /// renderer's default font). Not serialized.
    std::shared_ptr<Font> font;

    void onPaint(UIBatch& batch) override;
    /// Text extents when a font is set (advance width at the resolved
    /// fontSize, height = that fontSize); falls back to the offsets-derived
    /// size otherwise (the paint-time batch font is not reachable from a
    /// const sizing query).
    glm::vec2 preferredSize() const override;

    void vlkSerializeProperties(Serializer& s) override {
        TransformNode::vlkSerializeProperties(s);
        vlkSerializeWidget(s);
        s.field("text", text);
        s.field("fontSize", fontSize);
        s.field("textColor", textColor);
    }

protected:
    WidgetStyle defaultStyle() const override;
};

} // namespace vlk

#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Event/EventBus.hpp"
#include "vlk/Node/TransformNode.hpp"
#include "vlk/Serialize/Serialize.hpp"
#include "vlk/UI/Theme.hpp"

#include <glm/glm.hpp>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>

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

    virtual void onFocusChanged() {}

private:
    static void paintWidgetChildren(Node& node, const UIRect& parentRect, UIBatch& batch,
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

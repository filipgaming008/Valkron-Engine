#include "vlk/UI/Widget.hpp"

#include "vlk/Core/Hash.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Event/EventBus.hpp"
#include "vlk/Event/EngineEvents.hpp"
#include "vlk/Serialize/Serialize.hpp"
#include "vlk/UI/UIRenderer.hpp"

#include <algorithm>

namespace vlk {

// -- Layout ------------------------------------------------------------------

void WidgetNode::layout(const UIRect& parentRect) {
    // Godot-style anchors+offsets: each edge = anchored corner position plus
    // its offset (offsets.x/y = distance from min corner, offsets.z/w =
    // distance from max corner; equal anchors => offsets.z/w are measured
    // from the same edge as x/y).
    const float minX = parentRect.x + anchors.x * parentRect.width + offsets.x;
    const float minY = parentRect.y + anchors.y * parentRect.height + offsets.y;
    const float maxX = parentRect.x + anchors.z * parentRect.width + offsets.z;
    const float maxY = parentRect.y + anchors.w * parentRect.height + offsets.w;

    rect.x = minX;
    rect.y = minY;
    rect.width = std::max(0.0f, maxX - minX);
    rect.height = std::max(0.0f, maxY - minY);

    // Children arrange themselves within this rect (containers override the
    // hook and position their children sequentially instead).
    arrangeChildren(rect);
}

void WidgetNode::arrangeChildren(const UIRect& contentRect) {
    // Default arrangement: children position themselves from their own
    // anchors+offsets within this widget's rect.
    forEachChild([contentRect](Node& child) {
        if (auto* widget = dynamic_cast<WidgetNode*>(&child))
            widget->layout(contentRect);
    }, /*recursive=*/false);
}

void WidgetNode::layoutChildren() {
    arrangeChildren(rect);
}

glm::vec2 WidgetNode::preferredSize() const {
    // The offsets span: the size under equal (absolute-positioning) anchors.
    // Content widgets (Label) and containers override this.
    return {std::max(0.0f, offsets.z - offsets.x), std::max(0.0f, offsets.w - offsets.y)};
}

// -- Event wiring (mouse interaction) ------------------------------------------

void WidgetNode::onStart() {
    auto* self = this;
    mouseMoved_ = EventBus::get().subscribe<MouseMoved>([self](const MouseMoved& e) {
        const bool inside = self->hitTest({static_cast<float>(e.x), static_cast<float>(e.y)});
        if (inside && !self->hovered) {
            self->hovered = true;
            self->onMouseEnter();
        } else if (!inside && self->hovered) {
            self->hovered = false;
            self->onMouseExit();
        }
        return false;
    });
    mousePressed_ = EventBus::get().subscribe<MouseButtonPressed>(
        [self](const MouseButtonPressed& e) {
            // Clicks require the cursor to be over the widget (hover state is
            // maintained by MouseMoved; the button event carries no position).
            if (e.button == 0 && self->visible && self->hovered) {
                self->onMouseDown(self->rect.center());
                return true; // consumed: widgets below don't react
            }
            return false;
        });
    mouseReleased_ = EventBus::get().subscribe<MouseButtonReleased>(
        [self](const MouseButtonReleased& e) {
            if (e.button == 0 && self->pressed) {
                self->onMouseUp(self->rect.center());
            }
            return false;
        });
}

void WidgetNode::onDestroy() {
    mouseMoved_.unsubscribe();
    mousePressed_.unsubscribe();
    mouseReleased_.unsubscribe();
}

void WidgetNode::vlkSerializeWidget(Serializer& s) {
    s.field("anchors", anchors);
    s.field("offsets", offsets);
    s.field("color", color);
    s.field("visible", visible);
    s.field("focusable", focusable);

    SerializeNode& raw = s.raw();
    if (s.isSaving()) {
        // Scene-level theme hint: written only when set (the root-panel
        // convention), re-applied on load through UIRenderer::applyThemeHint.
        if (!themeHint.empty())
            raw["theme"] = themeHint;
        // Partial style override: only non-zeroed fields are written — they
        // are the ones that win; zeroed fields reload as absent = inherit.
        if (styleOverride && WidgetStyle::anySet(*styleOverride)) {
            SerializeNode& overNode = raw["styleOverride"];
            overNode.makeObject();
            Serializer overSerializer(overNode, true);
            const auto writeColor = [&](std::string_view key, glm::vec4& value) {
                if (WidgetStyle::isSet(value))
                    overSerializer.field(key, value);
            };
            const auto writeScalar = [&](std::string_view key, float& value) {
                if (WidgetStyle::isSet(value))
                    overSerializer.field(key, value);
            };
            writeColor("background", styleOverride->background);
            writeColor("backgroundHover", styleOverride->backgroundHover);
            writeColor("backgroundPressed", styleOverride->backgroundPressed);
            writeColor("backgroundFocused", styleOverride->backgroundFocused);
            writeColor("textColor", styleOverride->text);
            writeColor("accent", styleOverride->accent);
            writeScalar("fontSize", styleOverride->fontSize);
            writeScalar("cornerRadius", styleOverride->cornerRadius);
            writeScalar("borderWidth", styleOverride->borderWidth);
        }
    } else {
        if (const SerializeNode* themeNode = raw.find("theme");
            themeNode != nullptr && themeNode->isString()) {
            themeHint = themeNode->asString();
            if (!themeHint.empty())
                UIRenderer::get().applyThemeHint(themeHint);
        }
        if (const SerializeNode* overNode = raw.find("styleOverride");
            overNode != nullptr && overNode->isObject()) {
            // Load onto a zeroed style: fields the file omits stay zeroed
            // (inherit from the theme / member defaults).
            styleOverride.emplace(WidgetStyle::zeroed());
            Serializer overSerializer(*const_cast<SerializeNode*>(overNode), false);
            styleOverride->vlkSerialize(overSerializer);
        }
    }
}

// -- Style resolution (UI-2 theming) ---------------------------------------------

/// Base fallback layer: the generic widget color paints the background (the
/// pre-theming look for Panel and the layout containers).
WidgetStyle WidgetNode::defaultStyle() const {
    WidgetStyle style;
    style.background = color;
    return style;
}

WidgetStyle WidgetNode::resolvedStyle(const Theme& theme) const {
    // Per-field chain: member defaults -> theme entry -> override (each layer
    // only replaces the fields it actually sets — zero-inherit).
    WidgetStyle resolved = defaultStyle();
    if (const WidgetStyle* themed = theme.find(vlkTypeName()))
        resolved = WidgetStyle::blend(resolved, *themed);
    if (styleOverride)
        resolved = WidgetStyle::blend(resolved, *styleOverride);
    return resolved;
}

// -- Painting (milestone D) -----------------------------------------------------

/// Default visuals: one quad covering the widget rect with the resolved
/// style's state background (theme-driven; the member `color` is the last
/// fallback layer). The uv points at the center of the batch's white texture
/// so the fragment coverage is 1 and the color passes through unmodified.
void WidgetNode::onPaint(UIBatch& batch) {
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    batch.addRect(rect, style.stateBackground(hovered, pressed, focused));
}

void WidgetNode::paintWidgets(Node& widgetRoot, const glm::vec2 framebufferSize,
                              UIBatch& batch) {
    const UIRect screen{0.0f, 0.0f, framebufferSize.x, framebufferSize.y};

    if (auto* rootWidget = dynamic_cast<WidgetNode*>(&widgetRoot)) {
        rootWidget->layout(screen);
        if (rootWidget->visible)
            rootWidget->onPaint(batch);
        paintWidgetChildren(*rootWidget, rootWidget->rect, batch);
        return;
    }
    paintWidgetChildren(widgetRoot, screen, batch);
}

/// Recursive helper: lays out the direct widget children of `node` against
/// `parentRect`, paints them, then descends. Non-widget containers are
/// traversed transparently so widgets nested inside plain nodes still paint
/// (laid out against the nearest ancestor widget's rect).
///
/// LayoutGroups are skipped for the per-child re-layout: they position their
/// children themselves inside their own layout pass (child anchors are
/// ignored), and re-running the anchor layout here would clobber the
/// arranged rects.
void WidgetNode::paintWidgetChildren(Node& node, const UIRect& parentRect, UIBatch& batch) {
    const auto* nodeWidget = dynamic_cast<const WidgetNode*>(&node);
    const bool parentArrangesChildren = nodeWidget != nullptr && nodeWidget->positionsChildren();

    node.forEachChild(
        [&](Node& child) {
            if (auto* widget = dynamic_cast<WidgetNode*>(&child)) {
                // Widgets laid out by an ancestor's layout() pass are already
                // correct; re-running is idempotent and covers widgets whose
                // ancestors skip layout (non-widget containers).
                if (!parentArrangesChildren)
                    widget->layout(parentRect);
                if (widget->visible)
                    widget->onPaint(batch);
                paintWidgetChildren(*widget, widget->rect, batch);
            } else {
                paintWidgetChildren(child, parentRect, batch);
            }
        },
        /*recursive=*/false);
}

void Button::onPaint(UIBatch& batch) {
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    const glm::vec4 fill = style.stateBackground(hovered, pressed, focused);
    // 2px darker border, then the state-driven fill. UI-3's SDF path replaces
    // this pair with style.cornerRadius/borderWidth + a real border color.
    batch.addRect(rect, glm::vec4(fill.r * 0.55f, fill.g * 0.55f, fill.b * 0.55f, fill.a));
    constexpr float border = 2.0f;
    if (rect.width > border * 2.0f && rect.height > border * 2.0f)
        batch.addRect(UIRect{rect.x + border, rect.y + border, rect.width - border * 2.0f,
                             rect.height - border * 2.0f},
                      fill);
}

WidgetStyle Button::defaultStyle() const {
    WidgetStyle style;
    style.background = normalColor;
    style.backgroundHover = hoverColor;
    style.backgroundPressed = pressedColor;
    style.backgroundFocused = hoverColor; // focused reads as hovered (updateColor parity)
    return style;
}

void CheckBox::onPaint(UIBatch& batch) {
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    // The checked box fill is the style's accent; unchecked paints the state
    // background (themed hover/press states apply while unchecked).
    batch.addRect(rect, checked ? style.accent
                                : style.stateBackground(hovered, pressed, focused));
    if (!checked)
        return;
    // Inner check mark, inset ~25% from the box edges, in the style's text
    // color.
    const float insetX = rect.width * 0.25f;
    const float insetY = rect.height * 0.25f;
    batch.addRect(UIRect{rect.x + insetX, rect.y + insetY, rect.width - insetX * 2.0f,
                         rect.height - insetY * 2.0f},
                  style.text);
}

WidgetStyle CheckBox::defaultStyle() const {
    WidgetStyle style;
    style.background = uncheckedColor;
    style.accent = checkedColor;
    style.text = {0.94f, 0.96f, 0.98f, 1.0f}; // the check-mark quad (was hardcoded)
    return style;
}

void Slider::onPaint(UIBatch& batch) {
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());

    // Track: the state background (themed hover/press apply; the member
    // default leaves them unset so the stock look has no state reaction).
    batch.addRect(rect, style.stateBackground(hovered, pressed, focused));

    const float fillWidth = rect.width * value;
    if (fillWidth > 0.0f)
        batch.addRect(UIRect{rect.x, rect.y, fillWidth, rect.height}, style.accent);

    // Thumb: a half-height square centered on the fill's leading edge, in the
    // style's text color.
    const float thumbWidth = std::max(8.0f, rect.height * 0.5f);
    if (rect.width > thumbWidth) {
        const float thumbX = std::clamp(rect.x + fillWidth - thumbWidth * 0.5f, rect.x,
                                        rect.x + rect.width - thumbWidth);
        batch.addRect(UIRect{thumbX, rect.y, thumbWidth, rect.height}, style.text);
    }
}

WidgetStyle Slider::defaultStyle() const {
    WidgetStyle style;
    style.background = trackColor;
    style.accent = fillColor;
    style.text = {0.92f, 0.94f, 0.97f, 1.0f}; // the thumb quad (was hardcoded)
    return style;
}

void ProgressBar::onPaint(UIBatch& batch) {
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    batch.addRect(rect, style.background); // the track (member `color` fallback)
    const float fillWidth = rect.width * value;
    if (fillWidth > 0.0f)
        batch.addRect(UIRect{rect.x, rect.y, fillWidth, rect.height}, style.accent);
}

WidgetStyle ProgressBar::defaultStyle() const {
    WidgetStyle style;
    style.background = color;
    style.accent = fillColor;
    return style;
}

void Label::onPaint(UIBatch& batch) {
    Font* usedFont = font.get();
    if (usedFont == nullptr)
        usedFont = batch.font(); // the batch's default font (null headless)
    if (usedFont == nullptr || !usedFont->valid() || text.empty())
        return;
    const WidgetStyle style = resolvedStyle(UIRenderer::get().theme());
    const float scale = style.fontSize / usedFont->pixelHeight();
    batch.addText(*usedFont, text, {rect.x, rect.y}, style.text, scale);
}

WidgetStyle Label::defaultStyle() const {
    WidgetStyle style;
    style.text = textColor;
    style.fontSize = fontSize;
    return style;
}

glm::vec2 Label::preferredSize() const {
    const Font* usedFont = font.get();
    if (usedFont == nullptr || !usedFont->valid() || text.empty())
        return WidgetNode::preferredSize(); // no measurable font: offsets size
    // Themed sizing: the resolved fontSize (override -> theme -> member).
    const float fontSize = resolvedStyle(UIRenderer::get().theme()).fontSize;
    const float scale = fontSize / usedFont->pixelHeight();
    return {usedFont->textWidth(text, scale), fontSize};
}

// -- Button ---------------------------------------------------------------------

void Button::onStart() {
    WidgetNode::onStart();
    focusable = true;
    updateColor();
}

void Button::onMouseDown(glm::vec2) {
    pressed = true;
    updateColor();
}

void Button::onMouseUp(glm::vec2) {
    const bool wasPressed = pressed;
    pressed = false;
    updateColor();
    if (wasPressed && hovered)
        emitSignal("pressed");
}

void Button::onFocusChanged() {
    updateColor();
}

void Button::accept() {
    emitSignal("pressed");
}

void Button::updateColor() {
    color = pressed ? pressedColor : (hovered ? hoverColor
                                              : (focused ? hoverColor : normalColor));
}

// -- CheckBox ---------------------------------------------------------------------

void CheckBox::onStart() {
    WidgetNode::onStart();
    focusable = true;
    syncColor();
}

void CheckBox::onMouseUp(glm::vec2) {
    checked = !checked;
    syncColor();
    emitSignal("toggled");
}

void CheckBox::accept() {
    checked = !checked;
    syncColor();
    emitSignal("toggled");
}

void CheckBox::syncColor() {
    color = checked ? checkedColor : uncheckedColor;
}

// -- Slider ------------------------------------------------------------------------

void Slider::onStart() {
    WidgetNode::onStart();
    focusable = true;
    sliderMoved_ = EventBus::get().subscribe<MouseMoved>(
        [this](const MouseMoved& e) {
            if (dragging_ && pressed)
                setValue(valueAtPoint({static_cast<float>(e.x), static_cast<float>(e.y)}));
            return false;
        });
}

void Slider::onDestroy() {
    sliderMoved_.unsubscribe();
    WidgetNode::onDestroy();
}

void Slider::onMouseDown(glm::vec2 point) {
    pressed = true;
    dragging_ = true;
    setValue(valueAtPoint(point));
}

void Slider::onMouseUp(glm::vec2) {
    // The value stays where the last drag position left it.
    dragging_ = false;
    pressed = false;
}

void Slider::setValue(float newValue, bool emit) {
    value = std::clamp(newValue, 0.0f, 1.0f);
    if (emit)
        emitSignal("value_changed");
}

float Slider::valueAtPoint(glm::vec2 point) const {
    if (rect.width <= 0.0f)
        return value;
    return std::clamp((point.x - rect.x) / rect.width, 0.0f, 1.0f);
}

} // namespace vlk

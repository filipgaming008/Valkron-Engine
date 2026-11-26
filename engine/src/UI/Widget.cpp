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
}

// -- Painting (milestone D) -----------------------------------------------------

/// Default visuals: one quad covering the widget rect with the widget color.
/// The uv points at the center of the batch's white texture so the fragment
/// coverage is 1 and the color passes through unmodified.
void WidgetNode::onPaint(UIBatch& batch) {
    batch.addRect(rect, color);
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
    // 2px darker border, then the state-driven fill.
    batch.addRect(rect, glm::vec4(color.r * 0.55f, color.g * 0.55f, color.b * 0.55f, color.a));
    constexpr float border = 2.0f;
    if (rect.width > border * 2.0f && rect.height > border * 2.0f)
        batch.addRect(UIRect{rect.x + border, rect.y + border, rect.width - border * 2.0f,
                             rect.height - border * 2.0f},
                      color);
}

void CheckBox::onPaint(UIBatch& batch) {
    batch.addRect(rect, color);
    if (!checked)
        return;
    // White inner check mark, inset ~25% from the box edges.
    const float insetX = rect.width * 0.25f;
    const float insetY = rect.height * 0.25f;
    batch.addRect(UIRect{rect.x + insetX, rect.y + insetY, rect.width - insetX * 2.0f,
                         rect.height - insetY * 2.0f},
                  {0.94f, 0.96f, 0.98f, 1.0f});
}

void Slider::onPaint(UIBatch& batch) {
    batch.addRect(rect, trackColor);

    const float fillWidth = rect.width * value;
    if (fillWidth > 0.0f)
        batch.addRect(UIRect{rect.x, rect.y, fillWidth, rect.height}, fillColor);

    // Thumb: a half-height square centered on the fill's leading edge.
    const float thumbWidth = std::max(8.0f, rect.height * 0.5f);
    if (rect.width > thumbWidth) {
        const float thumbX = std::clamp(rect.x + fillWidth - thumbWidth * 0.5f, rect.x,
                                        rect.x + rect.width - thumbWidth);
        batch.addRect(UIRect{thumbX, rect.y, thumbWidth, rect.height},
                      {0.92f, 0.94f, 0.97f, 1.0f});
    }
}

void ProgressBar::onPaint(UIBatch& batch) {
    batch.addRect(rect, color); // the track is the widget color
    const float fillWidth = rect.width * value;
    if (fillWidth > 0.0f)
        batch.addRect(UIRect{rect.x, rect.y, fillWidth, rect.height}, fillColor);
}

void Label::onPaint(UIBatch& batch) {
    Font* usedFont = font.get();
    if (usedFont == nullptr)
        usedFont = batch.font(); // the batch's default font (null headless)
    if (usedFont == nullptr || !usedFont->valid() || text.empty())
        return;
    const float scale = fontSize / usedFont->pixelHeight();
    batch.addText(*usedFont, text, {rect.x, rect.y}, textColor, scale);
}

glm::vec2 Label::preferredSize() const {
    const Font* usedFont = font.get();
    if (usedFont == nullptr || !usedFont->valid() || text.empty())
        return WidgetNode::preferredSize(); // no measurable font: offsets size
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

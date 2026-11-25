#include "vlk/UI/Widget.hpp"

#include "vlk/Core/Hash.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Event/EventBus.hpp"
#include "vlk/Event/EngineEvents.hpp"
#include "vlk/Serialize/Serialize.hpp"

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

    // Children lay out within this rect.
    const UIRect childRect = rect;
    forEachChild([childRect](Node& child) {
        if (auto* widget = dynamic_cast<WidgetNode*>(&child))
            widget->layout(childRect);
    }, /*recursive=*/false);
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

void Button::onMouseUp(glm::vec2 point) {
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

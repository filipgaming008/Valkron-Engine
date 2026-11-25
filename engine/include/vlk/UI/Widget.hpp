#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Event/EventBus.hpp"
#include "vlk/Node/TransformNode.hpp"

#include <glm/glm.hpp>

#include <algorithm>
#include <string>

namespace vlk {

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
    void layout(const UIRect& parentRect);

    // -- State -----------------------------------------------------------------
    glm::vec4 color{0.25f, 0.27f, 0.33f, 1.0f};
    bool visible = true;
    bool focusable = false;
    bool focused = false; // set via focus management (one per focus group)

    bool hovered = false;
    bool pressed = false;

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

protected:
    void onStart() override;
    void onDestroy() override;

    virtual void onFocusChanged() {}

private:
    EventBus::Connection mouseMoved_;
    EventBus::Connection mousePressed_;
    EventBus::Connection mouseReleased_;
};

/// A plain container widget (background color, groups children for layout).
class VLK_API Panel final : public WidgetNode {
public:
    VLK_NODE_TYPE(Panel, "Panel")
    using WidgetNode::WidgetNode;
};

/// Clickable button; emits "pressed" on click (mouse or ui_accept focus).
class VLK_API Button final : public WidgetNode {
public:
    VLK_NODE_TYPE(Button, "Button")
    using WidgetNode::WidgetNode;

    glm::vec4 normalColor{0.22f, 0.49f, 0.82f, 1.0f};
    glm::vec4 hoverColor{0.31f, 0.60f, 0.93f, 1.0f};
    glm::vec4 pressedColor{0.16f, 0.36f, 0.64f, 1.0f};

    void onMouseDown(glm::vec2 point) override;
    void onMouseUp(glm::vec2 point) override;
    void onFocusChanged() override;
    void accept() override;

protected:
    void onStart() override;
    void updateColor();
};

/// Toggle widget; emits "toggled" on click.
class VLK_API CheckBox final : public WidgetNode {
public:
    VLK_NODE_TYPE(CheckBox, "CheckBox")
    using WidgetNode::WidgetNode;

    bool checked = false;
    glm::vec4 checkedColor{0.24f, 0.68f, 0.44f, 1.0f};
    glm::vec4 uncheckedColor{0.4f, 0.42f, 0.47f, 1.0f};

    void onMouseUp(glm::vec2 point) override;
    void accept() override;

protected:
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
    glm::vec4 trackColor{0.18f, 0.19f, 0.24f, 1.0f};
    glm::vec4 fillColor{0.85f, 0.65f, 0.2f, 1.0f};

    void onMouseDown(glm::vec2 point) override;
    void onMouseUp(glm::vec2 point) override;
    /// Sets the value (clamped) and emits "value_changed".
    void setValue(float newValue, bool emit = true);
    /// Maps a point within the rect to a 0..1 value.
    float valueAtPoint(glm::vec2 point) const;

protected:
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
    glm::vec4 fillColor{0.36f, 0.72f, 0.42f, 1.0f};

    void setValue(float newValue) { value = std::clamp(newValue, 0.0f, 1.0f); }
};

} // namespace vlk

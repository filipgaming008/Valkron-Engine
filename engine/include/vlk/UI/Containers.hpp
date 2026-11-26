#pragma once

#include "vlk/UI/Widget.hpp"

namespace vlk {

/// How a LayoutGroup sizes its children along one axis. Serialized as int:
/// 0 = Fixed, 1 = Hug, 2 = Fill.
enum class ChildSizing : uint8_t {
    Fixed = 0, ///< child keeps the size implied by its own offsets
    Hug = 1,   ///< child shrinks to its preferredSize()
    Fill = 2,  ///< child shares the leftover axis space equally
};

/// Layout direction of a LayoutGroup. Serialized as int:
/// 0 = Horizontal, 1 = Vertical.
enum class Orientation : uint8_t {
    Horizontal = 0,
    Vertical = 1,
};

/// Abstract flow container: after WidgetNode::layout positions the group's
/// own rect from anchors+offsets, the group arranges its widget children
/// sequentially along `orientation` with `spacing` px between neighbours,
/// inset by `padding` (left/top/right/bottom px).
///
/// MIXED ANCHORS + CONTAINERS: children of a LayoutGroup are positioned AND
/// sized by the group — the children's own anchors are IGNORED. Offsets still
/// matter as the size source for ChildSizing::Fixed (the offsets span, i.e.
/// the size the child gets under equal anchors). Children of plain WidgetNode
/// parents (Panel, Button, ...) keep the normal anchor semantics.
///
/// Invisible children (visible == false) get no slot: they are skipped by the
/// arrangement and by preferredSize, and do not consume spacing.
///
/// Sizing is per axis (mainSizing along the layout direction, crossSizing
/// across it) and applies to every child of the group; the group's own size
/// still comes from its anchors+offsets (or from preferredSize when the group
/// itself is a Hug child of another container).
class VLK_API LayoutGroup : public WidgetNode {
public:
    VLK_NODE_TYPE(LayoutGroup, "LayoutGroup")

    using WidgetNode::WidgetNode;

    Orientation orientation = Orientation::Vertical;
    float spacing = 4.0f;                      // px between children (main axis)
    glm::vec4 padding{0.0f, 0.0f, 0.0f, 0.0f}; // px: left/top/right/bottom
    /// Sizing mode of children along the layout direction.
    ChildSizing mainSizing = ChildSizing::Hug;
    /// Sizing mode of children across the layout direction.
    ChildSizing crossSizing = ChildSizing::Hug;

    /// Stacked/summed children plus padding and spacing:
    /// vertical:   width  = padding.l+r + max child preferred width
    ///             height = padding.t+b + sum child heights + spacing*(n-1)
    /// horizontal: the same with the axes swapped.
    glm::vec2 preferredSize() const override;

    /// This group positions its children itself (their anchors are ignored).
    bool positionsChildren() const override { return true; }

    void vlkSerializeProperties(Serializer& s) override {
        TransformNode::vlkSerializeProperties(s);
        vlkSerializeWidget(s);
        s.field("orientation", orientation); // int enum (see Orientation)
        s.field("spacing", spacing);
        s.field("padding", padding);
        s.field("mainSizing", mainSizing); // int enum (see ChildSizing)
        s.field("crossSizing", crossSizing);
    }

protected:
    void arrangeChildren(const UIRect& contentRect) override = 0;

    /// The shared sequential arrangement for VBox/HBox: places the visible
    /// widget children one after another along the orientation inside
    /// `contentRect` (already the group's rect), then lets each child arrange
    /// ITS children within the assigned slot.
    void arrangeSequentially(const UIRect& contentRect);
};

/// Vertical flow container: children stacked top to bottom.
class VLK_API VBox final : public LayoutGroup {
public:
    VLK_NODE_TYPE(VBox, "VBox")

    VBox() { orientation = Orientation::Vertical; }
    explicit VBox(std::string_view name) : LayoutGroup(name) {
        orientation = Orientation::Vertical;
    }

protected:
    void arrangeChildren(const UIRect& contentRect) override {
        arrangeSequentially(contentRect);
    }
};

/// Horizontal flow container: children laid out left to right.
class VLK_API HBox final : public LayoutGroup {
public:
    VLK_NODE_TYPE(HBox, "HBox")

    HBox() { orientation = Orientation::Horizontal; }
    explicit HBox(std::string_view name) : LayoutGroup(name) {
        orientation = Orientation::Horizontal;
    }

protected:
    void arrangeChildren(const UIRect& contentRect) override {
        arrangeSequentially(contentRect);
    }
};

/// Uniform-column grid: `columns` cells per row (each column an equal share
/// of the content width, `spacing` px between columns), `rowSpacing` px
/// between rows. Row height = the largest measured child height in that row
/// (Fixed mainSizing measures the child's offsets span, otherwise its
/// preferred height). Every child stretches to fill its cell — crossSizing is
/// ignored (cells are uniform). Children are placed row-major in child order.
class VLK_API Grid : public LayoutGroup {
public:
    VLK_NODE_TYPE(Grid, "Grid")

    Grid() { orientation = Orientation::Vertical; } // unused by Grid's layout
    explicit Grid(std::string_view name) : LayoutGroup(name) {
        orientation = Orientation::Vertical;
    }

    int columns = 2;
    float rowSpacing = 4.0f; // px between rows (the column gap is `spacing`)

    /// padding + columns * max child preferred width + column gaps,
    /// padding + sum of per-row preferred heights + row gaps.
    glm::vec2 preferredSize() const override;

    void vlkSerializeProperties(Serializer& s) override {
        LayoutGroup::vlkSerializeProperties(s);
        s.field("columns", columns);
        s.field("rowSpacing", rowSpacing);
    }

protected:
    void arrangeChildren(const UIRect& contentRect) override;
};

} // namespace vlk

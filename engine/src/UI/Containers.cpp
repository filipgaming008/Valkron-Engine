#include "vlk/UI/Containers.hpp"

#include <algorithm>
#include <cstddef>
#include <vector>

namespace vlk {

namespace {

/// Visible widget children in child order. Containers skip hidden children:
/// they get no slot, don't consume spacing, and don't count for sizing.
std::vector<WidgetNode*> arrangedKids(Node& group) {
    std::vector<WidgetNode*> kids;
    for (const auto& child : group.children())
        if (auto* widget = dynamic_cast<WidgetNode*>(child.get()); widget && widget->visible)
            kids.push_back(widget);
    return kids;
}

std::vector<const WidgetNode*> arrangedKids(const Node& group) {
    std::vector<const WidgetNode*> kids;
    for (const auto& child : group.children())
        if (const auto* widget = dynamic_cast<const WidgetNode*>(child.get());
            widget && widget->visible)
            kids.push_back(widget);
    return kids;
}

/// The child's offsets span along the given axis, clamped >= 0 — the size the
/// child keeps under ChildSizing::Fixed (equal to its absolute-positioning
/// size when its anchors are equal, which is the common case).
float offsetsSpan(const WidgetNode& child, bool vertical) {
    const glm::vec4& o = child.offsets;
    return vertical ? std::max(0.0f, o.w - o.y) : std::max(0.0f, o.z - o.x);
}

/// The child's preferred size along the given axis.
float preferredExtent(const WidgetNode& child, bool vertical) {
    const glm::vec2 pref = child.preferredSize();
    return vertical ? pref.y : pref.x;
}

/// Content rect inset: returns the padded area inside `rect`.
UIRect paddedArea(const UIRect& rect, const glm::vec4& padding) {
    const float left = rect.x + padding.x;
    const float top = rect.y + padding.y;
    return {left, top, std::max(0.0f, rect.width - padding.x - padding.z),
            std::max(0.0f, rect.height - padding.y - padding.w)};
}

} // namespace

// -- LayoutGroup ---------------------------------------------------------------

glm::vec2 LayoutGroup::preferredSize() const {
    const auto kids = arrangedKids(*this);
    const bool vertical = orientation == Orientation::Vertical;

    glm::vec2 size{0.0f, 0.0f};
    for (const WidgetNode* kid : kids) {
        const glm::vec2 pref = kid->preferredSize();
        if (vertical) {
            size.x = std::max(size.x, pref.x);
            size.y += pref.y;
        } else {
            size.x += pref.x;
            size.y = std::max(size.y, pref.y);
        }
    }
    if (kids.size() > 1) {
        const float gaps = spacing * static_cast<float>(kids.size() - 1);
        vertical ? size.y += gaps : size.x += gaps;
    }
    size.x += padding.x + padding.z;
    size.y += padding.y + padding.w;
    return size;
}

void LayoutGroup::arrangeSequentially(const UIRect& contentRect) {
    const auto kids = arrangedKids(*this);
    if (kids.empty())
        return;
    const bool vertical = orientation == Orientation::Vertical;
    const UIRect area = paddedArea(contentRect, padding);
    const float contentMain = vertical ? area.height : area.width;
    const float contentCross = vertical ? area.width : area.height;

    // Main-axis slot sizes. Fill children split the space left over by the
    // group's spacing equally (real division — fractional pixels are fine);
    // a negative leftover collapses them to zero height/width.
    const float childCount = static_cast<float>(kids.size());
    float usedMain = kids.size() > 1 ? spacing * (childCount - 1.0f) : 0.0f;
    if (mainSizing != ChildSizing::Fill) {
        for (WidgetNode* kid : kids)
            usedMain += mainSizing == ChildSizing::Fixed ? offsetsSpan(*kid, vertical)
                                                         : preferredExtent(*kid, vertical);
    }
    const float fillSize =
        mainSizing == ChildSizing::Fill ? std::max(0.0f, contentMain - usedMain) / childCount : 0.0f;

    // Cross-axis slot sizes per mode; children align to the content start
    // edge (left for vertical groups, top for horizontal ones).
    float cursor = vertical ? area.y : area.x;
    for (WidgetNode* kid : kids) {
        const float mainSize =
            mainSizing == ChildSizing::Fill
                ? fillSize
                : (mainSizing == ChildSizing::Fixed ? offsetsSpan(*kid, vertical)
                                                    : preferredExtent(*kid, vertical));
        const float crossSize = crossSizing == ChildSizing::Fill    ? contentCross
                                : crossSizing == ChildSizing::Fixed ? offsetsSpan(*kid, !vertical)
                                                                    : preferredExtent(*kid, !vertical);

        kid->rect = vertical ? UIRect{area.x, cursor, crossSize, mainSize}
                             : UIRect{cursor, area.y, mainSize, crossSize};
        // The slot is final: let the child arrange ITS children within it
        // (nested containers) without re-deriving its own rect.
        kid->layoutChildren();
        cursor += mainSize + spacing;
    }
}

// -- Grid ------------------------------------------------------------------------

glm::vec2 Grid::preferredSize() const {
    const auto kids = arrangedKids(*this);
    const int colCount = std::max(1, columns);
    const size_t rowCount = (kids.size() + static_cast<size_t>(colCount) - 1) /
                            static_cast<size_t>(colCount);

    float maxChildWidth = 0.0f;
    std::vector<float> rowHeights(rowCount, 0.0f);
    for (size_t i = 0; i < kids.size(); ++i) {
        const glm::vec2 pref = kids[i]->preferredSize();
        maxChildWidth = std::max(maxChildWidth, pref.x);
        rowHeights[i / static_cast<size_t>(colCount)] =
            std::max(rowHeights[i / static_cast<size_t>(colCount)], pref.y);
    }

    glm::vec2 size{maxChildWidth * static_cast<float>(colCount), 0.0f};
    for (float height : rowHeights)
        size.y += height;
    if (colCount > 1)
        size.x += spacing * static_cast<float>(colCount - 1);
    if (rowCount > 1)
        size.y += rowSpacing * static_cast<float>(rowCount - 1);
    size.x += padding.x + padding.z;
    size.y += padding.y + padding.w;
    return size;
}

void Grid::arrangeChildren(const UIRect& contentRect) {
    const auto kids = arrangedKids(*this);
    if (kids.empty())
        return;
    const int colCount = std::max(1, columns);
    const size_t cols = static_cast<size_t>(colCount);
    const size_t rowCount = (kids.size() + cols - 1) / cols;

    const UIRect area = paddedArea(contentRect, padding);
    // Uniform columns: every column an equal share of the content width.
    const float cellWidth =
        cols > 1
            ? std::max(0.0f, (area.width - spacing * static_cast<float>(cols - 1)) /
                                 static_cast<float>(cols))
            : area.width;

    // Row heights: the tallest measured child in the row (Fill measures as
    // Hug — rows are as tall as their content needs).
    std::vector<float> rowHeights(rowCount, 0.0f);
    for (size_t i = 0; i < kids.size(); ++i) {
        const float height = mainSizing == ChildSizing::Fixed
                                 ? offsetsSpan(*kids[i], /*vertical=*/true)
                                 : preferredExtent(*kids[i], /*vertical=*/true);
        rowHeights[i / cols] = std::max(rowHeights[i / cols], height);
    }

    float y = area.y;
    for (size_t row = 0; row < rowCount; ++row) {
        for (size_t col = 0; col < cols; ++col) {
            const size_t index = row * cols + col;
            if (index >= kids.size())
                break;
            WidgetNode* kid = kids[index];
            const float x = area.x + static_cast<float>(col) * (cellWidth + spacing);
            kid->rect = UIRect{x, y, cellWidth, rowHeights[row]};
            kid->layoutChildren();
        }
        y += rowHeights[row] + rowSpacing;
    }
}

} // namespace vlk

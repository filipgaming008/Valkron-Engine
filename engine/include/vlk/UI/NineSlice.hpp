#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/UI/Text.hpp"
#include "vlk/UI/Widget.hpp"

#include <glm/glm.hpp>

#include <string>
#include <vector>

namespace vlk {

/// Nine-slice panel brush (UI-3): stretches a texture over a widget rect as
/// 9 quads — 4 corner cells at their native texel size, 4 edge cells
/// stretched along one axis, and a center cell stretched over the rest — so
/// borders and rounded corners keep their pixel size while the panel scales.
///
/// Pure quad math: `appendQuads` needs only the texture's PIXEL SIZE (no
/// renderer), so the UV regions are fully testable headless through a fake
/// UIBatch sink. The GPU side (texture upload via the renderer's texture
/// registry, RGBA sampling path) lives in UIRenderer; Panel drives it from
/// `styleOverride.texturePath`/`sliceInsets` (see WidgetStyle).
///
/// The 9 cells are appended row-major, top-left to bottom-right:
///     TL corner | top edge    | TR corner
///     left edge | center      | right edge
///     BL corner | bottom edge | BR corner
struct VLK_API NineSliceBrush {
    /// Asset-relative texture path (resolved like any texture asset).
    std::string texture;
    /// Texel insets: left/top/right/bottom — the strips that stay unscaled.
    glm::vec4 sliceInsets{12.0f, 12.0f, 12.0f, 12.0f};

    NineSliceBrush() = default;
    NineSliceBrush(std::string_view brushTexture, glm::vec4 insets)
        : texture(brushTexture), sliceInsets(insets) {}

    /// Computes the 9 cell rects (in panel pixels) and their texture regions
    /// (in texture TEXELS) for a panel `rect` against a `textureSize` px
    /// texture. Texture-side insets clamp to half the texture; panel-side
    /// insets clamp to half the rect (a too-small panel squeezes its corner
    /// strips and collapses the edges rather than folding cells over each
    /// other).
    static void cells(const UIRect& rect, glm::vec2 textureSize, glm::vec4 insets,
                      UIRect outCells[9], UIRect outUv[9]);

    /// Appends the 9 quads (54 vertices, UIBatch::addQuad winding) tinted
    /// with `color`; UVs are the normalized texture regions of `cells`.
    void appendQuads(const UIRect& rect, glm::vec2 textureSize, const glm::vec4& color,
                     std::vector<UIVertex>& out) const;
};

} // namespace vlk

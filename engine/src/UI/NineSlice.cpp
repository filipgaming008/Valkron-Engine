#include "vlk/UI/NineSlice.hpp"

namespace vlk {

namespace {

/// Splits `origin..origin+span` into 3 segments by the inset pair (lo =
/// left/top inset, hi = right/bottom inset), clamped so the segments stay
/// non-negative and the outer segments never exceed half the span. Writes
/// the 4 EDGES into `out`.
void splitSpan(float origin, float span, float insetLo, float insetHi, float out[4]) {
    const float half = std::max(0.0f, span * 0.5f);
    const float lo = std::clamp(insetLo, 0.0f, half);
    const float hi = std::clamp(insetHi, 0.0f, half);
    out[0] = origin;
    out[1] = origin + lo;
    out[2] = origin + std::max(lo, span - hi);
    out[3] = origin + span;
}

} // namespace

void NineSliceBrush::cells(const UIRect& rect, const glm::vec2 textureSize,
                           const glm::vec4 insets, UIRect outCells[9], UIRect outUv[9]) {
    // Texture-side insets: clamped to half the texture (a strip can never
    // fold onto itself).
    const float texW = std::max(1.0f, textureSize.x);
    const float texH = std::max(1.0f, textureSize.y);
    const float insetL = std::clamp(insets.x, 0.0f, texW * 0.5f);
    const float insetT = std::clamp(insets.y, 0.0f, texH * 0.5f);
    const float insetR = std::clamp(insets.z, 0.0f, texW * 0.5f);
    const float insetB = std::clamp(insets.w, 0.0f, texH * 0.5f);

    // Panel-side column/row edges: the panel insets shrink with the rect so a
    // too-small panel stretches narrower strips instead of overlapping.
    float xs[4];
    float ys[4];
    splitSpan(rect.x, rect.width, std::min(insetL, rect.width * 0.5f),
              std::min(insetR, rect.width * 0.5f), xs);
    splitSpan(rect.y, rect.height, std::min(insetT, rect.height * 0.5f),
              std::min(insetB, rect.height * 0.5f), ys);

    // Texture-side edges (texel space, top-left origin — matching the UI's
    // y-down UV convention).
    float us[4];
    float vs[4];
    splitSpan(0.0f, texW, insetL, insetR, us);
    splitSpan(0.0f, texH, insetT, insetB, vs);

    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            const int cell = row * 3 + col;
            outCells[cell] = UIRect{xs[col], ys[row], std::max(0.0f, xs[col + 1] - xs[col]),
                                    std::max(0.0f, ys[row + 1] - ys[row])};
            outUv[cell] = UIRect{us[col], vs[row], std::max(0.0f, us[col + 1] - us[col]),
                                 std::max(0.0f, vs[row + 1] - vs[row])};
        }
    }
}

void NineSliceBrush::appendQuads(const UIRect& rect, const glm::vec2 textureSize,
                                 const glm::vec4& color,
                                 std::vector<UIVertex>& out) const {
    UIRect cellRects[9];
    UIRect uvTexels[9];
    cells(rect, textureSize, sliceInsets, cellRects, uvTexels);

    out.reserve(out.size() + 9 * 6);
    for (int i = 0; i < 9; ++i) {
        const UIRect& cell = cellRects[i];
        if (cell.width <= 0.0f || cell.height <= 0.0f)
            continue;
        // Texel region -> normalized UVs (v grows downward like the texture
        // rows — the same convention the font atlas uses).
        const glm::vec2 uv0{uvTexels[i].x / textureSize.x, uvTexels[i].y / textureSize.y};
        const glm::vec2 uv1{(uvTexels[i].x + uvTexels[i].width) / textureSize.x,
                            (uvTexels[i].y + uvTexels[i].height) / textureSize.y};
        const glm::vec2 tl{cell.x, cell.y};
        const glm::vec2 tr{cell.x + cell.width, cell.y};
        const glm::vec2 br{cell.x + cell.width, cell.y + cell.height};
        const glm::vec2 bl{cell.x, cell.y + cell.height};
        out.push_back(UIVertex{tl, uv0, color});
        out.push_back(UIVertex{tr, {uv1.x, uv0.y}, color});
        out.push_back(UIVertex{br, uv1, color});
        out.push_back(UIVertex{tl, uv0, color});
        out.push_back(UIVertex{br, uv1, color});
        out.push_back(UIVertex{bl, {uv0.x, uv1.y}, color});
    }
}

} // namespace vlk

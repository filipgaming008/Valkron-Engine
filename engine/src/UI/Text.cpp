#include "vlk/UI/Text.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <utility>

// stb_truetype implementation, compiled in THIS translation unit only. The
// include is wrapped in a namespace: ImGui's imgui_draw.cpp (linked into the
// engine through vlk_imgui) already defines the unprefixed stbtt_* symbols
// from its vendored copy, so the global namespace must stay untouched.
// stb headers are designed to be includable inside a namespace.
namespace vlk::fontstb {
#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>
} // namespace vlk::fontstb

namespace vlk {

namespace {

/// Atlas bake range: printable ASCII (space .. tilde).
constexpr int kFirstChar = 32;
constexpr int kCharCount = 95;

/// Atlas size candidates, tried in order until the bake fits
/// (stbtt_BakeFontBitmap returns 0 when glyphs do not fit).
constexpr std::pair<int, int> kAtlasSizes[] = {
    {1024, 512}, {1024, 1024}, {2048, 1024}, {2048, 2048},
};

/// Absolute or cwd-relative paths pass through; anything else resolves
/// against the asset base (same rule as texture paths in the renderer).
std::filesystem::path resolveAssetPath(std::string_view path) {
    const std::filesystem::path candidate(path);
    if (candidate.is_absolute() || fs::fileExists(fs::normalized(path)))
        return candidate;
    return fs::Paths::assetPath(path);
}

FontBake bakeFont(const uint8_t* ttfData, size_t size, float pixelHeight) {
    if (ttfData == nullptr || size == 0) {
        VLK_LOG_ERROR("Font bake failed: empty font data");
        return {};
    }
    if (!(pixelHeight > 0.0f)) {
        VLK_LOG_ERROR("Font bake failed: pixel height must be positive");
        return {};
    }

    for (const auto& [atlasWidth, atlasHeight] : kAtlasSizes) {
        std::vector<uint8_t> coverage(static_cast<size_t>(atlasWidth) * atlasHeight);
        std::vector<fontstb::stbtt_bakedchar> bakedChars(kCharCount);

        const int baked = fontstb::stbtt_BakeFontBitmap(
            ttfData, 0, pixelHeight, coverage.data(), atlasWidth, atlasHeight, kFirstChar,
            kCharCount, bakedChars.data());
        if (baked <= 0)
            continue; // did not fit; retry with a taller atlas

        FontBake bake;
        bake.width = static_cast<uint32_t>(atlasWidth);
        bake.height = static_cast<uint32_t>(atlasHeight);
        bake.pixelHeight = pixelHeight;
        bake.firstChar = static_cast<uint32_t>(kFirstChar);
        bake.glyphs.resize(kCharCount);
        for (int i = 0; i < kCharCount; ++i) {
            const fontstb::stbtt_bakedchar& ch = bakedChars[static_cast<size_t>(i)];
            BakedGlyph& glyph = bake.glyphs[static_cast<size_t>(i)];
            glyph.u0 = static_cast<uint16_t>(ch.x0);
            glyph.v0 = static_cast<uint16_t>(ch.y0);
            glyph.u1 = static_cast<uint16_t>(ch.x1);
            glyph.v1 = static_cast<uint16_t>(ch.y1);
            glyph.xoff = ch.xoff;
            glyph.yoff = ch.yoff;
            glyph.xadvance = ch.xadvance;
        }
        bake.coverage = std::move(coverage);
        return bake;
    }

    VLK_LOG_ERROR("Font bake failed: glyphs do not fit any atlas up to {}x{}",
                  kAtlasSizes[std::size(kAtlasSizes) - 1].first,
                  kAtlasSizes[std::size(kAtlasSizes) - 1].second);
    return {};
}

} // namespace

// -- Loading -----------------------------------------------------------------

std::shared_ptr<Font> Font::load(const std::string_view assetPath, const float pixelHeight) {
    const std::filesystem::path resolved = resolveAssetPath(assetPath);
    std::vector<std::byte> bytes;
    if (!fs::readFileBytes(resolved.string(), bytes) || bytes.empty()) {
        VLK_LOG_ERROR("Font '{}' could not be read", resolved.string());
        return nullptr;
    }
    auto font = std::make_shared<Font>();
    font->bake_ = bakeFont(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(),
                           pixelHeight);
    if (!font->valid())
        return nullptr;
    VLK_LOG_INFO("Font baked ({}x{} atlas, {:.0f} px)", font->bake_.width, font->bake_.height,
                 font->bake_.pixelHeight);
    return font;
}

std::shared_ptr<Font> Font::loadFromMemory(const uint8_t* ttfData, const size_t size,
                                           const float pixelHeight) {
    auto font = std::make_shared<Font>();
    font->bake_ = bakeFont(ttfData, size, pixelHeight);
    if (!font->valid())
        return nullptr;
    return font;
}

// -- Metrics -----------------------------------------------------------------

const BakedGlyph* Font::glyphFor(const char c) const {
    // Bytes >= 128 (UTF-8 continuations etc.) and the bake gap map to
    // out-of-range indices and are skipped by callers.
    const uint32_t index = static_cast<uint32_t>(static_cast<uint8_t>(c)) - bake_.firstChar;
    if (index >= bake_.glyphs.size())
        return nullptr;
    return &bake_.glyphs[index];
}

float Font::textWidth(const std::string_view text, const float scale) const {
    float width = 0.0f;
    for (const char c : text) {
        if (const BakedGlyph* glyph = glyphFor(c))
            width += glyph->xadvance * scale;
    }
    return width;
}

Font::GlyphMetrics Font::glyphMetrics(const char c) const {
    if (const BakedGlyph* glyph = glyphFor(c))
        return {glyph->xoff, glyph->yoff, glyph->xadvance};
    return {};
}

// -- Quad generation -----------------------------------------------------------

void Font::appendTextQuads(const std::string_view text, const glm::vec2 topLeft,
                           const glm::vec4& color, std::vector<UIVertex>& out,
                           const float scale) const {
    if (!valid() || text.empty())
        return;

    const float invWidth = 1.0f / static_cast<float>(bake_.width);
    const float invHeight = 1.0f / static_cast<float>(bake_.height);
    float penX = topLeft.x;
    float penY = topLeft.y;

    for (const char c : text) {
        const BakedGlyph* glyph = glyphFor(c);
        if (glyph == nullptr)
            continue; // outside the baked range: no advance, no quad

        // stb-style integer snapping of the pen position keeps runs crisp;
        // the glyph box size stays float (scale is applied to it directly).
        const float x0 = std::floor((penX + glyph->xoff * scale) + 0.5f);
        const float y0 = std::floor((penY + glyph->yoff * scale) + 0.5f);
        const float x1 = x0 + static_cast<float>(glyph->u1 - glyph->u0) * scale;
        const float y1 = y0 + static_cast<float>(glyph->v1 - glyph->v0) * scale;

        // The bake writes row 0 at the atlas top, so v grows downward with
        // the glyph's y — matching the y-down UI space directly.
        const float u0 = static_cast<float>(glyph->u0) * invWidth;
        const float v0 = static_cast<float>(glyph->v0) * invHeight;
        const float u1 = static_cast<float>(glyph->u1) * invWidth;
        const float v1 = static_cast<float>(glyph->v1) * invHeight;

        // Two triangles: TL, TR, BR / TL, BR, BL (culling is off).
        out.push_back({{x0, y0}, {u0, v0}, color});
        out.push_back({{x1, y0}, {u1, v0}, color});
        out.push_back({{x1, y1}, {u1, v1}, color});
        out.push_back({{x0, y0}, {u0, v0}, color});
        out.push_back({{x1, y1}, {u1, v1}, color});
        out.push_back({{x0, y1}, {u0, v1}, color});

        penX += glyph->xadvance * scale;
    }
}

} // namespace vlk

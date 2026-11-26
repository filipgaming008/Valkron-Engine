#pragma once

#include "vlk/Core/Defines.hpp"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace vlk {

class Renderer;

/// One interleaved UI vertex (32 bytes): position in top-left pixel space,
/// atlas UV, and a per-vertex color. Two triangles per quad, triangle list.
struct VLK_API UIVertex {
    glm::vec2 pos;
    glm::vec2 uv;
    glm::vec4 color;
};
static_assert(sizeof(UIVertex) == 32, "UIVertex must be 32 bytes (vec2 pos, vec2 uv, vec4 color)");

/// One baked glyph: its texel box inside the font atlas (u/v are top-left /
/// bottom-right corners, row 0 = atlas top) plus the pen offsets that place
/// the glyph relative to the current draw position (y-down, top-left origin).
struct VLK_API BakedGlyph {
    uint16_t u0 = 0;
    uint16_t v0 = 0;
    uint16_t u1 = 0;
    uint16_t v1 = 0;
    float xoff = 0.0f;
    float yoff = 0.0f;
    float xadvance = 0.0f;
};

/// CPU-side result of rasterizing a font into one atlas: single-channel
/// coverage (row 0 = top) + the per-glyph boxes. Everything needed to draw
/// text is here, so baking and measuring are fully testable headless; the
/// GPU upload of `coverage` (as an R8_UNORM image) is UIRenderer's job.
struct VLK_API FontBake {
    uint32_t width = 0;
    uint32_t height = 0;
    float pixelHeight = 0.0f;
    uint32_t firstChar = 32; // ASCII space: bakes printables 32..126
    std::vector<BakedGlyph> glyphs;
    std::vector<uint8_t> coverage; // width * height bytes

    bool valid() const { return !coverage.empty() && !glyphs.empty(); }
};

/// A rasterized font (stb_truetype bake into one coverage atlas).
///
/// Baking is CPU-only: a Font can exist and measure/layout text without any
/// renderer. UIRenderer owns the GPU upload (R8_UNORM atlas + descriptor set)
/// keyed by Font instance; text drawing goes through
/// Font::appendTextQuads -> UIVertex runs sampled with the red channel as
/// coverage.
class VLK_API Font : public std::enable_shared_from_this<Font> {
public:
    Font() = default;
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;
    /// Bakes the printable ASCII range (32..126) at `pixelHeight` from a font
    /// file. Relative paths resolve against the asset base. Returns nullptr
    /// on failure (details are logged). No renderer required.
    static std::shared_ptr<Font> load(std::string_view assetPath, float pixelHeight = 32.0f);

    /// Same bake from in-memory TTF/OTF bytes (tests, embedded fonts).
    static std::shared_ptr<Font> loadFromMemory(const uint8_t* ttfData, size_t size,
                                                float pixelHeight = 32.0f);

    bool valid() const { return bake_.valid(); }
    float pixelHeight() const { return bake_.pixelHeight; }
    uint32_t firstChar() const { return bake_.firstChar; }
    const FontBake& bake() const { return bake_; }

    /// Advance width of `text` in pixels (baked pixel height, multiplied by
    /// `scale`). Characters outside the baked range contribute nothing, so
    /// the result is additive: width(a + b) == width(a) + width(b).
    float textWidth(std::string_view text, float scale = 1.0f) const;

    struct GlyphMetrics {
        float xoff = 0.0f;
        float yoff = 0.0f;
        float xadvance = 0.0f;
    };
    /// Pen metrics for one character (zeros when the character is not baked).
    GlyphMetrics glyphMetrics(char c) const;

    /// Appends 6 vertices per glyph (2 triangles, UIVertex layout) covering
    /// the glyphs of `text`, positioned so the text block's top-left lands at
    /// `topLeft` (UI pixel space, y-down; glyph tops sit on the baseline
    /// cursor stb-style, so the first line's ascenders may start above it by
    /// the font's descent relative to the cursor). `scale` resizes the
    /// glyphs/advances (fontSize / baked pixelHeight for scaled labels).
    /// Unmapped characters are skipped.
    void appendTextQuads(std::string_view text, glm::vec2 topLeft, const glm::vec4& color,
                         std::vector<UIVertex>& out, float scale = 1.0f) const;

private:
    const BakedGlyph* glyphFor(char c) const;

    FontBake bake_;
};

} // namespace vlk

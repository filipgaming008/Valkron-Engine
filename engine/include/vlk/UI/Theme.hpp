#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <glm/glm.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>

namespace vlk {

/// Per-widget-type visual style.
///
/// ZERO-INHERIT CONVENTION: a zeroed field (a {0,0,0,0} color or a 0.0f
/// scalar) reads as "unset" and inherits from the next resolution layer.
/// Widgets resolve their effective style per field (see
/// WidgetNode::resolvedStyle):
///
///     WidgetNode::styleOverride   (non-zeroed fields win)
///     -> the Theme entry for the widget's vlkTypeName() (non-zeroed win)
///     -> the widget's member defaults (WidgetNode::defaultStyle — the
///        pre-theming hardcoded colors, e.g. Button::normalColor)
///
/// Within a resolved style, zeroed STATE colors (backgroundHover/Pressed/
/// Focused) mean "paint the plain background for that interaction state".
///
/// cornerRadius/borderWidth drive UI-3's SDF shader path (rounded corners +
/// border ring). borderColor is the ring color — zeroed derives it from the
/// fill (fill * 0.55, the classic darker-edge look). texturePath switches a
/// Panel to nine-slice rendering (NineSliceBrush; empty = the SDF path);
/// sliceInsets are that texture's left/top/right/bottom texel insets
/// (zeroed = 12 px).
struct VLK_API WidgetStyle {
    glm::vec4 background{0.25f, 0.27f, 0.33f, 1.0f};
    glm::vec4 backgroundHover{};   ///< zeroed = paint `background`
    glm::vec4 backgroundPressed{}; ///< zeroed = paint `background`
    glm::vec4 backgroundFocused{}; ///< zeroed = paint `background`
    glm::vec4 text{1.0f, 1.0f, 1.0f, 1.0f};      ///< labels, check marks, thumbs
    glm::vec4 accent{0.31f, 0.60f, 0.93f, 1.0f}; ///< fills, checked states, sliders
    float fontSize = 24.0f;
    float cornerRadius = 6.0f; ///< UI-3: SDF rounded-rect radius (px)
    float borderWidth = 0.0f;  ///< UI-3: SDF border ring width (px)
    glm::vec4 borderColor{};   ///< UI-3: ring color; zeroed = fill * 0.55
    std::string texturePath;   ///< UI-3: nine-slice texture; empty = SDF path
    glm::vec4 sliceInsets{};   ///< UI-3: nine-slice texel insets l/t/r/b; zeroed = 12

    bool operator==(const WidgetStyle&) const = default;

    /// True when the field carries a value under the zero-inherit convention.
    static bool isSet(const glm::vec4& color) { return color != glm::vec4(0.0f); }
    static bool isSet(float value) { return value != 0.0f; }
    static bool isSet(const std::string& value) { return !value.empty(); }

    /// True when any field of `style` is set (the style would change
    /// something if blended over a base).
    static bool anySet(const WidgetStyle& style);

    /// An all-zero style: every field reads "inherit". The base for partial
    /// style overrides and for theme entries loaded from minimal files.
    static WidgetStyle zeroed();

    /// One resolution step: each non-zeroed field of `over` replaces `base`'s;
    /// zeroed fields keep `base`'s value.
    static WidgetStyle blend(const WidgetStyle& base, const WidgetStyle& over);

    /// The background for a widget's interaction state: the dedicated state
    /// color when set (pressed > hovered > focused), else `background`.
    glm::vec4 stateBackground(bool hovered, bool pressed, bool focused) const;

    /// Both directions. Fields are written under their JSON names ("text"
    /// serializes as "textColor"); zeroed fields write explicit zeros so a
    /// saved style reloads exactly.
    void vlkSerialize(Serializer& s);
};

/// A named table of per-widget-type styles ("Button", "Panel", ...).
///
/// THEME FILES are JSON, written by save():
///
///     {
///       "name": "default",
///       "theme": {
///         "Button": { "background": [0.22, 0.49, 0.82, 1.0], ... },
///         "Panel": { ... }
///       }
///     }
///
/// Entries may list only the fields they change: entries load onto a zeroed
/// style, so missing fields stay inherited (the widget's member defaults).
/// A widget type ABSENT from the theme resolves entirely from its member
/// defaults — the stock pre-theming look.
struct VLK_API Theme {
    std::string name = "default";
    std::unordered_map<std::string, WidgetStyle> widgetStyles;

    /// Get-or-default: returns the entry for `widgetType`, inserting the
    /// default-constructed (shipped default) style when absent. For authoring
    /// and mutation; resolution uses the non-mutating find().
    WidgetStyle& style(std::string_view widgetType);

    /// Non-mutating lookup: nullptr when the theme has no entry for the type
    /// (the widget then falls through to its member defaults).
    const WidgetStyle* find(std::string_view widgetType) const;

    /// name + the widgetStyles map ("theme" object keyed by type).
    void vlkSerialize(Serializer& s);

    /// Parses a theme file. A missing/unreadable/invalid file logs a warning
    /// and returns the shipped defaults (name "default", no entries — widgets
    /// fall back to their member defaults). `path` is used exactly as given;
    /// asset-base resolution is the caller's job (UIRenderer::loadTheme).
    static Theme loadOrDefault(const std::filesystem::path& path);

    /// Writes the wrapped JSON layout documented above (parents created).
    void save(const std::filesystem::path& path) const;
};

} // namespace vlk

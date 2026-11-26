#include "vlk/UI/Theme.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Serialize/JsonSerializer.hpp"

namespace vlk {

// -- WidgetStyle ----------------------------------------------------------------

bool WidgetStyle::anySet(const WidgetStyle& style) {
    return isSet(style.background) || isSet(style.backgroundHover) ||
           isSet(style.backgroundPressed) || isSet(style.backgroundFocused) ||
           isSet(style.text) || isSet(style.accent) || isSet(style.fontSize) ||
           isSet(style.cornerRadius) || isSet(style.borderWidth) ||
           isSet(style.borderColor) || isSet(style.texturePath) ||
           isSet(style.sliceInsets);
}

WidgetStyle WidgetStyle::zeroed() {
    WidgetStyle style;
    style.background = {};
    style.backgroundHover = {};
    style.backgroundPressed = {};
    style.backgroundFocused = {};
    style.text = {};
    style.accent = {};
    style.fontSize = 0.0f;
    style.cornerRadius = 0.0f;
    style.borderWidth = 0.0f;
    style.borderColor = {};
    style.texturePath.clear();
    style.sliceInsets = {};
    return style;
}

WidgetStyle WidgetStyle::blend(const WidgetStyle& base, const WidgetStyle& over) {
    WidgetStyle out = base;
    if (isSet(over.background))
        out.background = over.background;
    if (isSet(over.backgroundHover))
        out.backgroundHover = over.backgroundHover;
    if (isSet(over.backgroundPressed))
        out.backgroundPressed = over.backgroundPressed;
    if (isSet(over.backgroundFocused))
        out.backgroundFocused = over.backgroundFocused;
    if (isSet(over.text))
        out.text = over.text;
    if (isSet(over.accent))
        out.accent = over.accent;
    if (isSet(over.fontSize))
        out.fontSize = over.fontSize;
    if (isSet(over.cornerRadius))
        out.cornerRadius = over.cornerRadius;
    if (isSet(over.borderWidth))
        out.borderWidth = over.borderWidth;
    if (isSet(over.borderColor))
        out.borderColor = over.borderColor;
    if (isSet(over.texturePath))
        out.texturePath = over.texturePath;
    if (isSet(over.sliceInsets))
        out.sliceInsets = over.sliceInsets;
    return out;
}

glm::vec4 WidgetStyle::stateBackground(bool hovered, bool pressed, bool focused) const {
    if (pressed && isSet(backgroundPressed))
        return backgroundPressed;
    if (hovered && isSet(backgroundHover))
        return backgroundHover;
    if (focused && isSet(backgroundFocused))
        return backgroundFocused;
    return background;
}

void WidgetStyle::vlkSerialize(Serializer& s) {
    s.field("background", background);
    s.field("backgroundHover", backgroundHover);
    s.field("backgroundPressed", backgroundPressed);
    s.field("backgroundFocused", backgroundFocused);
    s.field("textColor", text);
    s.field("accent", accent);
    s.field("fontSize", fontSize);
    s.field("cornerRadius", cornerRadius);
    s.field("borderWidth", borderWidth);
    s.field("borderColor", borderColor);
    if (s.isSaving() ? !texturePath.empty() : true)
        s.field("texturePath", texturePath);
    s.field("sliceInsets", sliceInsets);
}

// -- Theme ------------------------------------------------------------------------

WidgetStyle& Theme::style(std::string_view widgetType) {
    // Default-inserts the shipped default style on a miss (get-or-default).
    return widgetStyles[std::string(widgetType)];
}

const WidgetStyle* Theme::find(std::string_view widgetType) const {
    const auto found = widgetStyles.find(std::string(widgetType));
    return found == widgetStyles.end() ? nullptr : &found->second;
}

void Theme::vlkSerialize(Serializer& s) {
    s.field("name", name);

    SerializeNode& raw = s.raw();
    if (s.isSaving()) {
        SerializeNode& styles = raw["theme"];
        styles.makeObject();
        for (auto& [typeName, entry] : widgetStyles) {
            Serializer entrySerializer(styles[std::string_view(typeName)], true);
            entry.vlkSerialize(entrySerializer);
        }
    } else {
        // The saved layout wraps the styles map in "theme"; a bare styles map
        // (the root object itself) is tolerated. Non-object values are skipped
        // (they cannot be style entries).
        const SerializeNode* styles = raw.find("theme");
        if (styles == nullptr || !styles->isObject())
            styles = &raw;
        if (!styles->isObject())
            return;
        for (const auto& [key, entryNode] : styles->asObject()) {
            if (!entryNode.isObject())
                continue;
            // Entries load onto a zeroed style: fields the file omits stay
            // zeroed = inherited from the widget's member defaults.
            WidgetStyle& entry =
                widgetStyles.try_emplace(key, WidgetStyle::zeroed()).first->second;
            Serializer entrySerializer(const_cast<SerializeNode&>(entryNode), false);
            entry.vlkSerialize(entrySerializer);
        }
    }
}

Theme Theme::loadOrDefault(const std::filesystem::path& path) {
    Theme theme; // shipped defaults: name "default", no entries

    std::string json;
    if (!fs::readFileText(path.string(), json)) {
        VLK_LOG_WARN("Theme file '{}' not found; using shipped defaults", path.string());
        return theme;
    }
    SerializeNode parsed;
    if (!JsonSerializer::fromJson(json, parsed) || !parsed.isObject()) {
        VLK_LOG_WARN("Theme file '{}' is not valid JSON; using shipped defaults",
                     path.string());
        return theme;
    }

    Serializer serializer(parsed, false);
    theme.vlkSerialize(serializer);
    return theme;
}

void Theme::save(const std::filesystem::path& path) const {
    SerializeNode root;
    root.makeObject();
    // vlkSerialize mutates (the load direction); saving only reads values.
    Serializer serializer(root, true);
    const_cast<Theme*>(this)->vlkSerialize(serializer);
    fs::writeFileText(path.string(), JsonSerializer::toJson(root));
    VLK_LOG_INFO("Theme '{}' saved to '{}'", name, path.string());
}

} // namespace vlk

#include "vlk/Input/KeyNames.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string_view>

namespace vlk {

namespace {

/// Key code <-> name pairs, verified against GLFW/glfw3.h and sorted ascending
/// by code for binary-search lookups.
struct KeyNameEntry {
    KeyCode code;
    const char* name;
};

constexpr KeyNameEntry kKeyNames[] = {
    {32,  "Space"},
    {39,  "Apostrophe"},
    {44,  "Comma"},
    {45,  "Minus"},
    {46,  "Period"},
    {47,  "Slash"},
    {48,  "0"}, {49, "1"}, {50, "2"}, {51, "3"}, {52, "4"},
    {53,  "5"}, {54, "6"}, {55, "7"}, {56, "8"}, {57, "9"},
    {59,  "Semicolon"},
    {61,  "Equal"},
    {65,  "A"}, {66, "B"}, {67, "C"}, {68, "D"}, {69, "E"}, {70, "F"}, {71, "G"},
    {72,  "H"}, {73, "I"}, {74, "J"}, {75, "K"}, {76, "L"}, {77, "M"}, {78, "N"},
    {79,  "O"}, {80, "P"}, {81, "Q"}, {82, "R"}, {83, "S"}, {84, "T"}, {85, "U"},
    {86,  "V"}, {87, "W"}, {88, "X"}, {89, "Y"}, {90, "Z"},
    {91,  "BracketLeft"},
    {92,  "Backslash"},
    {93,  "BracketRight"},
    {96,  "GraveAccent"},
    {161, "World1"},
    {162, "World2"},
    {256, "Escape"},
    {257, "Enter"},
    {258, "Tab"},
    {259, "Backspace"},
    {260, "Insert"},
    {261, "Delete"},
    {262, "Right"},
    {263, "Left"},
    {264, "Down"},
    {265, "Up"},
    {266, "PageUp"},
    {267, "PageDown"},
    {268, "Home"},
    {269, "End"},
    {280, "CapsLock"},
    {281, "ScrollLock"},
    {282, "NumLock"},
    {283, "PrintScreen"},
    {284, "Pause"},
    {290, "F1"},  {291, "F2"},  {292, "F3"},  {293, "F4"},
    {294, "F5"},  {295, "F6"},  {296, "F7"},  {297, "F8"},
    {298, "F9"},  {299, "F10"}, {300, "F11"}, {301, "F12"},
    {302, "F13"}, {303, "F14"}, {304, "F15"}, {305, "F16"},
    {306, "F17"}, {307, "F18"}, {308, "F19"}, {309, "F20"},
    {310, "F21"}, {311, "F22"}, {312, "F23"}, {313, "F24"},
    {314, "F25"},
    {320, "KP_0"}, {321, "KP_1"}, {322, "KP_2"}, {323, "KP_3"}, {324, "KP_4"},
    {325, "KP_5"}, {326, "KP_6"}, {327, "KP_7"}, {328, "KP_8"}, {329, "KP_9"},
    {330, "KP_Decimal"},
    {331, "KP_Divide"},
    {332, "KP_Multiply"},
    {333, "KP_Subtract"},
    {334, "KP_Add"},
    {335, "KP_Enter"},
    {336, "KP_Equal"},
    {340, "LeftShift"},
    {341, "LeftControl"},
    {342, "LeftAlt"},
    {343, "LeftSuper"},
    {344, "RightShift"},
    {345, "RightControl"},
    {346, "RightAlt"},
    {347, "RightSuper"},
    {348, "Menu"},
};

/// Case-insensitive comparison of a table name against the queried name.
bool nameEqualsIgnoreCase(const char* entryName, std::string_view name) {
    const std::string_view known(entryName);
    if (known.size() != name.size())
        return false;
    for (size_t i = 0; i < known.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(known[i])) !=
            std::tolower(static_cast<unsigned char>(name[i])))
            return false;
    }
    return true;
}

} // namespace

const char* keyName(KeyCode code) {
    const KeyNameEntry* end = std::end(kKeyNames);
    const KeyNameEntry* it = std::lower_bound(
        std::begin(kKeyNames), end, code,
        [](const KeyNameEntry& entry, KeyCode value) { return entry.code < value; });
    if (it != end && it->code == code)
        return it->name;
    return nullptr;
}

bool keyCodeFromName(std::string_view name, KeyCode& out) {
    for (const KeyNameEntry& entry : kKeyNames) {
        if (nameEqualsIgnoreCase(entry.name, name)) {
            out = entry.code;
            return true;
        }
    }
    return false;
}

} // namespace vlk

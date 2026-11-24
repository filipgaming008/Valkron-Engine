#pragma once

#include "vlk/Core/Defines.hpp"

#include <cstdint>
#include <string>

namespace vlk {

// ---------------------------------------------------------------------------
// Window events
// ---------------------------------------------------------------------------

struct VLK_API WindowClosed {
    uint32_t windowId = 0;
};

struct VLK_API WindowResized {
    uint32_t windowId = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct VLK_API WindowMinimized {
    uint32_t windowId = 0;
};

struct VLK_API WindowFocusChanged {
    uint32_t windowId = 0;
    bool focused = false;
};

// ---------------------------------------------------------------------------
// Keyboard events
// ---------------------------------------------------------------------------

using KeyCode = uint16_t; // GLFW key codes (GLFW_KEY_*)
using KeyModifier = int;  // GLFW_MOD_* bitmask

struct VLK_API KeyPressed {
    uint32_t windowId = 0;
    KeyCode code = 0;
    KeyModifier modifiers = 0;
    bool repeat = false;
};

struct VLK_API KeyReleased {
    uint32_t windowId = 0;
    KeyCode code = 0;
    KeyModifier modifiers = 0;
};

/// Unicode text input (from the OS IME layer), one event per codepoint.
struct VLK_API TextTyped {
    uint32_t windowId = 0;
    uint32_t codepoint = 0;
};

// ---------------------------------------------------------------------------
// Mouse events
// ---------------------------------------------------------------------------

using MouseButton = uint8_t; // GLFW mouse button codes (GLFW_MOUSE_BUTTON_*)

struct VLK_API MouseButtonPressed {
    uint32_t windowId = 0;
    MouseButton button = 0;
    KeyModifier modifiers = 0;
};

struct VLK_API MouseButtonReleased {
    uint32_t windowId = 0;
    MouseButton button = 0;
    KeyModifier modifiers = 0;
};

/// Position is in window space (origin top-left); delta is movement since the
/// last MouseMoved.
struct VLK_API MouseMoved {
    uint32_t windowId = 0;
    double x = 0.0;
    double y = 0.0;
    double dx = 0.0;
    double dy = 0.0;
};

struct VLK_API MouseScrolled {
    uint32_t windowId = 0;
    double dx = 0.0;
    double dy = 0.0;
};

struct VLK_API MouseEntered {
    uint32_t windowId = 0;
};

struct VLK_API MouseLeft {
    uint32_t windowId = 0;
};

// ---------------------------------------------------------------------------
// Input action events (published by the InputManager)
// ---------------------------------------------------------------------------

/// A named input action transitioned to held. `name` is the action's
/// registered name (stable StringId hash).
struct VLK_API ActionPressed {
    uint64_t id = 0;
    std::string name;
};

/// A named input action was released.
struct VLK_API ActionReleased {
    uint64_t id = 0;
    std::string name;
};

// ---------------------------------------------------------------------------
// Application lifecycle
// ---------------------------------------------------------------------------

struct VLK_API AppShutdownRequested {
    std::string reason;
};

} // namespace vlk

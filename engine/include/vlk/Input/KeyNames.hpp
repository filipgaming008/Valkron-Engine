#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Event/EngineEvents.hpp"

#include <string_view>

namespace vlk {

/// GLFW key code -> human-readable name ("Space", "A", "F5", "KP_0", ...).
/// Returns nullptr for codes without a name (e.g. GLFW_KEY_UNKNOWN).
VLK_API const char* keyName(KeyCode code);

/// Case-insensitive key name -> GLFW key code. Returns false when the name is
/// unknown; `out` is left untouched then.
VLK_API bool keyCodeFromName(std::string_view name, KeyCode& out);

} // namespace vlk

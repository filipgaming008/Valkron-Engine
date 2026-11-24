#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <string>
#include <string_view>

namespace vlk {

/// Converts between SerializeNode trees and JSON text. Objects keep their
/// insertion order where the backend allows it.
class VLK_API JsonSerializer {
public:
    /// Tree -> formatted JSON. Indentation of `indent` spaces (0 = compact).
    static std::string toJson(const SerializeNode& tree, int indent = 2);

    /// JSON -> tree. Returns false on parse errors (details are logged).
    static bool fromJson(std::string_view json, SerializeNode& out);
};

} // namespace vlk

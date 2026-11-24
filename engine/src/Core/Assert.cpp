#include "vlk/Core/Assert.hpp"

namespace vlk {

void abortWithMessage(std::string_view message, const std::source_location& location) {
    Log::write(LogLevel::Fatal,
               std::format("{}\n    at {}:{} ({})", message, location.file_name(),
                           location.line(), location.function_name()));
    std::abort();
}

} // namespace vlk

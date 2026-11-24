#pragma once

#include "vlk/Core/Log.hpp"

#include <source_location>

namespace vlk {

/// Fatal abort: logs a message with the failing location and terminates the
/// process. Used by the assert macros; call directly for hard engine errors.
[[noreturn]] VLK_API void abortWithMessage(std::string_view message,
                                           const std::source_location& location);

} // namespace vlk

/// Debug-only assertion. Compiled out in release builds.
#if !defined(NDEBUG)
    #define VLK_ASSERT(cond, ...)                                                  \
        do {                                                                       \
            if (!(cond)) {                                                         \
                ::vlk::abortWithMessage(                                           \
                    std::format("Assertion '{}' failed: {}", #cond,                \
                                std::format(__VA_ARGS__)),                         \
                    VLK_SRC_LOC);                                                  \
            }                                                                      \
        } while (false)
#else
    #define VLK_ASSERT(cond, ...) ((void)0)
#endif

/// Always-on check: fires in debug AND release. Use for conditions that must
/// never break regardless of build type.
#define VLK_VERIFY(cond, ...)                                                      \
    do {                                                                           \
        if (!(cond)) {                                                             \
            ::vlk::abortWithMessage(                                               \
                std::format("Verification '{}' failed: {}", #cond,                 \
                            std::format(__VA_ARGS__)),                             \
                VLK_SRC_LOC);                                                      \
        }                                                                          \
    } while (false)

/// Unconditional fatal error with a formatted message.
#define VLK_PANIC(...)                                                             \
    do {                                                                           \
        ::vlk::abortWithMessage(std::format(__VA_ARGS__), VLK_SRC_LOC);             \
    } while (false)

#define VLK_SRC_LOC std::source_location::current()

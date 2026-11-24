#pragma once

#include "vlk/Core/Defines.hpp"

#include <format>
#include <string_view>

namespace vlk {

enum class LogLevel : int {
    Trace,
    Debug,
    Info,
    Warn,
    Error,
    Fatal,
};

/// Global engine logger. Output goes to stdout (info and below) and stderr
/// (warn and above). Thread-safe.
class VLK_API Log {
public:
    /// Configure minimum level and whether ANSI colors are enabled.
    static void init(LogLevel minLevel = LogLevel::Info, bool useColors = true);
    static void shutdown();

    static bool shouldLog(LogLevel level);

    template <typename... Args>
    static void trace(std::format_string<Args...> fmt, Args&&... args) {
        write(LogLevel::Trace, std::format(fmt, std::forward<Args>(args)...));
    }
    template <typename... Args>
    static void debug(std::format_string<Args...> fmt, Args&&... args) {
        write(LogLevel::Debug, std::format(fmt, std::forward<Args>(args)...));
    }
    template <typename... Args>
    static void info(std::format_string<Args...> fmt, Args&&... args) {
        write(LogLevel::Info, std::format(fmt, std::forward<Args>(args)...));
    }
    template <typename... Args>
    static void warn(std::format_string<Args...> fmt, Args&&... args) {
        write(LogLevel::Warn, std::format(fmt, std::forward<Args>(args)...));
    }
    template <typename... Args>
    static void error(std::format_string<Args...> fmt, Args&&... args) {
        write(LogLevel::Error, std::format(fmt, std::forward<Args>(args)...));
    }
    template <typename... Args>
    static void fatal(std::format_string<Args...> fmt, Args&&... args) {
        write(LogLevel::Fatal, std::format(fmt, std::forward<Args>(args)...));
    }

    /// Raw write of a pre-formatted message (also used by the templates).
    static void write(LogLevel level, std::string_view message);
};

} // namespace vlk

#define VLK_LOG_TRACE(...) ::vlk::Log::trace(__VA_ARGS__)
#define VLK_LOG_DEBUG(...) ::vlk::Log::debug(__VA_ARGS__)
#define VLK_LOG_INFO(...)  ::vlk::Log::info(__VA_ARGS__)
#define VLK_LOG_WARN(...)  ::vlk::Log::warn(__VA_ARGS__)
#define VLK_LOG_ERROR(...) ::vlk::Log::error(__VA_ARGS__)
#define VLK_LOG_FATAL(...) ::vlk::Log::fatal(__VA_ARGS__)

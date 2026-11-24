#include "vlk/Core/Log.hpp"

#include <cstdio>
#include <mutex>
#include <optional>

namespace vlk {

namespace {

struct LogState {
    std::mutex mutex;
    LogLevel minLevel = LogLevel::Trace;
    bool useColors = true;
};

LogState& state() {
    static LogState s;
    return s;
}

std::optional<std::string_view> colorFor(LogLevel level) {
    switch (level) {
        case LogLevel::Trace: return "\033[90m";   // bright black
        case LogLevel::Debug: return "\033[36m";   // cyan
        case LogLevel::Info:  return "\033[32m";   // green
        case LogLevel::Warn:  return "\033[33m";   // yellow
        case LogLevel::Error: return "\033[31m";   // red
        case LogLevel::Fatal: return "\033[1;91m"; // bright red, bold
    }
    return std::nullopt;
}

std::string_view labelFor(LogLevel level) {
    switch (level) {
        case LogLevel::Trace: return "TRACE";
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Warn:  return "WARN ";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Fatal: return "FATAL";
    }
    return "?????";
}

} // namespace

void Log::init(LogLevel minLevel, bool useColors) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    s.minLevel = minLevel;
    s.useColors = useColors;
}

void Log::shutdown() {
    // Nothing to release right now; kept for symmetry with platform sinks later.
}

bool Log::shouldLog(LogLevel level) {
    return static_cast<int>(level) >= static_cast<int>(state().minLevel);
}

void Log::write(LogLevel level, std::string_view message) {
    auto& s = state();
    if (!shouldLog(level))
        return;

    const bool toStderr = static_cast<int>(level) >= static_cast<int>(LogLevel::Warn);
    FILE* out = toStderr ? stderr : stdout;

    std::string line;
    line.reserve(message.size() + 32);
    line += '[';
    line += labelFor(level);
    line += "] ";
    line += message;
    line += '\n';

    if (s.useColors) {
        if (auto color = colorFor(level)) {
            std::string colored;
            colored += *color;
            colored += line;
            colored += "\033[0m";
            line = std::move(colored);
        }
    }

    std::lock_guard lock(s.mutex);
    std::fwrite(line.data(), 1, line.size(), out);
    std::fflush(out);
}

} // namespace vlk

#pragma once
#include <xc/format.hpp>

namespace xc {
enum class LogLevel : u8 { Verbose, Debug, Info, Warning, Error, Fatal, Off };

#ifdef XCORE_LOG_LEVEL
inline constexpr LogLevel minimum_log_level = LogLevel::XCORE_LOG_LEVEL;
#else
inline constexpr LogLevel minimum_log_level = LogLevel::Info;
#endif

constexpr bool log_enabled(LogLevel level) {
    return level != LogLevel::Off && level >= minimum_log_level;
}

namespace detail {
consteval const char *log_prefix(LogLevel level) {
    switch (level) {
    case LogLevel::Verbose:
        return "[Verbose] ";
    case LogLevel::Debug:
        return "[Debug] ";
    case LogLevel::Info:
        return "[Info] ";
    case LogLevel::Warning:
        return "[Warning] ";
    case LogLevel::Error:
        return "[Error] ";
    case LogLevel::Fatal:
        return "[Fatal] ";
    case LogLevel::Off:
        return "";
    }
    __builtin_unreachable();
}

[[gnu::cold, gnu::noinline]] inline void finish_log(TextWriter &line, const char *prefix) {
    line.append('\n');
    if (line.truncated()) {
        line.clear();
        line.append(prefix).append("log record too long\n");
    }
}

template <class... Args>
Text<192> log_record(const char *prefix, const FormatString<Args...> &pattern, Args... values) {
    Text<192> line;
    line.append(prefix);
    format_to(line, pattern, values...);
    finish_log(line, prefix);
    return line;
}
} // namespace detail
} // namespace xc

// Both the destination and the arguments belong inside the discarded statement.
#define XC_LOG(level, sink, ...)                                                                   \
    do {                                                                                           \
        if constexpr (::xc::log_enabled(::xc::LogLevel::level))                                    \
            (sink)(::xc::detail::log_record(::xc::detail::log_prefix(::xc::LogLevel::level),       \
                                            __VA_ARGS__));                                         \
    } while (false)

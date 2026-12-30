#ifndef RADAPTER_LOGS_HPP
#define RADAPTER_LOGS_HPP

#include <fmt/core.h>
#include "describe/describe.hpp"
#include "radapter/export.hpp"

namespace radapter {

#define _RADAPTER_ENUM(cls, name, ...) \
enum cls name {}

#define RADAPTER_ENUM_CLASS(name, ...) _RADAPTER_ENUM(class, name, ##__VA_ARGS__)
#define RADAPTER_ENUM(name, ...) _RADAPTER_ENUM(, name, ##__VA_ARGS__)

enum LogLevel {
    debug = 0,
    info,
    warn,
    error,
    disabled,
};

/// Global level a fresh Instance starts with and the pre-Instance stderr logger
/// uses; `--log-level` overrides both.
inline constexpr LogLevel DefaultLogLevel = info;

/// Initial category column width of the standard log line; the Instance logger
/// and the pre-Instance stderr logger both start from it.
inline constexpr unsigned DefaultLogCategoryWidth = 12;

DESCRIBE("radapter::LogLevel", LogLevel, void) {
    MEMBER("D", debug);
    MEMBER("I", info);
    MEMBER("W", warn);
    MEMBER("E", error);
    MEMBER("debug", debug);
    MEMBER("info", info);
    MEMBER("warn", warn);
    MEMBER("error", error);
}

namespace detail {
std::runtime_error RADAPTER_API doErr(fmt::string_view fmt, fmt::format_args args);
[[noreturn]] void RADAPTER_API doRaise(fmt::string_view fmt, fmt::format_args args);
}

template<typename...Args>
std::runtime_error Err(fmt::format_string<Args...> fmt, Args&&...a) {
    return detail::doErr(fmt, fmt::make_format_args(a...));
}

template<typename...Args>
[[noreturn]] void Raise(fmt::format_string<Args...> fmt, Args&&...a) {
    detail::doRaise(fmt, fmt::make_format_args(a...));
}

}

#endif //RADAPTER_LOGS_HPP

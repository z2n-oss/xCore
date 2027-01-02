#pragma once
#include "log.hpp"
#include <xc/format.hpp>

namespace kernel {
template <class... Args> void log(const xc::FormatString<Args...> &pattern, Args... values) {
    xc::Text<192> line;
    xc::format_to(line, pattern, values...);
    emit(line.c_str(), line.size());
}
} // namespace kernel

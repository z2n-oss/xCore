#pragma once
#include "log.hpp"
#include <xc/format.hpp>

namespace kernel {
template <xc::Format Pattern, class... Args> void log(Args... values) {
    xc::Text<192> line;
    xc::format_to<Pattern>(line, values...);
    emit(line.c_str(), line.size());
}
} // namespace kernel

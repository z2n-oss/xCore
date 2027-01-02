#pragma once
#include "log.hpp"
#include <xc/log.hpp>

namespace kernel {
inline void debugcon(const xc::TextWriter &text) {
    emit(text.c_str(), text.size());
}
} // namespace kernel

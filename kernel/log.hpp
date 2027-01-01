#pragma once

#include <xc/base.hpp>

namespace kernel {
void log(const char *text);
void emit(const void *data, xc::usize bytes);
[[noreturn]] void panic(const char *reason);
} // namespace kernel

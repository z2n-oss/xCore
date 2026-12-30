#pragma once

#include <xc/base.hpp>

namespace kernel {
void log(const char *text);
void emit(const void *data, xc::usize bytes);
void hex(xc::u64 number);
[[noreturn]] void panic(const char *reason);
} // namespace kernel

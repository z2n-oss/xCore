#pragma once

#include <xc/base.hpp>

namespace kernel {
void log(const char *text);
void hex(xc::u64 number);
[[noreturn]] void panic(const char *reason);
} // namespace kernel

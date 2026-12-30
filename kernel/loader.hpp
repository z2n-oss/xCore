#pragma once
#include "core.hpp"
#include <xc/elf.hpp>

namespace kernel {
Status load_program(Process &process, boot::Range volume, bool expose_archive, Startup &info,
                    u64 &entry);
} // namespace kernel

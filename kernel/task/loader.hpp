#pragma once
#include "core.hpp"
#include <xc/elf.hpp>

namespace kernel {
[[nodiscard]] Result<u64> load_program(Process &process, boot::Range volume, bool expose_archive,
                                       Startup &info);
} // namespace kernel

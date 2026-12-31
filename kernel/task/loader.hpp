#pragma once
#include <xc/abi.hpp>
#include <xc/boot/protocol.hpp>
#include <xc/result.hpp>

namespace kernel {
using namespace xc;
struct Process;

[[nodiscard]] Result<u64> load_program(Process &process, boot::Range volume, bool expose_archive,
                                       abi::Startup &info);
} // namespace kernel

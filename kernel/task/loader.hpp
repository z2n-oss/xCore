#pragma once
#include <xc/abi.hpp>
#include <xc/boot/protocol.hpp>
#include <xc/boot/archive.hpp>
#include <xc/result.hpp>

namespace kernel {
using namespace xc;
struct Process;

[[nodiscard]] Result<u64> load_program(Process &process, boot::Range volume,
                                       const boot::Archive &archive, bool expose_archive,
                                       abi::Startup &info);
} // namespace kernel

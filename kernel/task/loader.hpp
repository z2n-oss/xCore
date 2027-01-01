#pragma once
#include <xc/boot/protocol.hpp>
#include <xc/result.hpp>

namespace kernel {
namespace vm {
class Space;
}

[[nodiscard]] xc::Result<xc::u64> load_root(vm::Space &space, xc::boot::Range bytes);
} // namespace kernel

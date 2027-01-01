#pragma once
#include <xc/launch.hpp>
#include <xc/result.hpp>

namespace kernel {
struct Process;

namespace vm {
class Space;
}

// The creator holds its VM lock. No other thread can enter the draft.
[[nodiscard]] xc::Status construct(Process &creator, vm::Space &space, const xc::abi::Launch &plan,
                                   xc::abi::Initial &initial);
} // namespace kernel

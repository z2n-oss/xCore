#pragma once
#include "task/process.hpp"

namespace kernel {
// The kernel keeps cells for the lifetime of the machine. A host
// fixture keeps its process cell until every test worker has joined.
struct FixtureProcess : Process {
    ProcessGate cell{.object = this};

    constexpr FixtureProcess() noexcept : Process{} { gate = &cell; }
};
} // namespace kernel

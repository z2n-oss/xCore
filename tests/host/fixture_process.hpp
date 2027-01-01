#pragma once
#include "task/process.hpp"

namespace kernel {
// The kernel keeps cells for the lifetime of the machine. A host
// fixture keeps its process cell until every test worker has joined.
struct FixtureProcess : Process {
    LocalReaders local;
    ProcessGate cell{.object = this, .local = &local};

    constexpr FixtureProcess() noexcept : Process{} { gate = &cell; }
};
} // namespace kernel

#pragma once
#include <xc/abi.hpp>
#include <xc/result.hpp>

namespace kernel {
using namespace xc;

struct Process;

enum class PortMode { detached, bound, anonymous };

struct Port {
    Process *server;
    u32 refs;
    bool published;
    bool anonymous;
};

[[nodiscard]] Result<Handle> make_port(Process &process, PortMode mode);
} // namespace kernel

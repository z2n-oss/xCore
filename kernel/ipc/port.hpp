#pragma once
#include "log.hpp"
#include "task/owners.hpp"
#include <xc/abi.hpp>
#include <xc/result.hpp>

namespace kernel {
using namespace xc;

enum class PortMode { detached, bound, anonymous };

struct Port {
    usize refs{};
    bool anonymous{};

  private:
    ProcessGate *bound_{};
    PublishedProcess published_;

  public:
    // The launch draft reserves the binding before dropping control to
    // load the image. Only a successful readiness handshake exposes it.
    [[nodiscard]] bool bind(Process &server) {
        if (bound_)
            return false;
        bound_ = Owner{server}.gate;
        return true;
    }

    Process *bound() const { return bound_ ? bound_->object : nullptr; }

    void publish(bool ready) { published_.set(ready ? bound_ : nullptr); }

    ProcessGate *destination() const { return published_.get(); }

    void unbind(Process &server) {
        if (bound_ != Owner{server}.gate)
            panic("detaching a different port owner");
        publish(false);
        bound_ = nullptr;
    }
};

[[nodiscard]] Result<Handle> make_port(Process &process, PortMode mode);
} // namespace kernel

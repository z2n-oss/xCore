#pragma once
#include "log.hpp"
#include "task/owners.hpp"
#include <xc/abi.hpp>
#include <xc/result.hpp>

namespace kernel {
using namespace xc;

enum class PortMode { detached, bound, anonymous };

struct Port {
    bool anonymous{};

  private:
    usize refs_{};
    ProcessGate *bound_{};
    PublishedProcess published_;

  public:
    // The source capability pins this object while a new handle is issued.
    void retain() { __atomic_fetch_add(&refs_, 1, __ATOMIC_RELAXED); }

    [[nodiscard]] bool release() { return !__atomic_sub_fetch(&refs_, 1, __ATOMIC_ACQ_REL); }

    // The launch draft reserves the binding before dropping control to
    // load the image. Only a successful readiness handshake exposes it.
    [[nodiscard]] bool bind(Process &server) {
        ProcessGate *empty = nullptr;
        return __atomic_compare_exchange_n(&bound_, &empty, Owner{server}.gate, false,
                                           __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    }

    // The gate survives process reuse. Protect it and recheck the binding
    // and server identity before following its payload.
    ProcessGate *binding() const { return __atomic_load_n(&bound_, __ATOMIC_ACQUIRE); }

    Process *bound() const {
        auto *gate = binding();
        return gate ? gate->object : nullptr;
    }

    // Publication and unbinding share the bound server's exclusion.
    void publish(bool ready) { published_.set(ready ? binding() : nullptr); }

    ProcessGate *destination() const { return published_.get(); }

    void unbind(Process &server) {
        if (binding() != Owner{server}.gate)
            panic("detaching a different port owner");
        publish(false);
        __atomic_store_n(&bound_, nullptr, __ATOMIC_RELEASE);
    }
};

[[nodiscard]] Result<Handle> make_port(Process &process, PortMode mode);
} // namespace kernel

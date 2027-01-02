#pragma once
#include <xc/thread.hpp>

namespace xc {
namespace link {
struct Context;
}

namespace [[gnu::visibility("hidden")]] crt {
[[noreturn]] void enter(const abi::Initial &system, const abi::Startup &program, Rings rings,
                        const link::Context *graph);
[[noreturn]] void finish(int code);
[[nodiscard]] Status prepare_tls(const abi::TlsImage &main, const link::Context *graph);
[[nodiscard]] Status install_tls(Rings rings, u64 storage = 0);
void release_tls();
void drain_thread_callbacks();
void finish_process_callbacks();

// Fork must hold both guards in this order through the snapshot.
[[nodiscard]] LockGuard lock_callbacks();

class [[nodiscard]] HeapSnapshot {
  public:
    HeapSnapshot();
    ~HeapSnapshot();
    HeapSnapshot(const HeapSnapshot &) = delete;
    HeapSnapshot &operator=(const HeapSnapshot &) = delete;
};
} // namespace crt
} // namespace xc

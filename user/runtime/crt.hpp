#pragma once
#include <xc/thread.hpp>
#include <span>

namespace xc {
namespace link {
struct Context;
struct Module;
} // namespace link

namespace [[gnu::visibility("hidden")]] crt {
[[noreturn]] void enter(const abi::Initial &system, const abi::Startup &program, Rings rings,
                        const link::Context *graph);
[[noreturn]] void finish(int code);
[[noreturn]] void finish_thread(u64 value);
[[nodiscard]] Status prepare_modules(const abi::Startup &main, const link::Context *graph);
[[nodiscard]] std::span<const link::Module> loaded_modules();
[[nodiscard]] Status install_tls(Rings rings, u64 storage = 0);
void release_tls();
// A thread can install one cleanup phase after all language TLS callbacks.
[[nodiscard]] bool after_thread_locals(void (*callback)());
void drain_thread_callbacks();
void finish_process_callbacks();

// Lock callbacks first, then any linked resource owner, then the heap.
[[nodiscard]] Result<u64> fork_resources();
[[nodiscard]] Result<u64> snapshot_process();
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

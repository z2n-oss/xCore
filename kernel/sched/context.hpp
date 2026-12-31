#pragma once
#include "cpu.hpp"

namespace kernel::sched {
// A return can reuse live FPU and TLS state or restore a saved register file.
enum class Registers : u8 { live, saved };

inline void save(Thread &thread, const arch::Frame &frame) {
    thread.bases.save();
    thread.saved_on = thread.cpu;
    thread.frame = frame;
    thread.fpu.save();
}

// The common successful wake only transfers the assignment. Prepare its
// result on the saving CPU. Cancellation and timeout override it locally
// under the wait claim before publishing their own result.
inline void save_wait(Thread &thread, arch::Frame &frame) {
    frame.rax = 0;
    save(thread, frame);
}

void deactivate(Cpu &local);
void select_root(Process &process, Cpu &local);
void restore_thread(Thread &thread);
void activate(Thread &thread, Cpu &local, Registers registers = Registers::live);
void cooperate(Cpu &local);

// The current assignment pins the selected thread across the final VM
// acquisition. Its identity has a single owner, Cpu::current.
class [[nodiscard]] Resume {
    enum class Action : u32 { ready, reenter, switch_thread, idle, poll };

    union {
        arch::Frame *frame_;
        u32 live_id_;
    };

    Action action_;
    u32 wakes_;

    constexpr Resume(arch::Frame *frame, Action action, u32 wakes)
        : frame_(frame), action_(action), wakes_(wakes) {}

  public:
    static Resume ready(arch::Frame &frame, u32 wakes = 0) {
        return {&frame, Action::ready, wakes};
    }

    static Resume resume_current(Cpu &local, arch::Frame &frame, u32 wakes = 0) {
        return {&frame, local.active ? Action::ready : Action::reenter, wakes};
    }

    static Resume switch_to(Thread &thread, u32 wakes = 0) {
        return {&thread.frame, Action::switch_thread, wakes};
    }

    static Resume idle(u32 wakes = 0) { return {nullptr, Action::idle, wakes}; }

    static Resume poll(u32 wakes, u32 live_id = 0) {
        Resume pending{nullptr, Action::poll, wakes};
        pending.live_id_ = live_id;
        return pending;
    }

    // A protected early activation has already loaded this assignment.
    Resume activated() const { return ready(*frame_, wakes_); }

    bool polling() const { return action_ == Action::poll; }

    u32 live_id() const { return polling() ? live_id_ : 0; }

    void notify() const {
        if (wakes_)
            arch::notify_peers(wakes_, arch::wake_vector);
    }

    [[noreturn]] void resume(Cpu &local) const;
};

static_assert(sizeof(Resume) == 2 * sizeof(u64));
} // namespace kernel::sched

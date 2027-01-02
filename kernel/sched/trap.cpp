#include "diag/print.hpp"
#include "arch/x86_64/instructions.hpp"
#include "clock.hpp"
#include "device/device.hpp"
#include "dispatch.hpp"
#include "handoff.hpp"
#include "task/syscall.hpp"
#include "timer.hpp"
#include "words.hpp"

namespace kernel::sched {
namespace {
using abi::Call;

// Register-only calls have no wait points and never walk user pointers.
// The active root remains published until we can service a revocation.
Resume system_call(Cpu &local, arch::Frame &frame) {
    auto &thread = *local.current;
    switch (Call(frame.rax)) {
    case Call::self:
        frame.rax = thread.id;
        return Resume::ready(frame);
    case Call::core:
        frame.rax = local.id();
        return Resume::ready(frame);
    case Call::clock:
        frame.rax = now();
        return Resume::ready(frame);
    case Call::cpu_stats: {
        const auto sample = Cpu::sample_one(frame.rdi);
        if (!sample) {
            frame.rax = result(sample.error());
            return Resume::ready(frame);
        }
        frame.rax = 0;
        frame.rsi = sample->switches;
        frame.rdx = sample->timer_irqs;
        return Resume::ready(frame);
    }
    case Call::get_thread_pointer:
        frame.rax = thread.bases.pointer();
        return Resume::ready(frame);
    case Call::set_thread_pointer:
        if (frame.rdi >= vm::user_end) {
            frame.rax = result(Status::invalid);
            return Resume::ready(frame);
        }
        thread.bases.set_pointer(frame.rdi);
        frame.rax = 0;
        return Resume::ready(frame);
    case Call::affinity:
        if (frame.rdi && frame.rdi != thread.id)
            break;
        if (frame.rsi) {
            if (auto resume = try_affinity(local, frame))
                return *resume;
            break;
        }
        frame.rsi = frame.rdx < Affinity::count(arch::cpu_count())
                        ? thread.affinity.word(unsigned(frame.rdx))
                        : 0;
        frame.rax = 0;
        return Resume::ready(frame);
    case Call::enter:
        return enter_ipc(frame, local);
    case Call::wait_word:
    case Call::wait_word_for:
    case Call::wake_word:
        return handle_word(frame, local);
    case Call::sleep:
        if (frame.rdi) {
            if (!wait_limit(frame.rdi)) {
                frame.rax = 0;
                return Resume::ready(frame);
            }
            if (auto done = try_sleep(frame, local))
                return *done;
            break;
        }
        [[fallthrough]];
    case Call::yield:
        frame.rax = 0;
        // A yield can return here only if there is no competitor. Observe
        // remote posts before checking for cancellation or migration.
        if (!local.ready.count() && !local.posted.pending() && !local.changes.pending())
            return Resume::ready(frame);
        return end_slice(local, frame, SliceEnd::yield);
    default:
        break;
    }

    auto &process = *thread.process;
    SwitchLocks locks;
    if (!handle_control(thread, frame, locks.tasks)) {
        locks.enter_vm(process, local);
        handle_syscall(thread, frame, locks.tasks);
    }
    return finish_call(local, frame, process, locks);
}

Resume page_fault(Cpu &local, arch::Frame &frame, u64 address) {
    auto &process = *local.current->process;
    SwitchLocks locks;
    locks.enter_vm(process, local);
    if (!process.space.fault(address, frame.error)) {
        locks.tasks.acquire(Owner{process});
        process.stop(locks.tasks, -1, &frame, address);
    }
    return finish_call(local, frame, process, locks);
}

Resume ordered_trap(Cpu &local, arch::Frame &frame, u64 address) {
    SwitchLocks locks;
    locks.enter_interrupt(local);
    if (!local.current)
        panic("unassigned kernel interrupt");
    locks.tasks.acquire(Owner{*local.current->process});
    local.current->process->stop(locks.tasks, -1, &frame, address);
    return finish_interrupt(local, frame, locks);
}

[[noreturn, gnu::cold]] void kernel_fault(const Cpu &local, const arch::Frame &frame, u64 address) {
    XC_LOG(Fatal, debugcon,
           "kernel exception on CPU {:#x} vector={:#x} error={:#x} rip={:#x} cr2={:#x}", local.id(),
           frame.vector, frame.error, frame.rip, address);
    panic("kernel exception");
}

Resume transition(Cpu &local, arch::Frame &frame) {
    const auto vector = frame.vector;
    const auto address = vector == 14 ? arch::fault_address() : 0;
    if (vector == arch::tlb_vector) {
        cooperate(local);
        arch::end_interrupt();
        // A delayed IPI can reach the idle loop. Park again in that case.
        return local.current ? Resume::resume_current(local, frame) : Resume::idle();
    }
    if (!(frame.cs & 3) && (vector < 32 || local.current))
        kernel_fault(local, frame, address);
    if (vector == arch::wake_vector ||
        (vector >= arch::irq_base && vector < arch::irq_base + arch::device_vectors)) {
        static_assert(arch::device_vectors <= 64);
        if (vector == arch::wake_vector)
            arch::end_interrupt();
        else if (const auto line = vector - arch::irq_base; !interrupt(line))
            local.retry_irqs |= u64{1} << line;
        auto next = try_posted(local, frame);
        if (!next) {
            SwitchLocks locks;
            locks.enter_interrupt(local);
            next = finish_interrupt(local, frame, locks);
        }
        resume_timer(local);
        return *next;
    }
    if (vector == 255) {
        // Spurious APIC interrupts have no in-service bit to acknowledge.
        return local.current ? Resume::resume_current(local, frame) : Resume::idle();
    }
    if (vector == arch::timer_vector) {
        arch::end_interrupt();
        return timer_interrupt(local, frame);
    }
    if (local.current) {
        if (vector == arch::syscall_vector && frame.rip < vm::user_end &&
            frame.rsp < vm::user_end) {
            const auto before = local.ready.count();
            auto outcome = system_call(local, frame);
            if (local.ready.count() > before && outcome.continues(frame))
                return end_slice(local, frame, SliceEnd::yield);
            return outcome;
        }
        if (vector == 14)
            return page_fault(local, frame, address);
    }
    return ordered_trap(local, frame, address);
}
} // namespace

extern "C" [[noreturn]] void handle_trap(arch::Frame *frame) {
    if (frame->vector == 2)
        arch::halt();
    auto &local = Cpu::local();
    auto result = transition(local, *frame);
    if (result.polling()) {
        local.flush_wakes();
        result = await_post(local, result.live_id());
    }
    result.resume(local);
}
} // namespace kernel::sched

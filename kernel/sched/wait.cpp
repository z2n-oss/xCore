#include "clock.hpp"
#include "cpu.hpp"
#include "scheduler.hpp"
#include "words.hpp"
#include "task/syscall.hpp"

namespace kernel {
using namespace sched;

// Word waits require the owner domain. Event waits hold the endpoint claim
// or ordered coverage. Finish remote timer removal under that protection
// before publishing a wake or allowing a thread to rearm on another CPU.
void Thread::detach() {
    const auto wait = phase.read();
    if (wait.reason == Phase::word) {
        // A wake already removed its complete prefix. Timeout, stop
        // and unmap can instead remove one directly linked waiter.
        if (links.next) {
            auto &domain = wait.shared ? word_region->waits : process->waits;
            domain.lookup(wait.lane)->queues.erase(*this);
        }
        word_region = nullptr;
    } else if (wait_queue) {
        wait_queue->erase(*this);
        wait_queue = nullptr;
    }
    // The waiting parent's gate owns both links. The child must take
    // that gate before it can orphan itself or wake the parent.
    if (waiting_for) {
        waiting_for->waiter = nullptr;
        waiting_for = nullptr;
    }
    if (wait.armed) {
        Cpu::cancel_timer(wait.owner, timer);
        phase = wait.reason;
    }
}

void Thread::unblock(i64 value) {
    detach();
    if (process->life == Life::running) {
        frame.rax = value;
        make_ready(*this);
    }
}

void Thread::block(Phase reason, u64 timeout, u8 lane) {
    if (wait_queue)
        wait_queue->push(*this);
    const auto deadline = timeout == forever ? forever : expires_at(now(), timeout);
    WaitState::Snapshot wait{
        .lane = lane, .shared = reason == Phase::word && word_region, .reason = reason};
    if (deadline != forever) {
        auto &local = Cpu::local();
        wait.armed = true;
        wait.owner = local.id();
        local.timers.arm(timer, id, deadline);
    }
    phase.publish(wait);
}

// The process writer excludes every private registration and wake.
void Process::cancel_waits(u64 base, u64 bytes) {
    waits.each([&](WordDomain &lane) {
        while (auto *head = lane.queues.lower(base)) {
            if (head->word_va - base >= bytes)
                break;
            lane.queues.consume(*head, *head->links.previous,
                                [](Thread &t) { t.unblock(result(Status::cancelled)); });
        }
    });
}

void sched::cancel_mappings(Process &p, u64 base, u64 bytes, const vm::Area *first) {
    TaskGuard tasks;
    if (p.waits.pending()) {
        tasks.acquire(Owner{p});
        p.cancel_waits(base, bytes);
    }
    // Only affected mappings can name shared queues to cancel.
    // A protected range can coalesce with either unmodified neighbor.
    const auto end = base + bytes;
    for (auto *area = first; area && area->begin < end; area = area->next) {
        if (!area->object)
            continue;
        const auto low = max(base, area->begin), high = min(end, area->end);
        const auto from = area->offset + (low - area->begin), to = from + (high - low);
        area->object->waits.each([&](WordDomain &lane) {
            tasks.acquire(Owner{p});
            Guard claim(lane.lock);
            auto cursor = from;
            while (auto *item = lane.queues.lower(cursor)) {
                const auto key = item->word_hook.key;
                if (key >= to)
                    break;
                cursor = key + sizeof(u32);
                auto *last = item->links.previous;
                while (item) {
                    auto *next = item == last ? nullptr : item->links.next;
                    if (item->process == &p && item->word_va >= low && item->word_va < high)
                        item->unblock(result(Status::cancelled));
                    item = next;
                }
            }
        });
    }
}

} // namespace kernel

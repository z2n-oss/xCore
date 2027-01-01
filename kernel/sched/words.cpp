#include "words.hpp"
#include "admission.hpp"
#include "dispatch.hpp"
#include "task/syscall.hpp"

namespace kernel::sched {
namespace {
constinit WordBucket buckets[Word::buckets];

// Comparison and registration share one bucket critical section.
struct Operation {
    abi::Call kind;
    u64 address, argument, timeout;

    bool waiting() const { return kind == abi::Call::wait_word; }

    bool valid() const { return address % sizeof(u32) == 0 && (waiting() || argument); }

    template <class Capture>
    Result<usize> wait(const Word &word, unsigned key, Thread &caller, Capture capture) const {
        if (!word.matches(u32(argument)))
            return std::unexpected(Status::conflict);
        if (!timeout)
            return std::unexpected(Status::timeout);
        capture();
        caller.word_va = word.va;
        caller.word_pa = word.key();
        caller.block(Phase::word, timeout, key);
        return 0;
    }

    // With interrupts masked the resident translation stays valid until
    // the next cooperation point. A conflict is a complete operation.
    bool changed_early(Cpu &local, Process &process) const {
        if (!waiting() || !timeout || local.ready.count() ||
            local.active != &process.space.residents())
            return false;
        const auto word = local.word_cache.lookup(process, address);
        if (!word.pa || word.shared)
            return false;
        // A peer can store the next value before we need to enqueue.
        // Bound the delay even when this CPU has no other work.
        constexpr unsigned private_probes = 16;
        for (unsigned n = 0; n < private_probes; ++n) {
            if (!word.matches(u32(argument))) {
                local.word_early.add();
                return true;
            }
            arch::relax();
        }
        return false;
    }
};

// A failed claim can service a TLB request before retrying. Repeat the
// cache lookup inside admission unless the caller holds the VM lock.
Result<Resume> try_word(const Operation &op, arch::Frame &frame, Cpu &local, Guard &memory,
                        const Word *resolved = nullptr) {
    auto &caller = *local.current;
    auto &process = *caller.process;
    return participate(
        local, InitialOwners::local(Owner{process}, local.id()),
        [&](auto &participant) -> Result<Resume> {
            if (local.changes.pending() || process.life != Life::running ||
                (!resolved && local.active != &process.space.residents()))
                return std::unexpected(Status::unsupported);
            const auto word = resolved ? *resolved : local.word_cache.lookup(process, op.address);
            if (!resolved && !word.pa)
                return std::unexpected(Status::unsupported);
            const auto key = word.bucket(process);
            BucketGuard claim;
            if (!claim.try_acquire(buckets[key].lock))
                return std::unexpected(Status::busy);
            const auto rc =
                op.waiting()
                    ? op.wait(word, key, caller, [&] { save_wait(caller, frame); })
                    : buckets[key].wake(
                          word, process, op.argument,
                          [&](Owner peer) { return participant.extend(peer); },
                          [&](Thread &peer) { resume_peer(peer, local, Assignment::additional); });
            if (!rc && rc.error() == Status::busy)
                return std::unexpected(participant.full() ? Status::unsupported : Status::busy);
            (resolved ? local.word_resolved : local.word_cached).add();
            if (rc && op.waiting()) {
                // No old slot access after releasing the bucket. Only the ID
                // can cross the brief poll to identify a live register file.
                const u64 live_id = caller.id;
                caller.assigned = false;
                claim.reset();
                memory.reset();
                return after_block(local, Assignment::additional, Idle::poll, live_id);
            }
            frame.rax = encode(rc);
            return Resume::resume_current(local, frame);
        });
}
} // namespace

WordBucket &word_bucket(unsigned index) {
    return buckets[index];
}

Resume handle_word(arch::Frame &frame, Cpu &local) {
    auto &caller = *local.current;
    auto &process = *caller.process;
    const Operation op{abi::Call(frame.rax), frame.rdi, frame.rsi, frame.rdx};
    if (!op.valid()) {
        frame.rax = result(Status::invalid);
        return Resume::ready(frame);
    }
    if (op.changed_early(local, process)) {
        frame.rax = result(Status::conflict);
        return Resume::ready(frame);
    }
    SwitchLocks locks;
    if (auto done = try_word(op, frame, local, locks.memory))
        return *done;
    locks.enter_vm(process, local);
    const auto word = Word::resolve(process, op.address, op.waiting());
    if (!word) {
        frame.rax = result(word.error());
        return finish_call(local, frame, process, locks);
    }
    local.word_cache.remember(process, *word);
    if (auto done = try_word(op, frame, local, locks.memory, &*word))
        return *done;

    local.word_ordered.add();
    const Owner self{process};
    locks.tasks.acquire(self);
    if (process.life != Life::running) {
        frame.rax = result(Status::cancelled);
        return finish_call(local, frame, process, locks);
    }
    const auto key = word->bucket(process);
    auto &bucket = buckets[key];
    if (op.waiting()) {
        BucketGuard claim(bucket.lock);
        frame.rax = encode(op.wait(*word, key, caller, [] {}));
    } else {
        const auto acquire_pair = [&](Owner peer) {
            locks.tasks.acquire(self, peer);
            return process.life == Life::running;
        };
        frame.rax = encode(bucket.wake_ordered(
            *word, process, op.argument, [&](Owner peer) { return locks.tasks.contains(peer); },
            acquire_pair, [](Thread &peer) { peer.unblock(0); }));
    }
    return finish_call(local, frame, process, locks);
}
} // namespace kernel::sched

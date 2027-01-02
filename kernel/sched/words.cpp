#include "words.hpp"
#include "admission.hpp"
#include "clock.hpp"
#include "dispatch.hpp"
#include "task/syscall.hpp"

namespace kernel::sched {
namespace {
// Comparison and registration share one domain critical section.
struct Operation {
    abi::Call kind;
    u64 address, argument, deadline;

    bool waiting() const { return kind != abi::Call::wake_word; }

    bool valid() const { return address % sizeof(u32) == 0 && (waiting() || argument); }

    Status check(const Word &word) const {
        if (!word.matches(u32(argument)))
            return Status::conflict;
        return deadline ? Status::ok : Status::timeout;
    }

    // Admission orders a preceding user store before observing an
    // absent directory. First publication precedes the final value
    // check under the lock, closing the race with an empty wake.
    WordDomain *locate(const Word &word, Process &p, arch::Frame &frame) const {
        auto &directory = word.directory(p);
        const auto lane = word.lane();
        if (auto *domain = directory.lookup(lane))
            return domain;
        if (!waiting())
            frame.rax = 0;
        else if (const auto status = check(word); status != Status::ok)
            frame.rax = result(status);
        else if (auto *domain = directory.install(lane))
            return domain;
        else
            frame.rax = result(Status::no_memory);
        return nullptr;
    }

    template <class Capture>
    Result<usize> wait(const Word &word, WordDomain &domain, Thread &caller,
                       Capture capture) const {
        if (auto status = check(word); status != Status::ok)
            return std::unexpected(status);
        if (word.region && domain.issued == ~u64{})
            return std::unexpected(Status::limit);
        if (!domain.queues.push(word.key(), caller))
            return std::unexpected(Status::no_memory);
        capture();
        caller.word_va = word.va;
        caller.word_region = word.region;
        if (word.region)
            caller.word_order = ++domain.issued;
        caller.block(Phase::word, deadline, word.lane());
        return 0;
    }

    // With interrupts masked the resident translation stays valid until
    // the next cooperation point. A conflict is a complete operation.
    bool changed_early(Cpu &local, Process &process) const {
        if (!waiting() || !deadline || local.ready.count() ||
            local.active != &process.space.residents())
            return false;
        const auto word = local.word_cache.lookup(process, address);
        if (!word.pa || word.region)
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
            auto *selected = op.locate(word, process, frame);
            if (!selected)
                return Resume::resume_current(local, frame);
            auto &domain = *selected;
            Guard claim;
            if (!claim.try_acquire(domain.lock))
                return std::unexpected(Status::busy);
            bool self_claimed = false;
            const auto protect = [&](Owner peer) {
                if (peer != Owner{process})
                    return participant.extend(peer);
                if (!self_claimed)
                    self_claimed = participant.claim_caller();
                return self_claimed;
            };
            const auto rc =
                op.waiting()
                    ? op.wait(word, domain, caller, [&] { save_wait(caller, frame); })
                    : WordWake(domain, word).attempt(op.argument, protect, [&](Thread &peer) {
                          resume_peer(peer, local, Assignment::additional);
                      });
            if (!rc && rc.error() == Status::busy)
                return std::unexpected(participant.full() ? Status::unsupported : Status::busy);
            (resolved ? local.word_resolved : local.word_cached).add();
            if (rc && op.waiting()) {
                // No old slot access after releasing the domain. Only the ID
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

void release_on_exit(Thread &thread, TaskGuard &state) {
    const auto address = __atomic_load_n(&thread.queue.sq->release_address, __ATOMIC_ACQUIRE);
    if (!address || address % sizeof(u64))
        return;
    auto &process = *thread.process;
    const auto *area = process.space.lookup(address);
    if (!area || area->use != vm::Use::shared || !allows(area->access, Access::write))
        return;

    // Neither allocate on behalf of an exiting thread nor trust a user
    // supplied address with private, immutable or special-purpose memory.
    auto *region = area->object.get();
    const auto offset = area->offset + (address - area->begin);
    const auto page = region->frame(offset, false);
    if (!page)
        return;
    const Word word{address, page + offset % page_size, region, offset};
    release_owner(*vm::direct<u64>(word.pa), thread.id);

    // A previous unlock may already have cleared the word, or a successor
    // may own it. Wake all earlier registrations even in those cases.
    auto *domain = region->waits.lookup(word.lane());
    if (!domain)
        return;
    const Owner self{process};
    (void)WordWake(*domain, word)
        .ordered(
            ~usize{}, [&](Owner peer) { return state.contains(peer); },
            [&](Owner peer) {
                state.acquire(self, peer);
                return true;
            },
            [](Thread &peer) { peer.unblock(0); });
    state.acquire(self);
}

Resume handle_word(arch::Frame &frame, Cpu &local) {
    auto &caller = *local.current;
    auto &process = *caller.process;
    Operation op{abi::Call(frame.rax), frame.rdi, frame.rsi, frame.rdx};
    if (!op.valid()) {
        frame.rax = result(Status::invalid);
        return Resume::ready(frame);
    }
    if (op.changed_early(local, process)) {
        frame.rax = result(Status::conflict);
        return Resume::ready(frame);
    }
    if (op.waiting())
        op.deadline = wait_limit(op.deadline, op.kind == abi::Call::wait_word_for);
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
    auto *selected = op.locate(*word, process, frame);
    if (!selected)
        return finish_call(local, frame, process, locks);
    auto &domain = *selected;
    if (op.waiting()) {
        Guard claim(domain.lock);
        frame.rax = encode(op.wait(*word, domain, caller, [] {}));
    } else {
        const auto acquire_pair = [&](Owner peer) {
            locks.tasks.acquire(self, peer);
            return process.life == Life::running;
        };
        frame.rax =
            encode(WordWake(domain, *word)
                       .ordered(
                           op.argument, [&](Owner peer) { return locks.tasks.contains(peer); },
                           acquire_pair, [](Thread &peer) { peer.unblock(0); }));
    }
    return finish_call(local, frame, process, locks);
}
} // namespace kernel::sched

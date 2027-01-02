#include "route.hpp"
#include "arch/per_cpu.hpp"
#include "state.hpp"
#include "port.hpp"
#include "cap/transfer.hpp"
#include "device/device.hpp"
#include "diag/stats.hpp"
#include "diag/counter.hpp"
#include "task/process.hpp"
#include "task/thread.hpp"
#include <xc/memory.hpp>
#include <xc/detail/bytes.hpp>

namespace kernel {
using namespace xc::abi;

namespace {
// The thread identity selects a directory entry. It never authorizes a
// reply. A binding observed before admission must still be covered when
// we read a credit. The full token is matched under both endpoint claims.
struct ReplyKey {
    ReplyToken token;

    // The trusted, strictly increasing submission position already
    // identifies the request within this thread's generation.
    static constexpr u64 last_position = ~u64{} / depth;

    static constexpr ReplyToken issue(u64 position, u64 origin, u32 credit) {
        return {origin, position * depth + credit};
    }

    static constexpr u64 position(u64 correlation) { return correlation / depth; }

    constexpr u32 credit() const { return token.value % depth; }

    constexpr u32 thread() const { return TaskId{token.origin}.index(); }

    Owner owners() const {
        auto *cell = token ? thread_cell(thread()) : nullptr;
        auto *p = cell ? cell->owner.get() : nullptr;
        return p ? Owner{*p} : Owner{};
    }

    Thread *origin(const Owners &scope) const {
        auto *cell = token ? thread_cell(thread()) : nullptr;
        auto *p = cell ? cell->owner.get() : nullptr;
        if (!p || !scope.contains(Owner{*p}))
            return nullptr;
        auto *object = cell->object;
        return object->id == token.origin ? object : nullptr;
    }
};

bool valid_request(const Submission &item) {
    return item.action == SubmissionKind::request && item.token == ReplyToken{} &&
           item.status == Status::ok && item.message.length <= max_text &&
           item.consent <= Consent::issue;
}

bool valid_reply(const Submission &item) {
    return item.action == SubmissionKind::reply && item.consent == Consent::none && !item.cookie &&
           !item.port && !item.memory && item.rights == Rights::none;
}

struct Destination {
    Process *server;
    u32 badge;
};

Result<Destination> destination(Process &client, Handle port, const Owners &scope,
                                Participation *claims = nullptr) {
    const auto *cap = client.handles.port(port);
    if (!cap || !has(cap->rights, Rights::send))
        return std::unexpected(Status::denied);
    // Read only the published identity before coverage and recheck the
    // binding after extension. A new binding can appear after discovery.
    auto *gate = cap->port->destination();
    if (!gate)
        return std::unexpected(Status::peer_closed);
    if (!scope.contains(Owner{*gate})) {
        if (!claims)
            return std::unexpected(Status::peer_closed);
        if (!claims->extend(Owner{*gate}))
            return std::unexpected(Status::busy);
        if (cap->port->destination() != gate)
            return std::unexpected(Status::unsupported);
    }
    auto *server = gate->object;
    if (!server || server->life != Life::running || server->endpoint.listener != cap->port)
        return std::unexpected(Status::peer_closed);
    return Destination{server, cap->badge};
}

// Kernel entry is non-preemptible. Each CPU owns one scratch area for the
// duration of enter(), avoiding per-thread storage and stack clearing.
struct alignas(64) Batch {
    LocalCount submitted, replied, routed, ordered, queued, granted;
    LocalBalance requests;
    Submission items[depth];

    // Only requests to one port and replies to distinct slots of
    // one thread can be validated together. Fall back for every other case.
    BatchKind classify(u32 count) const {
        if (items[0].action == SubmissionKind::request) {
            u64 memory = 0;
            for (unsigned i = 0; i < count; ++i) {
                const auto &item = items[i];
                if (item.port != items[0].port || !valid_request(item))
                    return BatchKind::individual;
                memory |= item.memory.value;
            }
            return memory ? BatchKind::grants : BatchKind::requests;
        }
        u32 seen = 0;
        static_assert(depth <= 32);
        for (unsigned i = 0; i < count; ++i) {
            const auto &item = items[i];
            const ReplyKey key{item.token};
            const auto slot = key.credit();
            if (!valid_reply(item) || item.message.length > max_text ||
                item.token.origin != items[0].token.origin || (seen & (1u << slot)))
                return BatchKind::individual;
            seen |= 1u << slot;
        }
        return BatchKind::replies;
    }
};

constinit arch::PerCpu<Batch> batches;

Batch &local() {
    return batches[arch::cpu()];
}

// All writes occur while routing is locked. Even an early return publishes
// exactly the initialized prefix, in one release store to the user page.
class [[nodiscard]] Publication {
    Queue &queue_;
    u32 begin_, tail_;

  public:
    explicit Publication(Queue &queue) : queue_(queue), begin_(queue.cq->tail), tail_(begin_) {}

    Publication(const Publication &) = delete;
    Publication &operator=(const Publication &) = delete;

    ~Publication() { commit(); }

    // A remote CPU can dispatch the woken thread immediately. Commit the
    // visible prefix before transferring ownership to its ready queue.
    void commit() {
        if (tail_ != begin_) {
            __atomic_store_n(&queue_.cq->tail, tail_, __ATOMIC_RELEASE);
            begin_ = tail_;
        }
    }

    bool room() const { return tail_ - queue_.consumed + queue_.reserved < depth; }

    template <class F> bool publish(F write) {
        if (!room())
            panic("IPC credit accounting");
        if (!write(queue_.cq->entries[tail_ % depth]))
            return false;
        ++tail_;
        return true;
    }

    void response(u64 position, u64 cookie, Status status, const Message &message) {
        publish([&](Event &event) {
            event.cookie = cookie;
            event.correlation = position;
            event.source = 0;
            event.badge = 0;
            event.memory = {};
            event.status = status;
            event.kind = Kind::response;
            event.origin = queue_.cq->thread.id;
            xc::detail::copy_forward(&event.message, &message, sizeof(Message));
            return true;
        });
    }
};

// Only stable directory keys escape discovery. Both destination() and
// ReplyKey::origin revalidate the binding under the resulting claims.
void cover_batch(TaskGuard &state, Process &caller, const Submission *items, unsigned count) {
    state.gather(Owner{caller}, [&](auto include) {
        for (unsigned i = 0; i < count; ++i) {
            const auto &item = items[i];
            if (item.action == SubmissionKind::reply) {
                include(ReplyKey{item.token}.owners());
            } else if (item.action == SubmissionKind::request) {
                const auto *cap = caller.handles.port(item.port);
                if (cap && has(cap->rights, Rights::send)) {
                    if (auto *gate = cap->port->destination())
                        include(Owner{*gate});
                }
            }
        }
    });
}

// Only the real target protects the delivery link. A stale token or
// a wrong recipient must stop before inspecting it. The caller already
// checked the origin generation before looking inside the credit.
bool delivered(const Request &pending, Process &server, ReplyToken token) {
    return token && pending.correlation == token.value && pending.target == &server &&
           !pending.delivery;
}

Request *request(Process &server, ReplyToken token, const Owners &scope) {
    const ReplyKey key{token};
    auto *origin = key.origin(scope);
    if (!origin)
        return nullptr;
    auto &r = origin->queue.pending[key.credit()];
    return delivered(r, server, token) ? &r : nullptr;
}

void unlink(Request &r) {
    r.target->endpoint.mailbox.active.erase(r);
    auto &q = r.origin->queue;
    q.available.give(&r - q.pending);
    --q.reserved;
    r.correlation = 0;
}

void withdraw(Request &r, RetiredRegions &retired) {
    auto &server = *r.target;
    if (auto *message = r.delivery) {
        const auto handle = message->memory;
        server.endpoint.mailbox.remove(r);
        // An undelivered grant still belongs to the mailbox. Delivery
        // transfers ownership to the receiver, even if the client exits.
        if (handle)
            server.withdraw_grant(handle, retired);
    }
}

void finish(Publication &output, Request &r, Status status, const Message &message) {
    const auto position = ReplyKey::position(r.correlation), cookie = r.cookie;
    unlink(r);
    output.response(position, cookie, status, message);
}

void complete(Request &r, Status status, const Message &message) {
    auto &origin = *r.origin;
    local().requests.debit();
    {
        Publication output(origin.queue);
        finish(output, r, status, message);
    }
    if (origin.phase == Phase::event)
        origin.unblock(0);
}

// The caller holds both the target and the origin.
Status reply(Process &server, ReplyToken token, Status status, const Message &message,
             const Owners &scope) {
    auto *r = request(server, token, scope);
    if (!r)
        return Status::denied;
    if (message.length > max_text)
        return Status::invalid;
    complete(*r, status, message);
    local().replied.add();
    return Status::ok;
}

// Exit events remain in the zombie's process slot until dequeued. They
// cannot be lost to a full service inbox or a slow initial task.
bool take(Process &process, Event &event) {
    if (process.endpoint.notifications) {
        event = {};
        event.kind = Kind::notification;
        event.message.args[0] = process.endpoint.notifications;
        process.endpoint.notifications = 0;
        return true;
    }
    if (process.endpoint.lease_expired) {
        event = {};
        event.kind = Kind::lease_expired;
        process.endpoint.lease_expired = false;
        return true;
    }
    if (take_interrupt(process, event))
        return true;
    if (process.initial() && take_lifecycle(event))
        return true;
    auto &box = process.endpoint.mailbox;
    auto *message = box.unread;
    if (!message) {
        process.endpoint.drained();
        return false;
    }
    event = *message->delivery;
    box.remove(*message);
    if (event.memory)
        process.handles.publish_grant(event.memory);
    return true;
}

void fill(Thread &thread) {
    Publication output(thread.queue);
    while (output.room() &&
           output.publish([&](Event &out) { return take(*thread.process, out); })) {
    }
}

void deliver(Thread &thread, const Destination &route, const Submission &sqe, u64 position,
             Handle attachment, Publication *receiver) {
    const auto [server, badge] = route;
    auto &box = server->endpoint.mailbox;
    auto &queue = thread.queue;
    const auto slot = queue.available.take();
    if (slot == depth)
        panic("missing request slot");
    const auto token = ReplyKey::issue(position, thread.id, slot);
    auto &pending = queue.pending[slot];

    pending.origin = &thread;
    pending.target = server;
    pending.correlation = token.value;
    pending.cookie = sqe.cookie;
    pending.admission = {thread.process->subject, sqe.consent};
    pending.delivery = nullptr;
    // The active list initializes both links.
    box.active.push(pending);
    ++queue.reserved;
    const auto write = [&](Event &event) {
        event.cookie = 0;
        event.correlation = token.value;
        event.source = thread.process->id;
        event.badge = badge;
        event.memory = attachment;
        event.status = Status::ok;
        event.kind = Kind::request;
        event.origin = token.origin;
        xc::detail::copy_forward(&event.message, &sqe.message, sizeof(Message));
        return true;
    };
    if (receiver) {
        receiver->publish(write);
        if (attachment)
            server->handles.publish_grant(attachment);
    } else {
        const bool empty = !box.unread;
        auto &message = queue.message(slot);
        write(message);
        box.enqueue(pending, message);
        if (empty)
            server->endpoint.signal();
    }
}

Status submit(Thread &thread, const Submission &sqe, u64 position, EventWait wait,
              const Owners &scope) {
    if (!valid_request(sqe))
        return Status::invalid;
    auto &sender = *thread.process;
    auto route = destination(sender, sqe.port, scope);
    if (!route)
        return route.error();
    auto *server = route->server;
    auto *receiver = server->endpoint.receivers.first;
    auto &box = server->endpoint.mailbox;
    if (wait.exclusive() && server == &sender && !receiver)
        return Status::conflict;
    if (!receiver && box.waiting == box.limit)
        return Status::busy;
    if (position > ReplyKey::last_position)
        return Status::limit;

    Handle attachment{};
    if (sqe.memory) {
        auto *memory = sender.export_region(sqe.memory, sqe.rights);
        if (!memory)
            return Status::denied;
        auto reserved = server->reserve_grant(*memory, sqe.rights);
        if (!reserved)
            return reserved.error();
        attachment = *reserved;
    }

    local().requests.credit();
    if (receiver) {
        Publication output(receiver->queue);
        deliver(thread, *route, sqe, position, attachment, &output);
        output.commit();
        receiver->unblock(0);
    } else {
        local().queued.add();
        deliver(thread, *route, sqe, position, attachment, nullptr);
    }
    return Status::ok;
}

// Reserve room for the entire batch before the first delivery. A
// receiver can only reduce the number of slots used by the inbox.
bool can_send(Thread &thread, Process &server, u32 count) {
    const auto &box = server.endpoint.mailbox;
    auto &q = thread.queue;
    return count <= box.limit - box.waiting && q.room(count) &&
           q.cq->submitted <= ReplyKey::last_position - count;
}

Thread *send_all(Thread &thread, const Destination &route, const Submission *items, u32 count,
                 auto attachment) {
    const auto first = thread.queue.cq->submitted + 1;
    auto *receiver = route.server->endpoint.receivers.first;
    auto &cpu = local();
    cpu.submitted.add(count);
    cpu.requests.credit(count);
    u32 i = 0;
    // A waiter is linked only while the inbox is empty and the CQ has
    // room. Commit each contiguous prefix before waking its owner. Keep
    // the final waiter for the caller's normal scheduling decision.
    while (receiver) {
        Publication output(receiver->queue);
        for (; i < count && output.room(); ++i)
            deliver(thread, route, items[i], first + i, attachment(i), &output);
        if (i == count || !receiver->links.next)
            break;
        output.commit();
        receiver->unblock(0);
        receiver = route.server->endpoint.receivers.first;
    }
    cpu.queued.add(count - i);
    for (; i < count; ++i)
        deliver(thread, route, items[i], first + i, attachment(i), nullptr);
    return receiver;
}

Result<Thread *> send_grants(Thread &caller, const Destination &route, const Submission *items,
                             u32 count) {
    GrantBatch batch;
    auto granted = batch.transfer(*caller.process, *route.server, items, count);
    if (!granted)
        return std::unexpected(granted.error());
    local().granted.add(*granted);
    return send_all(caller, route, items, count, [&](u32 i) { return batch[i]; });
}

bool can_reply(Process &server, const Queue &queue, const Submission *items, u32 count) {
    for (u32 i = 0; i < count; ++i) {
        const auto &r = queue.pending[ReplyKey{items[i].token}.credit()];
        if (!delivered(r, server, items[i].token))
            return false;
    }
    return true;
}

void reply_all(Queue &queue, const Submission *items, u32 count) {
    auto &cpu = local();
    cpu.replied.add(count);
    cpu.requests.debit(count);
    Publication output(queue);
    for (u32 i = 0; i < count; ++i) {
        const auto &item = items[i];
        auto &r = queue.pending[ReplyKey{item.token}.credit()];
        finish(output, r, item.status, item.message);
    }
}

Status check_credits(Queue &q, EventWait wait) {
    if (!q.refresh())
        return Status::invalid;
    return wait.exclusive() && !q.idle() ? Status::busy : Status::ok;
}

// A local sender resolves the port before claiming its own endpoint.
// A control transaction already owns both endpoints.
Result<Thread *> route_batch(Thread &caller, const Submission *items, u32 count, BatchKind kind,
                             const Owners &scope, Participation *claims, EventWait wait) {
    auto &p = *caller.process;
    if (kind != BatchKind::replies) {
        const auto port = destination(p, items[0].port, scope, claims);
        if (!port && port.error() == Status::busy)
            return std::unexpected(Status::busy);
        if (!port || port->server == &p)
            return std::unexpected(Status::unsupported);
        auto &server = *port->server;
        if (claims && !claims->claim_caller())
            return std::unexpected(Status::busy);
        if (claims && check_credits(caller.queue, wait) != Status::ok)
            return std::unexpected(Status::unsupported);
        if (!can_send(caller, server, count))
            return std::unexpected(Status::unsupported);
        if (kind == BatchKind::grants)
            return send_grants(caller, *port, items, count);
        return send_all(caller, *port, items, count, [](u32) { return Handle{}; });
    }
    const ReplyKey key{items[0].token};
    auto *origin = key.origin(scope);
    auto *client = origin ? origin->process : nullptr;
    if (!client || client == &p || client->life != Life::running)
        return std::unexpected(Status::unsupported);
    if (claims && check_credits(caller.queue, wait) != Status::ok)
        return std::unexpected(Status::unsupported);
    // A failed reply must have space for its rejection.
    if (!caller.queue.room() || !can_reply(p, origin->queue, items, count))
        return std::unexpected(Status::unsupported);
    reply_all(origin->queue, items, count);
    return origin->phase == Phase::event ? origin : nullptr;
}
} // namespace

void initialize_ipc(unsigned cpus) {
    batches.initialize(cpus);
}

Statistics collect_stats() {
    Statistics result{};
    result.handles = count_handles();
    result.in_flight = LocalBalance::sample(batches, &Batch::requests);
    for (const auto &cpu : batches) {
        result.submissions += cpu.submitted.read();
        result.replies += cpu.replied.read();
        result.ipc_routed += cpu.routed.read();
        result.ipc_ordered += cpu.ordered.read();
        result.ipc_queued += cpu.queued.read();
        result.ipc_grants += cpu.granted.read();
    }
    return result;
}

void Mailbox::enqueue(Request &request, Event &message) {
    if (waiting == limit || request.delivery)
        panic("inbox admission mismatch");
    ++waiting;
    request.delivery = &message;
    if (!unread)
        unread = &request;
}

void Mailbox::remove(Request &request) {
    if (unread == &request)
        unread = request.links.next;
    request.delivery = nullptr;
    --waiting;
}

bool Queue::install(Submissions *submissions, Completions *completions) {
    if (outbox)
        panic("installing live IPC rings");
    outbox.reset(vm::metadata_frame());
    if (!outbox)
        return false;
    sq = submissions;
    cq = completions;
    return true;
}

bool Queue::refresh() {
    const u32 next = __atomic_load_n(&sq->consumed, __ATOMIC_ACQUIRE);
    if (next - consumed > cq->tail - consumed)
        return false;
    consumed = next;
    return true;
}

bool Queue::room(u32 count) const {
    return cq->tail - consumed + reserved + count <= depth;
}

void pump(Process &process, TaskGuard &state) {
    if (!state.contains(Owner{process}))
        panic("unclaimed endpoint pump");
    if (process.life != Life::running)
        return;
    process.endpoint.signal();
    while (auto *thread = process.endpoint.receivers.first) {
        auto &q = thread->queue;
        fill(*thread);
        if (q.cq->tail == q.consumed)
            break;
        thread->unblock(0);
    }
}

void EventWait::block(Thread &caller) const {
    // Exclusive calls wake only on their own terminal response. With all
    // credits reserved, ordinary waits also have no space for the inbox.
    if (!exclusive() && caller.queue.room())
        caller.wait_queue = &caller.process->endpoint.receivers;
    caller.block(Phase::event, deadline);
}

PendingBatch::PendingBatch(Thread &caller, const Submission *items, u64 head, u32 count,
                           BatchKind kind, EventWait intent)
    : caller_(caller), items_(items), head_(head), count_(count), kind_(kind),
      owners(kind == BatchKind::requests || kind == BatchKind::grants
                 ? InitialOwners::local(Owner{*caller.process}, caller.cpu)
                 : InitialOwners{Owner{*caller.process}, kind == BatchKind::replies
                                                             ? ReplyKey{items[0].token}.owners()
                                                             : Owner{}}),
      wait(intent) {}

Result<PendingBatch> PendingBatch::freeze(Thread &caller, EventWait wait) {
    const auto &q = caller.queue;
    const auto head = q.cq->submitted;
    const auto tail = __atomic_load_n(&q.sq->tail, __ATOMIC_ACQUIRE);
    if (tail < head || tail - head > depth || (wait.exclusive() && tail - head != 1))
        return std::unexpected(Status::invalid);
    const auto count = u32(tail - head);
    auto &batch = local();
    auto kind = BatchKind::individual;
    if (count) {
        // Freeze the entire prefix before claiming either endpoint.
        const auto start = head % depth;
        const auto first = min(count, depth - start);
        memcpy(batch.items, q.sq->entries + start, first * sizeof(Submission));
        if (first < count)
            memcpy(batch.items + first, q.sq->entries, (count - first) * sizeof(Submission));
        if (wait.exclusive() && batch.items[0].action != SubmissionKind::request)
            return std::unexpected(Status::invalid);
        // No ticket escapes a refused exclusive call. An expired absolute
        // deadline must not start a new operation.
        if (wait.exclusive() && !wait.deadline)
            return std::unexpected(Status::timeout);
        kind = batch.classify(count);
    }
    return PendingBatch{caller, batch.items, head, count, kind, wait};
}

EventAction PendingBatch::apply(const Owners &scope, u32 consumed) {
    auto &thread = caller_;
    auto &q = thread.queue;
    while (consumed < count_ && q.room()) {
        const auto &sqe = items_[consumed++];
        if (sqe.action == SubmissionKind::reply) {
            const auto status =
                valid_reply(sqe) ? reply(*thread.process, sqe.token, sqe.status, sqe.message, scope)
                                 : Status::invalid;
            if (status != Status::ok)
                Publication(q).publish([&](Event &event) {
                    event = {};
                    event.kind = Kind::rejected_reply;
                    event.correlation = sqe.token.value;
                    event.origin = sqe.token.origin;
                    event.status = status;
                    return true;
                });
            continue;
        }
        local().submitted.add();
        const auto position = head_ + consumed;
        const auto status = sqe.action == SubmissionKind::withdrawn
                                ? Status::cancelled
                                : submit(thread, sqe, position, wait, scope);
        if (status != Status::ok)
            Publication(q).response(position, sqe.cookie, status, {});
    }
    if (consumed)
        __atomic_store_n(&q.cq->submitted, head_ + consumed, __ATOMIC_RELEASE);
    if (!wait.exclusive())
        fill(thread);
    return wait.decide(q.cq->tail != q.consumed, consumed != count_);
}

// A heterogeneous prefix can touch the caller and at most one peer per
// entry. Acquire each peer once. Never wait with a partial set of claims.
Result<Exchange> PendingBatch::try_group(Participation &claims) {
    auto &p = *caller_.process;
    if (check_credits(caller_.queue, wait) != Status::ok)
        return std::unexpected(Status::unsupported);
    for (u32 i = 0; i < count_; ++i) {
        const auto &item = items_[i];
        if (item.action == SubmissionKind::request) {
            if (item.memory)
                return std::unexpected(Status::unsupported);
            auto route = destination(p, item.port, claims.owners(), &claims);
            if (!route)
                return std::unexpected(route.error());
        } else if (item.action == SubmissionKind::reply) {
            const ReplyKey key{item.token};
            if (!claims.extend(key.owners()))
                return std::unexpected(Status::busy);
            auto *origin = key.origin(claims.owners());
            auto *other = origin ? origin->process : nullptr;
            if (!other || other->life != Life::running)
                return std::unexpected(Status::unsupported);
        } else if (item.action != SubmissionKind::withdrawn) {
            return std::unexpected(Status::unsupported);
        }
    }
    local().routed.add();
    return Exchange{nullptr, apply(claims.owners())};
}

Result<Exchange> PendingBatch::try_route(Participation &claims) {
    auto &p = *caller_.process;
    // Device and lifecycle delivery need process control. Other mailboxes
    // can accept and drain queued requests under their process claims.
    if (p.life != Life::running || p.initial() || p.devices.handles || p.devices.interrupts ||
        p.endpoint.notifications || p.endpoint.lease_expired)
        return std::unexpected(Status::unsupported);
    if (count_ && kind_ == BatchKind::individual)
        return try_group(claims);
    auto &q = caller_.queue;
    Thread *wake = nullptr;
    if (count_) {
        auto peer = route_batch(caller_, items_, count_, kind_, claims.owners(), &claims, wait);
        if (!peer)
            return std::unexpected(peer.error());
        local().routed.add();
        wake = *peer;
        __atomic_store_n(&q.cq->submitted, head_ + count_, __ATOMIC_RELEASE);
    } else {
        if (!q.refresh())
            return std::unexpected(Status::invalid);
    }
    if (!wait.exclusive() && p.endpoint.pending())
        fill(caller_);
    return Exchange{wake, wait.decide(q.cq->tail != q.consumed)};
}

Status PendingBatch::enter(TaskGuard &state) {
    auto &thread = caller_;
    auto &q = thread.queue;
    const auto count = count_;
    // A classified prefix names one port or one origin. Plan mixed
    // submissions together so every change is covered before commit.
    const auto lookups = kind_ == BatchKind::individual ? count : 1u;
    cover_batch(state, *thread.process, items_, lookups);
    if (thread.process->life != Life::running)
        return Status::cancelled;
    if (count)
        local().ordered.add();
    if (auto status = check_credits(q, wait); status != Status::ok)
        return status;

    // A request reserves a credit for its reply. A queued reply needs a
    // credit only on rejection. Advance the shared cursor once per batch.
    u32 consumed = 0;
    if (kind_ == BatchKind::requests || kind_ == BatchKind::replies) {
        if (auto peer = route_batch(thread, items_, count, kind_, state.owners(), nullptr, wait)) {
            if (*peer)
                (*peer)->unblock(0);
            consumed = count;
        }
    }
    const auto action = apply(state.owners(), consumed);
    if (action == EventAction::block)
        wait.block(thread);
    return status_of(action);
}

Status cancel_request(Thread &caller, Ticket ticket) {
    if (!ticket || ticket.origin != caller.id)
        return Status::missing;
    // Keep the final grant drop outside admission. The executing thread
    // pins this queue. A reply and withdrawal consume the same reservation.
    RetiredRegions retired;
    const Owner self{*caller.process};
    TaskGuard state(self);
    Request *match = nullptr;
    auto &queue = caller.queue;
    queue.available.allocated([&](unsigned slot) {
        if (ReplyKey::position(queue.pending[slot].correlation) == ticket.sequence)
            match = &queue.pending[slot];
    });
    if (match)
        state.acquire(self, Owner{*match->target});
    if (caller.process->life != Life::running)
        return Status::cancelled;
    // Only the caller can reuse this credit. A peer completing it while
    // we acquired the pair clears the token before dropping the caller.
    if (!match || !match->correlation)
        return Status::missing;
    withdraw(*match, retired);
    complete(*match, Status::cancelled, {});
    return Status::ok;
}

namespace {
// All request-bound operations use the same original receiver and credit
// checks as a reply. No pointer borrowed here can outlive these claims.
Result<Request *> live_request(Process &server, ReplyToken token, TaskGuard &state,
                               Owner draft = {}) {
    const ReplyKey key{token};
    if (draft.gate) {
        state.gather(Owner{server}, [&](auto include) {
            include(draft);
            include(key.owners());
        });
    } else {
        state.acquire(Owner{server}, key.owners());
    }
    if (server.life != Life::running)
        return std::unexpected(Status::cancelled);
    auto *delivery = request(server, token, state.owners());
    if (!delivery)
        return std::unexpected(Status::denied);
    if (delivery->origin->process->life != Life::running)
        return std::unexpected(Status::cancelled);
    return delivery;
}
} // namespace

Result<u64> lease_key(Process &server, ReplyToken token, Handle handle, u64 bind_key,
                      TaskGuard &state) {
    auto delivery = live_request(server, token, state);
    if (!delivery)
        return std::unexpected(delivery.error());
    auto *listener = server.endpoint.listener;
    if (!listener)
        return std::unexpected(Status::denied);
    return LeaseBook::resolve(*listener, *(*delivery)->origin->process, handle, bind_key);
}

Result<Subject> request_subject(Process &server, ReplyToken token, TaskGuard &state) {
    return live_request(server, token, state).transform([](const Request *r) {
        return r->admission.subject();
    });
}

Result<Subject> reserve_subject(Process &server, Handle authority) {
    static constinit SubjectSequence revisions;
    auto *grant = server.lookup(authority, Object::system);
    if (!grant || !has(grant->rights, Rights::issue_subject))
        return std::unexpected(Status::denied);
    // The process gate protects the reservation. Replacing a pending
    // value burns its serial even if the service failed before publication.
    auto next = revisions.issue();
    if (next)
        grant->revision = next->revision;
    return next;
}

Result<Subject> issue_subject(Process &server, Handle authority, ReplyToken token, Subject expected,
                              Subject next, TaskGuard &state) {
    auto delivery = live_request(server, token, state);
    if (!delivery)
        return std::unexpected(delivery.error());
    auto *grant = server.lookup(authority, Object::system);
    if (!grant || !has(grant->rights, Rights::issue_subject))
        return std::unexpected(Status::denied);
    auto &call = **delivery;
    auto &subject = call.origin->process->subject;
    if (auto rc = call.admission.check(Consent::issue, subject); rc != Status::ok)
        return std::unexpected(rc);
    if (subject != expected || (next && next.revision != grant->revision))
        return std::unexpected(Status::conflict);
    // An empty subject explicitly drops the identity on logout.
    grant->revision = 0;
    call.admission.consume();
    subject = next;
    return next;
}

Result<Admission *> launch_consent(Process &server, Process &draft, ReplyToken token,
                                   TaskGuard &state) {
    auto delivery = live_request(server, token, state, Owner{draft});
    if (!delivery)
        return std::unexpected(delivery.error());
    auto &call = **delivery;
    auto rc = call.admission.check(Consent::launch, call.origin->process->subject);
    if (rc != Status::ok)
        return std::unexpected(rc);
    return &call.admission;
}

Status respond(Process &server, ReplyToken token, Status status, const Message &message,
               TaskGuard &state) {
    state.acquire(Owner{server}, ReplyKey{token}.owners());
    if (server.life != Life::running)
        return Status::cancelled;
    return reply(server, token, status, message, state.owners());
}

void abandon(Thread &thread, RetiredRegions &retired, TaskGuard &state) {
    auto &server = *thread.process;
    auto &q = thread.queue;
    bool unread;
    // The queue invariant bounds pending plus unread entries by depth.
    state.gather(Owner{server}, [&](auto include) {
        unread = server.life == Life::running && q.cq && q.sq;
        q.available.allocated([&](unsigned slot) { include(Owner{*q.pending[slot].target}); });
        if (unread) {
            (void)q.refresh();
            for (auto cursor = q.consumed; cursor != q.cq->tail; ++cursor) {
                const auto &event = q.cq->entries[cursor % depth];
                if (event.kind == Kind::request)
                    include(ReplyKey{event.token()}.owners());
            }
        }
    });
    q.available.allocated([&](unsigned slot) {
        auto &request = q.pending[slot];
        withdraw(request, retired);
        unlink(request);
        local().requests.debit();
    });

    if (!unread || server.life != Life::running)
        return;
    // A consumed token may have moved to another worker. Only reclaim
    // requests still unread in this CQ. An invalid cursor cannot move the
    // trusted head. The old origin may already have cancelled or recycled.
    const auto tail = q.cq->tail;
    while (q.consumed != tail) {
        const auto &event = q.cq->entries[q.consumed++ % depth];
        if (event.kind != Kind::request)
            continue;
        if (event.memory)
            server.close(event.memory, retired, state);
        if (auto *r = request(server, event.token(), state.owners()))
            complete(*r, Status::cancelled, {});
    }
}

void disconnect(Process &process, RetiredRegions &retired, TaskGuard &state) {
    const Owner server{process};
    state.acquire(server);
    // Retain the binding until all earlier deliveries are gone. A
    // replacement cannot attach to the mailbox during a gate handoff.
    if (auto *listener = process.endpoint.listener)
        listener->publish(false);
    // No new sender can join the detached mailbox. Cancellation or a
    // reply can remove the sampled front while we acquire its peer.
    auto &active = process.endpoint.mailbox.active;
    while (auto *call = active.first) {
        const Owner client{*call->origin->process};
        if (!state.contains(client)) {
            state.acquire(server, client);
            continue;
        }
        withdraw(*call, retired);
        complete(*call, Status::peer_closed, {});
    }
    state.acquire(server);
    process.endpoint.unbind(process);
}
} // namespace kernel

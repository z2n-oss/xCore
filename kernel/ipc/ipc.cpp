#include "route.hpp"
#include "state.hpp"
#include "port.hpp"
#include "cap/transfer.hpp"
#include "device/device.hpp"
#include "diag/stats.hpp"
#include "task/process.hpp"
#include "task/thread.hpp"
#include <xc/memory.hpp>

namespace kernel {
using namespace xc::abi;

namespace {
// A thread slot keeps its sequence across owners. Token decoding needs no
// lookup table, and independent senders do not share a sequence counter.
struct alignas(64) Outbox {
    u64 sequence;
    Delivery messages[depth];
};

// Each origin credit owns one immutable delivery slot until the server
// takes the message or the sender cancels it. Idle servers need no storage.
constinit Outbox outboxes[max_threads]{};
static_assert(max_threads <= 256 && depth <= 256);

constexpr u64 last_sequence = ~u64{} >> 16;

bool valid_request(const Submission &item) {
    return item.action == SubmissionKind::request && !item.token && item.status == Status::ok &&
           item.message.length <= max_text && !item.reserved;
}

bool valid_reply(const Submission &item) {
    return item.action == SubmissionKind::reply && !item.reserved && !item.cookie && !item.port &&
           !item.memory && item.rights == Rights::none;
}

struct Destination {
    Process *server;
    u32 badge;
};

// Only published identity cells and the permanent slot number can be
// inspected before protection. A prediction never authorizes a delivery.
Result<Process *> peer(RouteClaims *claims, auto read) {
    auto *owner = read();
    if (!owner)
        return std::unexpected(Status::peer_closed);
    if (claims && !claims->scope.contains(Owners{*owner})) {
        if (!claims->scope.extend(Owners{*owner}))
            return std::unexpected(Status::busy);
        if (read() != owner)
            return std::unexpected(Status::unsupported);
    }
    if (owner->life != Life::running)
        return std::unexpected(Status::peer_closed);
    return owner;
}

Result<Destination> destination(Process &client, Handle port, RouteClaims *claims = nullptr) {
    const auto *cap = client.handles.port(port);
    if (!cap || !has(cap->rights, Rights::send))
        return std::unexpected(Status::denied);
    auto server = peer(claims, [&] { return cap->port->destination(); });
    if (!server)
        return std::unexpected(server.error());
    if ((*server)->endpoint.listener != cap->port)
        return std::unexpected(Status::peer_closed);
    return Destination{*server, cap->badge};
}

// Kernel entry is non-preemptible. Each CPU owns one scratch area for the
// duration of enter(), avoiding per-thread storage and stack clearing.
struct alignas(64) Batch {
    // Read only under exclusive scheduler ownership. An acceptance and
    // its completion may occur on different CPUs.
    u64 submitted, replied, accepted, completed;
    u64 routed, ordered, queued, granted;
    Submission items[depth];
    // A CPU-private prediction for the next admission. Never cache a
    // capability, permission or reference to the previous generation.
    u32 client{};
    Handle port{};
    Owners peer{};

    // Only requests to one port and replies to distinct slots of
    // one thread can be validated together. Fall back for every other case.
    BatchKind classify(u32 count) const {
        if (items[0].action == SubmissionKind::request) {
            u32 memory = 0;
            for (unsigned i = 0; i < count; ++i) {
                const auto &item = items[i];
                if (item.port != items[0].port || !valid_request(item))
                    return BatchKind::ordered;
                memory |= item.memory.value;
            }
            return memory ? BatchKind::grants : BatchKind::requests;
        }
        u32 seen = 0;
        static_assert(depth <= 32);
        for (unsigned i = 0; i < count; ++i) {
            const auto &item = items[i];
            const auto slot = item.token & 255;
            if (!valid_reply(item) || item.message.length > max_text ||
                ((item.token ^ items[0].token) & 0xff00) || slot >= depth || (seen & (1u << slot)))
                return BatchKind::ordered;
            seen |= 1u << slot;
        }
        return BatchKind::replies;
    }
};

constinit Batch batches[arch::max_cpus]{};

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
            event.message = message;
            return true;
        });
    }
};

// The published directory can also be sampled before admission. A
// sample names an exclusion domain. Resolve identity again before use.
Owners origin_owner(u64 token) {
    const auto slot = (token >> 8) & 255;
    if (slot >= max_threads)
        return {};
    if (auto *owner = thread_owners[slot].get())
        return Owners{*owner};
    return {};
}

// The ticket stabilizes membership and port bindings. Only the port
// filter can rule out a slot that a memory operation is editing.
Owners ordered_owners(Process &caller, const Submission *items, unsigned count) {
    Owners owners{caller};
    for (unsigned i = 0; i < count; ++i) {
        const auto &item = items[i];
        if (item.action == SubmissionKind::reply) {
            owners |= origin_owner(item.token);
        } else if (item.action == SubmissionKind::request) {
            const auto *cap = caller.handles.port(item.port);
            if (cap && has(cap->rights, Rights::send)) {
                if (auto *server = cap->port->destination())
                    owners |= Owners{*server};
            }
        }
    }
    return owners;
}

Request *request(u64 token) {
    const u32 thread_index = (token >> 8) & 255;
    const u32 slot = token & 255;
    if (thread_index >= max_threads || slot >= depth || !token ||
        !thread_owners[thread_index].get())
        return nullptr;
    auto &r = threads[thread_index].queue.pending[slot];
    return r.token == token ? &r : nullptr;
}

void unlink(Request &r) {
    r.target->endpoint.mailbox.active.erase(r);
    auto &q = r.origin->queue;
    q.available.give(&r - q.pending);
    --q.reserved;
    r.token = 0;
}

void withdraw(Request &r, RetiredRegions &retired) {
    auto &server = *r.target;
    if (auto *message = r.delivery) {
        const auto handle = message->event.memory;
        server.endpoint.mailbox.remove(*message);
        // An undelivered grant still belongs to the mailbox. Delivery
        // transfers ownership to the receiver, even if the client exits.
        if (handle)
            server.withdraw_grant(handle, retired);
    }
}

void complete(Request &r, Status status, const Message &message) {
    auto &origin = *r.origin;
    const auto position = r.position, cookie = r.cookie;
    unlink(r);
    ++local().completed;
    Publication(origin.queue).response(position, cookie, status, message);
    if (origin.phase == Phase::event)
        origin.unblock(0);
}

// Exit events remain in the zombie's process slot until dequeued. They
// cannot be lost to a full service inbox or a slow supervisor.
bool take(Process &process, Event &event) {
    if (process.endpoint.notifications) {
        event = {};
        event.kind = Kind::notification;
        event.message.args[0] = process.endpoint.notifications;
        process.endpoint.notifications = 0;
        return true;
    }
    if (take_interrupt(process, event))
        return true;
    if (process.supervisor && take_lifecycle(event))
        return true;
    auto &box = process.endpoint.mailbox;
    auto *message = box.queued.first;
    if (!message) {
        process.endpoint.drained();
        return false;
    }
    event = message->event;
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
    const auto origin = &thread - threads;
    auto &sequence = outboxes[origin].sequence;
    const auto slot = queue.available.take();
    if (slot == depth)
        panic("missing request slot");
    const auto token = (++sequence << 16) | (u64(origin) << 8) | slot;
    auto &pending = queue.pending[slot];

    pending = {&thread, server, token, sqe.cookie, position, nullptr, {}};
    box.active.push(pending);
    ++queue.reserved;
    const auto write = [&](Event &event) {
        event.cookie = 0;
        event.correlation = token;
        event.source = thread.process->id;
        event.badge = badge;
        event.memory = attachment;
        event.status = Status::ok;
        event.kind = Kind::request;
        event.origin = 0;
        event.message = sqe.message;
        return true;
    };
    if (receiver) {
        receiver->publish(write);
        if (attachment)
            server->handles.publish_grant(attachment);
    } else {
        const bool empty = !box.queued.first;
        write(box.enqueue(pending));
        if (empty)
            server->endpoint.signal();
    }
}

Status submit(Thread &thread, const Submission &sqe, u64 position, EventWait wait) {
    if (!valid_request(sqe))
        return Status::invalid;
    auto &sender = *thread.process;
    auto route = destination(sender, sqe.port);
    if (!route)
        return route.error();
    auto *server = route->server;
    auto *receiver = server->endpoint.receivers.first;
    auto &box = server->endpoint.mailbox;
    if (wait.exclusive() && server == &sender && !receiver)
        return Status::conflict;
    if (!receiver && box.waiting == inbox_size)
        return Status::busy;
    auto &queue = thread.queue;
    const auto origin = &thread - threads;
    auto &sequence = outboxes[origin].sequence;
    if (sequence == last_sequence)
        return Status::limit;
    const auto slot = queue.available.first();
    if (slot == depth)
        return Status::busy;

    Handle attachment{};
    if (sqe.memory) {
        auto *memory = sender.export_region(sqe.memory, sqe.rights);
        if (!memory)
            return Status::denied;
        attachment = server->reserve_grant(*memory, sqe.rights);
        if (!attachment)
            return Status::limit;
    }

    ++local().accepted;
    if (receiver) {
        Publication output(receiver->queue);
        deliver(thread, *route, sqe, position, attachment, &output);
        output.commit();
        receiver->unblock(0);
    } else {
        ++local().queued;
        deliver(thread, *route, sqe, position, attachment, nullptr);
    }
    return Status::ok;
}

// One destination and at most one waiting receiver. Any failed precondition
// sends the entire batch through the ordered, per-entry admission path.
bool can_send(Thread &thread, Process &server, u32 count) {
    static_assert(depth <= inbox_size);
    auto &q = thread.queue;
    auto *receiver = server.endpoint.receivers.first;
    return server.endpoint.mailbox.waiting + count <= inbox_size &&
           (!receiver || (!receiver->links.next && !server.endpoint.mailbox.waiting)) &&
           q.cq->tail - q.consumed + q.reserved + count <= depth &&
           outboxes[&thread - threads].sequence <= last_sequence - count;
}

Thread *send_all(Thread &thread, const Destination &route, const Submission *items, u32 count,
                 auto attachment) {
    const auto first = thread.queue.cq->submitted + 1;
    auto *receiver = route.server->endpoint.receivers.first;
    auto &cpu = local();
    cpu.submitted += count;
    cpu.accepted += count;
    u32 i = 0;
    if (receiver) {
        Publication output(receiver->queue);
        for (; i < count && output.room(); ++i)
            deliver(thread, route, items[i], first + i, attachment(i), &output);
    }
    cpu.queued += count - i;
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
    local().granted += *granted;
    return send_all(caller, route, items, count, [&](u32 i) { return batch[i]; });
}

bool can_reply(Process &server, const Queue &queue, const Submission *items, u32 count) {
    for (u32 i = 0; i < count; ++i) {
        const auto &r = queue.pending[items[i].token & 255];
        if (r.token != items[i].token || !r.token || r.target != &server || r.delivery)
            return false;
    }
    return true;
}

void reply_all(Queue &queue, const Submission *items, u32 count) {
    auto &cpu = local();
    cpu.replied += count;
    cpu.completed += count;
    Publication output(queue);
    for (u32 i = 0; i < count; ++i) {
        const auto &item = items[i];
        auto &r = queue.pending[item.token & 255];
        const auto position = r.position, cookie = r.cookie;
        unlink(r);
        output.response(position, cookie, item.status, item.message);
    }
}

// Both directions claim the server first. A sender and a replier should
// not each keep the lock that the other needs. The control path already
// owns the domain. Nothing in the prefix has been published on failure.
Result<Thread *> route_batch(Thread &caller, const Submission *items, u32 count, BatchKind kind,
                             RouteClaims *claims, EventWait wait) {
    auto &p = *caller.process;
    const auto acquire = [&](Process &server, Process &client) -> Result<> {
        if (!claims)
            return {};
        if (!claims->server.try_acquire(server.endpoint.lock) ||
            !claims->client.try_acquire(client.endpoint.lock))
            return std::unexpected(Status::busy);
        if (!caller.queue.refresh())
            return std::unexpected(Status::invalid);
        // Even a reply needs one credit in case it must be rejected.
        if ((wait.exclusive() && !caller.queue.idle()) || !caller.queue.room())
            return std::unexpected(Status::unsupported);
        return {};
    };
    if (kind != BatchKind::replies) {
        const auto port = destination(p, items[0].port, claims);
        if (!port && port.error() == Status::busy)
            return std::unexpected(Status::busy);
        if (!port || port->server == &p)
            return std::unexpected(Status::unsupported);
        auto &server = *port->server;
        if (auto rc = acquire(server, p); !rc)
            return std::unexpected(rc.error());
        if (!can_send(caller, server, count))
            return std::unexpected(Status::unsupported);
        if (claims) {
            auto &hint = local();
            hint.client = caller.id;
            hint.port = items[0].port;
            hint.peer = Owners{server};
        }
        if (kind == BatchKind::grants)
            return send_grants(caller, *port, items, count);
        return send_all(caller, *port, items, count, [](u32) { return Handle{}; });
    }
    // A slot may still be under construction outside the control lock.
    // Look at its tokens only after checking published membership.
    const auto slot = (items[0].token >> 8) & 255;
    if (slot >= max_threads)
        return std::unexpected(Status::unsupported);
    auto client = peer(claims, [&] { return thread_owners[slot].get(); });
    if (!client && client.error() == Status::busy)
        return std::unexpected(Status::busy);
    if (!client || *client == &p)
        return std::unexpected(Status::unsupported);
    if (auto rc = acquire(p, **client); !rc)
        return std::unexpected(rc.error());
    auto &origin = threads[slot];
    if (!can_reply(p, origin.queue, items, count))
        return std::unexpected(Status::unsupported);
    reply_all(origin.queue, items, count);
    return origin.phase == Phase::event ? &origin : nullptr;
}
} // namespace

Statistics collect_stats() {
    auto result = stats;
    result.handles = count_handles();
    for (const auto &cpu : batches) {
        result.submissions += cpu.submitted;
        result.replies += cpu.replied;
        result.in_flight += cpu.accepted - cpu.completed;
        result.ipc_routed += cpu.routed;
        result.ipc_ordered += cpu.ordered;
        result.ipc_queued += cpu.queued;
        result.ipc_grants += cpu.granted;
    }
    return result;
}

Event &Mailbox::enqueue(Request &r) {
    if (waiting == inbox_size || r.delivery)
        panic("inbox admission mismatch");
    ++waiting;
    const auto slot = &r - r.origin->queue.pending;
    auto &message = outboxes[r.origin - threads].messages[slot];
    message.request = &r;
    r.delivery = &message;
    queued.push(message);
    return message.event;
}

void Mailbox::remove(Delivery &message) {
    queued.erase(message);
    message.request->delivery = nullptr;
    --waiting;
}

bool Queue::refresh() {
    const u32 next = __atomic_load_n(&sq->consumed, __ATOMIC_ACQUIRE);
    if (next - consumed > cq->tail - consumed)
        return false;
    consumed = next;
    return true;
}

bool Queue::room() const {
    return cq->tail - consumed + reserved < depth;
}

void pump(Process &process, TaskGuard &state) {
    state.cover(Owners{process});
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
    caller.block(Phase::event, timeout);
}

bool PendingBatch::accepts(EventWait wait) const {
    if (!wait.exclusive())
        return count_ <= depth;
    return wait.timeout == forever && count_ == 1 && items_[0].action == SubmissionKind::request;
}

PendingBatch::PendingBatch(Thread &thread) : caller_(thread), owners_(*thread.process) {
    auto &q = thread.queue;
    head_ = q.cq->submitted;
    const auto tail = __atomic_load_n(&q.sq->tail, __ATOMIC_ACQUIRE);
    static_assert(depth < 255);
    count_ = tail < head_ || tail - head_ > depth ? depth + 1 : u8(tail - head_);
    auto &batch = local();
    items_ = batch.items;
    if (!count_ || count_ > depth)
        return;
    // Freeze the entire prefix before taking shared scheduler state.
    const auto start = head_ % depth;
    const auto first = min(count_, depth - start);
    memcpy(batch.items, q.sq->entries + start, first * sizeof(Submission));
    if (first < count_)
        memcpy(batch.items + first, q.sq->entries, (count_ - first) * sizeof(Submission));
    kind_ = batch.classify(count_);
    if (kind_ == BatchKind::replies)
        owners_ |= origin_owner(items_[0].token);
    else if (transferable() && batch.client == thread.id && batch.port == items_[0].port)
        owners_ |= batch.peer;
}

Result<Exchange> PendingBatch::try_route(RouteClaims &claims, EventWait wait) {
    auto &p = *caller_.process;
    // The coordinator owns device and lifecycle delivery. Other mailboxes
    // can accept and drain queued requests under their process claims.
    if (!accepts(wait) || !transferable() || p.life != Life::running || p.supervisor ||
        p.devices.handles || p.devices.interrupts || p.endpoint.notifications)
        return std::unexpected(Status::unsupported);
    auto &q = caller_.queue;
    Thread *wake = nullptr;
    if (count_) {
        auto peer = route_batch(caller_, items_, count_, kind_, &claims, wait);
        if (!peer)
            return std::unexpected(peer.error());
        ++local().routed;
        wake = *peer;
        __atomic_store_n(&q.cq->submitted, head_ + count_, __ATOMIC_RELEASE);
    } else {
        if (!claims.server.try_acquire(p.endpoint.lock))
            return std::unexpected(Status::busy);
        if (!q.refresh())
            return std::unexpected(Status::invalid);
    }
    if (!wait.exclusive() && p.endpoint.pending())
        fill(caller_);
    return Exchange{wake, wait.decide(q.cq->tail != q.consumed)};
}

Status PendingBatch::enter(EventWait wait, TaskGuard &state) {
    auto &thread = caller_;
    auto &q = thread.queue;
    const auto *items = items_;
    const auto head = head_;
    const auto count = count_;
    if (!accepts(wait))
        return Status::invalid;
    state.acquire(scheduler_lock, Owners{});
    // A classified prefix names one port or one origin. Plan mixed
    // submissions together so a batch needs a single reader drain.
    const auto lookups = kind_ == BatchKind::ordered ? count : 1u;
    state.cover(ordered_owners(*thread.process, items, lookups));
    if (thread.process->life != Life::running)
        return Status::cancelled;
    if (count)
        ++local().ordered;
    if (!q.refresh())
        return Status::invalid;
    if (wait.exclusive() && !q.idle())
        return Status::busy;

    // A request reserves a credit for its reply. A queued reply needs a
    // credit only on rejection. Advance the shared cursor once per batch.
    u32 consumed = 0;
    if ((kind_ == BatchKind::requests || kind_ == BatchKind::replies) && q.room()) {
        if (auto peer = route_batch(thread, items, count, kind_, nullptr, wait)) {
            if (*peer)
                (*peer)->unblock(0);
            consumed = count;
        }
    }
    while (consumed < count && q.room()) {
        const auto &sqe = items[consumed++];
        if (sqe.action == SubmissionKind::reply) {
            const auto status = valid_reply(sqe) ? respond(*thread.process, sqe.token, sqe.status,
                                                           sqe.message, state)
                                                 : Status::invalid;
            if (status != Status::ok)
                Publication(q).publish([&](Event &event) {
                    event = {};
                    event.kind = Kind::rejected_reply;
                    event.correlation = sqe.token;
                    event.status = status;
                    return true;
                });
            continue;
        }
        ++local().submitted;
        const auto position = head + consumed;
        const auto status = sqe.action == SubmissionKind::withdrawn
                                ? Status::cancelled
                                : submit(thread, sqe, position, wait);
        if (status != Status::ok)
            Publication(q).response(position, sqe.cookie, status, {});
    }
    if (consumed)
        __atomic_store_n(&q.cq->submitted, head + consumed, __ATOMIC_RELEASE);
    if (!wait.exclusive())
        fill(thread);
    const auto action = wait.decide(q.cq->tail != q.consumed, consumed != count);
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
    TaskGuard state(scheduler_lock, Owners{*caller.process});
    if (caller.process->life != Life::running)
        return Status::cancelled;
    auto &queue = caller.queue;
    Request *match = nullptr;
    queue.available.allocated([&](unsigned slot) {
        auto &pending = queue.pending[slot];
        if (pending.position == ticket.sequence)
            match = &pending;
    });
    if (!match)
        return Status::missing;
    // The origin pins the target, but a receive-only drain can still
    // clear delivery until the target closes.
    state.cover(Owners{*match->target});
    withdraw(*match, retired);
    complete(*match, Status::cancelled, {});
    return Status::ok;
}

Status respond(Process &server, u64 token, Status status, const Message &message,
               TaskGuard &state) {
    state.cover(Owners{server} | origin_owner(token));
    auto *r = request(token);
    if (!r || r->target != &server || r->delivery)
        return Status::denied;
    if (message.length > max_text)
        return Status::invalid;
    complete(*r, status, message);
    ++local().replied;
    return Status::ok;
}

void abandon(Thread &thread, RetiredRegions &retired, TaskGuard &state) {
    auto &server = *thread.process;
    state.cover(Owners{server});
    auto &q = thread.queue;
    Owners peers;
    q.available.allocated([&](unsigned slot) { peers |= Owners{*q.pending[slot].target}; });
    const bool unread = server.life == Life::running && q.cq && q.sq;
    if (unread) {
        (void)q.refresh();
        for (auto cursor = q.consumed; cursor != q.cq->tail; ++cursor) {
            const auto &event = q.cq->entries[cursor % depth];
            if (event.kind == Kind::request)
                peers |= origin_owner(event.token());
        }
    }
    state.cover(peers);
    q.available.allocated([&](unsigned slot) {
        auto &request = q.pending[slot];
        withdraw(request, retired);
        unlink(request);
        ++local().completed;
    });

    if (!unread)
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
        auto *r = request(event.token());
        if (r && r->target == &server && !r->delivery)
            complete(*r, Status::cancelled, {});
    }
}

void disconnect(Process &process, RetiredRegions &retired, TaskGuard &state) {
    state.cover(Owners{process});
    process.endpoint.unbind(process);
    // All active links belong to the target. A linked request keeps
    // its origin alive. The origin's CQ still needs separate exclusion.
    auto &active = process.endpoint.mailbox.active;
    Owners origins;
    for (auto *call = active.first; call; call = call->links.next)
        origins |= Owners{*call->origin->process};
    state.cover(origins);
    while (auto *call = active.first) {
        withdraw(*call, retired);
        complete(*call, Status::peer_closed, {});
    }
}
} // namespace kernel

#include "core.hpp"

namespace kernel {
namespace {
// A thread slot keeps its sequence across owners. Token decoding needs no
// lookup table, and independent senders do not share a sequence counter.
u64 issued[max_threads];
static_assert(max_threads <= 256 && depth <= 256);

Request *request(u64 token) {
    const u32 thread_index = (token >> 8) & 255;
    const u32 slot = token & 255;
    if (thread_index >= max_threads || slot >= depth || !token)
        return nullptr;
    auto &r = threads[thread_index].queue.pending[slot];
    return r.token == token ? &r : nullptr;
}

void retire(Request &r) {
    auto &server = *r.target;
    if (auto *message = r.delivery) {
        const auto handle = message->event.memory;
        server.mailbox.remove(*message);
        // An undelivered grant still belongs to the mailbox. Delivery
        // transfers ownership to the receiver, even if the client exits.
        if (handle)
            server.close(handle);
    }
    server.mailbox.active.erase(r);
    auto &q = r.origin->queue;
    q.available.give(&r - q.pending);
    --q.reserved;
    --stats.in_flight;
    r.token = 0;
}

void complete(Request &r, Status status, const Message &message) {
    auto &origin = *r.origin;
    const auto cookie = r.cookie;
    retire(r);
    origin.queue.response(cookie, status, message);
    if (origin.phase == Phase::event)
        origin.unblock(0);
}

// Exit events remain in the zombie's process slot until dequeued. They
// cannot be lost to a full service inbox or a slow supervisor.
bool take(Process &process, Event &event) {
    if (process.notifications) {
        event = {};
        event.kind = Kind::notification;
        event.message.args[0] = process.notifications;
        process.notifications = 0;
        return true;
    }
    if (take_interrupt(process, event))
        return true;
    if (process.supervisor && take_lifecycle(event))
        return true;
    auto &box = process.mailbox;
    auto *message = box.queued.first;
    if (!message) {
        __atomic_store_n(&process.incoming, false, __ATOMIC_RELEASE);
        return false;
    }
    event = message->event;
    box.remove(*message);
    return true;
}

void fill(Thread &thread) {
    auto &q = thread.queue;
    while (q.room() && q.publish([&](Event &out) { return take(*thread.process, out); })) {
    }
}

Status submit(Thread &thread, const Submission &sqe) {
    if (sqe.action != SubmissionKind::request || sqe.token || sqe.status != Status::ok ||
        sqe.message.length > max_text || sqe.reserved)
        return Status::invalid;
    auto &sender = *thread.process;
    auto *cap = sender.lookup(sqe.port, Object::port);
    if (!cap || !has(cap->rights, Rights::send))
        return Status::denied;
    auto *server = cap->port->server;
    if (!server || !cap->port->published || server->life != Life::running)
        return Status::peer_closed;

    auto *receiver = server->receivers.first;
    auto &box = server->mailbox;
    if (!receiver && box.vacant.first() == inbox_size)
        return Status::busy;
    auto &queue = thread.queue;
    const auto origin = &thread - threads;
    auto &sequence = issued[origin];
    if (sequence == (~u64{} >> 16))
        return Status::limit;
    const auto slot = queue.available.first();
    if (slot == depth)
        return Status::busy;

    Handle attachment{};
    if (sqe.memory) {
        auto *memory = sender.lookup(sqe.memory, Object::region);
        if (!memory || !has(memory->rights, Rights::transfer) || !has(memory->rights, sqe.rights) ||
            !has(sqe.rights, Rights::read))
            return Status::denied;
        attachment = server->grant(*memory->region, sqe.rights);
        if (!attachment)
            return Status::limit;
    }

    // From here on admission cannot fail. Reserve the reply credit before
    // publishing a request to an already waiting receiver.
    const auto token = (++sequence << 16) | (u64(origin) << 8) | slot;
    auto &pending = queue.pending[slot];
    queue.available.erase(slot);
    pending = {&thread, server, token, sqe.cookie, nullptr, {}};
    box.active.push(pending);
    ++queue.reserved;
    ++stats.in_flight;
    const auto write = [&](Event &event) {
        event = {.cookie = 0,
                 .token = token,
                 .source = sender.id,
                 .badge = cap->badge,
                 .memory = attachment,
                 .status = Status::ok,
                 .kind = Kind::request,
                 .reserved = 0,
                 .message = sqe.message};
        return true;
    };
    if (receiver) {
        receiver->queue.publish(write);
        receiver->unblock(0);
    } else {
        write(box.enqueue(pending));
        __atomic_store_n(&server->incoming, true, __ATOMIC_RELEASE);
    }
    return Status::ok;
}
} // namespace

Event &Mailbox::enqueue(Request &r) {
    const auto slot = vacant.take();
    if (slot == inbox_size)
        panic("inbox admission mismatch");
    auto &message = messages[slot];
    message.request = &r;
    r.delivery = &message;
    queued.push(message);
    return message.event;
}

void Mailbox::remove(Delivery &message) {
    queued.erase(message);
    message.request->delivery = nullptr;
    vacant.give(&message - messages);
}

void Queue::response(u64 cookie, Status status, const Message &message) {
    publish([&](Event &event) {
        event = {.cookie = cookie,
                 .token = 0,
                 .source = 0,
                 .badge = 0,
                 .memory = {},
                 .status = status,
                 .kind = Kind::response,
                 .reserved = 0,
                 .message = message};
        return true;
    });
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

void pump(Process &process) {
    if (process.life != Life::running)
        return;
    __atomic_store_n(&process.incoming, true, __ATOMIC_RELEASE);
    while (auto *thread = process.receivers.first) {
        auto &q = thread->queue;
        fill(*thread);
        if (q.cq->tail == q.consumed)
            break;
        thread->unblock(0);
    }
}

i64 enter(Thread &thread, bool wait, u64 timeout) {
    auto &q = thread.queue;
    const u32 end = __atomic_load_n(&q.sq->tail, __ATOMIC_ACQUIRE);
    if (!q.refresh() || end - q.cq->submitted > depth)
        return result(Status::invalid);
    // Reserve one completion credit per admitted request. A dead server
    // can therefore always publish failure, even if the client has stopped.
    while (q.cq->submitted != end && q.room()) {
        const u32 head = q.cq->submitted;
        Submission sqe;
        memcpy(&sqe, &q.sq->entries[head % depth], sizeof(sqe));
        __atomic_store_n(&q.cq->submitted, head + 1, __ATOMIC_RELEASE);
        if (sqe.action == SubmissionKind::reply) {
            const bool valid = !sqe.reserved && !sqe.cookie && !sqe.port && !sqe.memory &&
                               sqe.rights == Rights::none;
            const auto status =
                valid ? Status(respond(*thread.process, sqe.token, sqe.status, sqe.message))
                      : Status::invalid;
            if (status != Status::ok)
                q.publish([&](Event &event) {
                    event = {};
                    event.kind = Kind::rejected_reply;
                    event.token = sqe.token;
                    event.status = status;
                    return true;
                });
            continue;
        }
        ++stats.submissions;
        auto status = submit(thread, sqe);
        if (status != Status::ok)
            q.response(sqe.cookie, status, {});
    }
    fill(thread);
    if (q.cq->tail != q.consumed)
        return 0;
    if (q.cq->submitted != end)
        return result(Status::busy);
    if (!wait)
        return 0;
    if (!timeout)
        return result(Status::timeout);
    thread.block(Phase::event, timeout);
    return 0;
}

i64 respond(Process &server, u64 token, Status status, const Message &message) {
    auto *r = request(token);
    if (!r || r->delivery || r->target != &server)
        return result(Status::denied);
    if (message.length > max_text)
        return result(Status::invalid);
    complete(*r, status, message);
    ++stats.replies;
    return 0;
}

void abandon(Thread &thread) {
    auto &q = thread.queue;
    q.available.allocated([&](unsigned slot) { retire(q.pending[slot]); });
}

void disconnect(Process &process) {
    if (process.listener) {
        process.listener->published = false;
        process.listener->server = nullptr;
    }
    process.listener = nullptr;
    while (auto *call = process.mailbox.active.first)
        complete(*call, Status::peer_closed, {});
}
} // namespace kernel

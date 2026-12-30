#include "core.hpp"

namespace kernel {
namespace {
u64 next_token;

Request *request(u64 token) {
    const u32 thread_index = (token >> 8) & 255;
    const u32 slot = token & 255;
    if (thread_index >= max_threads || slot >= depth || !token)
        return nullptr;
    auto &r = threads[thread_index].queue.pending[slot];
    return r.token == token ? &r : nullptr;
}

void complete(Request &r, Status status, const Message &message) {
    auto &origin = *r.origin;
    auto &queue = origin.queue;
    Event event{};
    event.kind = Kind::response;
    event.cookie = r.cookie;
    event.status = status;
    event.message = message;
    --queue.reserved;
    --stats.in_flight;
    r = {};
    queue.publish(event);
    if (origin.phase == Phase::event)
        origin.unblock(0);
}

// Exit events remain in the zombie's process slot until dequeued. They
// cannot be lost to a full service inbox or a slow supervisor.
bool take(Process &process, Event &event) {
    if (process.notifications) {
        event.kind = Kind::notification;
        event.message.args[0] = process.notifications;
        process.notifications = 0;
        return true;
    }
    if (take_interrupt(process, event))
        return true;
    if (process.supervisor) {
        for (auto &p : processes) {
            if (p.birth_pending) {
                p.birth_pending = false;
                event.kind = Kind::forked;
                event.source = p.id;
                event.message.args[0] = p.image;
                return true;
            }
            if (p.life != Life::zombie || !p.exit_pending)
                continue;
            event = p.death;
            p.exit_pending = false;
            if (!p.parent_id)
                p.life = Life::unused;
            return true;
        }
    }
    if (process.head == process.tail)
        return false;
    event = process.inbox[process.head++ % inbox_size];
    auto *r = request(event.token);
    if (!r || r->target != &process)
        panic("stale IPC inbox");
    r->delivered = true;
    return true;
}

void fill(Thread &thread) {
    auto &q = thread.queue;
    while (q.room()) {
        Event event{};
        if (!take(*thread.process, event))
            break;
        q.publish(event);
    }
}

Status submit(Thread &thread, const Submission &sqe) {
    if (sqe.message.length > max_text || sqe.reserved)
        return Status::invalid;
    auto &sender = *thread.process;
    auto *cap = sender.lookup(sqe.port, Object::port);
    if (!cap || !has(cap->rights, Rights::send))
        return Status::denied;
    auto *server = cap->port->server;
    if (!server || !cap->port->published || server->life != Life::running)
        return Status::peer_closed;
    if (server->tail - server->head == inbox_size)
        return Status::busy;
    auto &queue = thread.queue;
    unsigned slot = 0;
    while (slot < depth && queue.pending[slot].token)
        ++slot;
    if (slot == depth)
        return Status::busy;
    Event event{};
    if (sqe.memory) {
        auto *memory = sender.lookup(sqe.memory, Object::region);
        if (!memory || !has(memory->rights, Rights::transfer) || !has(memory->rights, sqe.rights) ||
            !has(sqe.rights, Rights::read))
            return Status::denied;
        event.memory = server->grant(*memory->region, sqe.rights);
        if (!event.memory)
            return Status::limit;
    }
    event.kind = Kind::request;
    event.source = sender.id;
    event.badge = cap->badge;
    event.message = sqe.message;
    event.token = (++next_token << 16) | (u64(&thread - threads) << 8) | slot;
    queue.pending[slot] = {&thread, server, event.token, sqe.cookie, false};
    ++queue.reserved;
    ++stats.in_flight;
    server->inbox[server->tail++ % inbox_size] = event;
    pump(*server);
    return Status::ok;
}
} // namespace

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

void Queue::publish(const Event &event) {
    if (!room())
        panic("IPC credit accounting");
    const u32 index = cq->tail;
    cq->entries[index % depth] = event;
    __atomic_store_n(&cq->tail, index + 1, __ATOMIC_RELEASE);
}

void pump(Process &process) {
    if (process.life != Life::running)
        return;
    for (auto &thread : threads) {
        if (thread.process != &process || thread.phase != Phase::event)
            continue;
        auto &q = thread.queue;
        fill(thread);
        if (q.cq->tail != q.consumed)
            thread.unblock(0);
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
        ++stats.submissions;
        auto status = submit(thread, sqe);
        if (status != Status::ok) {
            Event failure{};
            failure.kind = Kind::response;
            failure.cookie = sqe.cookie;
            failure.status = status;
            q.publish(failure);
        }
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
    if (!r || !r->delivered || r->target != &server)
        return result(Status::denied);
    if (message.length > max_text)
        return result(Status::invalid);
    complete(*r, status, message);
    ++stats.replies;
    return 0;
}

void abandon(Thread &thread) {
    for (auto &r : thread.queue.pending) {
        if (!r.token)
            continue;
        if (!r.delivered) {
            auto &server = *r.target;
            u32 write = server.head;
            for (u32 i = server.head; i != server.tail; ++i) {
                auto &e = server.inbox[i % inbox_size];
                if (e.token != r.token)
                    server.inbox[write++ % inbox_size] = e;
                else if (e.memory)
                    server.close(e.memory);
            }
            server.tail = write;
        }
        r = {};
        --stats.in_flight;
    }
    thread.queue.reserved = 0;
}

void disconnect(Process &process) {
    if (process.listener) {
        process.listener->published = false;
        process.listener->server = nullptr;
    }
    process.listener = nullptr;
    for (auto &thread : threads) {
        if (thread.phase == Phase::unused)
            continue;
        for (auto &r : thread.queue.pending)
            if (r.target == &process)
                complete(r, Status::peer_closed, {});
    }
    process.head = process.tail = 0;
}
} // namespace kernel

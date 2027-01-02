#include "leases.hpp"
#include "ipc/route.hpp"
#include "task/process.hpp"

namespace kernel {
struct ServiceLease {
    index::KeyTree<ServiceLease>::Hook key_hook;
    Port *port{};
    u64 references{1};
    u64 watcher{};
    ServiceLease *next{};
};

namespace {
using Leases = vm::SharedMetadataPool<ServiceLease>;

void notify(const ServiceLease &lease) {
    auto *gate = lease.port->binding();
    if (!gate)
        return;
    TaskGuard guard(Owner{*gate});
    auto *server = gate->object;
    if (!server || server->id != lease.watcher || server->life != Life::running ||
        server->endpoint.listener != lease.port || lease.port->binding() != gate)
        return;
    if (!server->endpoint.lease_expired) {
        server->endpoint.lease_expired = true;
        pump(*server, guard);
    }
}
} // namespace

void LeaseBook::initialize(unsigned cpus) {
    Leases::initialize(cpus);
}

void LeaseBook::retain(ServiceLease &lease) {
    Guard guard(lease.port->leases.lock_);
    ++lease.references;
}

ServiceLease *LeaseBook::attach(Port &port, u64 key) {
    {
        Guard guard(lock_);
        if (auto *entry = entries_.find(key)) {
            ++entry->references;
            // This entry already owns a port reference. The listener
            // and entry pin it while we return the provisional reference.
            port.drop();
            return entry;
        }
    }
    auto fresh = Leases::take();
    if (!fresh)
        return nullptr;
    fresh->port = &port;
    // Only the listening process under its exclusive gate can add a
    // new key. Drops and fork may erase or retain an existing entry.
    Guard guard(lock_);
    if (entries_.insert(key, *fresh) != fresh.get())
        panic("concurrent lease binding");
    return fresh.release();
}

Result<u64> LeaseBook::resolve(Port &listener, Process &client, Handle handle, u64 bind_key) {
    auto *cap = client.lookup(handle);
    if (!cap)
        return std::unexpected(Status::denied);
    if (!bind_key) {
        if (cap->kind != Object::lease || cap->lease->port != &listener)
            return std::unexpected(Status::denied);
        return cap->lease->key_hook.key;
    }
    if (cap->kind != Object::lease_slot || cap->port != &listener)
        return std::unexpected(Status::denied);
    auto *entry = listener.leases.attach(listener, bind_key);
    if (!entry)
        return std::unexpected(Status::no_memory);
    // Local describe_handle can run under the bank alone. Neither
    // allocating a group nor taking the port lock needs this bank.
    Guard bank(client.handles.lock(handle));
    cap->lease = entry;
    cap->kind = Object::lease;
    cap->rights = Rights::use;
    return bind_key;
}

bool LeaseBook::watch(u64 key, u64 listener) {
    Guard guard(lock_);
    auto *entry = entries_.find(key);
    if (entry)
        entry->watcher = listener;
    return entry != nullptr;
}

void LeaseReleases::drop(ServiceLease &lease) {
    auto &book = lease.port->leases;
    {
        Guard guard(book.lock_);
        if (--lease.references)
            return;
        book.entries_.erase(lease);
    }
    if (lease.watcher) {
        lease.next = pending_;
        pending_ = &lease;
    } else {
        lease.port->drop();
        Leases::put(&lease);
    }
}

void LeaseReleases::drain() {
    while (pending_) {
        auto *entry = pending_;
        pending_ = entry->next;
        notify(*entry);
        entry->port->drop();
        Leases::put(entry);
    }
}
} // namespace kernel

#include "protocol/sessions.hpp"
#include "services/files/permissions.hpp"
#include <atomic>
#include <cstdio>
#include <stdexcept>
#include <thread>

namespace {
using namespace services::identity;
namespace fs = services::fs;

void check(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}

void publication() {
    alignas(8) u8 storage[4 * page_size]{};
    Projection writer(storage, sizeof(storage)), reader(storage, sizeof(storage));
    const u32 groups[] = {2, 3, 37, 508};
    Credentials owner{Subject{1}, 111, 112, groups, 4, true, "owner"};
    check(!reader.lookup({}) && !reader.lookup(owner.subject) &&
              writer.publish(owner) == Status::ok && writer.publish(owner) == Status::conflict,
          "publication identity");
    const auto held = reader.lookup(owner.subject);
    check(held && held->uid == 111 && held->administrator && held->member(112) &&
              held->member(37) && !held->member(36) && held->groups != owner.groups,
          "private group storage");
    check(!fs::permits(*held, 111, 112, 0077, 4) && !fs::permits(*held, 42, 37, 0707, 4) &&
              fs::permits(*held, 42, 508, 0040, 4) && fs::permits(*held, 42, 1, 0006, 6),
          "exactly one discretionary permission class");
    check(!fs::removable(*held, 0, 01777, 555) && fs::removable(*held, 0, 01777, 111) &&
              !fs::permits(Credentials{.uid = 0, .gid = 0}, 111, 112, 0700, 1),
          "sticky and numeric zero");
    auto other = owner;
    other.subject = Subject{3};
    const u32 invalid[] = {3, 2};
    other.groups = invalid;
    other.count = 2;
    check(writer.publish(other) == Status::invalid && !reader.lookup(other.subject),
          "unsorted groups");
    other.groups = nullptr;
    other.count = 0;
    check(writer.publish(other) == Status::ok && !reader.lookup({2}), "gap in reserved serials");
    writer.revoke(owner.subject);
    check(!reader.lookup(owner.subject) && reader.lookup(other.subject) && held->member(508),
          "revocation changed a borrowed reference");
    writer.revoke_user(owner.uid);
    check(!reader.lookup(other.subject), "revoke all admissions for account");

    writer.failed(10);
    Projection replacement(storage, sizeof(storage));
    check(replacement.throttled(1'000'000'009) && !replacement.throttled(1'000'000'010),
          "backoff lost across service restart");
    replacement.succeeded();
    check(!replacement.throttled(11), "successful login did not clear backoff");
    other.uid = 133;
    auto status = Status::ok;
    do {
        other.subject.revision++;
        status = replacement.publish(other);
    } while (status == Status::ok);
    check(status == Status::limit && !reader.lookup(other.subject) && held->member(508) &&
              !reader.lookup(owner.subject) &&
              reader.lookup({other.subject.revision - 1})->uid == 133,
          "projection budget wrapped or recycled a subject");
}

void concurrent() {
    alignas(8) u8 storage[128 * page_size]{};
    Projection writer(storage, sizeof(storage)), reader(storage, sizeof(storage));
    constexpr u32 count = 4096;
    std::atomic<bool> complete{};
    std::thread consumer([&] {
        for (u32 i = 1; i <= count; ++i) {
            Result<Credentials> snapshot;
            do {
                snapshot = reader.lookup({i});
            } while (!snapshot && !complete.load(std::memory_order_acquire));
            if (!snapshot)
                snapshot = reader.lookup({i});
            check(snapshot && snapshot->uid == i && snapshot->member(i + 1) &&
                      snapshot->member(i + 2) && !snapshot->member(i + 3),
                  "partially published identity");
        }
    });
    for (u32 i = 1; i <= count; ++i) {
        const u32 extra = i + 2;
        check(writer.publish({Subject{i}, i, i + 1, &extra, 1, false, "member"}) == Status::ok,
              "append");
    }
    complete.store(true, std::memory_order_release);
    consumer.join();
}
} // namespace

int main() {
    publication();
    concurrent();
    std::puts("sessions PASS");
}

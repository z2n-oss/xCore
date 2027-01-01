#pragma once
#include "process/index.hpp"
#include "protocol/custody.hpp"

namespace custody {
// Each process owns the storage for both notifications. A death can
// arrive while the fork is in flight. No allocation is needed on exit.
class Ledger {
    struct Record;

    struct Pending {
        Record *record{};
        Pending *next{};
        u64 sequence{};
    };

    struct Record {
        u64 pid{}, label{};
        Kind origin{};
        Pending birth{}, death{};
        Status status{};
        u32 vector{};
        u64 args[4]{};
    };

    ProcessIndex<Record> processes_;
    Pending *head_{}, *tail_{};
    u64 issued_{}, sent_{}, retired_{};

    void append(Record &record, Pending &notice) {
        notice = {&record, nullptr, ++issued_};
        if (tail_)
            tail_->next = &notice;
        else
            head_ = &notice;
        tail_ = &notice;
    }

  public:
    [[nodiscard]] bool record(const abi::Event &event) {
        if (event.kind == Kind::exited) {
            auto *record = processes_.find(event.source);
            if (!record || record->death.record)
                return false;
            record->status = event.status;
            record->vector = event.message.op;
            memcpy(record->args, event.message.args, sizeof(record->args));
            append(*record, record->death);
            return true;
        }
        const auto inserted =
            processes_.insert({.label = event.message.args[0], .origin = event.kind},
                              [&]() -> Result<u64> { return event.source; });
        if (!inserted)
            return false;
        if (event.kind == Kind::forked) {
            auto &record = *processes_.find(*inserted);
            append(record, record.birth);
        }
        return true;
    }

    // A restart acknowledges the last committed prefix before enumerating
    // identities. Until then even an exited process remains discoverable.
    [[nodiscard]] bool acknowledge(u64 cursor) {
        if (cursor < retired_ || cursor > sent_)
            return false;
        while (retired_ < cursor) {
            auto *next = head_;
            if (!next || next->sequence != retired_ + 1)
                return false;
            head_ = next->next;
            if (!head_)
                tail_ = nullptr;
            retired_ = next->sequence;
            if (next == &next->record->death)
                (void)processes_.remove(next->record->pid);
        }
        return true;
    }

    abi::Message census(u64 cursor, u64 root) const {
        Census page;
        while (!page.full()) {
            const auto *next = processes_.next(cursor);
            if (!next) {
                cursor = 0;
                break;
            }
            // Unacknowledged forks are delivered exactly once by drain.
            if (next->origin != Kind::forked || next->birth.sequence <= retired_)
                page.items[page.count++] = {next->pid, next->label, next->origin};
        }
        return page.encode(cursor, root);
    }

    bool pending() const { return head_; }

    bool outstanding() const { return sent_ != retired_; }

    void offer(Delivery &page) {
        usize count = 0;
        sent_ = retired_;
        for (auto *p = head_; p && count < Delivery::capacity; p = p->next) {
            const auto &entry = *p->record;
            auto &out = page.items[count++];
            out = {};
            out.pid = entry.pid;
            out.label = entry.label;
            if (p == &entry.birth)
                out.kind = Kind::forked;
            else {
                out.kind = Kind::exited;
                out.status = entry.status;
                out.vector = entry.vector;
                memcpy(out.args, entry.args, sizeof(out.args));
            }
            sent_ = p->sequence;
        }
        page.publish(sent_);
    }
};
} // namespace custody

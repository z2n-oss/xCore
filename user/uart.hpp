#pragma once
#include <xc/abi.hpp>

namespace serial {
using namespace xc;

// A completed write means that the UART has accepted all of its bytes.
// Keep the message and reply token together until then. Input interrupts
// and control requests can run while a full transmitter blocks progress.
class Transmitter {
    struct Write {
        u64 token;
        u32 length;
        char text[2 * abi::max_text];
    };

    Write queue_[abi::depth];
    u32 head_{}, tail_{}, offset_{};
    u64 progress_{};

  public:
    static constexpr unsigned quantum = 64;
    static constexpr u64 stall_ms = 2000;

    bool pending() const { return head_ != tail_; }

    u64 delay(u64 now) const {
        if (!pending())
            return forever;
        const auto elapsed = now - progress_;
        return elapsed < stall_ms ? stall_ms - elapsed : 0;
    }

    [[nodiscard]] Status submit(u64 token, const abi::Message &message, u64 now) {
        if (!token || message.length > abi::max_text)
            return Status::invalid;
        if (tail_ - head_ == abi::depth)
            return Status::busy;
        if (!pending())
            progress_ = now;
        auto &item = queue_[tail_++ % abi::depth];
        item.token = token;
        item.length = 0;
        for (u32 i = 0; i < message.length; ++i) {
            const auto c = message.text[i];
            if (c == '\n')
                item.text[item.length++] = '\r';
            item.text[item.length++] = c;
        }
        return Status::ok;
    }

    template <class Complete> void cancel(Status status, Complete complete) {
        while (pending())
            complete(queue_[head_++ % abi::depth].token, status);
        offset_ = 0;
    }

    template <class Port, class Complete> void pump(Port &port, u64 now, Complete complete) {
        unsigned budget = quantum;
        while (pending()) {
            auto &item = queue_[head_ % abi::depth];
            if (offset_ == item.length) {
                ++head_;
                offset_ = 0;
                complete(item.token, Status::ok);
                continue;
            }
            if (!budget)
                break;
            const auto count = min(port.writable(), min(budget, item.length - offset_));
            if (!count) {
                if (!delay(now))
                    cancel(Status::timeout, complete);
                break;
            }
            for (usize i = 0; i < count; ++i)
                port.write(item.text[offset_++]);
            budget -= count;
            progress_ = now;
        }
    }
};

class Receiver {
    char data_[1024];
    u32 head_{}, tail_{};
    u64 pending_{};

  public:
    bool room() const { return tail_ - head_ < sizeof(data_); }

    // The new reader can be a restarted shell. Only a successful delivery
    // commits the read to the previous reader.
    u64 replace(u64 token) {
        const auto old = pending_;
        pending_ = token;
        return old;
    }

    template <class Port, class Deliver> void pump(Port &port, Deliver deliver) {
        while (room() && port.readable())
            data_[tail_++ % sizeof(data_)] = port.read();
        if (!pending_ || head_ == tail_)
            return;
        abi::Message message{};
        message.length = min(tail_ - head_, abi::max_text);
        for (usize i = 0; i < message.length; ++i)
            message.text[i] = data_[(head_ + i) % sizeof(data_)];
        if (deliver(replace(0), message) == Status::ok)
            head_ += message.length;
    }
};
} // namespace serial

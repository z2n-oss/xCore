#pragma once
#include <xc/abi.hpp>

namespace serial {
using namespace xc;

// A completed write means that the UART has accepted all of its bytes.
// Keep the message and reply token together until then. Input interrupts
// and control requests can run while a full transmitter blocks progress.
class Transmitter {
    struct Write {
        abi::ReplyToken token;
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

    [[nodiscard]] Status submit(abi::ReplyToken token, const abi::Message &message, u64 now) {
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
    static constexpr char etx = 3;
    char data_[1024];
    abi::ReplyToken pending_{};
    u32 head_{}, tail_{}, inspected_{};
    bool watching_{}, overflow_{}, discard_{};

    static constexpr bool line_end(char c) { return c == '\r' || c == '\n'; }

    char at(u32 offset) const { return data_[(head_ + offset) % sizeof(data_)]; }

    // Every ETX in the inspected prefix has already settled a watch.
    // Skip those bytes in place. No suffix moves when a watch fires.
    void skip_interrupts() {
        while (inspected_ && at(0) == etx) {
            ++head_;
            --inspected_;
        }
    }

    template <class Deliver> void input(Deliver &deliver) {
        if (head_ == tail_) {
            if (overflow_ && deliver(replace({}), Status::too_large, {}) == Status::ok)
                overflow_ = false;
            return;
        }
        abi::Message message{};
        u32 count = 0;
        while (count < tail_ - head_ && message.length < abi::max_text) {
            const auto index = count++;
            const auto c = at(index);
            if (index < inspected_ && c == etx)
                continue;
            message.text[message.length++] = c;
            if (line_end(c))
                break;
        }
        if (deliver(replace({}), Status::ok, message) == Status::ok) {
            head_ += count;
            inspected_ -= min(inspected_, count);
            skip_interrupts();
        }
    }

  public:
    enum class Mode { input, interrupt };
    static constexpr unsigned quantum = 64;

    // Backpressure ordinary input. A foreground job must remain interruptible
    // even with a full FIFO and no ordinary reader to make space.
    bool receiving() const { return watching_ || (!overflow_ && tail_ - head_ < sizeof(data_)); }

    abi::ReplyToken replace(abi::ReplyToken token, Mode mode = Mode::input) {
        const auto old = pending_;
        pending_ = token;
        watching_ = token && mode == Mode::interrupt;
        return old;
    }

    template <class Port, class Deliver> void pump(Port &port, Deliver deliver) {
        while (watching_ && inspected_ < tail_ - head_) {
            if (at(inspected_++) == etx) {
                // A denied watch belongs to a cancelled job. Its control
                // edge must never be replayed against the next job.
                skip_interrupts();
                (void)deliver(replace({}), Status::ok, {});
            }
        }
        for (unsigned i = 0; i < quantum && receiving() && port.readable(); ++i) {
            const auto c = port.read();
            if (watching_ && c == etx) {
                discard_ = false;
                (void)deliver(replace({}), Status::ok, {});
            } else if (overflow_ || tail_ - head_ == sizeof(data_)) {
                // Retain the queued prefix and report the gap in order.
                overflow_ = true;
                discard_ = !line_end(c);
            } else if (discard_) {
                // The watch was replaced before reaching a line boundary.
                discard_ = !line_end(c);
            } else {
                data_[tail_++ % sizeof(data_)] = c;
                inspected_ += watching_;
            }
        }
        if (pending_ && !watching_)
            input(deliver);
    }

    // Probe once after enabling the edge route. The probe can fill the
    // last slot or settle the watch that kept RX enabled at saturation.
    template <class Port, class Deliver> void rearm(Port &port, bool transmit, Deliver deliver) {
        port.interrupts(receiving(), transmit);
        if (receiving()) {
            pump(port, deliver);
            if (!receiving())
                port.interrupts(false, transmit);
        }
    }
};
} // namespace serial

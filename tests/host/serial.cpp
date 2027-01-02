#include "../../user/services/serial/uart.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace serial;

void require(bool condition, const char *reason) {
    if (!condition)
        throw std::runtime_error(reason);
}

struct Port {
    unsigned capacity{}, probes{};
    std::string output, input;
    usize offset{};
    bool rx{}, tx{};

    void interrupts(bool receive, bool transmit) {
        rx = receive;
        tx = transmit;
    }

    unsigned writable() {
        ++probes;
        return min(capacity, 16);
    }

    void write(char c) {
        require(capacity != 0, "write to a full FIFO");
        --capacity;
        output += c;
    }

    bool readable() const { return offset < input.size(); }

    char read() {
        require(readable(), "read from an empty FIFO");
        return input[offset++];
    }
};

constexpr abi::ReplyToken caller(u64 value) {
    return value ? abi::ReplyToken{(1ull << 32) + 1, value} : abi::ReplyToken{};
}

using Results = std::vector<std::pair<abi::ReplyToken, Status>>;

void transmit() {
    Port port;
    Transmitter tx;
    Results results;
    auto complete = [&](abi::ReplyToken token, Status status) {
        results.emplace_back(token, status);
    };
    abi::Message msg{};
    require(!tx.pending() && tx.delay(0) == forever, "idle transmitter");
    require(tx.submit(caller(0), msg, 0) == Status::invalid, "zero token");
    msg.length = abi::max_text + 1;
    require(tx.submit(caller(1), msg, 0) == Status::invalid, "oversized message");
    std::string expected;
    Results wanted;
    for (unsigned round = 0; round < 5; ++round) {
        for (unsigned i = 0; i < abi::depth; ++i) {
            msg.length = i ? abi::max_text : 0;
            for (unsigned j = 0; j < msg.length; ++j) {
                char c = (j + i) % 7 ? char('a' + i) : '\n';
                msg.text[j] = c;
                if (c == '\n')
                    expected += '\r';
                expected += c;
            }
            const auto token = round * abi::depth + i + 1;
            require(tx.submit(caller(token), msg, 0) == Status::ok, "admission");
            wanted.emplace_back(caller(token), Status::ok);
        }
        require(tx.submit(caller(100), msg, 0) == Status::busy, "unbounded admission");
        port.capacity = 0;
        port.probes = 0;
        tx.pump(port, 0, complete);
        require(port.probes == 1 && results.size() == round * abi::depth + 1,
                "blocked writer spun or acknowledged unsent data");
        for (unsigned i = 1; tx.pending(); ++i) {
            require(i < 256, "transmitter made no progress");
            port.capacity = i % 3 ? i % 17 + 1 : 1024;
            const auto before = port.output.size();
            tx.pump(port, i, complete);
            require(port.output.size() - before <= Transmitter::quantum, "exceeded event budget");
        }
        require(results == wanted && port.output == expected, "output order or CRLF conversion");
    }
}

void stall() {
    Port port;
    Transmitter tx;
    Results results;
    auto complete = [&](abi::ReplyToken token, Status status) {
        results.emplace_back(token, status);
    };
    const abi::Message msg{0, 2, {}, {'a', 'b'}};
    constexpr u64 start = forever - 12;
    require(tx.submit(caller(1), msg, start) == Status::ok, "start timed write");
    port.capacity = 1;
    tx.pump(port, start + 20, complete);
    require(tx.submit(caller(2), msg, start + 25) == Status::ok &&
                tx.delay(start + 25) == Transmitter::stall_ms - 5,
            "another writer changed the stall deadline");
    tx.pump(port, start + 19 + Transmitter::stall_ms, complete);
    require(results.empty() && port.output == "a", "early timeout");
    tx.pump(port, start + 20 + Transmitter::stall_ms, complete);
    require(results == Results{{caller(1), Status::timeout}, {caller(2), Status::timeout}} &&
                !tx.pending(),
            "timeout did not return every token");
    require(tx.submit(caller(3), msg, 4) == Status::ok, "queue after timeout");
    tx.cancel(Status::cancelled, complete);
    require(tx.submit(caller(4), msg, 5) == Status::ok, "queue after cancellation");
    port.capacity = 2;
    tx.pump(port, 5, complete);
    require(port.output == "aab" && results.size() == 4 &&
                results[2] == Results::value_type{caller(3), Status::cancelled} &&
                results[3] == Results::value_type{caller(4), Status::ok},
            "incomplete write survived restart");
}

void receive() {
    Port port;
    for (unsigned i = 0; i < 4097; ++i)
        port.input += char('a' + i % 23);
    Receiver rx;
    std::string observed;
    auto deliver = [&](abi::ReplyToken token, Status status, const abi::Message &msg) {
        require(status == Status::ok, "unexpected read error");
        if (token == caller(2))
            return Status::denied;
        require(token == caller(3) && msg.length && msg.length <= abi::max_text,
                "wrong read request");
        observed.append(msg.text, msg.length);
        return Status::ok;
    };
    while (rx.receiving() && port.readable()) {
        const auto before = port.offset;
        rx.pump(port, deliver);
        require(port.offset > before && port.offset - before <= Receiver::quantum,
                "input pump made no progress or exceeded budget");
    }
    require(!rx.receiving() && port.offset == 1024, "read beyond available storage");
    require(!rx.replace(caller(1)) && rx.replace(caller(2)) == caller(1), "replaced reader");
    rx.pump(port, deliver);
    require(!rx.receiving() && !rx.replace(caller(3)), "failed delivery consumed input");
    for (unsigned i = 0; observed.size() < port.input.size(); ++i) {
        require(i < 64, "stalled receiver");
        rx.pump(port, deliver);
        require(!rx.replace(caller(3)), "read did not complete");
    }
    require(observed == port.input && rx.receiving() && !port.readable(), "lost input on wrap");
}

struct Input {
    Receiver rx;
    Port port;
    u64 denied{}, completed{};
    Status status{};
    std::string bytes;

    auto deliver() {
        return [this](abi::ReplyToken token, Status result, const abi::Message &msg) {
            require(token && !completed && msg.length <= abi::max_text, "invalid read reply");
            completed = token.value;
            status = result;
            bytes.assign(msg.text, msg.length);
            return token == caller(denied) ? Status::denied : Status::ok;
        };
    }

    void pump() { rx.pump(port, deliver()); }

    void expect(u64 token, std::string_view text, Status result = Status::ok) {
        require(completed == token && status == result && bytes == text, "unexpected input reply");
        completed = 0;
    }

    void read(u64 token, std::string_view text, Status result = Status::ok) {
        require(!rx.replace(caller(token)), "unexpected pending reader");
        pump();
        expect(token, text, result);
    }

    void watch(u64 token) {
        require(!rx.replace(caller(token), Receiver::Mode::interrupt), "unexpected existing watch");
        pump();
    }
};

void hidden() {
    Input in;
    in.port.input = "first\r\nabX\b c\r\nnext\n";
    in.read(1, "first\r");
    services::HiddenLine line;
    const auto read = [&](u64 id, Status expected) {
        require(!in.rx.read_hidden(caller(id), &line), "concurrent secret");
        for (unsigned i = 0; i < 32 && in.rx.hidden(); ++i)
            in.pump();
        in.expect(id, "", expected);
    };
    read(2, Status::ok);
    require(line.used == 4 && line.bytes[0] == 'a' && line.bytes[2] == ' ' && line.bytes[3] == 'c',
            "hidden editing or CRLF");
    read(3, Status::ok);
    require(line.used == 4 && line.bytes[0] == 'n', "CRLF replay");
    in.port.input += std::string(129, 'x') + "suffix\npublic\n";
    read(4, Status::too_large);
    require(!line.used && !line.bytes[0], "rejected prefix survived");
    in.read(5, "public\n");
    in.port.input += "a\003b\001c\nd\n";
    read(6, Status::cancelled);
    read(7, Status::invalid);
    in.denied = 8;
    read(8, Status::ok);
    require(!line.used && !line.bytes[0], "cancelled recipient kept line");
    in.port.input += "partial";
    require(!in.rx.read_hidden(caller(9), &line), "secret admission");
    in.pump();
    require(in.rx.hidden() && in.rx.replace({}) == caller(9) && !line.bytes[0],
            "replacement failed to clear prefix");
    in.port.input += "unreceived\nok\n";
    in.read(10, "ok\n");
    in.port.input += "orphaned bytes\nvisible\n";
    require(!in.rx.read_hidden(caller(11), nullptr), "discard admission");
    in.pump();
    in.expect(11, "", Status::ok);
    in.read(12, "visible\n");
}

void foreground() {
    Input in;
    in.port.input = "spin\r\nabc\003def\rnext\n";
    in.read(1, "spin\r");
    in.watch(2);
    in.expect(2, "");
    in.read(3, "\n");
    in.read(4, "abcdef\r");
    in.read(5, "next\n");

    in.port.input += "part";
    in.watch(6);
    require(!in.completed && in.rx.receiving(), "watch consumed ordinary input");
    in.port.input += "ial\003line\n";
    in.pump();
    in.expect(6, "");
    in.read(7, "partialline\n");

    in.port.input += "retained";
    in.watch(8);
    require(in.rx.replace(caller(9)) == caller(8), "restarted shell lost the displaced token");
    in.port.input += "\003\r";
    in.pump();
    in.expect(9, "retained\003\r");

    in.port.input += "spin\r\003hello\n";
    in.read(10, "spin\r");
    in.watch(11);
    in.expect(11, "");
    in.read(12, "hello\n");

    in.denied = 13;
    in.watch(13);
    in.port.input += "late\003interrupt\r";
    in.pump();
    in.expect(13, "");
    in.read(14, "lateinterrupt\r");
}

void wrapped_watch() {
    Input in;
    const std::string pad(63, 'p');
    for (unsigned i = 0; i < 16; ++i) {
        in.port.input += pad;
        in.read(i + 1, pad);
    }
    // The first ETX occupies the last physical slot of the FIFO.
    in.port.input += "spin\r0123456789\003suffix\003next\r";
    in.read(17, "spin\r");
    in.denied = 18;
    in.watch(18);
    in.expect(18, "");
    in.watch(19);
    in.expect(19, "");
    in.denied = 20;
    in.read(20, "0123456789suffixnext\r");
    in.read(21, "0123456789suffixnext\r");
    in.watch(22);
    require(!in.completed && in.rx.replace(caller(0)) == caller(22),
            "stale interrupt reached a later job");
}

void saturation() {
    const auto line = std::string(63, 'a') + '\r';
    for (unsigned excess : {0u, 128u}) {
        Input in;
        for (unsigned i = 0; i < 16; ++i) {
            in.port.input += line;
            in.rx.rearm(in.port, true, in.deliver());
        }
        require(!in.port.rx && in.port.tx && in.port.offset == 1024, "RX saturated mask");
        in.watch(1);
        in.port.input += std::string(excess, 'x') + "\003after\r";
        for (unsigned n = 0; n < excess; n += Receiver::quantum) {
            const auto before = in.port.offset;
            in.rx.rearm(in.port, true, in.deliver());
            require(in.port.rx && in.port.tx && !in.completed &&
                        in.port.offset - before == Receiver::quantum,
                    "saturated watch lost IRQ progress or exceeded its budget");
        }
        in.rx.rearm(in.port, true, in.deliver());
        in.expect(1, "");
        require(!in.port.rx && in.port.tx && in.port.offset == 1025 + excess,
                "post-acknowledgement input failed to restore RX backpressure");
        for (unsigned i = 0; i < 16; ++i)
            in.read(i + 2, line);
        if (excess) {
            in.denied = 18;
            in.read(18, "", Status::too_large);
            in.read(19, "", Status::too_large);
        }
        in.read(20, "after\r");
    }
}

void cancelled_overflow() {
    Input in;
    const auto line = std::string(63, 'b') + '\n';
    for (unsigned i = 0; i < 15; ++i) {
        in.port.input += line;
        in.pump();
    }
    const std::string fragment(64, 'c');
    in.port.input += fragment;
    in.pump();
    in.port.input += "truncated";
    in.watch(1);
    require(!in.completed && in.rx.replace(caller(0)) == caller(1),
            "watch cancellation at saturation");
    in.port.input += "suffix\rintact\n";
    for (unsigned i = 0; i < 15; ++i)
        in.read(i + 2, line);
    in.read(17, fragment);
    in.read(18, "", Status::too_large);
    in.read(19, "intact\n");
}
} // namespace

int main() try {
    transmit();
    stall();
    receive();
    hidden();
    foreground();
    wrapped_watch();
    saturation();
    cancelled_overflow();
    std::cout << "serial FIFO, ordering, cancellation, timeout and input recovery passed\n";
} catch (const std::exception &error) {
    std::cerr << "serial check failed: " << error.what() << '\n';
    return 1;
}

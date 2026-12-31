#include "../../user/services/serial/uart.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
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

using Results = std::vector<std::pair<u64, Status>>;

void transmit() {
    Port port;
    Transmitter tx;
    Results results;
    auto complete = [&](u64 token, Status status) { results.emplace_back(token, status); };
    abi::Message msg{};
    require(!tx.pending() && tx.delay(0) == forever, "idle transmitter");
    require(tx.submit(0, msg, 0) == Status::invalid, "zero token");
    msg.length = abi::max_text + 1;
    require(tx.submit(1, msg, 0) == Status::invalid, "oversized message");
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
            require(tx.submit(token, msg, 0) == Status::ok, "admission");
            wanted.emplace_back(token, Status::ok);
        }
        require(tx.submit(100, msg, 0) == Status::busy, "unbounded admission");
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
    auto complete = [&](u64 token, Status status) { results.emplace_back(token, status); };
    const abi::Message msg{0, 2, {}, {'a', 'b'}};
    constexpr u64 start = forever - 12;
    require(tx.submit(1, msg, start) == Status::ok, "start timed write");
    port.capacity = 1;
    tx.pump(port, start + 20, complete);
    require(tx.submit(2, msg, start + 25) == Status::ok &&
                tx.delay(start + 25) == Transmitter::stall_ms - 5,
            "another writer changed the stall deadline");
    tx.pump(port, start + 19 + Transmitter::stall_ms, complete);
    require(results.empty() && port.output == "a", "early timeout");
    tx.pump(port, start + 20 + Transmitter::stall_ms, complete);
    require(results == Results{{1, Status::timeout}, {2, Status::timeout}} && !tx.pending(),
            "timeout did not return every token");
    require(tx.submit(3, msg, 4) == Status::ok, "queue after timeout");
    tx.cancel(Status::cancelled, complete);
    require(tx.submit(4, msg, 5) == Status::ok, "queue after cancellation");
    port.capacity = 2;
    tx.pump(port, 5, complete);
    require(port.output == "aab" && results.size() == 4 &&
                results[2] == Results::value_type{3, Status::cancelled} &&
                results[3] == Results::value_type{4, Status::ok},
            "incomplete write survived restart");
}

void receive() {
    Port port;
    for (unsigned i = 0; i < 4097; ++i)
        port.input += char('a' + i % 23);
    Receiver rx;
    std::string observed;
    auto deliver = [&](u64 token, const abi::Message &msg) {
        if (token == 2)
            return Status::denied;
        require(token == 3 && msg.length && msg.length <= abi::max_text, "wrong read request");
        observed.append(msg.text, msg.length);
        return Status::ok;
    };
    rx.pump(port, deliver);
    require(!rx.room() && port.offset == 1024, "read beyond available storage");
    require(!rx.replace(1) && rx.replace(2) == 1, "replaced reader");
    rx.pump(port, deliver);
    require(!rx.room() && !rx.replace(3), "failed delivery consumed input");
    for (unsigned i = 0; observed.size() < port.input.size(); ++i) {
        require(i < 64, "stalled receiver");
        rx.pump(port, deliver);
        require(!rx.replace(3), "read did not complete");
    }
    require(observed == port.input && rx.room() && !port.readable(), "lost input on wrap");
}
} // namespace

int main() try {
    transmit();
    stall();
    receive();
    std::cout << "serial FIFO, ordering, cancellation, timeout and input recovery passed\n";
} catch (const std::exception &error) {
    std::cerr << "serial check failed: " << error.what() << '\n';
    return 1;
}

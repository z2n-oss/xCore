#pragma once
#include "message.hpp"
#include <xc/memory.hpp>
#include <xc/result.hpp>
#include <type_traits>

namespace custody {
using namespace xc;
using abi::Kind;

// Only init and its current delegate share this port. Labels are opaque
// to init. Sequence numbers cover deliveries, not process identities.
enum class Op : u32 { census, drain, power };

struct Identity {
    u64 pid, label;
    Kind origin;
};

struct Change {
    u64 pid;
    u64 label;
    u64 args[4];
    Status status;
    Kind kind;
    u32 vector;
};

// One published page at a time. init owns all records beyond the
// acknowledged prefix. The window bounds a transfer, never the ledger.
// Both signals are level hints. The cursors carry all ordering.
struct Delivery {
    static constexpr usize capacity = (page_size - 2 * sizeof(u64)) / sizeof(Change);
    u64 produced{}, consumed{};
    Change items[capacity]{};

    u64 cursor() const { return __atomic_load_n(&consumed, __ATOMIC_ACQUIRE); }

    u64 limit() const { return __atomic_load_n(&produced, __ATOMIC_ACQUIRE); }

    void publish(u64 end) { __atomic_store_n(&produced, end, __ATOMIC_RELEASE); }

    void commit(u64 at) { __atomic_store_n(&consumed, at, __ATOMIC_RELEASE); }
};

static_assert(sizeof(Delivery) <= page_size);

inline constexpr u64 advanced = 1;

struct Census {
    using T = Identity;
    static_assert(std::is_trivially_copyable_v<T>);
    static constexpr usize capacity = abi::max_text / sizeof(T);
    T items[capacity]{};
    usize count{};

    bool full() const { return count == capacity; }

    abi::Message encode(u64 cursor, u64 root = 0) const {
        abi::Message out{};
        out.args[0] = cursor;
        out.args[1] = root;
        out.length = count * sizeof(T);
        memcpy(out.text, items, out.length);
        return out;
    }

    bool decode(const abi::Message &message) {
        if (message.length > sizeof(items) || message.length % sizeof(T))
            return false;
        count = message.length / sizeof(T);
        memcpy(items, message.text, message.length);
        return true;
    }
};
} // namespace custody

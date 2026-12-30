#pragma once
#include <xc/base.hpp>

namespace xc {
enum class Status : i32 {
    ok = 0,
    invalid = -1,
    denied = -2,
    missing = -3,
    busy = -4,
    timeout = -5,
    peer_closed = -6,
    no_memory = -7,
    limit = -8,
    fault = -9,
    cancelled = -10,
    conflict = -11,
    bad_image = -12,
    read_only = -13,
    not_directory = -14,
    is_directory = -15,
    not_empty = -16,
    too_large = -17,
    unsupported = -18,
};

struct Handle {
    u32 value{};

    explicit constexpr operator bool() const { return value != 0; }

    constexpr bool operator==(const Handle &) const = default;
};
enum class Rights : u32 { none = 0, read = 1, write = 2, transfer = 4, all = 7 };

constexpr Rights operator|(Rights a, Rights b) {
    return Rights(u32(a) | u32(b));
}

constexpr bool has(Rights a, Rights b) {
    return (u32(a) & u32(b)) == u32(b);
}

inline constexpr u64 forever = ~u64{0};

namespace abi {
// Numbers identify mechanisms. All service opcodes and names live in user space.
enum class Call : u64 {
    exit_process,
    start,
    stop,
    make_port,
    close,
    shutdown,
    thread_create,
    thread_exit,
    join,
    affinity,
    self,
    core,
    yield,
    wait_word,
    wake_word,
    sleep,
    clock,
    stats,
    create_memory,
    map,
    unmap,
    enter,
    reply,
    interrupt_ack,
};

inline constexpr usize grant_count = 8;
inline constexpr usize depth = 16;
inline constexpr usize max_text = 152;
inline constexpr usize max_args = 160;
inline constexpr usize max_cpus = 8;

enum class Privilege : u32 { none = 0, serial = 1, archive = 2 };

struct Grant {
    Handle handle;
    Rights rights;
    u32 badge;
};

struct Launch {
    u32 image;
    Privilege privilege;
    Handle listen;
    Grant grants[grant_count];
    char args[max_args];
};

struct Startup {
    u32 pid;
    u32 image;
    u64 archive;
    u64 archive_bytes;
    Handle handles[grant_count];
    char args[max_args];
};

struct Message {
    u32 op;
    u32 length;
    u64 args[4];
    char text[max_text];
};

struct Submission {
    u64 cookie;
    Handle port;
    Handle memory;
    Rights rights;
    u32 reserved;
    Message message;
};

enum class Kind : u32 { request, response, interrupt, exited };

struct Event {
    u64 cookie, token;
    u32 source, badge;
    Handle memory;
    Status status;
    Kind kind;
    u32 reserved;
    Message message;
};

// A producer publishes fully written entries with release stores. Monotonic
// counters wrap modulo 2^32. Only the low bits are used to address slots.
struct alignas(64) Submissions {
    u64 self;
    u64 completions;
    u32 tail;
    u32 consumed;
    u32 tid;
    u32 reserved;
    alignas(64) Submission entries[depth];
};

struct alignas(64) Completions {
    u32 submitted;
    u32 tail;
    alignas(64) Event entries[depth];
};

static_assert(sizeof(Message) == 192 && sizeof(Submission) == 216 && sizeof(Event) == 232);
static_assert(sizeof(Submissions) <= page_size && sizeof(Completions) <= page_size);
static_assert((depth & (depth - 1)) == 0);

struct Statistics {
    u64 uptime_ms;
    u64 free_pages;
    u64 processes, threads, memory_objects, handles, in_flight;
    u64 submissions, replies, context_switches, preemptions;
    u64 switches[max_cpus];
    u64 timer_irqs[max_cpus];
    u32 cpus;
    u32 parallel_peak;
};
} // namespace abi
} // namespace xc

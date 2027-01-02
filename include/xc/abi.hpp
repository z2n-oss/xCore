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
    interrupted = -19,
    unavailable = -20,
    loop = -21,
};

struct Handle {
    u64 value{};

    explicit constexpr operator bool() const { return value != 0; }

    constexpr bool operator==(const Handle &) const = default;
};

// A protected, boot-local reference to an immutable user-space credential.
// Zero means unassigned. A revision is never an authority or a numeric UID.
struct Subject {
    u64 revision{};

    constexpr explicit operator bool() const { return revision != 0; }

    constexpr bool operator==(const Subject &) const = default;
};

enum class Object : u32 { none, port, region, system, io_ports, interrupt, lease_slot, lease, pci };

constexpr bool is_device(Object kind) {
    return kind == Object::io_ports || kind == Object::interrupt || kind == Object::pci;
}

enum class Rights : u32 {
    none = 0,
    read = 1,
    write = 2,
    transfer = 4,
    memory_all = 7,
    send = 8,
    bind = 16,
    use = 32,
    launch = 64,
    manage = 128,
    power = 256,
    allocate_port = 512,
    hardware = 1024,
    reserve = 2048,
    launch_for = 4096,
    issue_subject = 8192,
    launch_issuer = 16384
};

constexpr Rights operator|(Rights a, Rights b) {
    return Rights(u32(a) | u32(b));
}

constexpr bool has(Rights a, Rights b) {
    return (u32(a) & u32(b)) == u32(b);
}

enum class Access : u8 {
    none = 0,
    read = 1,
    write = 2,
    execute = 4,
    read_write = 3,
    read_execute = 5,
    all = 7
};

constexpr bool allows(Access granted, Access requested) {
    return (u32(granted) & u32(requested)) == u32(requested);
}

constexpr bool valid_access(Access access) {
    return access == Access::none || access == Access::read || access == Access::read_write ||
           access == Access::read_execute;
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
    set_thread_pointer,
    get_thread_pointer,
    join,
    affinity,
    affinity_set,
    self,
    core,
    yield,
    wait_word,
    wait_word_for,
    wake_word,
    sleep,
    clock,
    stats,
    create_memory,
    memory_size,
    map,
    unmap,
    protect,
    seal,
    snapshot,
    fork_process,
    wait_process,
    enter,
    cancel,
    reply,
    interrupt_ack,
    describe_handle,
    claim,
    enable_io,
    publish_port,
    notify,
    task_limits,
    cpu_stats,
    thread_detach,
    create_lease,
    lease_key,
    leased,
    storage_page,
    pci_enable,
    pci_config,
    pci_read,
    pci_write,
    pci_map_dma,
    current_subject,
    request_subject,
    reserve_subject,
    issue_subject,
};

enum class MemoryMode : u64 { shared, exclusive };
enum class PageOp : u64 { populate, discard, next };

// Inline grants describe a single launch. They do not limit a handle table.
inline constexpr usize grant_count = 18;
inline constexpr usize depth = 16;
inline constexpr usize max_text = 152;
inline constexpr usize max_args = 160;

struct Resource {
    Object kind;
    u32 first, count;
};

struct HandleInfo {
    Resource resource;
    Rights rights;
    u32 badge;

    constexpr u64 attributes() const { return (u64(badge) << 32) | u32(rights); }

    constexpr u64 range() const { return (u64(resource.count) << 32) | resource.first; }

    static constexpr HandleInfo from_registers(Object kind, u64 attributes, u64 range) {
        return {
            {kind, u32(range), u32(range >> 32)}, Rights(u32(attributes)), u32(attributes >> 32)};
    }
};

struct Grant {
    Handle handle;
    Rights rights;
    u32 badge;
};

// Direct children and threads remain charged until collection. The
// limit applies to one process and is inherited across fork.
struct TaskLimits {
    u32 threads{~u32{}};
    u32 children{~u32{}};
};

inline constexpr u32 default_inbox = 128;

// Lengths and offsets in the VM interface are bytes. A nonzero address
// requests that exact free range. Zero length maps the rest of an object.
struct MapRequest {
    u64 length{};
    u64 address{};
    u64 offset{};
    u64 alignment{page_size};
    u64 phase{};
    Handle memory{};
    Access access{Access::read_write};
};

// The low word of the placement argument selects the affinity word.
// Creation flags occupy the high word, before a worker becomes visible.
inline constexpr u64 thread_detached = u64{1} << 32;

// Return to the last thread so its runtime can finalize the process.
inline constexpr u64 thread_keep_last = 1;

// A thread can request private, demand-zero storage beside its guarded
// stack. The kernel owns the reservation through join or detached exit.
struct ThreadStorage {
    u64 length{};
    u64 alignment{page_size};
};

// Shared read-only. A nonzero scale selects a calibrated counter.
// Only the periodic fallback writes uptime_ms after startup.
struct Clock {
    u64 uptime_ms;
    u32 cpus, uncertainty_ns;
    u64 origin, scale;
};

// The first argument to a new process is a read-only page containing
// these system values followed by context_bytes opaque caller bytes.
struct Initial {
    u64 pid, clock_address;
    u64 view, view_bytes;
    Handle authority;
    Handle handles[grant_count];
    u32 context_bytes;
    bool fsgsbase;
};

struct Message {
    u32 op;
    u32 length;
    u64 args[4];
    char text[max_text];
};

enum class SubmissionKind : u32 { request, reply, withdrawn };
enum class EnterMode : u64 { flush, wait, wait_for, call };

// A server returns both words unmodified. Only the issuing queue knows
// the credit and sequence encoded in value.
struct ReplyToken {
    u64 origin{};
    u64 value{};

    constexpr explicit operator bool() const { return origin && value; }

    constexpr bool operator==(const ReplyToken &) const = default;
};

// A request can authorize one operation on behalf of its sender. The
// receiver also needs the corresponding, independently issued system right.
enum class Consent : u32 { none, launch, issue };

struct Submission {
    u64 cookie;
    Handle port;
    Handle memory;
    Rights rights;
    Consent consent;
    Message message;
    SubmissionKind action{SubmissionKind::request};
    Status status{};
    ReplyToken token{};
};

enum class Kind : u32 {
    request,
    response,
    interrupt,
    started,
    forked,
    exited,
    notification,
    rejected_reply,
    lease_expired
};

// The submitting thread owns the sequence. A fork gets a fresh origin.
struct Ticket {
    u64 sequence{};
    u64 origin{};

    constexpr explicit operator bool() const { return sequence && origin; }

    constexpr bool operator==(const Ticket &) const = default;
};

struct Event {
    u64 cookie, correlation;
    u64 source;
    u32 badge;
    Handle memory;
    Status status;
    Kind kind;
    u64 origin;
    Message message;

    // Requests and rejected replies name a server token. Responses name
    // the original submission, even on validation failure or cancellation.
    constexpr ReplyToken token() const {
        return kind == Kind::request || kind == Kind::rejected_reply
                   ? ReplyToken{origin, correlation}
                   : ReplyToken{};
    }

    constexpr Ticket ticket() const {
        return kind == Kind::response ? Ticket{correlation, origin} : Ticket{};
    }
};

// Thread IDs fit in 63 bits. The waiter flag must be in the low
// word so a late wait never sleeps on an uncontended replacement.
constexpr u64 exit_owner(u64 id) {
    return id << 1;
}

inline constexpr u64 owner_waiters = 1;

// Position zero precedes the first submission. The submission sequence
// never wraps. The completion cursor is a bounded distance modulo 2^32.
struct alignas(64) Submissions {
    u64 tail;
    u32 consumed;
    u64 release_address; // Optional shared owner word cleared on exit.
    alignas(64) Submission entries[depth];
};

// Isolate scheduling data from both hot cursors and completion payloads.
// The current thread can read each field independently without a trap.
struct alignas(64) ThreadInfo {
    u64 id;
    CpuId cpu;
    u64 affinity;
};

struct alignas(64) Completions {
    u64 submitted;
    u32 tail;
    alignas(64) Event entries[depth];
    ThreadInfo thread;
};

static_assert(sizeof(Message) == 192 && sizeof(Submission) == 248 && sizeof(Event) == 248);
static_assert(sizeof(Submissions) <= page_size && sizeof(Completions) <= page_size);
static_assert((depth & (depth - 1)) == 0);

struct Statistics {
    u64 uptime_ms;
    u64 free_pages;
    u64 processes, threads, memory_objects, handles, in_flight;
    u64 submissions, replies, context_switches, preemptions;
    u64 ipc_routed, ipc_ordered, ipc_queued, ipc_local, ipc_remote;
    u64 idle_polls, idle_hits, root_reuses;
    u64 word_cached, word_resolved, word_ordered, word_early;
    u64 demand_faults, cow_copies, forks;
    u64 tlb_batches, tlb_targets, tlb_acknowledged, tlb_departures, tlb_ipis, tlb_full;
    u64 tlb_drains, tlb_drain_targets;
    u32 cpus;
    u64 ipc_grants;
};

// A sample of one CPU at query time, independent of the aggregate cut.
struct CpuStatistics {
    u64 switches, timer_irqs;
};
} // namespace abi
} // namespace xc

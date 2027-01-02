#pragma once
#include <xc/boot/archive.hpp>
#include <xc/boot/roles.hpp>
#include <xc/memory.hpp>
#include <span>

namespace xc::units {
inline constexpr u32 max_burst = 8;
inline constexpr char filename[] = "services.bin";

enum class Type : u8 { daemon, oneshot, periodic };
enum class Restart : u8 { never, failure, always };

struct Unit {
    char name[24]{};
    char image[32]{};
    char args[72]{};
    u32 end{}, rank{};
    u32 timeout_ms{3000};
    u32 stop_ms{250};
    u32 period_ms{};
    u32 backoff_ms{25};
    u32 window_ms{5000};
    Type type{Type::daemon};
    Restart restart{Restart::never};
    u8 burst{3};
    u8 autostart{1};
};

struct Header {
    u32 magic{0x55534358}; // XCSU
    u16 version{2};
    u16 size{sizeof(Unit)};
    u32 count{}, edges{};
    u32 max_applications{};
};

static_assert(sizeof(Unit) == 160 && sizeof(Header) == 20);

constexpr bool identifier(const char *text) {
    if (!*text || *text == '.' || *text == '-')
        return false;
    for (; *text; ++text) {
        const char c = *text;
        if ((c < 'a' || c > 'z') && (c < 'A' || c > 'Z') && (c < '0' || c > '9') && c != '-' &&
            c != '_' && c != '.')
            return false;
    }
    return true;
}

// Keep declaration IDs stable. The two permutations index the same records
// by readiness order and by name. Each record ends one sorted range of edges.
// Views borrow immutable, aligned storage for the life of the archive.
class Manifest {
    std::span<const u32> edges_, order_, names_;

    static int compare(const char *a, const char *b) {
        while (*a && *a == *b) {
            ++a;
            ++b;
        }
        return int(u8(*a)) - int(u8(*b));
    }

    bool valid() const {
        u32 start = 0;
        for (u32 i = 0; i < header.count; ++i) {
            const auto &s = units[i];
            if (s.name[sizeof(s.name) - 1] || s.image[sizeof(s.image) - 1] ||
                s.args[sizeof(s.args) - 1] || !identifier(s.name) || !identifier(s.image))
                return false;
            if (s.type > Type::periodic || s.restart > Restart::always || s.autostart > 1 ||
                !s.burst || s.burst > max_burst || !s.window_ms || !s.backoff_ms || !s.timeout_ms ||
                !s.stop_ms || (s.type == Type::periodic ? !s.period_ms : s.period_ms != 0) ||
                (s.type != Type::daemon && s.restart == Restart::always))
                return false;
            if (s.end < start || s.end > header.edges || s.rank >= header.count ||
                order_[s.rank] != i || names_[i] >= header.count)
                return false;
            // Every edge goes to a strictly earlier rank. This proves
            // acyclicity without trusting the compiler's traversal.
            for (u32 j = start; j < s.end; ++j) {
                const auto id = edges_[j];
                if (id >= header.count || (j > start && edges_[j - 1] >= id) ||
                    units[id].rank >= s.rank || units[id].type == Type::periodic)
                    return false;
            }
            start = s.end;
        }
        if (start != header.edges)
            return false;
        // Validate strings and every index before comparing names.
        for (u32 i = 1; i < header.count; ++i)
            if (compare(units[names_[i - 1]].name, units[names_[i]].name) >= 0)
                return false;
        return true;
    }

  public:
    Header header{};
    std::span<const Unit> units;

    bool decode(Bytes bytes) {
        Header next{};
        if (!bytes.data || bytes.size < sizeof(next) ||
            reinterpret_cast<usize>(bytes.data) % alignof(Unit))
            return false;
        __builtin_memcpy(&next, bytes.data, sizeof(next));
        if (next.magic != Header{}.magic || next.version != Header{}.version ||
            next.size != sizeof(Unit) || !next.count)
            return false;
        // Both lengths originate in 32-bit fields. Size the entire
        // layout in 64 bits before forming any view.
        const auto length = sizeof(Header) + sizeof(Unit) * u64(next.count) +
                            sizeof(u32) * (u64(next.edges) + 2ull * next.count);
        if (length != bytes.size)
            return false;
        const auto *records = reinterpret_cast<const Unit *>(bytes.data + sizeof(next));
        const auto *edges = reinterpret_cast<const u32 *>(records + next.count);
        Manifest view;
        view.header = next;
        view.units = {records, next.count};
        view.edges_ = {edges, next.edges};
        view.order_ = {edges + next.edges, next.count};
        view.names_ = {edges + next.edges + next.count, next.count};
        if (!view.valid())
            return false;
        *this = view;
        return true;
    }

    u32 ordered(u32 slot) const { return order_[slot]; }

    std::span<const u32> after(u32 i) const {
        const auto start = i ? units[i - 1].end : 0;
        return edges_.subspan(start, units[i].end - start);
    }

    u32 find(const char *name) const {
        u32 lo = 0, hi = header.count;
        while (lo != hi) {
            const u32 middle = lo + (hi - lo) / 2;
            const auto id = names_[middle];
            const int order = compare(units[id].name, name);
            if (!order)
                return id;
            if (order < 0)
                lo = middle + 1;
            else
                hi = middle;
        }
        return header.count;
    }
};

template <class Index>
inline const char *check_policy(const Manifest &manifest, const boot::Archive &archive,
                                Index index) {
    const auto serial = manifest.find("serial");
    const auto shell = manifest.find("shell");
    if (serial == manifest.header.count || shell == manifest.header.count)
        return "missing console service";
    const auto prerequisites = manifest.after(shell);
    if (!manifest.units[serial].autostart || !manifest.after(serial).empty() ||
        !manifest.units[shell].autostart || prerequisites.size() != 1 ||
        prerequisites.front() != serial)
        return "serial must start independently and shell must depend on serial alone";
    const auto present = [&](const char *name) {
        return manifest.find(name) < manifest.header.count;
    };
    const bool raw = present("fat32");
    if ((raw && present("ext2")) || present("identity") != present("ext2") ||
        ((raw || present("ext2")) && !present("block")))
        return "inconsistent storage and identity roles";
    for (u32 i = 0; i < manifest.header.count; ++i) {
        const auto &unit = manifest.units[i];
        const auto image = archive.find(unit.image);
        if (image < 0)
            return "service image missing from boot archive";
        index(i, u32(image));
        if (const auto *binding = bootstrap_unit(unit.name)) {
            const auto *argument = raw && equal(unit.name, "block") ? "raw" : "";
            if (!equal(unit.image, binding->image) || unit.type != Type::daemon ||
                !equal(unit.args, argument))
                return "incompatible bootstrap service";
        } else if (reserved(unit.image))
            return "privileged service image cannot be reused";
    }
    return nullptr;
}

inline const char *check_policy(const Manifest &manifest, const boot::Archive &archive) {
    return check_policy(manifest, archive, [](u32, u32) {});
}
} // namespace xc::units

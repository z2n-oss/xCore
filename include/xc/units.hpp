#pragma once
#include <xc/boot/archive.hpp>
#include <xc/text.hpp>

namespace xc::units {
inline constexpr u32 capacity = 24;
inline constexpr u32 max_burst = 8;
inline constexpr char filename[] = "services.bin";

enum class Type : u8 { daemon, oneshot, periodic };
enum class Restart : u8 { never, failure, always };

struct Unit {
    char name[24]{};
    char image[32]{};
    char args[72]{};
    u32 after{};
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
    u16 version{1};
    u16 size{sizeof(Unit)};
    u32 count{};
    u32 reserved{};
};

static_assert(sizeof(Unit) == 156 && sizeof(Header) == 16);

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

struct Manifest {
    Header header;
    Unit units[capacity];

    usize size() const { return sizeof(Header) + sizeof(Unit) * header.count; }

    i32 find(const char *name) const {
        for (u32 i = 0; i < header.count; ++i)
            if (equal(name, units[i].name))
                return i;
        return -1;
    }

    // Construct a topological order without trusting either producer or
    // input order. Edges name prerequisites of an activation.
    const char *validate(u32 (&order)[capacity]) const {
        if (header.magic != Header{}.magic || header.version != Header{}.version ||
            header.reserved || header.size != sizeof(Unit) || !header.count ||
            header.count > capacity)
            return "unknown or empty service manifest";
        const u32 all = (1u << header.count) - 1;
        for (u32 i = 0; i < header.count; ++i) {
            const auto &unit = units[i];
            if (unit.name[sizeof(unit.name) - 1] || unit.image[sizeof(unit.image) - 1] ||
                unit.args[sizeof(unit.args) - 1] || !identifier(unit.name) ||
                !identifier(unit.image))
                return "invalid service name, image or arguments";
            for (u32 j = 0; j < i; ++j)
                if (equal(unit.name, units[j].name))
                    return "duplicate service name";
            if (unit.after & ~all)
                return "invalid dependency index";
            for (auto bits = unit.after; bits; bits &= bits - 1)
                if (units[__builtin_ctz(bits)].type == Type::periodic)
                    return "a periodic task cannot be a readiness dependency";
            if (unit.type > Type::periodic || unit.restart > Restart::always ||
                unit.autostart > 1 || !unit.burst || unit.burst > max_burst || !unit.window_ms ||
                unit.backoff_ms < 5 || unit.timeout_ms < 5 || unit.stop_ms < 5 ||
                (unit.type == Type::periodic ? unit.period_ms < 5 : unit.period_ms != 0) ||
                (unit.type != Type::daemon && unit.restart == Restart::always))
                return "invalid service policy or interval";
        }
        u32 done = 0;
        for (u32 slot = 0; slot < header.count; ++slot) {
            u32 i = 0;
            while (i < header.count && ((done & (1u << i)) || (units[i].after & ~done)))
                ++i;
            if (i == header.count)
                return "dependency cycle";
            order[slot] = i;
            done |= 1u << i;
        }
        return nullptr;
    }

    bool decode(Bytes bytes, u32 (&order)[capacity]) {
        if (bytes.size < sizeof(Header) || bytes.size > sizeof(Manifest))
            return false;
        __builtin_memcpy(&header, bytes.data, sizeof(header));
        if (header.count > capacity || size() != bytes.size)
            return false;
        __builtin_memcpy(units, bytes.data + sizeof(header), bytes.size - sizeof(header));
        return !validate(order);
    }
};

static_assert(offsetof(Manifest, units) == sizeof(Header));

// Bootstrap slots have a fixed ABI, and only the corresponding trusted image
// can use that role. Additional services receive no hardware or control grants.
enum class Profile { regular, terminal, filesystem, echo, shell };

constexpr Profile profile(const char *name) {
    if (equal(name, "serial"))
        return Profile::terminal;
    if (equal(name, "tmpfs"))
        return Profile::filesystem;
    if (equal(name, "echo"))
        return Profile::echo;
    if (equal(name, "shell"))
        return Profile::shell;
    return Profile::regular;
}

constexpr bool reserved(const char *image) {
    return profile(image) != Profile::regular || equal(image, "init") || equal(image, "ld-xcore");
}

inline const char *check_policy(const Manifest &manifest, const boot::Archive &archive) {
    const auto serial = manifest.find("serial");
    const auto shell = manifest.find("shell");
    if (serial < 0 || shell < 0)
        return "missing console service";
    const auto &driver = manifest.units[serial];
    const auto &console = manifest.units[shell];
    if (!driver.autostart || driver.after || !console.autostart || console.after != (1u << serial))
        return "serial must start independently and shell must depend on serial alone";
    for (u32 i = 0; i < manifest.header.count; ++i) {
        const auto &unit = manifest.units[i];
        if (archive.find(unit.image) < 0)
            return "service image missing from boot archive";
        if (profile(unit.name) != Profile::regular) {
            if (!equal(unit.image, unit.name) || unit.type != Type::daemon || unit.args[0])
                return "incompatible bootstrap service";
        } else if (reserved(unit.image))
            return "privileged service image cannot be reused";
    }
    return nullptr;
}
} // namespace xc::units

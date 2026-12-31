#pragma once
#include <xc/base.hpp>

// The loader targets PE32+ with the Microsoft x64 calling convention. Keep
// unused protocol entries opaque and check every offset used at the boundary.
namespace efi {
using namespace xc;
using Status = u64;
using Handle = void *;
constexpr Status invalid_parameter = (1ull << 63) | 2;
constexpr Status buffer_too_small = (1ull << 63) | 5;
constexpr Status load_error = (1ull << 63) | 1;

struct Guid {
    u32 a;
    u16 b, c;
    u8 d[8];
};

constexpr Guid loaded_image{
    0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
constexpr Guid simple_fs{0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
constexpr Guid file_info{0x09576e92, 0x6d3f, 0x11d2, {0x8e, 0x39, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
constexpr Guid acpi20{0x8868e871, 0xe4f1, 0x11d3, {0xbc, 0x22, 0, 0x80, 0xc7, 0x3c, 0x88, 0x81}};

struct LoadedImage {
    u32 revision;
    Handle parent;
    void *system;
    Handle device;
};

struct File {
    u64 revision;
    Status (*open)(File *, File **, const char16_t *, u64, u64);
    Status (*close)(File *);
    void *remove;
    Status (*read)(File *, usize *, void *);
    void *unused[3];
    Status (*info)(File *, const Guid *, usize *, void *);
};

struct FileSystem {
    u64 revision;
    Status (*open_volume)(FileSystem *, File **);
};

struct Services {
    u64 header[3], priority[2];
    Status (*allocate_pages)(u32, u32, usize, u64 *);
    Status (*free_pages)(u64, usize);
    Status (*get_map)(usize *, void *, u64 *, usize *, u32 *);
    void *unused1[11];
    Status (*protocol)(Handle, const Guid *, void **);
    void *unused2[9];
    Status (*exit_boot_services)(Handle, u64);
};

struct Table {
    Guid id;
    void *pointer;
};

struct System {
    u64 unused[12];
    Services *services;
    usize count;
    Table *tables;
};

static_assert(offsetof(Services, protocol) == 152);
static_assert(offsetof(Services, exit_boot_services) == 232);
static_assert(offsetof(System, services) == 96);
static_assert(offsetof(File, info) == 64);
} // namespace efi

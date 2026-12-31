#include "config.hpp"
#include "efi.hpp"
#include <xc/boot/protocol.hpp>
#include <xc/elf/format.hpp>
#include <xc/memory.hpp>
#include <xc/ownership.hpp>

namespace {
using namespace xc;
using namespace xc::boot;
using namespace efi;

extern "C" [[noreturn]] void enter_kernel(u64 table, u64 entry, u64 info);

struct Payload {
    Bytes kernel, archive, command;
};

static_assert(sizeof(Payload) == 48);
extern "C" const Payload xc_payload;

[[noreturn]] void fail(const char *why) {
    while (*why)
        asm volatile("outb %0, $0xe9" ::"a"(*why++));
    asm volatile("outb %0, $0xe9" ::"a"('\n'));
    for (;;)
        asm volatile("cli; hlt");
}

struct Descriptor {
    u32 type, reserved;
    u64 start, virtual_start, pages, attributes;
};

class Loader {
    Services &services_;
    Handle image_;

    static void close(File *file) noexcept { file->close(file); }

    using OpenFile = UniqueResource<File *, close>;

    template <class T> T *interface(Handle handle, const Guid &id) {
        void *result{};
        if (services_.protocol(handle, &id, &result))
            fail("UEFI: missing protocol");
        return static_cast<T *>(result);
    }

  public:
    Loader(Handle image, System &system) : services_(*system.services), image_(image) {}

    u64 reserve(usize bytes, u64 ceiling = physical_limit - 1) {
        auto address = ceiling;
        const auto size = align_up(bytes);
        // AllocateMaxAddress, EfiLoaderData. Exclude all loader allocations
        // from the normalized free list, including page-table descendants.
        if (services_.allocate_pages(1, 2, size / page_size, &address))
            fail("UEFI: page allocation failed");
        memset(reinterpret_cast<void *>(address), 0, size);
        return address;
    }

    Bytes read(File &root, const char16_t *path) {
        File *opened{};
        if (root.open(&root, &opened, path, 1, 0))
            return {};
        OpenFile file{opened};
        u64 record[64];
        usize length = sizeof(record);
        if (file->info(file.get(), &file_info, &length, record) || length < 16 || !record[1] ||
            record[1] > (64ull << 20))
            return {};
        auto *data = reinterpret_cast<u8 *>(reserve(record[1]));
        length = record[1];
        if (file->read(file.get(), &length, data) || length != record[1])
            return {};
        return {data, length};
    }

    // All file protocol objects must die before the final memory map.
    [[nodiscard]] bool load_volume(Config &config, Bytes &kernel, Bytes &archive) {
        const auto device = interface<LoadedImage>(image_, loaded_image)->device;
        auto *fs = interface<FileSystem>(device, simple_fs);
        File *opened{};
        if (fs->open_volume(fs, &opened))
            return false;
        OpenFile root{opened};
        const auto input = read(*root, u"\\XCORE.CFG");
        if (!input.size || !config.parse(input))
            return false;
        kernel = read(*root, config.kernel);
        archive = read(*root, config.archive);
        return kernel.size && archive.size;
    }

    void finish(Info &info) {
        constexpr usize capacity = 128 * 1024;
        auto *map = reinterpret_cast<u8 *>(reserve(capacity));
        for (int attempt = 0; attempt < 5; ++attempt) {
            usize bytes = capacity, stride = 0;
            u64 key;
            u32 version;
            if (services_.get_map(&bytes, map, &key, &stride, &version) ||
                stride < sizeof(Descriptor) || bytes % stride)
                fail("UEFI: invalid memory map");
            const auto status = services_.exit_boot_services(image_, key);
            if (status == invalid_parameter)
                continue;
            if (status)
                fail("UEFI: ExitBootServices failed");
            asm volatile("cli; cld" ::: "memory");
            for (usize off = 0; off < bytes; off += stride) {
                auto &descriptor = *reinterpret_cast<const Descriptor *>(map + off);
                if (descriptor.type != 7 || descriptor.start >= physical_limit)
                    continue;
                u64 start = max(0x100000, descriptor.start);
                u64 end = descriptor.start +
                          min(descriptor.pages, (physical_limit - descriptor.start) / page_size) *
                              page_size;
                if (end <= start)
                    continue;
                if (info.count >= Info::capacity)
                    fail("UEFI: too many memory ranges");
                u32 slot = info.count++;
                while (slot && info.usable[slot - 1].start > start) {
                    info.usable[slot] = info.usable[slot - 1];
                    --slot;
                }
                info.usable[slot] = {start, end - start};
            }
            if (!info.valid())
                fail("UEFI: inconsistent boot record");
            return;
        }
        fail("UEFI: unstable map key");
    }
};

class Tables {
    static constexpr u64 present = 1, writable = 2, huge = 128, nx = 1ull << 63;
    Loader &loader_;
    u64 *root_;

    u64 *descend(u64 *table, u64 va, unsigned shift) {
        auto &entry = table[(va >> shift) & 511];
        if (!entry)
            entry = loader_.reserve(page_size) | present | writable;
        return reinterpret_cast<u64 *>(entry & ~0xfffull);
    }

    u64 *directory(u64 va) { return descend(descend(root_, va, 39), va, 30); }

  public:
    explicit Tables(Loader &loader)
        : loader_(loader), root_(reinterpret_cast<u64 *>(loader.reserve(page_size))) {
        constexpr u64 span = 2ull << 20;
        for (u64 pa = 0; pa < physical_limit; pa += span) {
            const auto index = (pa >> 21) & 511;
            directory(pa)[index] = pa | present | writable | huge;
            directory(direct_base + pa)[index] = pa | present | writable | huge | nx;
        }
    }

    void load(const elf::Image &image, Info &info) {
        info.page_table = reinterpret_cast<u64>(root_);
        auto size = image.limit() - kernel_base;
        info.kernel = {loader_.reserve(size), size};
        image.load([&](const elf::Segment &s, const u8 *source) {
            const auto pa = info.kernel.start + (s.vaddr - kernel_base);
            memcpy(reinterpret_cast<void *>(pa), source, s.filesz);
            const u64 flags = present | ((s.flags & elf::Segment::write) ? writable : 0) |
                              ((s.flags & elf::Segment::exec) ? 0 : nx);
            for (usize off = 0; off < s.memsz; off += page_size) {
                auto va = s.vaddr + off;
                descend(directory(va), va, 21)[(va >> 12) & 511] = (pa + off) | flags;
            }
            return true;
        });
    }
};
} // namespace

extern "C" [[noreturn]] void efi_main(Handle image, System *system) {
    Loader loader(image, *system);
    Config config;
    Bytes executable = xc_payload.kernel;
    Bytes archive = xc_payload.archive;
    if (executable.size) {
        if (!config.parse(xc_payload.command, true) || !archive.size)
            fail("UEFI: invalid embedded resources");
        // Give XCBP an independent, page-aligned module below the physical ceiling.
        auto *copy = reinterpret_cast<u8 *>(loader.reserve(archive.size));
        memcpy(copy, archive.data, archive.size);
        archive.data = copy;
    } else if (!loader.load_volume(config, executable, archive)) {
        fail("UEFI: cannot load configured boot files");
    }
    elf::Image kernel;
    if (!kernel.parse(executable, kernel_base, kernel_limit))
        fail("UEFI: bad kernel ELF");
    const auto block = loader.reserve(sizeof(Info));
    auto &info = *reinterpret_cast<Info *>(block);
    info.magic = Info::signature;
    info.major = Info::revision;
    info.bytes = sizeof(Info);
    info.archive = {reinterpret_cast<u64>(archive.data), align_up(archive.size)};
    memcpy(info.init, config.init, sizeof(info.init));
    for (usize i = 0; i < system->count; ++i) {
        const auto &table = system->tables[i];
        if (!memcmp(&table.id, &acpi20, sizeof(Guid)))
            info.rsdp = reinterpret_cast<u64>(table.pointer);
    }
    info.trampoline = loader.reserve(page_size, 0x9ffff);
    Tables tables(loader);
    tables.load(kernel, info);
    const auto entry = kernel.entry();
    loader.finish(info);
    enter_kernel(info.page_table, entry, direct_base + block);
}

#include <xc/boot/protocol.hpp>
#include "config.hpp"
#include "manifest.hpp"
#include <xc/boot/archive.hpp>
#include <xc/elf/format.hpp>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace xc;
using Buffer = std::vector<u8>;

Buffer read_file(const std::string &path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in || in.tellg() < 0)
        throw std::runtime_error("cannot open " + path);
    Buffer bytes(static_cast<usize>(in.tellg()));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char *>(bytes.data()), bytes.size()))
        throw std::runtime_error("cannot read " + path);
    return bytes;
}

Buffer pack(int argc, char **argv) {
    Buffer image(page_size);
    boot::Archive archive{.magic = boot::Archive::signature, .count = 0, .entries = {}};
    for (int i = 3; i < argc; ++i) {
        const std::string arg(argv[i]);
        const auto split = arg.find('=');
        const auto name = arg.substr(0, split);
        if (split == std::string::npos || name.empty() ||
            name.size() >= sizeof(boot::Entry::name) || archive.count == boot::Archive::capacity ||
            name.find('/') != std::string::npos)
            throw std::runtime_error("bad boot entry " + arg);
        for (u32 j = 0; j < archive.count; ++j)
            if (name == archive.entries[j].name)
                throw std::runtime_error("duplicate " + name);
        auto bytes = read_file(arg.substr(split + 1));
        auto &entry = archive.entries[archive.count++];
        std::memcpy(entry.name, name.data(), name.size());
        entry.offset = image.size();
        entry.size = bytes.size();
        image.insert(image.end(), bytes.begin(), bytes.end());
        image.resize(align_up(image.size()));
    }
    if (!archive.valid(image.size()))
        throw std::runtime_error("bad archive");
    const auto config = archive.find(units::filename);
    if (config >= 0) {
        const auto &entry = archive.entries[config];
        units::Manifest manifest;
        u32 order[units::capacity]{};
        if (!manifest.decode({image.data() + entry.offset, entry.size}, order))
            throw std::runtime_error("invalid service records");
        if (const auto *error = units::check_policy(manifest, archive))
            throw std::runtime_error(error);
    }
    std::memcpy(image.data(), &archive, sizeof(archive));
    return image;
}

// Host-side firmware media only. The kernel receives an XCAR byte range
// after OVMF has finished all file I/O. No FAT code is linked into xCore.
class Volume {
    static constexpr usize sector = 512;
    static constexpr usize sectors = 128 * 1024;
    static constexpr usize reserved = 32, fat_sectors = 1024;
    static constexpr usize clusters = sectors - reserved - 2 * fat_sectors;
    static constexpr usize fat = reserved * sector, fat_size = fat_sectors * sector;
    static constexpr usize data = fat + 2 * fat_size;
    static_assert(clusters >= 65525 && fat_size / 4 >= clusters + 2);
    Buffer disk_ = Buffer(data);
    u32 next_ = 2;

    void word(usize offset, u16 value) {
        disk_[offset] = value;
        disk_[offset + 1] = value >> 8;
    }

    void dword(usize offset, u32 value) {
        word(offset, value);
        word(offset + 2, value >> 16);
    }

    void link(u32 index, u32 value) {
        dword(fat + 4 * index, value);
        dword(fat + fat_size + 4 * index, value);
    }

    static usize address(u32 index) { return data + (index - 2) * sector; }

    u32 allocate(usize length) {
        const u32 first = next_;
        if (!length || length > sectors * sector - address(first))
            throw std::runtime_error("boot volume capacity exceeded or empty file");
        const auto end = first + (length + sector - 1) / sector;
        while (next_ < end) {
            link(next_, next_ + 1 == end ? 0x0fffffff : next_ + 1);
            ++next_;
        }
        disk_.resize(address(next_));
        return first;
    }

    void entry(usize offset, const char (&name)[12], u32 start, u32 length = 0) {
        std::memcpy(&disk_[offset], name, 11);
        disk_[offset + 11] = length ? 0x20 : 0x10;
        word(offset + 20, start >> 16);
        word(offset + 24, 0x21);
        word(offset + 26, start);
        dword(offset + 28, length);
    }

    void file(usize offset, const char (&name)[12], const Buffer &bytes) {
        const auto first = allocate(bytes.size());
        entry(offset, name, first, bytes.size());
        std::memcpy(&disk_[address(first)], bytes.data(), bytes.size());
    }

    void metadata(u32 root) {
        std::memcpy(disk_.data(),
                    "\xeb\x58\x90"
                    "XCORE   ",
                    11);
        word(11, sector);
        disk_[13] = 1;
        word(14, reserved);
        disk_[16] = 2;
        disk_[21] = 0xf8;
        word(24, 63);
        word(26, 255);
        dword(32, sectors);
        dword(36, fat_sectors);
        dword(44, root);
        word(48, 1);
        word(50, 6);
        disk_[64] = 0x80;
        disk_[66] = 0x29;
        dword(67, 0x58434f52);
        std::memcpy(&disk_[71], "XCORE BOOT FAT32   ", 19);
        word(510, 0xaa55);
        dword(sector, 0x41615252);
        dword(sector + 484, 0x61417272);
        dword(sector + 488, clusters + 2 - next_);
        dword(sector + 492, next_ < clusters + 2 ? next_ : 0xffffffff);
        dword(sector + 508, 0xaa550000);
        word(3 * sector - 2, 0xaa55);
        std::memcpy(&disk_[6 * sector], disk_.data(), 3 * sector);
        link(0, 0x0ffffff8);
        link(1, 0x0fffffff);
    }

  public:
    explicit Volume(const Buffer &efi, const Buffer &kernel = {}, const Buffer &archive = {},
                    const Buffer &config = {}) {
        const auto root = allocate(sector);
        const auto dir = allocate(sector);
        const auto boot = allocate(sector);
        std::memcpy(&disk_[address(root)], "XCORE BOOT ", 11);
        disk_[address(root) + 11] = 8;
        entry(address(root) + 32, "EFI        ", dir);
        entry(address(dir), ".          ", dir);
        entry(address(dir) + 32, "..         ", 0);
        entry(address(dir) + 64, "BOOT       ", boot);
        entry(address(boot), ".          ", boot);
        entry(address(boot) + 32, "..         ", dir);
        file(address(boot) + 64, "BOOTX64 EFI", efi);
        if (!kernel.empty()) {
            file(address(root) + 64, "KERNEL  ELF", kernel);
            file(address(root) + 96, "BOOT    XAR", archive);
            file(address(root) + 128, "XCORE   CFG", config);
        }
        metadata(root);
    }

    void save(const std::string &path) const {
        const auto tmp = path + ".tmp";
        std::ofstream out(tmp, std::ios::binary);
        out.write(reinterpret_cast<const char *>(disk_.data()), disk_.size());
        out.close();
        if (!out)
            throw std::runtime_error("cannot write " + tmp);
        // The unallocated tail reads as zeros without writing it all out.
        std::filesystem::resize_file(tmp, sectors * sector);
        std::filesystem::rename(tmp, path);
    }
};
} // namespace

int main(int argc, char **argv) try {
    if (argc == 4 && std::string_view(argv[1]) == "services") {
        auto source = read_file(argv[3]);
        const auto manifest = units_compiler::compile(std::string(source.begin(), source.end()));
        std::ofstream out(argv[2], std::ios::binary);
        out.write(reinterpret_cast<const char *>(&manifest), manifest.size());
        out.close();
        if (!out)
            throw std::runtime_error("cannot save service records");
        return 0;
    }
    if (argc >= 3 && std::string_view(argv[1]) == "archive") {
        const auto archive = pack(argc, argv);
        std::ofstream out(argv[2], std::ios::binary);
        out.write(reinterpret_cast<const char *>(archive.data()), archive.size());
        out.close();
        if (!out)
            throw std::runtime_error("cannot save boot archive");
        return 0;
    }
    if (argc == 4 && std::string_view(argv[1]) == "esp") {
        Volume(read_file(argv[3])).save(argv[2]);
        return 0;
    }
    if (argc != 7 || std::string_view(argv[1]) != "volume")
        throw std::runtime_error("expected archive output [name=path ...] or volume output loader "
                                 "kernel archive config");
    const auto kernel = read_file(argv[4]);
    elf::Image image;
    if (!image.parse({kernel.data(), kernel.size()}, boot::kernel_base, boot::kernel_limit))
        throw std::runtime_error("invalid kernel ELF");
    auto config = read_file(argv[6]);
    efi::Config parsed;
    if (!parsed.parse({config.data(), config.size()}))
        throw std::runtime_error("invalid adapter config");
    Volume(read_file(argv[3]), kernel, read_file(argv[5]), config).save(argv[2]);
    return 0;
} catch (const std::exception &error) {
    std::cerr << "mkimage: " << error.what() << '\n';
    return 1;
}

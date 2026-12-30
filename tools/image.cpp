#include <xc/boot.hpp>
#include "config.hpp"
#include <xc/archive.hpp>
#include <xc/elf.hpp>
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
    std::memcpy(image.data(), &archive, sizeof(archive));
    return image;
}

// A deterministic FAT16 boot volume. Allocate each file as one chain of
// contiguous 1 KiB clusters and keep both FATs identical.
class Volume {
    static constexpr usize sector = 512, cluster = 2 * sector, sectors = 65536;
    static constexpr usize fat = sector, fat_size = 128 * sector;
    static constexpr usize root = fat + 2 * fat_size, data = root + 512 * 32;
    Buffer disk_ = Buffer(sectors * sector);
    u16 next_ = 2;

    void word(usize offset, u16 value) {
        disk_[offset] = value;
        disk_[offset + 1] = value >> 8;
    }

    void dword(usize offset, u32 value) {
        word(offset, value);
        word(offset + 2, value >> 16);
    }

    void link(u16 index, u16 value) {
        word(fat + 2 * index, value);
        word(fat + fat_size + 2 * index, value);
    }

    usize address(u16 index) const { return data + (index - 2) * cluster; }

    u16 allocate(usize length) {
        const u16 first = next_;
        if (!length || length > disk_.size() - address(first))
            throw std::runtime_error("boot volume capacity exceeded or empty file");
        const usize end = first + (length + cluster - 1) / cluster;
        while (next_ < end) {
            link(next_, next_ + 1u == end ? 0xffff : next_ + 1);
            ++next_;
        }
        return first;
    }

    void entry(usize offset, const char (&name)[12], u16 start, u32 length = 0) {
        std::memcpy(&disk_[offset], name, 11);
        disk_[offset + 11] = length ? 0x20 : 0x10;
        word(offset + 24, 0x21);
        word(offset + 26, start);
        dword(offset + 28, length);
    }

    void file(usize offset, const char (&name)[12], const Buffer &bytes) {
        const u16 first = allocate(bytes.size());
        entry(offset, name, first, bytes.size());
        std::memcpy(&disk_[address(first)], bytes.data(), bytes.size());
    }

  public:
    Volume(const Buffer &efi, const Buffer &kernel, const Buffer &archive, const Buffer &config) {
        std::memcpy(disk_.data(),
                    "\xeb\x3c\x90"
                    "XCORE   ",
                    11);
        word(11, sector);
        disk_[13] = cluster / sector;
        word(14, 1);
        disk_[16] = 2;
        word(17, 512);
        disk_[21] = 0xf8;
        word(22, fat_size / sector);
        word(24, 63);
        word(26, 255);
        dword(32, sectors);
        disk_[36] = 0x80;
        disk_[38] = 0x29;
        dword(39, 0x58434f52);
        std::memcpy(&disk_[43], "XCORE BOOT FAT16   ", 19);
        word(510, 0xaa55);
        link(0, 0xfff8);
        link(1, 0xffff);
        const auto dir = allocate(cluster);
        const auto boot = allocate(cluster);
        entry(root, "EFI        ", dir);
        entry(address(dir), ".          ", dir);
        entry(address(dir) + 32, "..         ", 0);
        entry(address(dir) + 64, "BOOT       ", boot);
        entry(address(boot), ".          ", boot);
        entry(address(boot) + 32, "..         ", dir);
        file(address(boot) + 64, "BOOTX64 EFI", efi);
        file(root + 32, "KERNEL  ELF", kernel);
        file(root + 64, "BOOT    XAR", archive);
        file(root + 96, "XCORE   CFG", config);
    }

    void save(const std::string &path) const {
        const auto tmp = path + ".tmp";
        std::ofstream out(tmp, std::ios::binary);
        out.write(reinterpret_cast<const char *>(disk_.data()), disk_.size());
        out.close();
        if (!out)
            throw std::runtime_error("cannot write " + tmp);
        std::filesystem::rename(tmp, path);
    }
};
} // namespace

int main(int argc, char **argv) try {
    if (argc >= 3 && std::string_view(argv[1]) == "archive") {
        const auto archive = pack(argc, argv);
        std::ofstream out(argv[2], std::ios::binary);
        out.write(reinterpret_cast<const char *>(archive.data()), archive.size());
        out.close();
        if (!out)
            throw std::runtime_error("cannot save boot archive");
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

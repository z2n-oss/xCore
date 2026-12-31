#pragma once
#include <xc/boot/archive.hpp>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace packing {
using namespace xc;
using Buffer = std::vector<u8>;
using Files = std::map<std::string, Buffer, std::less<>>;

// The packer and QEMU's modified images must produce the same wire
// layout. Assign image IDs only after all names have been collected.
inline Buffer encode(const Files &files) {
    using namespace boot;
    if (files.empty() || files.size() > ~u32{})
        throw std::runtime_error("invalid boot file count");
    const auto count = u32(files.size());
    const auto start = Archive::payload_start(count);
    usize total = start;
    for (const auto &[name, bytes] : files) {
        if (name.empty() || name.size() >= sizeof(Entry::name) ||
            name.find('/') != std::string::npos || name.find('\0') != std::string::npos ||
            name == "." || name == "..")
            throw std::runtime_error("bad boot entry " + name);
        if (bytes.size() > align_down(~usize{}) - total)
            throw std::runtime_error("boot archive size overflow");
        total += align_up(bytes.size());
    }
    Buffer output(total);
    const Archive::Header header{.count = count};
    std::memcpy(output.data(), &header, sizeof(header));
    usize index = sizeof(header), offset = start;
    for (const auto &[name, bytes] : files) {
        Entry item{.name = {}, .offset = offset, .size = bytes.size()};
        std::memcpy(item.name, name.data(), name.size());
        std::memcpy(output.data() + index, &item, sizeof(item));
        if (!bytes.empty())
            std::memcpy(output.data() + offset, bytes.data(), bytes.size());
        index += sizeof(item);
        offset += align_up(bytes.size());
    }
    if (!Archive::view({output.data(), output.size()}).valid())
        throw std::runtime_error("bad boot archive");
    return output;
}
} // namespace packing

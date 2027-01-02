#pragma once
#include <xc/boot/archive.hpp>
#include <xc/elf/prepare.hpp>
#include <xc/syscall.hpp>
#include <xc/text.hpp>

namespace xc::loader {
inline abi::Input<u8> payload() {
    return {environment().view, environment().view_bytes};
}

[[nodiscard]] inline Result<u64> start(const boot::Archive &archive, u32 image, const char *args,
                                       const abi::Launch &spec, u16 mask = 0022,
                                       const char *directory = "/") {
    elf::ProgramRecord record;
    auto &startup = record.program;
    startup.image = image;
    startup.creation_mask = mask;
    const auto item = archive.entry(image);
    if (!item.name)
        return std::unexpected(Status::bad_image);
    if (auto rc = record.pack(args, directory); rc != Status::ok)
        return std::unexpected(rc);
    if (!copy_string(startup.name, sizeof(startup.name), item.name))
        return std::unexpected(Status::too_large);
    auto resolve = [&](const char *name) -> Result<Bytes> {
        const auto index = archive.find(name);
        if (index < 0)
            return std::unexpected(Status::missing);
        return archive.file(index);
    };
    return elf::prepare(
        spec, record, item.bytes, payload(), resolve, [](const abi::Launch &request) {
            return decode_value(detail::invoke(abi::Call::start, detail::address(&request),
                                               environment().authority.value));
        });
}
} // namespace xc::loader

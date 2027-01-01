#include "loader.hpp"
#include "vm/vm.hpp"
#include <xc/elf/root.hpp>

namespace kernel {
using namespace xc;

// Only the initial address space needs an executable format in the kernel.
Result<u64> load_root(vm::Space &space, boot::Range bytes) {
    elf::Root image;
    if (!image.parse({vm::direct<u8>(bytes.start), bytes.size}))
        return std::unexpected(Status::bad_image);
    auto status = Status::ok;
    image.load([&](const elf::Segment &s, const u8 *data) {
        const auto access = s.flags & elf::Segment::exec    ? Access::read_execute
                            : s.flags & elf::Segment::write ? Access::read_write
                                                            : Access::read;
        status = space.insert({align_down(s.vaddr),
                               align_up(s.vaddr + s.memsz),
                               access,
                               access,
                               vm::Use::image,
                               false,
                               {},
                               0,
                               {data, s.filesz},
                               s.vaddr});
        return status == Status::ok;
    });
    if (status != Status::ok)
        return std::unexpected(status);
    return image.entry();
}
} // namespace kernel

#include "loader.hpp"
#include <xc/dynamic.hpp>
#include <xc/image.hpp>

namespace kernel {
namespace {
// Static images and the interpreter may need base-relative fixups. All
// dependency traversal and symbol lookup take place in user mode.
bool relocate_static(vm::Space &space, const elf::Image &image, u64 bias) {
    elf::Dynamic dynamic;
    if (!dynamic.parse(image) || dynamic.has(elf::Tag::needed))
        return false;
    auto packed = [&](u64 offset) {
        u64 value;
        return image.contains(offset, sizeof(u64), elf::Segment::write) &&
               space.fetch(bias + offset, value) && space.store(bias + offset, value + bias);
    };
    auto explicit_addend = [&](const elf::Rela &entry) {
        return entry.type() == elf::Relocation::relative && !entry.symbol() &&
               image.contains(entry.offset, sizeof(u64), elf::Segment::write) &&
               space.store(bias + entry.offset, bias + entry.addend);
    };
    return dynamic.packed(packed) && dynamic.relocations(explicit_addend) &&
           elf::seal_relro(image, bias, [&](u64 base, u64 size, Access access) {
               return space.protect(base, size, access, true) == Status::ok;
           });
}

Status map_image(vm::Space &space, const elf::Image &image, u64 &bias) {
    bias = 0;
    if (image.relocatable()) {
        const auto start = space.find(image.span(), image.alignment(),
                                      image.first() % image.alignment(), image.first());
        if (!start)
            return Status::no_memory;
        bias = start - image.first();
    }
    Status status = Status::ok;
    image.load([&](const elf::Segment &segment, const u8 *source) {
        const auto start = bias + segment.vaddr;
        const auto access = elf::segment_access(segment);
        status = space.insert({align_down(start),
                               align_up(start + segment.memsz),
                               access,
                               access,
                               vm::Use::image,
                               nullptr,
                               0,
                               {source, segment.filesz},
                               start});
        return status == Status::ok;
    });
    if (status == Status::ok && !image.interpreter() && !relocate_static(space, image, bias))
        status = Status::bad_image;
    return status;
}
} // namespace

Status load_program(Process &process, boot::Range volume, bool expose_archive, Startup &info,
                    u64 &entry) {
    const auto *archive = vm::direct<boot::Archive>(volume.start);
    auto &space = process.space;
    elf::Image image;
    if (!image.parse_user(archive->file(info.image)))
        return Status::bad_image;
    auto status = map_image(space, image, info.load_bias);
    if (status != Status::ok)
        return status;
    info.entry = entry = info.load_bias + image.entry();
    info.phdr = image.phdr(info.load_bias);
    info.phnum = image.header().phnum;
    info.phentsize = image.header().phentsize;
    info.tls = elf::tls_image(image, info.load_bias);
    constexpr u64 default_stack = 1 << 20;
    process.stack_size = max(default_stack, align_up(image.stack_size()));
    if (image.interpreter()) {
        const auto index = archive->find(image.interpreter());
        if (index < 0)
            return Status::missing;
        elf::Image interpreter;
        if (!interpreter.parse_user(archive->file(index), elf::Role::interpreter) ||
            interpreter.tls())
            return Status::bad_image;
        status = map_image(space, interpreter, info.interpreter_bias);
        if (status != Status::ok)
            return status;
        entry = info.interpreter_bias + interpreter.entry();
        process.stack_size = max(process.stack_size, align_up(interpreter.stack_size()));
        expose_archive = true;
    }
    if (expose_archive) {
        info.archive = space.find(volume.size);
        if (!info.archive)
            return Status::no_memory;
        info.archive_bytes = volume.size;
        return space.insert({info.archive, info.archive + volume.size, Access::read, Access::read,
                             vm::Use::archive, nullptr, volume.start});
    }
    return Status::ok;
}
} // namespace kernel

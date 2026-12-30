#include "object.hpp"
#include <xc/memory.hpp>
#include <utility>

namespace linker {
bool Object::open(Bytes data, u32 index, const abi::Startup *program) {
    file = index;
    if (!image.parse_user(data, program ? elf::Role::program : elf::Role::library) ||
        !dynamic.parse(image) || !symbols.parse(image, dynamic))
        return false;
    if (program) {
        bias = program->load_bias;
        return image.interpreter() && image.entry() + bias == program->entry;
    }
    auto span = Mapping::create({.length = image.span(),
                                 .alignment = image.alignment(),
                                 .phase = image.first() % image.alignment()});
    if (!span || !*span)
        return false;
    allocation = std::move(*span);
    bias = allocation.address() - image.first();
    return image.load([&](const elf::Segment &segment, const u8 *source) {
        // Anonymous VM supplies the zero extension. No page can execute
        // while we copy file bytes or apply relocations.
        if (segment.filesz)
            memcpy(reinterpret_cast<void *>(bias + segment.vaddr), source, segment.filesz);
        return true;
    });
}

bool Object::seal(bool main) const {
    const auto seal = [](u64 base, u64 length, Access access) {
        return seal_range(base, length, access) == Status::ok;
    };
    if (!main) {
        auto previous = image.first();
        const bool ok = image.load([&](const elf::Segment &segment, const u8 *) {
            const auto start = align_down(segment.vaddr);
            if (previous < start && !seal(bias + previous, start - previous, Access::none))
                return false;
            previous = align_up(segment.vaddr + segment.memsz);
            return seal(bias + start, previous - start, elf::segment_access(segment));
        });
        if (!ok)
            return false;
    }
    return elf::seal_relro(image, bias, seal);
}

bool Object::lifecycle(link::Module &module) const {
    using elf::Tag;
    auto function = [&](Tag tag, link::Callback &out) {
        const auto va = dynamic.value(tag);
        if (!va)
            return true;
        if (!image.contains(va, 1, elf::Segment::exec))
            return false;
        out = reinterpret_cast<link::Callback>(bias + va);
        return true;
    };
    auto array = [&](Tag ptr, Tag size, link::Callback *&out, usize &count) {
        const auto bytes = dynamic.value(size);
        if (!bytes)
            return true;
        const auto va = dynamic.value(ptr);
        if (!dynamic.has(ptr) || va % alignof(link::Callback) || bytes % sizeof(link::Callback) ||
            !image.contains(va, bytes))
            return false;
        out = reinterpret_cast<link::Callback *>(bias + va);
        count = bytes / sizeof(link::Callback);
        return true;
    };
    return function(Tag::init, module.init) && function(Tag::fini, module.fini) &&
           array(Tag::init_array, Tag::init_size, module.initializers, module.init_count) &&
           array(Tag::fini_array, Tag::fini_size, module.finalizers, module.fini_count);
}
} // namespace linker

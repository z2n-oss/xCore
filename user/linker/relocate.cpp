#include "object.hpp"
#include <xc/memory.hpp>

namespace linker {
namespace {
constexpr u8 weak = 2, tls = 6;
constexpr u16 absolute = 0xfff1;
} // namespace

bool Scope::lookup(usize index, u32 symbol, Definition &result) {
    result.module = index;
    if (!symbol)
        return true;
    const auto &object = objects_[index];
    const auto *reference = object.symbols.at(symbol);
    if (!reference)
        return false;
    const auto *name = object.symbols.string(reference->name);
    if (!name)
        return false;
    // Default visibility participates in executable-first, breadth-first
    // interposition. Local and non-default definitions bind in their object.
    if (reference->section && (!reference->binding() || (reference->visibility & 3))) {
        result.symbol = reference;
    } else {
        for (usize i = 0; i < context_.count; ++i) {
            if (const auto *candidate = objects_[i].symbols.find(name)) {
                result.symbol = candidate;
                result.module = i;
                break;
            }
        }
    }
    if (!result.symbol) {
        if (reference->binding() == weak && !reference->section)
            return true;
        missing_ = name;
        return false;
    }
    const auto &owner = objects_[result.module];
    const auto &definition = *result.symbol;
    if (definition.type() == tls) {
        const auto &template_image = context_.modules[result.module].tls;
        if (definition.size > template_image.size ||
            definition.value > template_image.size - definition.size)
            return false;
        result.value = definition.value;
    } else if (definition.section == absolute) {
        result.value = definition.value;
    } else {
        if (definition.type() > 2 || definition.section >= 0xff00 ||
            !owner.image.contains(definition.value, definition.size))
            return false;
        result.value = owner.bias + definition.value;
    }
    return true;
}

bool Scope::apply(usize index, const elf::Rela &entry) {
    using R = elf::Relocation;
    const auto &object = objects_[index];
    const auto type = entry.type();
    const auto width = type == R::pc32 || type == R::word32 || type == R::signed32 ? 4u : 8u;
    if (!object.image.contains(entry.offset, width, elf::Segment::write))
        return false;
    const auto place = object.bias + entry.offset;
    Definition definition{};
    if (!lookup(index, entry.symbol(), definition))
        return false;
    const bool needs_tls = type == R::module || type == R::dynamic_tls || type == R::static_tls;
    if (definition.symbol && (definition.symbol->type() == tls) != needs_tls)
        return false;
    u64 value = definition.value + entry.addend;
    switch (type) {
    case R::relative:
        if (entry.symbol())
            return false;
        value = object.bias + entry.addend;
        break;
    case R::absolute:
    case R::dynamic_tls:
        break;
    case R::global:
    case R::jump_slot:
        value = definition.value;
        break;
    case R::module:
        value = definition.module + 1;
        break;
    case R::static_tls:
        value -= context_.modules[definition.module].offset;
        break;
    case R::size64:
        value = entry.addend + (definition.symbol ? definition.symbol->size : 0);
        break;
    case R::word32:
        if (value != u32(value))
            return false;
        break;
    case R::pc32:
        value -= place;
        [[fallthrough]];
    case R::signed32:
        if (i64(value) != i32(value))
            return false;
        break;
    default:
        return false;
    }
    memcpy(reinterpret_cast<void *>(place), &value, width);
    return true;
}

bool Scope::relocate(usize index) {
    const auto &object = objects_[index];
    const auto packed = [&](u64 offset) {
        if (!object.image.contains(offset, sizeof(u64), elf::Segment::write))
            return false;
        auto *destination = reinterpret_cast<void *>(object.bias + offset);
        u64 addend;
        memcpy(&addend, destination, sizeof(addend));
        addend += object.bias;
        memcpy(destination, &addend, sizeof(addend));
        return true;
    };
    return object.dynamic.packed(packed) &&
           object.dynamic.relocations([&](const elf::Rela &entry) { return apply(index, entry); });
}
} // namespace linker

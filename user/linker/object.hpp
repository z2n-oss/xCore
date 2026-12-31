#pragma once
#include <xc/elf/image.hpp>
#include <xc/elf/link.hpp>
#include <xc/objects.hpp>
#include <xc/elf/symbols.hpp>

namespace linker {
using namespace xc;

struct Object {
    Mapping allocation;
    elf::Image image;
    elf::Dynamic dynamic;
    elf::Symbols symbols;
    u64 bias;
    u32 file;
    u32 parent{~u32{}};
    usize cursor{};

    bool open(Bytes data, u32 index, const abi::Startup *program);
    bool seal(bool main) const;
    bool lifecycle(link::Module &module) const;
};

struct Definition {
    const elf::Symbol *symbol;
    usize module;
    u64 value;
};

class Scope {
    const Object *objects_;
    const link::Context &context_;
    const char *missing_{};

    bool lookup(usize index, u32 symbol, Definition &result);
    bool apply(usize index, const elf::Rela &entry);

  public:
    Scope(const Object *objects, const link::Context &context)
        : objects_(objects), context_(context) {}

    bool relocate(usize index);

    const char *missing() const { return missing_; }
};
} // namespace linker

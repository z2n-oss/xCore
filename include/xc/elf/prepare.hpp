#pragma once
#include <xc/elf/dynamic.hpp>
#include <xc/elf/image.hpp>
#include <xc/heap.hpp>
#include <xc/launch.hpp>
#include <xc/memory.hpp>
#include <xc/ownership.hpp>
#include <xc/result.hpp>
#include <type_traits>

namespace xc::elf {
namespace planning {
// Most programs fit in the submitting thread's stack. Large program
// header and relocation tables grow independently of the ABI.
template <class T, usize Inline> class Records {
    static_assert(std::is_trivially_copyable_v<T>);
    T local_[Inline];
    UniqueResource<T *, free_bytes> spill_;
    usize count_{}, capacity_{Inline};

    T *data() { return spill_ ? spill_.get() : local_; }

  public:
    bool append(T value) {
        if (count_ == capacity_) {
            if (capacity_ > ~usize{} / (2 * sizeof(T)))
                return false;
            auto *next = static_cast<T *>(allocate_bytes(capacity_ * 2 * sizeof(T), alignof(T)));
            if (!next)
                return false;
            memcpy(next, data(), count_ * sizeof(T));
            spill_.reset(next);
            capacity_ *= 2;
        }
        data()[count_++] = value;
        return true;
    }

    abi::Input<T> input() { return abi::Input<T>::from(data(), count_); }
};

// An empty address space has at most two initial images. Place fixed
// ranges first and preserve the link-time residue of every load and TLS
// segment. The kernel chooses addresses for its own reservations later.
inline Result<u64> slide(const Image &image, const Image *occupied, u64 offset = 0) {
    constexpr u64 limit = 1ull << 47;
    if (!image.relocatable())
        return 0;
    // Try the lowest aligned address first. A fixed executable or
    // interpreter may occupy the very top of the user range.
    auto bias = image.first() ? 0 : image.alignment();
    if (occupied && bias + image.first() < offset + occupied->limit() &&
        bias + image.limit() > offset + occupied->first())
        bias = align_up(offset + occupied->limit() - image.first(), image.alignment());
    if (bias > limit - image.limit())
        return std::unexpected(Status::no_memory);
    return bias;
}

struct Plan {
    Records<abi::Placement, 8> ranges;
    Records<abi::Write, 16> patches;
    abi::Seal seals[2]{};
    unsigned seal_count{};

    Status add(const Image &image, u64 bias) {
        if (!image.load([&](const Segment &s, const u8 *bytes) {
                const auto page = align_down(s.vaddr);
                const auto size = align_up(s.vaddr + s.memsz) - page;
                if (!s.filesz)
                    return ranges.append({bias + page, size, segment_access(s), abi::Source::zero});
                return ranges.append({bias + page, size, segment_access(s), abi::Source::bytes,
                                      reinterpret_cast<u64>(bytes), s.vaddr - page, s.filesz});
            }))
            return Status::no_memory;
        if (image.interpreter())
            return Status::ok; // The interpreter owns dynamic relocation and RELRO.
        Dynamic dynamic;
        if (!dynamic.parse(image) || dynamic.has(Tag::needed))
            return Status::bad_image;
        auto failure = Status::bad_image;
        auto patch = [&](u64 offset, u64 value) {
            if (!image.contains(offset, sizeof(u64), Segment::write))
                return false;
            if (patches.append({bias + offset, value + bias}))
                return true;
            failure = Status::no_memory;
            return false;
        };
        auto packed = [&](u64 offset) {
            // A word may straddle the end of file initialization and BSS.
            const auto bytes = image.bytes_at(offset);
            u64 addend{};
            if (bytes.size)
                memcpy(&addend, bytes.data, min(sizeof(addend), bytes.size));
            return patch(offset, addend);
        };
        auto rela = [&](const Rela &entry) {
            return entry.type() == Relocation::relative && !entry.symbol() &&
                   patch(entry.offset, entry.addend);
        };
        if (!dynamic.packed(packed) || !dynamic.relocations(rela))
            return failure;
        seal_relro(image, bias, [&](u64 base, u64 size, Access access) {
            seals[seal_count++] = {base, size, access};
            return true;
        });
        return Status::ok;
    }
};
} // namespace planning

// Storage belongs to the builder. Only initialized bytes are submitted.
struct ProgramRecord {
    abi::Startup program{};
    char strings[abi::max_args + abi::max_directory];

    [[nodiscard]] Status pack(const char *args, const char *directory) {
        if (*directory != '/')
            return Status::invalid;
        const auto n = *args ? detail::bounded_length(args, abi::max_args) + 1 : 0;
        const auto m =
            equal(directory, "/") ? 0 : detail::bounded_length(directory, abi::max_directory) + 1;
        if (n > abi::max_args || m > abi::max_directory)
            return Status::too_large;
        memcpy(strings, args, n);
        memcpy(strings + n, directory, m);
        program.argument_bytes = n;
        program.directory_bytes = m;
        return Status::ok;
    }

    [[nodiscard]] abi::Input<u8> input() const {
        return abi::Input<u8>::from(reinterpret_cast<const u8 *>(this),
                                    sizeof(program) + program.argument_bytes +
                                        program.directory_bytes);
    }
};

static_assert(offsetof(ProgramRecord, strings) == sizeof(abi::Startup));
static_assert(sizeof(ProgramRecord) <= abi::max_context_bytes);

// Files and module lookup belong to the caller. The submit operation
// borrows all descriptors only for the duration of this call.
[[nodiscard]] inline Result<u64> prepare(abi::Launch spec, ProgramRecord &record, Bytes file,
                                         abi::Input<u8> modules, auto resolve, auto submit) {
    Image image, interpreter;
    if (!image.parse_user(file))
        return std::unexpected(Status::bad_image);
    const Image *fixed = nullptr;
    if (const auto *name = image.interpreter()) {
        const auto bytes = resolve(name);
        if (!bytes)
            return std::unexpected(bytes.error());
        if (!interpreter.parse_user(*bytes, Role::interpreter) || interpreter.tls())
            return std::unexpected(Status::bad_image);
        if (!interpreter.relocatable())
            fixed = &interpreter;
    }
    planning::Plan plan;
    const auto bias = planning::slide(image, fixed);
    if (!bias)
        return std::unexpected(bias.error());
    if (const auto rc = plan.add(image, *bias); rc != Status::ok)
        return std::unexpected(rc);
    auto &start = record.program;
    start.interpreter_bias = 0;
    start.load_bias = *bias;
    start.entry = *bias + image.entry();
    start.phdr = image.phdr(*bias);
    start.phnum = image.header().phnum;
    start.phentsize = image.header().phentsize;
    start.tls = tls_image(image, *bias);
    spec.entry = start.entry;
    spec.stack_size = max(1 << 20, align_up(image.stack_size()));
    if (image.interpreter()) {
        const auto base = planning::slide(interpreter, &image, *bias);
        if (!base)
            return std::unexpected(base.error());
        if (const auto rc = plan.add(interpreter, *base); rc != Status::ok)
            return std::unexpected(rc);
        start.interpreter_bias = *base;
        spec.entry = *base + interpreter.entry();
        spec.stack_size = max(spec.stack_size, align_up(interpreter.stack_size()));
        spec.view = modules;
    }
    spec.placements = plan.ranges.input();
    spec.writes = plan.patches.input();
    spec.seals = abi::Input<abi::Seal>::from(plan.seals, plan.seal_count);
    spec.context = record.input();
    return submit(spec);
}
} // namespace xc::elf

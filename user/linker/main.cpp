#include "object.hpp"
#include "../protocol/startup.hpp"
#include "../protocol/terminal.hpp"
#include <xc/events.hpp>
#include <xc/memory.hpp>
#include <xc/boot/archive.hpp>
#include <memory>

namespace linker {
namespace {
// Diagnostics reference only static strings and the read-only archive.
// Both outlive all temporary mappings used while linking.
struct LoadError {
    const char *reason;
    const char *detail = "";
};

template <class T = void> using Outcome = std::expected<T, LoadError>;

class Loader {
    const abi::Startup &startup_;
    const boot::Archive &archive_;
    Object *objects_{};
    link::Context *context_{};
    u32 *ids_{};
    u32 count_{};

    Outcome<u32> module(u32 file) {
        if (file >= archive_.count())
            return std::unexpected(LoadError{"invalid dependency index"});
        if (ids_[file])
            return ids_[file] - 1;
        const auto item = archive_.entry(file);
        if (!item.name || context_ || count_ >= archive_.count())
            return std::unexpected(LoadError{"invalid dependency graph"});
        const auto id = count_++;
        auto *object = std::construct_at(&objects_[id]);
        if (!object->open(item.bytes, file, id ? nullptr : &startup_))
            return std::unexpected(LoadError{"invalid ELF image", item.name});
        ids_[file] = id + 1;
        return id;
    }

    Outcome<u32> dependency(u32 owner, u64 name) {
        const auto *path = objects_[owner].symbols.string(name);
        if (!path || !*path)
            return std::unexpected(LoadError{"invalid dependency name"});
        const auto file = archive_.find(path);
        if (file < 0)
            return std::unexpected(LoadError{"missing dependency", path});
        return module(file);
    }

    Outcome<> discover() {
        for (u32 id = 0; id < count_; ++id) {
            usize cursor = 0;
            u64 name;
            while (objects_[id].dynamic.next_dependency(cursor, name))
                if (auto child = dependency(id, name); !child)
                    return std::unexpected(child.error());
        }
        return {};
    }

    Outcome<> order(u32 *result) {
        // The parent link marks a discovered module even in a cycle.
        // Resume its DT_NEEDED walk after visiting each new dependency.
        // No guest call stack grows with the length of a chain.
        u32 id = 0, ordered = 0;
        objects_[0].parent = 0;
        for (;;) {
            auto &object = objects_[id];
            u64 name;
            if (object.dynamic.next_dependency(object.cursor, name)) {
                const auto child = dependency(id, name);
                if (!child)
                    return std::unexpected(child.error());
                if (objects_[*child].parent == ~u32{}) {
                    objects_[*child].parent = id;
                    id = *child;
                }
                continue;
            }
            result[ordered++] = id;
            if (!id)
                break;
            id = object.parent;
        }
        if (ordered != count_)
            return std::unexpected(LoadError{"unreachable object"});
        return {};
    }

    bool callable(link::Callback callback) const {
        const auto address = detail::address(callback);
        for (usize i = 0; i < context_->count; ++i) {
            const auto &object = objects_[i];
            if (object.image.contains(address - object.bias, 1, elf::Segment::exec))
                return true;
        }
        return false;
    }

    Outcome<> validate(const link::Module &m) const {
        for (usize i = 0; i < m.init_count; ++i)
            if (!callable(m.initializers[i]))
                return std::unexpected(LoadError{"invalid initializer"});
        for (usize i = 0; i < m.fini_count; ++i)
            if (!callable(m.finalizers[i]))
                return std::unexpected(LoadError{"invalid finalizer"});
        return {};
    }

  public:
    Loader(const abi::Startup &startup, const boot::Archive &archive)
        : startup_(startup), archive_(archive) {}

    [[nodiscard]] Outcome<const link::Context *> load() {
        const auto capacity = archive_.count();
        if (startup_.image >= capacity)
            return std::unexpected(LoadError{"invalid boot archive"});
        // Demand-zero scratch pages cover only touched objects and file
        // IDs. The sealed metadata below contains exactly the loaded graph.
        const auto offset = align_up(capacity * sizeof(u32), alignof(Object));
        auto scratch = Mapping::create({.length = align_up(offset + capacity * sizeof(Object))});
        if (!scratch || !*scratch)
            return std::unexpected(LoadError{"out of memory"});
        ids_ = scratch->data<u32>();
        objects_ = reinterpret_cast<Object *>(scratch->data() + offset);
        ScopeExit cleanup{[&] {
            for (auto i = count_; i; --i)
                std::destroy_at(&objects_[i - 1]);
        }};

        // Insertion order is the global symbol search order. Dependencies
        // discovered at the same depth retain their DT_NEEDED order.
        if (auto first = module(startup_.image); !first)
            return std::unexpected(first.error());
        if (auto status = discover(); !status)
            return std::unexpected(status.error());

        const auto length =
            align_up(sizeof(link::Context) + count_ * (sizeof(link::Module) + sizeof(u32)));
        auto metadata = Mapping::create({.length = length});
        if (!metadata || !*metadata)
            return std::unexpected(LoadError{"out of memory"});
        context_ = std::construct_at(metadata->data<link::Context>());
        context_->count = count_;
        context_->modules = reinterpret_cast<link::Module *>(context_ + 1);
        auto *initializers = reinterpret_cast<u32 *>(context_->modules + count_);
        context_->order = initializers;
        link::Layout layout;
        for (u32 i = 0; i < context_->count; ++i) {
            auto &object = objects_[i];
            auto &m = *std::construct_at(&context_->modules[i]);
            m.tls = elf::tls_image(object.image, object.bias);
            m.name = archive_.entry(object.file).name;
            m.bias = object.bias;
            m.phdr = object.image.phdr(object.bias);
            m.phnum = object.image.header().phnum;
            if (!layout.add(m.tls, m.offset) || !object.lifecycle(m))
                return std::unexpected(LoadError{"invalid runtime metadata"});
        }
        if (auto status = order(initializers); !status)
            return std::unexpected(status.error());
        Scope scope(objects_, *context_);
        for (usize i = 0; i < context_->count; ++i) {
            if (!scope.relocate(i)) {
                if (scope.missing())
                    return std::unexpected(LoadError{"undefined symbol", scope.missing()});
                return std::unexpected(
                    LoadError{"invalid relocation", archive_.entry(objects_[i].file).name});
            }
            if (auto status = validate(context_->modules[i]); !status)
                return std::unexpected(status.error());
            if (!objects_[i].seal(i == 0))
                return std::unexpected(LoadError{"cannot protect image"});
        }
        if (seal_range(metadata->address(), length, Access::read) != Status::ok)
            return std::unexpected(LoadError{"cannot protect link metadata"});
        // Only a completely linked graph transfers its sealed mappings to
        // the process. Destroy scratch objects on both success and failure.
        for (usize i = 1; i < context_->count; ++i)
            (void)objects_[i].allocation.release();
        (void)metadata->release();
        return context_;
    }
};

void report(const abi::Initial &startup, Rings rings, LoadError error) {
    const auto terminal = startup.handles[services::index(services::Slot::terminal)];
    if (!terminal)
        return;
    Text<abi::max_text> text;
    text.append("ld-xcore: ").append(error.reason);
    if (*error.detail)
        text.append(" ").append(error.detail);
    auto message = services::message(services::TerminalOp::print);
    message.length = text.size() + 1;
    memcpy(message.text, text.c_str(), text.size());
    message.text[text.size()] = '\n';
    // TLS belongs to the target CRT. Take both rings and clock explicitly.
    EventLoop loop(rings);
    Event event{};
    if (loop.post(terminal, 1, message)) {
        const auto &clock = detail::clock_page(startup);
        const auto end = monotonic::after(monotonic::read(clock), monotonic::milliseconds(1000),
                                          clock.uncertainty_ns);
        (void)loop.wait_until(event, Deadline::at_ns(end));
    }
}
} // namespace
} // namespace linker

extern "C" [[noreturn]] void _start(const xc::abi::EntryPage *info, xc::abi::Submissions *sq,
                                    const xc::abi::Completions *cq) {
    if (!info->system.view || info->system.context_bytes != sizeof(xc::abi::Startup) ||
        !info->program.entry)
        xc::exit_process(126);
    const auto archive = xc::boot::Archive::view(info->system.view, info->system.view_bytes);
    auto context = linker::Loader(info->program, archive).load();
    if (!context) {
        linker::report(info->system, {sq, cq}, context.error());
        xc::exit_process(126);
    }
    using Entry = void (*)(const xc::abi::EntryPage *, xc::abi::Submissions *,
                           const xc::abi::Completions *, const xc::link::Context *);
    reinterpret_cast<Entry>(info->program.entry)(info, sq, cq, *context);
    __builtin_trap();
}

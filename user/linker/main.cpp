#include "object.hpp"
#include "../protocol/startup.hpp"
#include "../protocol/terminal.hpp"
#include <xc/events.hpp>
#include <xc/memory.hpp>
#include <xc/boot/archive.hpp>
#include <new>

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
    u32 *order_{};
    usize ordered_{};
    u32 ids_[boot::Archive::capacity]{};

    Outcome<u32> module(u32 file) {
        if (ids_[file])
            return ids_[file] - 1;
        if (context_->count >= archive_.count)
            return std::unexpected(LoadError{"invalid dependency graph"});
        const auto id = context_->count++;
        auto *object = ::new (&objects_[id]) Object{};
        if (!object->open(archive_.file(file), file, id ? nullptr : &startup_))
            return std::unexpected(LoadError{"invalid ELF image", archive_.entries[file].name});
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

    Outcome<> dependencies(u32 owner, bool traverse) {
        Outcome<> status;
        objects_[owner].dynamic.dependencies([&](u64 name) {
            auto index = dependency(owner, name);
            if (!index)
                status = std::unexpected(index.error());
            else if (traverse)
                status = order(*index);
            return status.has_value();
        });
        return status;
    }

    Outcome<> order(u32 id) {
        auto &object = objects_[id];
        if (object.visited)
            return {};
        // Mark before descending so cycles terminate.
        object.visited = true;
        auto status = dependencies(id, true);
        if (status)
            order_[ordered_++] = id;
        return status;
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
        if (!archive_.valid(startup_.archive_bytes) || startup_.image >= archive_.count)
            return std::unexpected(LoadError{"invalid boot archive"});
        const auto capacity = archive_.count;
        auto scratch = Mapping::create({.length = align_up(capacity * sizeof(Object))});
        const auto length =
            align_up(sizeof(link::Context) + capacity * (sizeof(link::Module) + sizeof(u32)));
        auto metadata = Mapping::create({.length = length});
        if (!scratch || !*scratch || !metadata || !*metadata)
            return std::unexpected(LoadError{"out of memory"});
        objects_ = scratch->data<Object>();
        context_ = ::new (metadata->data()) link::Context{};
        ScopeExit cleanup{[&] {
            for (auto i = context_->count; i; --i)
                objects_[i - 1].~Object();
        }};
        context_->modules = reinterpret_cast<link::Module *>(context_ + 1);
        order_ = reinterpret_cast<u32 *>(context_->modules + capacity);
        context_->order = order_;

        // Insertion order is the global symbol search order. Dependencies
        // discovered at the same depth retain their DT_NEEDED order.
        if (auto first = module(startup_.image); !first)
            return std::unexpected(first.error());
        link::Layout layout;
        for (u32 i = 0; i < context_->count; ++i) {
            auto &object = objects_[i];
            if (auto status = dependencies(i, false); !status)
                return std::unexpected(status.error());
            auto &m = *::new (&context_->modules[i]) link::Module{};
            m.tls = elf::tls_image(object.image, object.bias);
            if (!layout.add(m.tls, m.offset) || !object.lifecycle(m))
                return std::unexpected(LoadError{"invalid runtime metadata"});
        }
        if (auto status = order(0); !status)
            return std::unexpected(status.error());
        if (ordered_ != context_->count)
            return std::unexpected(LoadError{"unreachable object"});
        Scope scope(objects_, *context_);
        for (usize i = 0; i < context_->count; ++i) {
            if (!scope.relocate(i)) {
                if (scope.missing())
                    return std::unexpected(LoadError{"undefined symbol", scope.missing()});
                return std::unexpected(
                    LoadError{"invalid relocation", archive_.entries[objects_[i].file].name});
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

void report(Handle terminal, Rings rings, LoadError error) {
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
    // TLS belongs to the target CRT. Use only the explicit rings here.
    EventLoop loop(rings);
    Event event{};
    if (loop.post(terminal, 1, message) == Status::ok)
        (void)loop.wait(event, 1000);
}
} // namespace
} // namespace linker

extern "C" [[noreturn]] void _start(const xc::abi::Startup *info, xc::abi::Submissions *sq,
                                    const xc::abi::Completions *cq) {
    if (!info->archive || !info->entry)
        xc::exit_process(126);
    auto &archive = *reinterpret_cast<const xc::boot::Archive *>(info->archive);
    auto context = linker::Loader(*info, archive).load();
    if (!context) {
        linker::report(info->handles[services::index(services::Slot::terminal)], {sq, cq},
                       context.error());
        xc::exit_process(126);
    }
    using Entry = void (*)(const xc::abi::Startup *, xc::abi::Submissions *,
                           const xc::abi::Completions *, const xc::link::Context *);
    reinterpret_cast<Entry>(info->entry)(info, sq, cq, *context);
    __builtin_trap();
}

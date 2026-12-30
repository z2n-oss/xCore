#include "object.hpp"
#include "../protocol.hpp"
#include <xc/archive.hpp>
#include <xc/objects.hpp>

namespace linker {
namespace {
class Loader {
    const abi::Startup &startup_;
    Rings rings_;
    const boot::Archive &archive_;
    Object *objects_{};
    link::Context *context_{};
    u32 *order_{};
    usize ordered_{};

    [[noreturn]] void fail(const char *reason, const char *detail = "") const {
        const auto terminal = startup_.handles[services::terminal];
        if (terminal) {
            Text<abi::max_text> text;
            text.append("ld-xcore: ").append(reason);
            if (*detail)
                text.append(" ").append(detail);
            auto report = services::message(services::Op::print);
            report.length = text.size() + 1;
            memcpy(report.text, text.c_str(), text.size());
            report.text[text.size()] = '\n';
            // TLS belongs to the target CRT. Use only the explicit rings here.
            EventLoop loop(rings_);
            Event event{};
            if (loop.post(terminal, 1, report) == Status::ok)
                (void)loop.wait(event, 1000);
        }
        exit_process(126);
    }

    u32 module(u32 file) {
        for (u32 i = 0; i < context_->count; ++i)
            if (objects_[i].file == file)
                return i;
        if (context_->count >= archive_.count)
            fail("invalid dependency graph");
        const auto id = context_->count++;
        if (!objects_[id].open(archive_.file(file), file, id ? nullptr : &startup_))
            fail("invalid ELF image", archive_.entries[file].name);
        return id;
    }

    u32 dependency(u32 owner, u64 name) {
        const auto *path = objects_[owner].symbols.string(name);
        if (!path || !*path)
            fail("invalid dependency name");
        const auto file = archive_.find(path);
        if (file < 0)
            fail("missing dependency", path);
        return module(file);
    }

    void order(u32 id) {
        auto &object = objects_[id];
        if (object.visited)
            return;
        // Mark before descending so cycles terminate. Every module can
        // cause at most one recursive call that enters this body.
        object.visited = true;
        object.dynamic.dependencies([&](u64 name) {
            order(dependency(id, name));
            return true;
        });
        order_[ordered_++] = id;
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

    void validate(const link::Module &m) const {
        for (usize i = 0; i < m.init_count; ++i)
            if (!callable(m.initializers[i]))
                fail("invalid initializer");
        for (usize i = 0; i < m.fini_count; ++i)
            if (!callable(m.finalizers[i]))
                fail("invalid finalizer");
    }

  public:
    Loader(const abi::Startup &startup, Rings rings, const boot::Archive &archive)
        : startup_(startup), rings_(rings), archive_(archive) {}

    const link::Context *load() {
        if (!archive_.valid(startup_.archive_bytes) || startup_.image >= archive_.count)
            fail("invalid boot archive");
        const auto capacity = archive_.count;
        auto scratch = Mapping::create({.length = align_up(capacity * sizeof(Object))});
        const auto length =
            align_up(sizeof(link::Context) + capacity * (sizeof(link::Module) + sizeof(u32)));
        auto metadata = map_range({.length = length});
        if (!scratch || !scratch.value || !metadata || !metadata.value)
            fail("out of memory");
        objects_ = scratch.value.data<Object>();
        context_ = reinterpret_cast<link::Context *>(metadata.value);
        context_->modules = reinterpret_cast<link::Module *>(context_ + 1);
        order_ = reinterpret_cast<u32 *>(context_->modules + capacity);
        context_->order = order_;

        // Insertion order is the global symbol search order. Dependencies
        // discovered at the same depth retain their DT_NEEDED order.
        module(startup_.image);
        link::Layout layout;
        for (u32 i = 0; i < context_->count; ++i) {
            auto &object = objects_[i];
            object.dynamic.dependencies([&](u64 name) {
                dependency(i, name);
                return true;
            });
            auto &m = context_->modules[i];
            m.tls = elf::tls_image(object.image, object.bias);
            if (!layout.add(m.tls, m.offset) || !object.lifecycle(m))
                fail("invalid runtime metadata");
        }
        order(0);
        if (ordered_ != context_->count)
            fail("unreachable object");
        Scope scope(objects_, *context_);
        for (usize i = 0; i < context_->count; ++i) {
            if (!scope.relocate(i)) {
                if (scope.missing())
                    fail("undefined symbol", scope.missing());
                fail("invalid relocation", archive_.entries[objects_[i].file].name);
            }
            validate(context_->modules[i]);
            if (!objects_[i].seal(i == 0))
                fail("cannot protect image");
        }
        if (seal_range(metadata.value, length, Access::read) != Status::ok)
            fail("cannot protect link metadata");
        return context_;
    }
};
} // namespace
} // namespace linker

extern "C" [[noreturn]] void _start(const xc::abi::Startup *info, xc::abi::Submissions *sq,
                                    const xc::abi::Completions *cq) {
    if (!info->archive || !info->entry)
        xc::exit_process(126);
    auto &archive = *reinterpret_cast<const xc::boot::Archive *>(info->archive);
    linker::Loader loader(*info, {sq, cq}, archive);
    using Entry = void (*)(const xc::abi::Startup *, xc::abi::Submissions *,
                           const xc::abi::Completions *, const xc::link::Context *);
    reinterpret_cast<Entry>(info->entry)(info, sq, cq, loader.load());
    __builtin_trap();
}

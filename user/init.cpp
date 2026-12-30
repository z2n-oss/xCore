#include "protocol.hpp"
#include <xc/archive.hpp>
#include <xc/objects.hpp>

namespace {
using namespace services;
using namespace xc::abi;

enum class Role { app, console, files, responder, shell };

struct Child {
    u32 pid{};
    u32 image{};
    Role role{};
    u64 waiter{};
    u32 restarts{};
};

class Supervisor {
    const boot::Archive &archive_;
    Handle ports_[4]{};
    UniqueHandle storage_, io_, irq_;
    Child children_[32]{};

    static Handle port(bool bind = false) {
        auto rc = detail::invoke(Call::make_port, bind, environment().authority.value);
        return Handle{rc > 0 ? u32(rc) : 0};
    }

    int image_index(const char *name) const {
        for (u32 i = 0; i < archive_.count; ++i)
            if (equal(archive_.entries[i].name, name))
                return i;
        return -1;
    }

    i64 start(const char *name, Role role, const char *args = "", u64 waiter = 0,
              u32 restarts = 0) {
        const int index = image_index(name);
        if (index < 0)
            return i32(Status::missing);
        Child *child = nullptr;
        for (auto &slot : children_)
            if (!slot.pid) {
                child = &slot;
                break;
            }
        if (!child)
            return i32(Status::limit);
        Launch spec{};
        spec.image = index;
        if (!copy_string(spec.args, max_args, args))
            return i32(Status::too_large);
        switch (role) {
        case Role::console:
            spec.grants[io_ports] = {io_.get(), Rights::use, 0};
            spec.grants[irq] = {irq_.get(), Rights::use, 0};
            spec.listen = ports_[terminal];
            break;
        case Role::files:
            spec.archive = environment().authority;
            spec.listen = ports_[filesystem];
            spec.grants[storage] = {storage_.get(), Rights::read | Rights::write, 0};
            break;
        case Role::responder:
            spec.listen = ports_[echo];
            break;
        case Role::shell:
        case Role::app:
            for (usize i = 0; i < 4; ++i) {
                if (i == manager && role == Role::app)
                    continue;
                spec.grants[i] = {ports_[i], Rights::send, role == Role::shell ? control : 0u};
            }
            break;
        }
        auto pid =
            detail::invoke(Call::start, detail::address(&spec), environment().authority.value);
        if (pid > 0)
            *child = {u32(pid), u32(index), role, waiter, restarts};
        return pid;
    }

    void exited(const Event &event) {
        for (auto &child : children_) {
            if (child.pid != event.source)
                continue;
            const auto old = child;
            child = {};
            if (old.waiter)
                reply(old.waiter, event.status, event.message);
            if (old.role != Role::app) {
                const char *name = archive_.entries[old.image].name;
                if (start(name, old.role, "", 0, old.restarts + 1) < 0)
                    __builtin_trap();
            }
            return;
        }
    }

    bool reserved(const char *name) const {
        return equal(name, "init") || equal(name, "serial") || equal(name, "tmpfs") ||
               equal(name, "echo") || equal(name, "shell");
    }

    void handle(Event &event) {
        UniqueHandle attachment(event.memory);
        if (event.badge != control) {
            reply(event.token, Status::denied);
            return;
        }
        auto &m = event.message;
        Message response{};
        switch (Op(m.op)) {
        case Op::run: {
            m.text[max_text - 1] = 0;
            char *cursor = m.text;
            auto *name = word(cursor);
            if (reserved(name)) {
                reply(event.token, Status::denied);
                return;
            }
            const bool background = m.args[0];
            auto pid = start(name, Role::app, cursor, background ? 0 : event.token);
            if (pid < 0)
                reply(event.token, Status(pid));
            else if (background) {
                response.args[0] = pid;
                reply(event.token, Status::ok, response);
            }
            return;
        }
        case Op::list_tasks:
            for (u64 i = m.args[0]; i <= sizeof(children_) / sizeof(Child); ++i) {
                const auto *child = i == 0 ? nullptr : &children_[i - 1];
                if (child && !child->pid)
                    continue;
                response.args[0] = i + 1;
                response.args[1] = child ? child->pid : environment().pid;
                response.args[2] = child ? child->restarts : 0;
                response.args[3] = child && child->role == Role::app;
                const auto *name = child ? archive_.entries[child->image].name : "init";
                copy_string(response.text, sizeof(response.text), name);
                response.length = length(name);
                break;
            }
            reply(event.token, Status::ok, response);
            return;
        case Op::kill:
            for (const auto &child : children_) {
                if (!child.pid || child.pid != m.args[0])
                    continue;
                auto status = child.role == Role::app
                                  ? as_status(detail::invoke(Call::stop, child.pid, 137,
                                                             environment().authority.value))
                                  : Status::denied;
                reply(event.token, status);
                return;
            }
            reply(event.token, Status::missing);
            return;
        case Op::shutdown:
            detail::invoke(Call::shutdown, environment().authority.value);
            reply(event.token, Status::unsupported);
            return;
        default:
            reply(event.token, Status::unsupported);
        }
    }

  public:
    explicit Supervisor(const boot::Archive &archive) : archive_(archive) {}

    int run() {
        auto store = create_memory(tmpfs_pages);
        auto io = claim({Object::io_ports, 0x3f8, 8});
        auto line = claim({Object::interrupt, 4, 1});
        if (!store || !io || !line)
            return 1;
        storage_.reset(store.value.release());
        io_.reset(io.value.release());
        irq_.reset(line.value.release());
        for (usize i = 0; i < 4; ++i) {
            ports_[i] = port(i == manager);
            if (!ports_[i])
                return 2;
        }
        if (start("serial", Role::console) < 0 || start("tmpfs", Role::files) < 0 ||
            start("echo", Role::responder) < 0 || start("shell", Role::shell) < 0)
            return 3;
        EventLoop loop;
        for (;;) {
            Event event;
            if (loop.wait(event) != Status::ok)
                return 4;
            if (event.kind == Kind::exited)
                exited(event);
            else if (event.kind == Kind::forked) {
                for (auto &child : children_) {
                    if (child.pid)
                        continue;
                    child = {event.source, u32(event.message.args[0]), Role::app, 0, 0};
                    break;
                }
            } else if (event.kind == Kind::request)
                handle(event);
        }
    }
};
} // namespace

int app_main(const abi::Startup &info) {
    Supervisor manager_process(*reinterpret_cast<const boot::Archive *>(info.archive));
    return manager_process.run();
}

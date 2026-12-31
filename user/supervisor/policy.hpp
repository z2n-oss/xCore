#pragma once
#include "protocol/startup.hpp"
#include "protocol/manager.hpp"
#include "protocol/files.hpp"
#include <xc/memory.hpp>
#include <xc/objects.hpp>
#include <xc/units.hpp>
#include <utility>

namespace supervision {
using namespace services;
using namespace xc::units;
using namespace xc::abi;

class Policy {
    UniqueHandle ports_[port_count]{};
    UniqueHandle storage_, io_, irq_;

    static u32 authority() { return environment().authority.value; }

    void clients(Launch &spec, bool privileged) const {
        for (u32 i = privileged ? index(Slot::manager) : index(Slot::terminal); i < port_count; ++i)
            spec.grants[i] = {ports_[i].get(), Rights::send, privileged ? u32(Badge::control) : 0u};
    }

    Handle listener(Profile profile) const {
        switch (profile) {
        case Profile::terminal:
            return ports_[index(Slot::terminal)].get();
        case Profile::filesystem:
            return ports_[index(Slot::filesystem)].get();
        case Profile::echo:
            return ports_[index(Slot::echo)].get();
        default:
            return {};
        }
    }

  public:
    bool initialize() {
        // Board assignments are part of this trusted user-space policy.
        auto io = claim({Object::io_ports, 0x3f8, 8});
        auto line = claim({Object::interrupt, 4, 1});
        if (!io || !line)
            return false;
        // Build a complete policy before committing any ownership. The bound
        // manager port is acquired last, once every other operation succeeded.
        UniqueHandle created[port_count];
        for (u32 i = port_count; i-- > 0;) {
            auto result = create_port(i == index(Slot::manager));
            if (!result)
                return false;
            created[i] = std::move(*result);
        }
        io_ = std::move(*io);
        irq_ = std::move(*line);
        for (u32 i = 0; i < port_count; ++i)
            ports_[i] = std::move(created[i]);
        return true;
    }

    i64 start(u32 image, const char *args, const Unit *unit) {
        Launch spec{};
        spec.image = image;
        if (!copy_string(spec.args, max_args, args))
            return i32(Status::too_large);
        const auto role = unit ? profile(unit->name) : Profile::regular;
        spec.listen = listener(role);
        if (unit && unit->type == Type::daemon)
            spec.grants[index(Slot::manager)] = {ports_[index(Slot::manager)].get(), Rights::send,
                                                 u32(Badge::lifecycle)};
        switch (role) {
        case Profile::terminal:
            spec.grants[index(Slot::io_ports)] = {io_.get(), Rights::use, 0};
            spec.grants[index(Slot::irq)] = {irq_.get(), Rights::use, 0};
            break;
        case Profile::filesystem:
            // Allocation failure belongs to this launch. Once allocated,
            // init keeps the backing even when an instance exits.
            if (!storage_) {
                auto store = create_memory(fs::backing_pages);
                if (!store)
                    return i32(store.error());
                storage_ = std::move(*store);
            }
            spec.archive = environment().authority;
            spec.grants[index(Slot::storage)] = {storage_.get(), Rights::read | Rights::write, 0};
            break;
        case Profile::echo:
            break;
        case Profile::shell:
        case Profile::regular:
            clients(spec, role == Profile::shell);
            break;
        }
        return detail::invoke(Call::start, detail::address(&spec), authority());
    }

    void publish(const Unit &unit, u32 pid, bool enabled) const {
        const auto port = listener(profile(unit.name));
        if (port)
            detail::invoke(Call::publish_port, port.value, pid, enabled);
    }

    static Status stop(u32 pid, bool force) {
        return as_status(detail::invoke(force ? Call::stop : Call::notify, pid,
                                        force ? 137 : stop_requested, authority()));
    }

    static void power_off() { detail::invoke(Call::shutdown, authority()); }
};
} // namespace supervision

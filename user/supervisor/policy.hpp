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

    void grant_port(Launch &spec, Slot slot, u32 badge) const {
        const auto i = index(slot);
        spec.grants[i] = {ports_[i].get(), Rights::send, badge};
    }

    void clients(Launch &spec, bool privileged) const {
        for (const auto &entry : listeners)
            grant_port(spec, entry.port, privileged ? u32(Badge::control) : 0u);
    }

    Handle listener(Profile profile) const {
        const auto *entry = binding(profile);
        return entry ? ports_[index(entry->port)].get() : Handle{};
    }

  public:
    static constexpr Badge manager_badge(Profile role) {
        return role == Profile::shell ? Badge::control : Badge::lifecycle;
    }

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

    [[nodiscard]] static Result<u32> application(const boot::Archive &archive, const char *name) {
        const auto image = archive.find(name);
        if (image < 0)
            return std::unexpected(Status::missing);
        // Check the resolved name so /boot/serial has the same policy as serial.
        if (reserved(archive.entries[image].name))
            return std::unexpected(Status::denied);
        return u32(image);
    }

    [[nodiscard]] Result<u32> start(u32 image, const char *args, const Unit *unit) {
        Launch spec{};
        spec.image = image;
        if (!copy_string(spec.args, max_args, args))
            return std::unexpected(Status::too_large);
        const auto role = unit ? profile(unit->name) : Profile::regular;
        spec.listen = listener(role);
        if (unit && unit->type == Type::daemon)
            grant_port(spec, Slot::manager, u32(manager_badge(role)));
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
                    return std::unexpected(store.error());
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
        return decode_value(detail::invoke(Call::start, detail::address(&spec), authority()))
            .transform([](u64 pid) { return u32(pid); });
    }

    [[nodiscard]] Status publish(const Unit &unit, u32 pid, bool enabled) const {
        const auto port = listener(profile(unit.name));
        if (!port)
            return Status::ok;
        return as_status(detail::invoke(Call::publish_port, port.value, pid, enabled));
    }

    static Status stop(u32 pid, bool force) {
        return as_status(detail::invoke(force ? Call::stop : Call::notify, pid,
                                        force ? forced_exit : stop_requested, authority()));
    }

    static void power_off() { detail::invoke(Call::shutdown, authority()); }
};
} // namespace supervision

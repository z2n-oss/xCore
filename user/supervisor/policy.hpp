#pragma once
#include "client/discovery.hpp"
#include "loader/archive.hpp"
#include "protocol/manager.hpp"
#include <xc/memory.hpp>
#include <xc/objects.hpp>
#include <xc/units.hpp>
#include <utility>

namespace supervision {
using namespace services;
using namespace xc::units;
using namespace xc::abi;

class Policy {
    static u64 authority() { return environment().authority.value; }

    static void grant_port(Launch &spec, Slot slot, u32 badge) {
        const auto i = index(slot);
        spec.grants[i] = {service(slot), Rights::send, badge};
    }

    static void clients(Launch &spec, bool privileged) {
        for (const auto &entry : listeners) {
            if (entry.port == Slot::block || (entry.port == Slot::rtc && !privileged))
                continue;
            grant_port(spec, entry.port, privileged ? u32(Badge::control) : 0u);
        }
        spec.grants[index(Slot::civil_clock)] = {service(Slot::civil_clock), Rights::read, 0};
    }

    static Handle listener(Profile profile) {
        const auto *entry = binding(profile);
        return entry ? service(entry->port) : Handle{};
    }

  public:
    static bool present(Profile role) {
        if (role == Profile::block || role == Profile::fat32)
            return bool(service(Slot::device));
        return true;
    }

    static constexpr Badge manager_badge(Profile role) {
        return role == Profile::shell ? Badge::control : Badge::lifecycle;
    }

    [[nodiscard]] static Result<u32> application(const boot::Archive &archive, const char *name) {
        const auto image = archive.find(name);
        if (image < 0)
            return std::unexpected(Status::missing);
        // Check the resolved name so /boot/serial has the same policy as serial.
        const auto entry = archive.entry(image);
        if (!entry.name || reserved(entry.name))
            return std::unexpected(Status::denied);
        return u32(image);
    }

    [[nodiscard]] static Result<u64> start(const boot::Archive &archive, u32 image,
                                           const char *args, const Unit *unit, u64 label,
                                           ReplyToken on_behalf) {
        if ((!unit) != bool(on_behalf))
            return std::unexpected(Status::denied);
        Launch spec{};
        spec.on_behalf = on_behalf;
        spec.label = label;
        if (unit)
            spec.budget = Budget::reserve;
        const auto role = unit ? profile(unit->name) : Profile::regular;
        if (!present(role))
            return std::unexpected(Status::unavailable);
        spec.listen = listener(role);
        if (unit && unit->type == Type::daemon)
            grant_port(spec, Slot::manager, u32(manager_badge(role)));
        switch (role) {
        case Profile::terminal:
            spec.grants[index(Slot::io_ports)] = {service(Slot::io_ports), Rights::use, 0};
            spec.grants[index(Slot::irq)] = {service(Slot::irq), Rights::use, 0};
            break;
        case Profile::filesystem:
            if (!service(Slot::storage))
                return std::unexpected(Status::no_memory);
            spec.view = loader::payload();
            spec.grants[index(Slot::storage)] = {service(Slot::storage),
                                                 Rights::read | Rights::write, 0};
            break;
        case Profile::rtc:
            if (!service(Slot::rtc_ports) || !service(Slot::civil_clock))
                return std::unexpected(Status::unavailable);
            spec.grants[index(Slot::io_ports)] = {service(Slot::rtc_ports), Rights::use, 0};
            spec.grants[index(Slot::civil_clock)] = {service(Slot::civil_clock),
                                                     Rights::read | Rights::write, 0};
            break;
        case Profile::block:
            spec.grants[index(Slot::device)] = {service(Slot::device), Rights::use, 0};
            break;
        case Profile::fat32:
            if (!service(Slot::volume_state))
                return std::unexpected(Status::no_memory);
            grant_port(spec, Slot::block, u32(Badge::block));
            spec.grants[index(Slot::volume_state)] = {service(Slot::volume_state),
                                                      Rights::read | Rights::write, 0};
            spec.grants[index(Slot::civil_clock)] = {service(Slot::civil_clock), Rights::read, 0};
            break;
        case Profile::echo:
            break;
        case Profile::shell:
        case Profile::regular:
            clients(spec, role == Profile::shell);
            break;
        }
        return loader::start(archive, image, args, spec);
    }

    [[nodiscard]] static Status publish(const Unit &unit, u64 pid, bool enabled) {
        const auto port = listener(profile(unit.name));
        if (!port)
            return Status::ok;
        return as_status(detail::invoke(Call::publish_port, port.value, pid, enabled));
    }

    static Status stop(u64 pid, bool force) {
        return as_status(detail::invoke(force ? Call::stop : Call::notify, pid,
                                        force ? forced_exit : stop_requested, authority()));
    }

    [[nodiscard]] static Status open() {
        return as_status(detail::invoke(Call::publish_port, service(Slot::manager).value,
                                        environment().pid, true));
    }
};
} // namespace supervision

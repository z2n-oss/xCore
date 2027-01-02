#pragma once
#include "layout.hpp"
#include "queue.hpp"
#include <xc/pci.hpp>

namespace virtio {
// PCI common configuration offsets and mandatory access widths.
struct Register {
    u8 offset, width;
};

class Device {
    static constexpr Register offer_select{0, 4}, offer{4, 4}, accept_select{8, 4}, accept{12, 4};
    static constexpr Register config_vector{16, 2}, status{20, 1}, generation{21, 1};
    static constexpr Register select{22, 2}, size{24, 2}, vector{26, 2}, enable{28, 2},
        notify_offset{30, 2};
    static constexpr u8 acknowledge = 1, driver = 2, driver_ok = 4, features_ok = 8, failed = 128;
    static constexpr u8 agreed = acknowledge | driver | features_ok, ready = agreed | driver_ok;

    Handle handle_;
    Layout layout_;
    u64 doorbell_{};
    u8 generation_{};

    Result<u64> get(Register reg) const {
        const auto &window = layout_.common;
        return pci::read(handle_, window.bar, u64(window.offset) + reg.offset, reg.width);
    }

    bool set(Register reg, u32 value) const {
        const auto &window = layout_.common;
        return pci::write(handle_, window.bar, u64(window.offset) + reg.offset, reg.width, value) ==
               Status::ok;
    }

    bool address(u8 offset, u64 value) const {
        return set({offset, 4}, u32(value)) && set({u8(offset + 4), 4}, u32(value >> 32));
    }

    Result<u64> config(u32 offset) const {
        const auto &window = layout_.device;
        if (offset + sizeof(u32) > window.length)
            return std::unexpected(Status::invalid);
        return pci::read(handle_, window.bar, u64(window.offset) + offset, 4);
    }

    bool capacity(Disk &disk, bool limited) {
        const auto deadline = Deadline::after(1000);
        do {
            const auto before = get(generation);
            const auto low = config(0), high = config(4);
            const auto maximum = limited ? config(8) : Result<u64>{page_size};
            const auto after = get(generation);
            if (!before || !low || !high || !maximum || !after)
                return false;
            if (*before == *after) {
                generation_ = *after;
                disk.sectors = *low | (*high << 32);
                disk.batch = min(*maximum, page_size) / block::sector_bytes;
                return disk.sectors && disk.batch;
            }
            sleep_ms(1);
        } while (deadline.remaining_ns());
        return false;
    }

  public:
    Device(Handle handle, Layout layout) : handle_(handle), layout_(layout) {}

    bool reset() const {
        if (!set(status, 0))
            return false;
        const auto deadline = Deadline::after(1000);
        do {
            auto state = get(status);
            if (!state)
                return false;
            if (!*state)
                return true;
            sleep_ms(1);
        } while (deadline.remaining_ns());
        return false;
    }

    void fail() const {
        if (const auto state = get(status); state && *state)
            (void)set(status, *state | failed);
    }

    // Require VERSION_1 and ACCESS_PLATFORM even when firmware left a
    // functioning queue. Negotiate just the block features used here.
    [[nodiscard]] Result<u16> negotiate(Disk &disk) {
        constexpr u32 size_max = 1u << 1, ro = 1u << 5, flush = 1u << 9;
        constexpr u32 version = 1, access_platform = 2;
        if (!set(status, acknowledge) || !set(status, acknowledge | driver) ||
            !set(offer_select, 1))
            return std::unexpected(Status::fault);
        const auto high = get(offer);
        constexpr u32 required = version | access_platform;
        if (!high || (*high & required) != required)
            return std::unexpected(Status::unsupported);
        if (!set(offer_select, 0))
            return std::unexpected(Status::fault);
        const auto low = get(offer);
        if (!low || !set(accept_select, 0) || !set(accept, *low & (size_max | ro | flush)) ||
            !set(accept_select, 1) || !set(accept, required) || !set(status, agreed) ||
            get(status) != agreed)
            return std::unexpected(Status::fault);
        disk.flags = (*low & ro ? block::read_only : 0) | (*low & flush ? block::flush : 0);
        if (!capacity(disk, *low & size_max) || !set(select, 0) || get(enable) != 0)
            return std::unexpected(Status::fault);
        const auto count = queue_size(get(size).value_or(0));
        const auto offset = get(notify_offset);
        if (!count || !offset)
            return std::unexpected(Status::unsupported);
        const auto location = layout_.doorbell(*offset);
        if (!location)
            return std::unexpected(location.error());
        doorbell_ = *location;
        return count;
    }

    // Both configuration changes and queue completions share the one
    // remapped MSI-X entry granted by the device lease.
    bool start(u64 dma, u16 count) const {
        return set(config_vector, 0) && get(config_vector) == 0 && set(size, count) &&
               get(size) == count && set(vector, 0) && get(vector) == 0 &&
               address(32, dma + offsetof(QueuePage, table)) &&
               address(40, dma + offsetof(QueuePage, available)) &&
               address(48, dma + offsetof(QueuePage, used)) && set(enable, 1) && get(enable) == 1 &&
               set(status, ready) && healthy();
    }

    bool healthy() const { return get(status) == ready && get(generation) == generation_; }

    bool notify() const {
        return pci::write(handle_, layout_.notify.bar, doorbell_, 2, 0) == Status::ok;
    }

    bool arm() const { return xc::acknowledge(handle_) == Status::ok; }
};
} // namespace virtio

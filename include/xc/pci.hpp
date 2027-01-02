#pragma once
#include <xc/objects.hpp>

namespace xc::pci {
// Initial hardware policy names a unique vendor and device pair.
// A second match requires an explicit selection policy.
[[nodiscard]] inline Result<UniqueHandle> claim(u16 vendor, u16 device) {
    return xc::claim({Object::pci, vendor | (u32(device) << 16), 1});
}

[[nodiscard]] inline Result<u32> enable(Handle device) {
    for (;;) {
        u64 remaining = 0, reserved = 0;
        const auto rc =
            detail::invoke_registers(abi::Call::pci_enable, device.value, remaining, reserved);
        if (rc != i32(Status::busy) || !remaining)
            return decode_value(rc).transform([](u64 value) { return u32(value); });
        sleep_ns(remaining);
    }
}

[[nodiscard]] inline Result<u32> config(Handle device, u32 offset, u32 width) {
    return decode_value(detail::invoke(abi::Call::pci_config, device.value, offset, width))
        .transform([](u64 value) { return u32(value); });
}

[[nodiscard]] inline Result<u64> read(Handle device, u32 bar, u64 offset, u32 width) {
    u64 value = bar;
    const auto rc =
        detail::invoke_registers(abi::Call::pci_read, device.value, value, offset, width);
    if (rc < 0)
        return std::unexpected(Status(rc));
    return value;
}

[[nodiscard]] inline Status write(Handle device, u32 bar, u64 offset, u32 width, u64 value) {
    return as_status(
        detail::invoke(abi::Call::pci_write, device.value, bar, offset, width, value, 0));
}

[[nodiscard]] inline Result<u64> map_dma(Handle device, Handle memory) {
    return decode_value(detail::invoke(abi::Call::pci_map_dma, device.value, memory.value));
}
} // namespace xc::pci

-- Shared QEMU machine and serial settings for the two boot formats.
function main(target)
    local firmware = os.getenv("XCORE_OVMF") or "/usr/share/edk2/x64/OVMF.4m.fd"
    local dir = path.absolute(target:targetdir())
    local standalone = target:name() == "efi"
    local drive = path.join(dir, "xcore.img")
    if standalone then
        local esp = path.join(dir, "esp")
        os.mkdir(path.join(esp, "EFI/BOOT"))
        os.cp(target:targetfile(), path.join(esp, "EFI/BOOT/BOOTX64.EFI"))
        drive = "fat:ro:" .. esp
    end
    os.execv("qemu-system-x86_64", {"-machine", "q35", "-accel", "tcg,thread=multi",
        "-cpu", "max", "-smp", os.getenv("XCORE_CPUS") or "2", "-m", "256M",
        "-nic", "none", "-display", "none", "-monitor", "none", "-serial", "stdio",
        "-bios", firmware, "-drive", "if=virtio,format=raw,readonly=on,file=" .. drive,
        "-debugcon", "file:" .. path.join(dir, standalone and "efi.log" or "image.log"), "-no-reboot"})
end

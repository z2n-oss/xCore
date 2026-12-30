function main(target, unified)
    local firmware = os.getenv("XCORE_OVMF") or "/usr/share/edk2/x64/OVMF.4m.fd"
    local dir = path.absolute(target:targetdir())
    local drive = unified and "fat:ro:" .. path.join(dir, "esp") or path.join(dir, "xcore.img")
    os.execv("qemu-system-x86_64", {"-machine", "q35", "-accel", "tcg,thread=multi",
        "-cpu", "max", "-smp", os.getenv("XCORE_CPUS") or "2", "-m", "256M",
        "-nic", "none", "-display", "none", "-monitor", "none", "-serial", "stdio",
        "-bios", firmware, "-drive", "if=virtio,format=raw,readonly=on,file=" .. drive,
        "-debugcon", "file:" .. path.join(dir, unified and "uki.log" or "image.log"), "-no-reboot"})
end

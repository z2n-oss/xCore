-- Manual sessions and the system tests share the complete QEMU machine.
local function accelerator()
    local requested = os.getenv("XCORE_ACCEL") or "auto"
    assert(requested == "auto" or requested == "tcg" or requested == "kvm",
           "XCORE_ACCEL must be auto, kvm or tcg")
    if requested ~= "auto" then
        return requested
    end
    local available = try {
        function ()
            local device = io.open("/dev/kvm", "r+")
            device:close()
            return true
        end
    }
    return available and "kvm" or "tcg"
end

function main(target, opt)
    local system = target:name() == "system"
    local testing = system or (target:name() == "locks" and opt and opt.runargs and opt.runargs[1] == "overlap")
    local profiling = target:name() == "profile" or target:name() == "locks"
    local benchmark = profiling or target:name() == "scaling"
    local mode = testing and opt.runargs[1] or target:name()
    local cpus = testing and opt.runargs[2] or os.getenv("XCORE_CPUS") or (profiling and "4" or "2")
    assert(cpus:match("^[1-9][0-9]*$") and tonumber(cpus) >= 2 and tonumber(cpus) <= 255,
           "use between 2 and 255 xAPIC CPUs")
    local accel = accelerator()
    local firmware = os.getenv("XCORE_OVMF") or "/usr/share/edk2/x64/OVMF.4m.fd"
    assert(os.isfile(firmware), "set XCORE_OVMF to an x86-64 OVMF firmware file")
    local dir = path.absolute(target:targetdir())
    local logs = (testing or benchmark) and path.join(dir, "checks") or dir
    os.mkdir(logs)
    local tag = (testing or benchmark) and (mode .. "-" .. accel) or (mode == "efi" and "efi" or "image")
    local drive = path.join(dir, "xcore.img")
    if profiling then
        drive = path.join(logs, tag .. ".img")
        os.vrunv(target:dep("mkimage"):targetfile(), {"volume", drive, target:dep("uefi"):targetfile(),
            target:dep(target:name() .. "-kernel"):targetfile(), target:dep("archive"):targetfile(), "boot/xcore.cfg"})
    elseif mode == "efi" then
        -- Present just the standalone application to firmware. Keep the
        -- transport volume out of the two distributable artifact paths.
        local stage = path.absolute(target:autogendir())
        os.mkdir(stage)
        drive = path.join(stage, tag .. "-esp.img")
        os.vrunv(path.join(dir, "mkimage"), {"esp", drive, path.join(dir, "xcore.efi")})
    elseif mode == "loader" or mode == "services" or mode == "construction" or
           mode == "adoption" or mode == "mixed" or mode == "libc" then
        drive = path.join(logs, tag .. ".img")
    end
    local memory = testing and opt.runargs[3] or "256M"
    local args = {"-machine", "q35", "-accel", accel == "kvm" and "kvm" or "tcg,thread=multi",
        "-cpu", accel == "kvm" and "host" or "max", "-smp", cpus, "-m", memory,
        "-nic", "none", "-display", "none", "-monitor", "none", "-serial", "stdio",
        "-bios", path.absolute(firmware), "-drive", "if=virtio,format=raw,readonly=on,file=" .. drive,
        "-debugcon", "file:" .. path.join(logs, tag .. ".log"), "-no-reboot"}
    local runargs = {mode, cpus, accel, dir}
    if system then
        table.insert(runargs, path.absolute("boot/xcore.cfg"))
    end
    if testing then
        opt.runargs = table.join(runargs, args)
    elseif benchmark then
        os.execv(target:targetfile(), table.join(runargs, args))
    else
        print("xCore | q35 | " .. accel .. " | " .. cpus .. " CPUs | serial stdio")
        os.execv("qemu-system-x86_64", args)
    end
end

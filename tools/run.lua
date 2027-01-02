-- Manual sessions and the system tests share the complete QEMU machine.
local function accelerator(require_kvm)
    local requested = os.getenv("XCORE_ACCEL") or (require_kvm and "kvm" or "auto")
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
    local accel = accelerator(testing or benchmark)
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
    local storage = mode == "storage" or mode == "block"
    local data
    if storage then
        drive = path.join(logs, tag .. ".img")
        -- The guest harness creates a new private disk for each test.
        data = "@XCORE_TEST_DISK@"
    elseif not testing and not benchmark then
        local requested = os.getenv("XCORE_DATA")
        if requested ~= "none" then
            data = path.absolute(requested or ".xcore/data.img")
            if not requested and not os.isfile(data) then
                os.mkdir(path.directory(data))
                os.vrunv("python3", {"scripts/mkdata.py", data})
            end
            assert(os.isfile(data) and not data:startswith("/dev/"),
                   "XCORE_DATA must point to an existing disk image")
            print("xCore | writable data volume " .. data)
            data = data:gsub(",", ",,")
        end
    end
    local memory = testing and opt.runargs[3] or "256M"
    local args = {"-machine", data and accel == "kvm" and "q35,kernel-irqchip=split" or "q35", "-accel", accel == "kvm" and "kvm" or "tcg,thread=multi",
        "-cpu", accel == "kvm" and "host" or "max", "-smp", cpus, "-m", memory,
        "-nic", "none", "-display", "none", "-monitor", "none", "-serial", "stdio",
        "-drive", "if=virtio,format=raw,readonly=on,file=" .. drive,
        "-debugcon", "file:" .. path.join(logs, tag .. ".log"), "-no-reboot"}
    if data then
        -- With -bios OVMF can use the first writable FAT volume for
        -- NvVars. Keep both firmware and variables in a private snapshot.
        args = table.join(args, {
            "-drive", "if=pflash,unit=0,format=raw,snapshot=on,file=" .. path.absolute(firmware):gsub(",", ",,"),
            "-device", "intel-iommu,caching-mode=on,intremap=on,eim=off",
            "-drive", "if=none,id=storage,format=raw,file=" .. data,
            "-device", "pcie-root-port,id=storage_root,chassis=2",
            "-device", "virtio-blk-pci,bus=storage_root,drive=storage,disable-legacy=on,iommu_platform=on"
        })
    else
        args = table.join(args, {"-bios", path.absolute(firmware)})
    end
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

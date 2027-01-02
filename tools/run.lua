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

-- QEMU's -drive key-value parser treats doubled commas as literal.
local function drive_path(file)
    return (file:gsub(",", ",,"))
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
           mode == "adoption" or mode == "mixed" or mode == "libc" or
           mode == "storage" or mode == "block" then
        drive = path.join(logs, tag .. ".img")
    end
    local raw = mode == "storage" or mode == "block"
    local disk
    if raw or mode == "root" or mode == "identity" or mode == "rootio" then
        -- Only the test harness can substitute a fresh, private disk.
        disk = "@XCORE_TEST_DISK@"
    elseif not testing and not benchmark then
        local requested = os.getenv("XCORE_DISK")
        if requested ~= "none" then
            disk = path.absolute(requested or ".xcore/system.img")
            assert(requested ~= "" and not disk:startswith("/dev/"),
                   "XCORE_DISK must name an xCore disk image or none")
            os.vrunv("python3", {"scripts/system_disk.py", disk, "--esp", drive})
            print("xCore | writable system disk " .. disk)
        end
    end
    local memory = testing and opt.runargs[3] or "256M"
    local machine = disk and accel == "kvm" and "q35,kernel-irqchip=split" or "q35"
    local args = {"-machine", machine, "-accel", accel == "kvm" and "kvm" or "tcg,thread=multi",
        "-cpu", accel == "kvm" and "host" or "max", "-smp", cpus, "-m", memory,
        "-nic", "none", "-display", "none", "-monitor", "none", "-serial", "stdio",
        "-debugcon", "file:" .. path.join(logs, tag .. ".log"), "-no-reboot"}
    if not disk or raw then
        -- Raw test volumes contain no ESP. All diskless workloads also
        -- use this read-only firmware transport without a device grant.
        args = table.join(args, {"-drive", "if=virtio,format=raw,readonly=on,file=" .. drive_path(drive)})
    end
    if disk then
        -- Snapshot firmware variables privately. The system drive is
        -- both the firmware boot source and the isolated runtime device.
        local device = "virtio-blk-pci,bus=storage_root,drive=storage,disable-legacy=on,iommu_platform=on"
        args = table.join(args, {
            "-drive", "if=pflash,unit=0,format=raw,snapshot=on,file=" .. drive_path(path.absolute(firmware)),
            "-device", "intel-iommu,caching-mode=on,intremap=on,eim=off",
            "-drive", "if=none,id=storage,format=raw,file=" .. drive_path(disk),
            "-device", "pcie-root-port,id=storage_root,addr=0x5.0,chassis=5",
            "-device", raw and device or device .. ",bootindex=1"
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

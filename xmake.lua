set_project("xCore")
set_xmakever("3.0.0")
set_languages("c++23")
toolchain("xc-llvm")
    set_kind("standalone")
    set_toolset("cc", "clang")
    set_toolset("cxx", "clang++")
    set_toolset("as", "clang")
    set_toolset("ld", "ld.lld")
    set_toolset("ar", "llvm-ar")
toolchain_end()
set_allowedmodes("debug", "release")
set_defaultmode("debug")
set_targetdir("build/$(mode)")
set_warnings("all", "extra", "error")
add_includedirs("include")
if is_mode("debug") then
    set_symbols("debug")
    set_optimize("fast")
else
    set_optimize("faster")
end

local function host_tool(name, source)
    target(name)
        set_toolchains("clang")
        set_default(false)
        set_kind("binary")
        add_files(source)
        add_ldflags("-fuse-ld=lld", {force = true})
end

local function freestanding(name, triple)
    target(name)
        set_toolchains("xc-llvm")
        set_default(false)
        set_kind("binary")
        add_files("common/memory.cpp")
        add_cxxflags("--target=" .. triple, "-ffreestanding", "-fno-exceptions",
                     "-fno-rtti", "-fno-stack-protector", "-mno-red-zone",
                     "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
                     "-ffunction-sections", "-fdata-sections", "-nostdinc++",
                     {force = true})
        add_asflags("--target=" .. triple, {force = true})
end

local function elf(name, script)
    freestanding(name, "x86_64-unknown-none-elf")
        set_filename(name .. ".elf")
        set_toolset("ld", "ld.lld")
        add_cxxflags("-fno-pic", "-fno-pie", {force = true})
        add_ldflags("-T" .. script, "--gc-sections", "-z", "max-page-size=4096",
                    "--build-id=none", {force = true})
        add_extrafiles(script)
end

host_tool("mkimage", "tools/image.cpp")
    add_includedirs("boot/uefi")
target_end()

freestanding("uefi", "x86_64-pc-windows-msvc")
    set_filename("BOOTX64.EFI")
    add_files("boot/uefi/*.cpp", "boot/uefi/*.S")
    add_cxxflags("-mno-stack-arg-probe", "-mgeneral-regs-only", {force = true})
    set_toolset("ld", "lld-link")
    add_ldflags("/subsystem:efi_application", "/entry:efi_main", "/nodefaultlib",
                "/machine:x64", "/timestamp:0", "/opt:ref",
                "/alternatename:xc_payload=empty_payload", {force = true})
target_end()

elf("kernel", "kernel/arch/x86_64/kernel.ld")
    add_files("kernel/*.cpp", "kernel/arch/x86_64/*.cpp", "kernel/arch/x86_64/*.S")
    add_includedirs("kernel")
    add_cxxflags("-mcmodel=kernel", "-mgeneral-regs-only", {force = true})
target_end()

host_tool("contracts", "tests/contracts.cpp")
    add_includedirs("boot/uefi")
    add_tests("boot")
target_end()


target("image")
    set_kind("phony")
    add_deps("kernel", "uefi", "mkimage")
    on_build(function (target)
        local args = {path.join(target:targetdir(), "xcore.img"),
                      target:dep("uefi"):targetfile(), target:dep("kernel"):targetfile(),
                      "boot/xcore.cfg"}
        os.vrunv(target:dep("mkimage"):targetfile(), args)
        local dir = path.absolute(target:targetdir())
        os.vrunv("clang", {"--target=x86_64-pc-windows-msvc", "-c", path.absolute("boot/embedded.S"),
                          "-o", "embedded.obj"}, {curdir = dir})
        local out = path.join(dir, "xcore.efi")
        local link = {"/subsystem:efi_application", "/entry:efi_main", "/nodefaultlib",
                      "/machine:x64", "/timestamp:0", "/opt:ref", "/out:" .. out,
                      path.join(dir, "embedded.obj")}
        table.join2(link, target:dep("uefi"):objectfiles())
        os.vrunv("lld-link", link)
        os.mkdir(path.join(dir, "esp/EFI/BOOT"))
        os.cp(out, path.join(dir, "esp/EFI/BOOT/BOOTX64.EFI"))
    end)
    on_run(function (target)
        import("tools.run", {rootdir = os.projectdir()})(target, false)
    end)
target_end()

target("efi")
    set_default(false)
    set_kind("phony")
    add_deps("image")
    on_run(function (target)
        import("tools.run", {rootdir = os.projectdir()})(target, true)
    end)
target_end()

set_project("xCore")
set_version("0.2.0")
set_xmakever("3.0.0")
set_languages("c++26")
add_cxxflags("-fcoro-aligned-allocation", {force = true})
toolchain("xc-llvm")
    set_kind("standalone")
    set_toolset("cc", "clang")
    set_toolset("cxx", "clang++")
    set_toolset("as", "clang")
    set_toolset("ld", "ld@ld.lld")
    set_toolset("sh", "clang++")
    -- The bare-metal driver defaults to static linking. Select shared
    -- mode in LLD before xmake supplies the inherited library arguments.
    add_shflags("--target=x86_64-unknown-none-elf", "-nostdlib", "-fuse-ld=lld",
                "-Qunused-arguments", "-Wl,-shared,-Bdynamic")
    set_toolset("ar", "llvm-ar")
    on_load(function (tc)
        -- Apply to ELF links before exported dependency flags.
        tc:add("ld.ldflags", "--as-needed")
    end)
toolchain_end()
set_allowedmodes("debug", "release")
set_defaultmode("debug")

option("llvm_runtimes")
    set_default(false)
    set_showmenu(true)
    set_description("Build hosted C++ with staged LLVM sources (scripts/llvm_sources.py)")
option_end()

option("log_level")
    set_default("default")
    set_showmenu(true)
    set_description("Minimum log level (default uses Verbose in debug and Info in release)")
    set_values("default", "Verbose", "Debug", "Info", "Warning", "Error", "Fatal", "Off")
option_end()

local log_level = get_config("log_level") or "default"
if log_level == "default" then
    log_level = is_mode("debug") and "Verbose" or "Info"
end
add_defines("XCORE_LOG_LEVEL=" .. log_level)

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

local with_llvm = has_config("llvm_runtimes")
local sysroot_name = with_llvm and "sysroot-llvm" or "sysroot"
local sysroot = "build/$(mode)/" .. sysroot_name

local function hosted_headers()
    add_defines("__XC_LLVM_RUNTIMES")
    add_cxxflags("-nostdinc++", "-isystem" .. sysroot .. "/include/c++/v1", {force = true})
    add_cxflags("--sysroot=" .. sysroot, "-idirafter" .. sysroot .. "/include", {force = true})
end

local function native(name, triple, hosted)
    target(name)
        set_toolchains("xc-llvm")
        set_default(false)
        set_kind("binary")
        add_cxxflags("--target=" .. triple, "-fno-stack-protector", "-mno-red-zone",
                     "-ffunction-sections", "-fdata-sections", {force = true})
        if hosted and with_llvm then
            hosted_headers()
            add_cxxflags("-fexceptions", "-frtti", "-funwind-tables", {force = true})
        else
            add_cxxflags("-fno-exceptions", "-fno-rtti", "-fno-unwind-tables",
                         "-fno-asynchronous-unwind-tables", {force = true})
        end
        if hosted then
            add_cxxflags("-include", "xc/libcxx.h", {force = true})
        else
            add_cxxflags("-ffreestanding", {force = true})
            if triple == "x86_64-unknown-none-elf" then
                add_cxxflags("-include", "xc/freestanding.hpp", {force = true})
            else
                add_cxxflags("-nostdinc++", {force = true})
            end
        end
        add_asflags("--target=" .. triple, {force = true})
end

local function elf(name, script, hosted)
    native(name, "x86_64-unknown-none-elf", hosted)
        set_filename(name .. ".elf")
        set_toolset("ld", "ld@ld.lld")
        add_ldflags("--gc-sections", "-zmax-page-size=4096", "-znoexecstack",
                    "-zrelro", "--build-id=none", {force = true})
        if script then
            add_cxxflags("-fno-pic", "-fno-pie", {force = true})
            add_files(script)
        elseif is_mode("release") then
            -- Every user image lives in the resident boot archive.
            -- Keep dynamic linking metadata and omit local symbol tables.
            set_strip("all")
        end
end

host_tool("mkimage", "tools/image.cpp")
    add_includedirs("boot/uefi")
target_end()

host_tool("descriptor-contracts", "tests/host/descriptors.cpp")
    add_includedirs("user")
    add_tests("descriptors")
target_end()

host_tool("contracts", "tests/host/contracts.cpp")
    add_includedirs("boot/uefi")
    add_tests("boot")
target_end()

host_tool("topology-contracts", "tests/host/topology.cpp")
    add_includedirs("kernel")
    add_files("kernel/arch/x86_64/acpi.cpp")
    add_tests("xapic")
target_end()

host_tool("service-contracts", "tests/host/services.cpp")
    add_files("tests/host/recovery.cpp")
    add_includedirs("user")
    add_tests("services")
target_end()

host_tool("block-contracts", "tests/host/block.cpp")
    add_includedirs("user")
    add_tests("virtio")
target_end()

-- Share the verified source between the freestanding issuer and host
-- contracts. No host library or generated verifier enters the guest.
target("monocypher-sources")
    set_kind("phony")
    set_policy("build.fence", true)
    set_default(false)
    on_build(function ()
        os.vrunv("python3", {"scripts/monocypher.py", "--download"})
    end)
target_end()

local function account_engine(guest)
    local source = ".cache/upstream/monocypher-4.0.3/src"
    add_deps("monocypher-sources")
    add_files(source .. "/monocypher.c", {always_added = true})
    add_includedirs("user", source)
    add_cflags("-std=c17", {force = true})
    if guest then
        add_cflags("--target=x86_64-unknown-none-elf", "-fpie", "-ffreestanding",
                   "-fno-stack-protector", "-mno-red-zone", "-ffunction-sections",
                   "-fdata-sections", {force = true})
    end
    add_files("user/services/identity/accounts.cpp", "user/services/identity/password.cpp")
end

host_tool("session-contracts", "tests/host/sessions.cpp")
    add_includedirs("user")
    add_tests("sessions")
target_end()

host_tool("account-contracts", "tests/host/accounts.cpp")
    account_engine(false)
    add_tests("accounts")
target_end()

-- File enumeration can depend on checkout order. Keep the link and
-- archive member order stable when a target draws from a directory.
local function ordered_sources(pattern)
    local sources = os.files(pattern)
    table.sort(sources)
    return sources
end

local ext2_volume = {"user/services/ext2/blocks.cpp", "user/services/ext2/directory.cpp",
                      "user/services/ext2/disk.cpp", "user/services/ext2/disk_alloc.cpp",
                      "user/services/ext2/inode.cpp"}
host_tool("ext2-volume", "tests/host/ext2_volume.cpp")
    add_includedirs("user")
    add_files(table.unpack(ext2_volume))
    add_tests("volume")
target_end()

host_tool("ext2-catalog", "tests/host/ext2_catalog.cpp")
    add_includedirs("user")
    add_files(table.unpack(ext2_volume))
    add_files("user/services/ext2/catalog.cpp", "tests/host/sparse.cpp")
    add_tests("leases")
target_end()

host_tool("ext2-namespace", "tests/host/ext2_namespace.cpp")
    add_includedirs("user")
    add_files(table.unpack(ext2_volume))
    add_files("user/services/ext2/catalog.cpp", "tests/host/sparse.cpp")
    add_files(table.unpack(ordered_sources("user/services/ext2/namespace*.cpp")))
    add_tests("paths")
target_end()

local fat_engine = ordered_sources("user/services/fat32/*.cpp|fat32.cpp")
host_tool("fat32-contracts", "tests/host/fat32.cpp")
    add_includedirs("user")
    add_files(table.unpack(fat_engine))
    add_files("tests/host/sparse.cpp")
    add_tests("volume")
target_end()

host_tool("tmpfs-contracts", "tests/host/tmpfs.cpp")
    add_files("tests/host/sparse.cpp")
    add_includedirs("user")
    add_tests("publication")
target_end()

host_tool("task-contracts", "tests/host/tasks.cpp")
    add_tests("coroutines")
target_end()

host_tool("job-contracts", "tests/host/jobs.cpp")
    add_includedirs("user")
    add_tests("foreground")
target_end()

host_tool("runtime-contracts", "tests/host/runtime.cpp")
    add_tests("elf")
target_end()

host_tool("serial-contracts", "tests/host/serial.cpp")
    add_includedirs("user")
    add_tests("uart")
target_end()

host_tool("ipc-contracts", "tests/host/ipc.cpp")
    add_includedirs("kernel")
    add_files("kernel/ipc/ipc.cpp", "kernel/cap/objects.cpp", "kernel/cap/table.cpp",
              "kernel/cap/leases.cpp",
              "kernel/vm/region.cpp", "kernel/device/devices.cpp", "tests/host/devices.cpp")
    add_files("tests/host/boot.cpp")
    add_tests("ipc")
target_end()

host_tool("registry-contracts", "tests/host/registry.cpp")
    add_includedirs("kernel")
    add_tests("registry")
target_end()

host_tool("local-contracts", "tests/host/local.cpp")
    add_includedirs("kernel")
    add_files("tests/host/boot.cpp")
    add_tests("local")
target_end()

host_tool("quiescence-contracts", "tests/host/quiescence.cpp")
    add_includedirs("kernel")
    add_tests("quiescence")
target_end()

host_tool("shootdown-contracts", "tests/host/shootdown.cpp")
    add_includedirs("kernel")
    add_files("tests/host/boot.cpp")
    add_tests("shootdown")
target_end()

host_tool("ownership", "tests/host/ownership.cpp")
    add_includedirs("kernel")
    add_files("kernel/vm/vm.cpp", "kernel/vm/tables.cpp", "kernel/vm/region.cpp")
    add_files("tests/host/boot.cpp")
    add_tests("rollback")
target_end()

for _, name in ipairs({"kernel", "profile-kernel", "locks-kernel"}) do
    elf(name, "kernel/arch/x86_64/kernel.ld")
        set_policy("build.fence", true)
        -- Keep link order independent of directory enumeration for paired kernel trials.
        add_files("common/memory.cpp", "kernel/main.cpp", "kernel/device/devices.cpp",
                  "kernel/task/loader.cpp", "kernel/task/construct.cpp",
                  "kernel/task/process.cpp", "kernel/vm/frames.cpp",
                  "kernel/diag/contention.cpp", "kernel/diag/trace.cpp", "kernel/vm/residency.cpp",
                  "kernel/vm/vm.cpp", "kernel/sched/scheduler.cpp", "kernel/sched/cpu.cpp",
                  "kernel/sched/context.cpp", "kernel/sched/timer.cpp", "kernel/sched/wait.cpp",
                  "kernel/sched/words.cpp", "kernel/sched/handoff.cpp", "kernel/sched/trap.cpp",
                  "kernel/vm/tables.cpp",
                  "kernel/task/syscall.cpp", "kernel/vm/region.cpp", "kernel/cap/objects.cpp",
                  "kernel/cap/table.cpp", "kernel/cap/leases.cpp",
                  "kernel/ipc/ipc.cpp", "kernel/arch/x86_64/acpi.cpp",
                  "kernel/arch/x86_64/platform.cpp", "kernel/arch/x86_64/log.cpp",
                  "kernel/arch/x86_64/pci/remap.cpp", "kernel/arch/x86_64/pci/bus.cpp",
                  "kernel/arch/x86_64/entry.S", "kernel/arch/x86_64/trampoline.S",
                  "kernel/arch/x86_64/traps.S")
        add_includedirs("kernel")
        add_cxxflags("-mcmodel=kernel", "-mgeneral-regs-only", {force = true})
        if name == "profile-kernel" then
            add_defines("XCORE_PROFILE")
        elseif name == "locks-kernel" then
            add_defines("XCORE_LOCK_PROFILE")
        end
    target_end()
end

-- Both adapters link the same freestanding code with different resource objects.
native("adapter", "x86_64-pc-windows-msvc")
    set_kind("object")
    add_files("common/memory.cpp", "boot/uefi/main.cpp", "boot/uefi/enter.S")
    add_cxxflags("-mno-stack-arg-probe", "-mgeneral-regs-only", {force = true})
target_end()

local function application(name, filename)
    target(name)
        set_default(false)
        set_kind("binary")
        set_filename(filename)
        set_toolchains("xc-llvm")
        set_toolset("ld", "lld-link")
        add_deps("adapter")
        add_asflags("--target=x86_64-pc-windows-msvc", {force = true})
        add_ldflags("/subsystem:efi_application", "/entry:efi_main", "/nodefaultlib",
                    "/machine:x64", "/timestamp:0", "/opt:ref", {force = true})
end

application("uefi", "BOOTX64.EFI")
    add_files("boot/external.S")
target_end()

option("runtime_ubsan")
    set_default(false)
    set_showmenu(true)
    set_description("Trap undefined behavior in the freestanding user runtime")
option_end()

native("runtime", "x86_64-unknown-none-elf")
    set_kind("object")
    if has_config("runtime_ubsan") then
        add_cxxflags("-fsanitize=undefined", "-fsanitize-trap=all", {force = true})
    end
    add_files("common/memory.cpp", "user/runtime/runtime.cpp", "user/runtime/tls.cpp",
              "user/runtime/callbacks.cpp", "user/runtime/heap.cpp")
    add_cxxflags("-fpie", "-ftls-model=local-exec", {force = true})
target_end()

native("native-operators", "x86_64-unknown-none-elf")
    set_kind("object")
    add_files("user/runtime/operators.cpp")
    add_cxxflags("-fpie", "-ftls-model=local-exec", {force = true})
target_end()

-- The staged C library and its adapter share the native runtime objects.
local function crt_object(name, source)
    native(name, "x86_64-unknown-none-elf")
        set_kind("object")
        set_targetdir(sysroot .. "/lib")
        add_files(source)
        add_includedirs("user")
        add_cxxflags("-idirafterlibc/include", {force = true})
        add_cxxflags("-fPIC", {force = true})
        after_build(function (target)
            os.cp(target:objectfiles()[1], path.join(target:targetdir(), target:name() .. ".o"))
        end)
    target_end()
end

crt_object("crt0", "libc/src/start.cpp")
crt_object("crtbegin", "user/runtime/dso.cpp")

native("libc", "x86_64-unknown-none-elf")
    set_kind("static")
    set_basename("c")
    set_targetdir(sysroot .. "/lib")
    set_configdir(sysroot .. "/include")
    add_configfiles("libc/include/(**.h)", {onlycopy = true})
    add_deps("runtime", "crtbegin")
    if with_llvm then
        add_deps("xc-float", "xc-builtins")
        add_defines("__XC_LLVM_RUNTIMES")
    else
        add_deps("native-operators")
    end
    add_files("libc/src/errno.cpp", "libc/src/allocation.cpp", "libc/src/integer.cpp",
              "libc/src/process.cpp", "libc/src/time.cpp", "libc/src/assert.cpp",
              "libc/src/getenv.cpp", "libc/src/environment.cpp")
    for _, group in ipairs({"thread", "io", "stdio"}) do
        add_files(table.unpack(ordered_sources("libc/src/" .. group .. "/*.cpp")))
    end
    add_files("libc/src/ceil.cpp", "libc/src/sysconf.cpp", "libc/src/string.cpp")
    add_files(table.unpack(ordered_sources("libc/src/convert/*.cpp")))
    add_files("libc/src/link.cpp", "libc/src/calendar.cpp",
              "libc/src/search.cpp", "libc/src/locale.cpp", "libc/src/x86_64/jump.S")
    add_includedirs("user")
    add_cxxflags("-idirafterlibc/include", {force = true})
    add_cxxflags("-fpie", "-ftls-model=local-exec", {force = true})
target_end()

local llvm = ".cache/upstream/llvm-project-23.1.7.src"
-- Build target runtime archives from the checked source tree. No host
-- libraries or compiler-driver default linkage enter the guest.
if with_llvm then
    if not os.isfile(llvm .. "/.source-sha256") then
        raise("Run python3 scripts/llvm_sources.py --archive <pinned release tarball> first")
    end

    target("xc-float")
        set_toolchains("xc-llvm")
        set_kind("object")
        set_default(false)
        hosted_headers()
        add_files("libc/src/float.cpp", "libc/src/fixed.cpp", "libc/src/fenv.cpp")
        add_cxxflags("--target=x86_64-unknown-none-elf", "-fno-exceptions", "-fno-rtti",
                     "-fno-stack-protector", "-mno-red-zone", "-ffunction-sections", "-fdata-sections",
                     "-fpie", "-ftls-model=local-exec", "-frounding-math",
                     "-isystem" .. llvm .. "/libc", {force = true})
    target_end()

    target("xc-builtins")
        set_group("upstream")
        set_toolchains("xc-llvm")
        set_default(false)
        set_kind("static")
        set_basename("clang_rt.builtins-x86_64")
        set_targetdir(sysroot .. "/lib")
        set_warnings("none")
        add_cflags("--target=x86_64-unknown-none-elf", "-ffreestanding", "-mno-red-zone",
                   "-fno-stack-protector", "-fpie", "-ffunction-sections", "-fdata-sections",
                   "--sysroot=" .. sysroot, {force = true})
        for _, routine in ipairs({"udivmodti4", "udivti3", "divti3", "umodti3", "modti3",
                                  "divmodti4", "multi3", "muloti4"}) do
            add_files(llvm .. "/compiler-rt/lib/builtins/" .. routine .. ".c")
        end
    target_end()

    local function llvm_library(name, directory, files)
        target(name)
            set_group("upstream")
            set_toolchains("xc-llvm")
            set_default(false)
            set_kind("static")
            set_basename(name:sub(4))
            set_targetdir(sysroot .. "/lib")
            set_warnings("none")
            hosted_headers()
            add_cxflags("--target=x86_64-unknown-none-elf", "-fhosted", "-mno-red-zone",
                        "-fno-stack-protector", "-funwind-tables", "-fpie",
                        "-ftls-model=local-exec", "-ffunction-sections", "-fdata-sections",
                        {force = true})
            add_asflags("--target=x86_64-unknown-none-elf", {force = true})
            add_defines("NDEBUG")
            for _, source in ipairs(files) do
                add_files(llvm .. "/" .. directory .. "/src/" .. source)
            end
    end

    llvm_library("libunwind", "libunwind", {
        "libunwind.cpp", "UnwindLevel1.c", "UnwindLevel1-gcc-ext.c",
        "UnwindRegistersSave.S", "UnwindRegistersRestore.S"
    })
        add_deps("xc-builtins")
        set_configdir(sysroot .. "/include")
        add_configfiles(llvm .. "/libunwind/include/(*.h)", {onlycopy = true})
        add_includedirs(llvm .. "/libunwind/include")
        add_defines("_LIBUNWIND_IS_NATIVE_ONLY", "_LIBUNWIND_USE_DLADDR=0",
                    "_LIBUNWIND_REMEMBER_STACK_ALLOC")
        add_cxxflags("-fno-exceptions", "-fno-rtti", {force = true})
    target_end()

    llvm_library("libc++abi", "libcxxabi", {
        "abort_message.cpp", "cxa_aux_runtime.cpp", "cxa_default_handlers.cpp",
        "cxa_exception.cpp", "cxa_exception_storage.cpp", "cxa_handlers.cpp",
        "cxa_personality.cpp", "cxa_vector.cpp", "cxa_virtual.cpp", "fallback_malloc.cpp",
        "private_typeinfo.cpp", "stdlib_exception.cpp", "stdlib_stdexcept.cpp", "stdlib_typeinfo.cpp"
    })
        add_deps("libunwind")
        add_includedirs(llvm .. "/libcxx/src")
        add_defines("_LIBCXXABI_BUILDING_LIBRARY", "_LIBCPP_ENABLE_CXX17_REMOVED_UNEXPECTED_FUNCTIONS",
                    "LIBCXXABI_NON_DEMANGLING_TERMINATE")
        add_cxxflags("-fexceptions", "-frtti", {force = true})
    target_end()

    native("xc-cxx", "x86_64-unknown-none-elf", true)
        set_kind("object")
        add_files("libc/src/cxx/once.cpp")
        add_cxxflags("-fhosted", "-fpie", "-ftls-model=local-exec", {force = true})
        add_defines("_LIBCPP_BUILDING_LIBRARY")
    target_end()

    llvm_library("libc++", "libcxx", {
        "new.cpp", "new_helpers.cpp", "exception.cpp", "stdexcept.cpp", "verbose_abort.cpp",
        "expected.cpp", "optional.cpp", "variant.cpp", "algorithm.cpp", "any.cpp", "bind.cpp",
        "chrono.cpp", "error_category.cpp", "functional.cpp", "hash.cpp", "memory.cpp",
        "memory_resource.cpp", "system_error.cpp", "vector.cpp", "condition_variable_destructor.cpp",
        "condition_variable.cpp", "future.cpp", "mutex_destructor.cpp", "mutex.cpp", "shared_mutex.cpp",
        "thread.cpp", "string.cpp", "charconv.cpp", "ryu/d2fixed.cpp", "ryu/d2s.cpp", "ryu/f2s.cpp"
    })
        add_deps("libc++abi", "xc-cxx")
        set_configdir(sysroot .. "/include/c++/v1")
        add_configfiles(llvm .. "/libcxx/include/(**)|CMakeLists.txt|*.in|*.modulemap",
                        llvm .. "/libcxxabi/include/(*.h)", "libc/cxx/(*)", {onlycopy = true})
        add_defines("_LIBCPP_BUILDING_LIBRARY", "LIBCXX_BUILDING_LIBCXXABI",
                    "_LIBCPP_HAS_CLOCK_GETTIME")
        add_includedirs(llvm .. "/libcxx/src", llvm .. "/libc")
        add_cxxflags("-include", "xc/libcxx.h", {force = true})
        add_cxxflags("-fexceptions", "-frtti", {force = true})
    target_end()
end

target("sysroot")
    set_kind("phony")
    set_default(false)
    add_deps("libc", "crt0")
    if with_llvm then
        add_deps("libc++")
        set_configdir(sysroot .. "/share/licenses/llvm")
        for _, part in ipairs({"llvm", "compiler-rt", "libc", "libunwind", "libcxxabi", "libcxx"}) do
            add_configfiles(llvm .. "/(" .. part .. "/LICENSE.TXT)", {onlycopy = true})
        end
    end
target_end()

-- An optional audit of an unmodified source release, never a boot dependency.
target("bash-probe")
    set_kind("phony")
    set_default(false)
    add_deps("sysroot")
    on_run(function (target)
        local flags = {"scripts/bash_probe.py",
            "--sysroot", path.absolute(path.join(target:targetdir(), sysroot_name)),
            "--output", path.absolute(path.join(target:targetdir(), "ports")),
            "--target", "x86_64-unknown-none-elf", "--cc", "clang", "--build-cc", "clang",
            "--cflags=-std=gnu17 -O0 -fno-builtin -fno-stack-protector -fpie -ftls-model=local-exec -ffunction-sections -fdata-sections",
            "--ldflags=-nostdlib -fuse-ld=lld -Wl,-pie,--no-dynamic-linker,--gc-sections,-u,_start,-z,relro,-z,max-page-size=4096,-z,noexecstack"}
        local archive = os.getenv("XCORE_BASH_ARCHIVE")
        if archive then
            table.insert(flags, "--archive")
            table.insert(flags, path.absolute(archive))
        end
        os.execv("python3", flags)
    end)
target_end()

local function hosted_program(name, source, library)
    elf(name, nil, true)
        add_deps("libc", "crt0")
        add_files(source)
        add_cflags("--target=x86_64-unknown-none-elf", "-std=c23", "-fno-stack-protector",
                   "-ffunction-sections", "-fdata-sections", {force = true})
        add_cxflags("-fhosted", "-fpie", "-ftls-model=local-exec", {force = true})
        add_ldflags("-pie", "-u", "_start", {force = true})
        if not with_llvm then
            add_cxflags("--sysroot=" .. sysroot, "-idirafter" .. sysroot .. "/include",
                        {force = true})
        elseif source:endswith(".cpp") then
            add_deps("libc++")
            add_ldflags("--eh-frame-hdr", {force = true})
        end
        if library then
            set_policy("build.rpath", false)
            add_deps(library)
            add_cxxflags("-fno-direct-access-external-data", {force = true})
            add_ldflags("--dynamic-linker=/boot/ld-xcore", "--export-dynamic",
                        "--allow-shlib-undefined", "-znow", {force = true})
        else
            add_ldflags("--no-dynamic-linker", {force = true})
        end
    target_end()
end

hosted_program("cmain", "tests/libc/main.c")
hosted_program("cppmain", "tests/libc/main.cpp")
hosted_program("fdtest", "tests/libc/files.cpp")
hosted_program("idtest", "tests/libc/identity.c")
hosted_program("symlinks", "tests/libc/symlinks.c")
for _, name in ipairs({"calendar", "convert", "environment", "locale", "jump", "stdio", "threads"}) do
    hosted_program(name, "tests/libc/" .. name .. ".c")
end

if with_llvm then
    native("thrower", "x86_64-unknown-none-elf", true)
        set_kind("shared")
        add_deps("crtbegin")
        add_files("tests/libc/throw.cpp")
        add_cxxflags("-fhosted", "-fPIC", {force = true})
        add_shflags("-Wl,-soname,libthrower.so",
                    "-Wl,-znow,-zrelro,-znoexecstack,--eh-frame-hdr,--hash-style=gnu", {force = true})
    target_end()

    hosted_program("floats", "tests/libc/floats.c")
    hosted_program("exceptions", "tests/libc/exceptions.cpp")
    hosted_program("threaded", "tests/libc/threaded.cpp")
    hosted_program("hosted", "tests/libc/hosted.cpp")
    hosted_program("cross", "tests/libc/cross.cpp", "thrower")
end

local programs = {}
local function executable(name, mode, ...)
    elf(name)
        add_deps("runtime", "native-operators", "crtbegin")
        add_includedirs("user")
        add_files(...)
        add_cxxflags("-fpie", "-ftls-model=local-exec", {force = true})
        add_ldflags(mode == "pie" and "-pie" or "-static", "--no-dynamic-linker", {force = true})
        if mode == "root" then
            add_ldflags("--entry=_root", {force = true})
        end
    target_end()
end

local function program(source, mode, ...)
    local name = path.filename(source)
    table.insert(programs, name)
    executable(name, mode, "user/" .. source .. ".cpp", ...)
end

local function root(name, source)
    executable(name, "root", "user/init/entry.cpp", source)
end
root("init", "user/init/init.cpp")
root("construction", "tests/qemu/construction.cpp")
executable("adoption", "static", "user/shell/shell.cpp", "tests/qemu/adoption.cpp")
executable("mixed", "pie", "tests/qemu/mixed.cpp")
executable("tmpcheck", "pie", "tests/qemu/tmpcheck.cpp")
executable("ownercheck", "pie", "tests/qemu/ownercheck.cpp")
executable("accesscheck", "pie", "tests/qemu/accesscheck.cpp")
executable("blocktest", "static", "tests/qemu/blocktest.cpp")
executable("storage", "static", "tests/qemu/storage.cpp")
executable("rootio", "pie", "user/bench/storage.cpp")
table.insert(programs, "init")
program("supervisor/manager")
program("services/serial/serial")
local backing = "user/services/files/backing.cpp"
program("services/tmpfs/tmpfs", "pie", backing)
program("services/block/block", "pie")
local transport = "user/services/files/transport.cpp"
executable("fat32", "pie", "user/services/fat32/fat32.cpp", backing, transport,
           table.unpack(fat_engine))
program("services/ext2/ext2", "pie", backing, transport,
        table.unpack(ordered_sources("user/services/ext2/*.cpp|ext2.cpp")))
local account_store = "user/services/identity/store.cpp"
program("services/identity/identity", "pie", account_store)
target("identity")
    account_engine(true)
target_end()

-- LLD wraps only store::save(const Accounts &) in this private image.
executable("commitcheck", "pie", "user/services/identity/identity.cpp", account_store,
           "tests/qemu/commitcheck.cpp")
target("commitcheck")
    local symbol = "_ZN8services8identity5store4saveERKNS0_8AccountsE"
    add_defines('XCORE_SAVE_SYMBOL="' .. symbol .. '"')
    add_ldflags("--wrap=" .. symbol, {force = true})
    account_engine(true)
target_end()
executable("echod", "static", "user/services/echo.cpp")
table.insert(programs, "echod")
program("services/rtc/rtc")
program("shell/shell")
for _, source in ipairs(ordered_sources("user/coreutils/**.cpp")) do
    local name = path.basename(source)
    executable(name, "pie", source)
    table.insert(programs, name)
end
program("demo/hello")
program("demo/spin")
program("demo/fault")
program("services/probe", "pie")
program("tests/selftest", "pie")
program("tests/vmtest", "pie")
program("tests/forktest", "pie")
program("tests/smp", "pie")
program("bench/bench", "pie")
program("bench/sysbench", "pie")
program("tests/cpustate", "pie")
program("bench/vm/parallel", "pie")
program("tests/waittest", "pie")
program("bench/vm/vmparallel", "pie")
program("bench/ipc/streams", "pie")
program("bench/ipc/contend", "pie")
program("bench/sched/dispatch", "pie")
program("bench/sched/deadlines", "pie")
program("bench/sched/relays", "pie")
program("bench/sched/waitset", "pie")
program("tests/retire", "pie")
program("bench/vm/aliases", "pie")
program("bench/vm/sparse", "pie")
program("bench/vm/targets", "pie")
program("bench/ipc/channels", "pie")

table.insert(programs, "ld-xcore")
elf("ld-xcore")
    add_files("common/memory.cpp", "user/linker/relocate.cpp", "user/linker/object.cpp",
              "user/linker/main.cpp")
    add_cxxflags("-fpie", {force = true})
    add_ldflags("-pie", "--no-dynamic-linker", {force = true})
target_end()

local function library(name, tls, hash)
    table.insert(programs, name)
    native(name, "x86_64-unknown-none-elf")
        set_kind("shared")
        if is_mode("release") then
            set_strip("all")
        end
        add_deps("crtbegin")
        add_files("user/demo/" .. name .. ".cpp")
        add_cxxflags("-fPIC", "-ftls-model=" .. tls, {force = true})
        add_shflags("-Wl,-soname,lib" .. name .. ".so",
                    "-Wl,-znow,-zrelro,-znoexecstack,--hash-style=" .. hash, {force = true})
end

library("seed", "global-dynamic", "gnu")
target_end()
library("chain", "initial-exec", "sysv")
    add_deps("seed")
target_end()

table.insert(programs, "dynamic")
elf("dynamic")
    set_policy("build.rpath", false)
    add_deps("runtime", "native-operators", "crtbegin", "chain")
    add_includedirs("user")
    add_files("user/demo/dynamic.cpp")
    add_cxxflags("-fpie", "-fno-direct-access-external-data", {force = true})
    add_ldflags("-pie", "--dynamic-linker=/boot/ld-xcore", "--export-dynamic",
                "--allow-shlib-undefined", "-znow", {force = true})
target_end()

program("bench/ipc/interference", "pie")
program("bench/ipc/holdout", "pie")
program("bench/tls", "pie")
program("bench/sched/lifegroup", "pie")
program("bench/heapbench", "pie")
program("bench/ipc/asyncbench", "pie")
program("tests/population", "pie")

target("services")
    set_default(false)
    set_kind("binary")
    set_filename("services.bin")
    add_deps("mkimage", {inherit = false})
    on_link("tools.package")
target_end()

target("archive")
    set_default(false)
    set_kind("binary")
    set_filename("boot.xar")
    set_policy("build.fence", true)
    add_deps("mkimage", "services", programs, {inherit = false})
    set_values("programs", programs)
    on_link("tools.package")
target_end()

-- Clang's assembler omits .incbin inputs from its generated dependency file.
rule("xcore.payload")
    on_buildcmd_file(function (target, batch, source, opt)
        local object = target:objectfile(source)
        table.insert(target:objectfiles(), object)
        batch:show_progress(opt.progress, "embedding %s", source)
        batch:compile(source, object)
        batch:add_depfiles(source, "boot/xcore.cfg", target:dep("kernel"):targetfile(),
                           target:dep("archive"):targetfile())
        batch:set_depmtime(os.mtime(object))
        batch:set_depcache(target:dependfile(object))
    end)
rule_end()

application("efi", "xcore.efi")
    add_deps("kernel", "archive")
    add_asflags("-Wa,-I$(builddir)/$(mode)", {force = true})
    add_files("boot/embedded.S", {rules = {"xcore.payload", override = true}})
    on_run("tools.run")
target_end()

target("image")
    set_default(false)
    set_kind("binary")
    set_filename("xcore.img")
    add_deps("kernel", "uefi", "mkimage", "archive")
    on_link("tools.package")
    on_run("tools.run")
target_end()

-- An exportable system disk. Rebuilds update the ESP and retain root data.
target("disk")
    set_default(false)
    set_kind("phony")
    add_deps("image")
    on_build(function (target)
        os.vrunv("python3", {"scripts/system_disk.py", path.join(target:targetdir(), "system.img"),
                             "--esp", target:dep("image"):targetfile()})
    end)
target_end()

target("xcore")
    set_kind("phony")
    add_deps("image", "efi")
    on_run("tools.run")
target_end()

host_tool("system", "tests/qemu/system.cpp")
    add_deps("image", "efi", "construction", "adoption", "mixed", "tmpcheck", "cmain", "cppmain",
             "blocktest", "storage", "rootio", "fat32", "ownercheck", "accesscheck", "commitcheck",
             "fdtest", "idtest", "symlinks", "calendar", "convert", "environment", "locale", "jump", "stdio", "threads",
             {inherit = false})
    if with_llvm then
        add_defines("XCORE_LLVM_RUNTIMES")
        add_deps("floats", "exceptions", "cross", "threaded", "hosted", {inherit = false})
    end
    add_tests("block", {runargs = {"block", "2"}})
    add_tests("storage", {runargs = {"storage", "4"}})
    add_tests("root", {runargs = {"root", "4"}})
    add_tests("rootio", {runargs = {"rootio", "4"}})
    add_tests("identity", {runargs = {"identity", "2"}})
    add_tests("libc", {runargs = {"libc", "4"}})
    add_tests("mixed", {runargs = {"mixed", "4"}})
    add_tests("adoption", {runargs = {"adoption", "4"}})
    add_tests("construction", {runargs = {"construction", "2"}})
    add_tests("volume", {runargs = {"volume", "2"}})
    add_tests("efi", {runargs = {"efi", "4"}})
    add_tests("smp", {runargs = {"smp", "8"}})
    add_tests("topology", {runargs = {"topology", "9"}})
    add_tests("wide", {runargs = {"wide", "65", "512M"}})
    add_tests("ram", {runargs = {"ram", "2", "5G"}})
    add_tests("loader", {runargs = {"loader", "2"}})
    add_tests("services", {runargs = {"services", "2"}})
    add_tests("requests", {runargs = {"requests", "4"}})
    add_tests("population", {runargs = {"population", "4"}})
    before_test("tools.run")
    after_clean(function (target)
        os.rm(path.join(target:targetdir(), "checks"))
    end)
target_end()

local function benchmark(name, source)
    host_tool(name .. "-bench", "bench/" .. source .. ".cpp")
        add_cxxflags("-fno-vectorize", "-fno-slp-vectorize", {force = true})
        add_includedirs("kernel")
        add_tests(path.filename(source))
    target_end()
end
benchmark("index", "indexes")
benchmark("scheduler", "scheduler")
benchmark("pages", "pages")
benchmark("vacancies", "vacancies")
benchmark("growth", "growth")
target("growth-bench")
    -- Task reclamation destroys the process handle table.
    add_files("kernel/cap/table.cpp")
target_end()
benchmark("waits", "sched/waits")

host_tool("placement-bench", "bench/sched/placement.cpp")
target_end()

host_tool("supervisor-bench", "bench/services.cpp")
    add_includedirs("user")
target_end()

host_tool("frames-bench", "bench/frames.cpp")
    add_includedirs("kernel")
    add_tests("frames")
target_end()

host_tool("scaling", "bench/scaling.cpp")
    add_deps("image", {inherit = false})
    on_run("tools.run")
target_end()

for _, name in ipairs({"profile", "locks"}) do
    host_tool(name, "bench/" .. name .. ".cpp")
        add_deps(name .. "-kernel", "mkimage", "uefi", "archive", {inherit = false})
        if name == "locks" then
            add_tests("overlap", {runargs = {"overlap", "4"}})
            before_test("tools.run")
        end
        on_run("tools.run")
    target_end()
end

task("lint")
    set_menu {usage = "xmake lint", description = "Check formatting and run clang-tidy.", options = {}}
    on_run(function ()
        import("lib.detect.find_tool")
        assert(find_tool("clang-tidy") and find_tool("clang-format"), "LLVM tools required")
        local files = {}
        for _, dir in ipairs({"boot", "common", "include", "kernel", "libc", "tests", "tools", "user", "bench"}) do
            table.join2(files, os.files(dir .. "/**.cpp"), os.files(dir .. "/**.hpp"),
                        os.files(dir .. "/**.c"), os.files(dir .. "/**.h"))
        end
        os.vrunv("clang-format", table.join({"--dry-run", "--Werror"}, files))
        os.vrunv("clang-tidy", {"--verify-config", "--config-file=.clang-tidy"})
        import("core.project.config")
        import("core.project.project")
        config.load()
        local sources = {}
        for _, target in ipairs(project.ordertargets()) do
            if target:get("group") ~= "upstream" then
                for _, file in ipairs(target:sourcefiles()) do
                    if file:endswith(".cpp") or file:endswith(".c") then
                        table.insert(sources, file)
                    end
                end
            end
        end
        -- clang-tidy already visits every command for a given source.
        os.execv(os.programfile(), {"check", "-P", os.projectdir(), "clang.tidy", "--quiet",
            "--configfile=.clang-tidy", "--files=" .. table.concat(table.unique(sources), path.envsep())})
    end)
task_end()

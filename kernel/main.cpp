#include "task/process.hpp"
#include "vm/vm.hpp"
#include "arch/x86_64/platform.hpp"
#include <xc/boot/protocol.hpp>
#include <xc/boot/archive.hpp>
#include "log.hpp"
#include "arch/x86_64/instructions.hpp"

using namespace kernel;

extern "C" [[noreturn]] void kernel_main(const xc::boot::Info *info) {
    if (!info->valid(reinterpret_cast<xc::u64>(info) - xc::boot::direct_base,
                     vm::direct<xc::boot::Range>(info->inventory.start)))
        panic("invalid XCBP handoff");
    log("xCore: XCBP accepted, ranges=");
    hex(info->count);
    log(" root=");
    hex(info->page_table);
    log("\n");
    vm::initialize(*info);
    arch::initialize(*info, vm::kernel_root());
    if (arch::cpu_count() > arch::max_cpus)
        panic("CPU topology exceeds scheduler capacity");
    vm::initialize_cpus(arch::cpu_count());
    contention::begin();
    bootstrap(*info);
    arch::start();
}

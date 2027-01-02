#include "task/process.hpp"
#include "vm/vm.hpp"
#include "arch/x86_64/platform.hpp"
#include <xc/boot/protocol.hpp>
#include "diag/print.hpp"
#include "arch/x86_64/instructions.hpp"

using namespace kernel;

extern "C" [[noreturn]] void kernel_main(const xc::boot::Info *info) {
    if (!info->valid(reinterpret_cast<xc::u64>(info) - xc::boot::direct_base,
                     vm::direct<xc::boot::Range>(info->inventory.start)))
        panic("invalid XCBP handoff");
    XC_LOG(Debug, debugcon, "xCore: XCBP accepted, ranges={:#x} root={:#x}", info->count,
           info->page_table);
    vm::initialize(*info);
    arch::initialize(*info, vm::kernel_root());
    if (arch::cpu_count() > cpu_id_count)
        panic("logical CPU ID space exhausted");
    vm::initialize_cpus(arch::cpu_count());
    arch::initialize_isolation(*info);
    contention::begin();
    bootstrap(*info);
    arch::start();
}

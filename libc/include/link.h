#pragma once
#include <elf.h>
#include <stddef.h>
#include <xc/cdefs.h>

#define ElfW(name) Elf64_##name

struct dl_phdr_info {
    Elf64_Addr dlpi_addr;
    const char *dlpi_name;
    const Elf64_Phdr *dlpi_phdr;
    Elf64_Half dlpi_phnum;
};

__XC_BEGIN_DECLS
int dl_iterate_phdr(int (*visit)(struct dl_phdr_info *, size_t, void *), void *context);
__XC_END_DECLS

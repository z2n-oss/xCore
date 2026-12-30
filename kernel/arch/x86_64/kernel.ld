OUTPUT_FORMAT(elf64-x86-64)
ENTRY(kernel_entry)
PHDRS {
    text PT_LOAD FLAGS(5);
    ro PT_LOAD FLAGS(4);
    data PT_LOAD FLAGS(6);
}
SECTIONS {
    . = 0xffffffff80000000;
    .text : { KEEP(*(.text.entry)) *(.text .text.*) } :text
    .rodata ALIGN(4096) : { *(.rodata .rodata.*) } :ro
    .data ALIGN(4096) : { *(.data .data.*) } :data
    .bss ALIGN(4096) (NOLOAD) : { *(.bss .bss.*) *(COMMON) } :data
    .init_array : { KEEP(*(.init_array*)) } :data
    ASSERT(SIZEOF(.init_array) == 0, "kernel globals must be constant-initialized")
    /DISCARD/ : { *(.comment .note* .eh_frame* .llvm_addrsig) }
}

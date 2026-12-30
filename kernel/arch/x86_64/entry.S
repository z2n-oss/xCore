.section .text.entry,"ax"
.globl kernel_entry
kernel_entry:
    cli
    cld
    leaq boot_stack_top(%rip), %rsp
    xorq %rbp, %rbp
    call kernel_main
    ud2

.section .bss
.balign 4096
boot_stack:
    .skip 32768
boot_stack_top:

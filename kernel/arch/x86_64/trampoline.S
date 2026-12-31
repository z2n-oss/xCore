# This page is copied below 1 MiB once, then patched for each AP in turn.
.section .rodata.ap,"a"
.balign 16
.globl ap_start, ap_long, ap_gdt, ap_params, ap_end
.code16
ap_start:
    cli
    cld
    movw %cs, %ax
    movw %ax, %ds
    lgdtl (ap_params + 10 - ap_start)
    movl $0x620, %eax
    movl %eax, %cr4
    movl (ap_params - ap_start), %eax
    movl %eax, %cr3
    movl $0xc0000080, %ecx
    rdmsr
    orl $0x900, %eax
    wrmsr
    movl $0x80010033, %eax
    movl %eax, %cr0
    ljmpl *(ap_params + 4 - ap_start)

.code64
ap_long:
    movw $0x10, %ax
    movw %ax, %ss
    movw %ax, %ds
    movw %ax, %es
    movq ap_params+16(%rip), %rsp
    movq ap_params+32(%rip), %rax
    movzwl ap_params+40(%rip), %edi
    xorq %rbp, %rbp
    # The high entry is present in both roots. Do not touch the
    # per-CPU stack until its permanent mapping becomes visible.
    jmp *ap_params+24(%rip)
.balign 8
ap_gdt:
    .quad 0
    .quad 0x00af9a000000ffff
    .quad 0x00cf92000000ffff
ap_params:
    .long 0    # PML4
    .long 0    # linear long-mode entry
    .word 8
    .word 23
    .long 0    # GDT
    .quad 0    # stack top
    .quad 0    # high-half entry
    .quad 0    # supervisor PML4
    .word 0    # logical CPU index
    .word 0
    .long 0
ap_end:

.text
.globl ap_enter
ap_enter:
    movq %rax, %cr3
    call ap_main
    ud2

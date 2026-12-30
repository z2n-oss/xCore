# Microsoft x64 arguments: CR3, entry point, direct-mapped boot record.
.text
.globl enter_kernel
enter_kernel:
    cli
    cld
    movq %rcx, %r9
    movq %rdx, %r10
    movq %r8, %rdi
    movl $0xc0000080, %ecx
    rdmsr
    orl $(1 << 11), %eax
    wrmsr
    movq %cr4, %rax
    andq $~(1 << 7), %rax
    movq %rax, %cr4
    movq %r9, %cr3
    movq %cr0, %rax
    orq $(1 << 16), %rax
    movq %rax, %cr0
    jmp *%r10

.section .rdata,"dr"
.balign 8
.globl empty_payload
empty_payload:
    .zero 48

# All entry paths produce arch::Frame. Kernel execution is non-preemptible.
.text
.globl load_gdt
load_gdt:
    lgdt (%rdi)
    pushq $8
    leaq 1f(%rip), %rax
    pushq %rax
    lretq
1:  movw $16, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    xorl %eax, %eax
    movw %ax, %fs
    movw %ax, %gs
    movw $40, %ax
    ltr %ax
    ret

.altmacro
.macro VECTOR n
isr_\n:
.if (\n != 8) && ((\n < 10) || (\n > 14)) && (\n != 17) && (\n != 21) && (\n != 29) && (\n != 30)
    pushq $0
.endif
    pushq $\n
    jmp interrupt
.pushsection .rodata.isr,"a"
    .quad isr_\n
.popsection
.endm
.pushsection .rodata.isr,"a"
.globl isr_table
isr_table:
.popsection
.set i, 0
.rept 256
    VECTOR %i
    .set i, i+1
.endr

.globl syscall_entry
syscall_entry:
    swapgs
    movq %rsp, %gs:8
    movq %gs:0, %rsp
    pushq $27
    pushq %gs:8
    pushq %r11
    pushq $35
    pushq %rcx
    pushq $0
    pushq $256
    jmp save_frame

interrupt:
    testb $3, 24(%rsp)
    jz save_frame
    swapgs
save_frame:
    cld
    pushq %rax
    pushq %rcx
    pushq %rdx
    pushq %rbx
    pushq %rbp
    pushq %rsi
    pushq %rdi
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, %rdi
    andq $-16, %rsp
    call handle_trap
    ud2

.macro RESTORE_REGISTERS
    movq %rdi, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rbx
    popq %rdx
    popq %rcx
    popq %rax
.endm

# Frame::can_sysret verified the return address, stack and flags before
# selecting this path. No kernel memory is touched after restoring RSP.
.globl resume_call
resume_call:
    RESTORE_REGISTERS
    movq 40(%rsp), %rsp
    swapgs
    sysretq

.globl resume_user
resume_user:
    RESTORE_REGISTERS
    addq $16, %rsp
    swapgs
    iretq

.globl idle
idle:
    movq %gs:0, %rsp
    sti
    hlt
    cli
    ud2

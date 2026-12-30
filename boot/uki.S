# UKI-compatible section names. The embedded kernel is xCore ELF64 and the
# initial RAM image is XCAR. Only the xCore stub interprets these resources.
.section .linux,"dr"
.balign 8
kernel:
.incbin "kernel.elf"
kernel_end:

.section .initrd,"dr"
.balign 8
archive:
.incbin "boot.xar"
archive_end:

.section .osrel,"dr"
.asciz "NAME=xCore\nID=xcore\nPRETTY_NAME=\"xCore development\"\n"

.section .cmdline,"dr"
command:
.incbin "cmdline"
command_end:
.byte 0

.section .rdata,"dr"
.balign 8
.globl xc_payload
xc_payload:
.quad kernel, kernel_end - kernel
.quad archive, archive_end - archive
.quad command, command_end - command

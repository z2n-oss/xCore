# Standalone xCore EFI application with directly linked boot resources.
.section .xcore,"dr"
.balign 8
kernel:
.incbin "kernel.elf"
kernel_end:

.section .xar,"dr"
.balign 8
archive:
.incbin "boot.xar"
archive_end:

.section .config,"dr"
command:
.incbin "boot/xcore.cfg"
command_end:
.byte 0

.section .rdata,"dr"
.balign 8
.globl xc_payload
xc_payload:
.quad kernel, kernel_end - kernel
.quad archive, archive_end - archive
.quad command, command_end - command

# No linked payload. The UEFI adapter reads XCORE.CFG from its boot volume.
.section .rdata,"dr"
.balign 8
.globl xc_payload
xc_payload:
    .zero 48

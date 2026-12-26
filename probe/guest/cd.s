# 32-bit protected mode, loaded at GPA 0x100000. Tries to turn the caches off
# (CR0.CD), which neither a VM entry nor a VM exit would undo.
    .section __DATA,__const
    .globl _guest_cd_start, _guest_cd_end
_guest_cd_start:
    .code32
    movl %cr0, %eax
    orl  $0x40000000, %eax
    movl %eax, %cr0
    hlt
_guest_cd_end:

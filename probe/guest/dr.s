# 32-bit protected mode. +0: moves EAX through DR0 into EBX, stores ECX in
# DR6, halts. +10: loads DR1 into EBX, halts.
    .section __DATA,__const
    .globl _guest_dr_start, _guest_dr_end
_guest_dr_start:
    .code32
    movl %eax, %dr0         # 0f 23 c0
    movl %dr0, %ebx         # 0f 21 c3
    movl %ecx, %dr6         # 0f 23 f1
    hlt
    movl %dr1, %ebx         # +10
    hlt
_guest_dr_end:

# 32-bit protected mode. Reads and writes the dword at the address in ESI,
# forever: it stops only when that access no longer works.
    .section __DATA,__const
    .globl _guest_touchloop_start, _guest_touchloop_end
_guest_touchloop_start:
    .code32
1:  movl (%esi), %eax
    movl %eax, (%esi)
    jmp 1b
_guest_touchloop_end:

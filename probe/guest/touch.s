# 32-bit protected mode. Two entry points on the dword at the address in ESI:
# +0 reads it into EBX and halts; +3 reads it into EBX, stores EDI there, halts.
    .section __DATA,__const
    .globl _guest_touch_start, _guest_touch_end
_guest_touch_start:
    .code32
    movl (%esi), %ebx       # 8b 1e
    hlt                     # f4
    movl (%esi), %ebx
    movl %edi, (%esi)
    hlt
_guest_touch_end:

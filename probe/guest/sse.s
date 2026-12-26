# 32-bit protected mode with CR4.OSFXSR set by the test.
# +0: loads 16 bytes at ESI into XMM3, halts. +8: stores XMM5 at ESI, halts.
    .section __DATA,__const
    .globl _guest_sse_start, _guest_sse_end
    .p2align 4
_guest_sse_start:
    .code32
    movdqu (%esi), %xmm3    # f3 0f 6f 1e
    hlt
    .p2align 3, 0xf4
    movdqu %xmm5, (%esi)
    hlt
_guest_sse_end:

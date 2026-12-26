# 32-bit protected mode, paging off, loaded at GPA 0x100000 with the same page
# as its data. Proves the harness's protected-mode state.
    .section __DATA,__const
    .globl _guest_prot32_start, _guest_prot32_end
_guest_prot32_start:
    .code32
    movl $0x12345678, %eax
    movl %eax, 0x100800
    movl 0x100800, %ebx
    hlt
_guest_prot32_end:

# irq: 32-bit protected mode. +0: enables interrupts and spins. +16: the
# handler the probe's IDT points vector 0x30 at.
# cr8: 64-bit mode. Writes RAX to CR8, reads it back into RBX, halts.
    .section __DATA,__const
    .globl _guest_irq_start, _guest_irq_end, _guest_cr8_start, _guest_cr8_end
    .p2align 4
_guest_irq_start:
    .code32
    sti
    nop
1:  jmp 1b
    .p2align 4, 0xf4
    movl $0xabcd, %ebx
    hlt
_guest_irq_end:
_guest_cr8_start:
    .code64
    movq %rax, %cr8
    movq %cr8, %rbx
    hlt
_guest_cr8_end:

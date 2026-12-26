# Never exits by itself: 16-bit real mode at GPA 0x1000. Only a host
# interrupt or a kick gets the vcpu out.
    .section __DATA,__const
    .globl _guest_spin_start, _guest_spin_end
_guest_spin_start:
    .code16
1:  jmp 1b
_guest_spin_end:

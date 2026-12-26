# The walking skeleton's guest: 16-bit real mode, loaded at GPA 0x1000 and
# entered with CS:IP = 0:0x1000. VM exits are fault-like: the CPU does not
# advance RIP, the client does.
    .section __DATA,__const
    .globl _guest_skeleton_start, _guest_skeleton_end
_guest_skeleton_start:
    .code16
    cpuid                   # exit 10, RIP 0x1000, length 2
    hlt                     # exit 12, RIP 0x1002
    inc %bx                 # no exit: proves registers are loaded and saved
    hlt                     # exit 12, RIP 0x1004
    mov %eax, %cr2          # no exit: CR2 is not a VMCS field
    hlt                     # exit 12, RIP 0x1008
_guest_skeleton_end:

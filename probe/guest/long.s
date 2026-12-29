# 64-bit mode, loaded at GPA 0x4000 under identity paging the probe builds.
# Entry points (offsets fixed by the alignment lines):
#   +0x00  load a 64-bit constant through RAX into R15, halt
#   +0x20  read a quadword through the kernel GS base, then SYSCALL
#   +0x40  where LSTAR points: halt
#   +0x50  RDMSR of the MSR in ECX into RAX, halt
#   +0x60  store RAX in DR0, halt
#   +0x70  WRMSR of EDX:EAX to the MSR in ECX, halt
#   +0x80  return RDTSC in RAX, halt
    .section __DATA,__const
    .globl _guest_long_start, _guest_long_end
    .p2align 6
_guest_long_start:
    .code64
    movabsq $0x1122334455667788, %rax
    movq %rax, %r15
    hlt
    .p2align 5, 0xf4
    swapgs
    movq %gs:0, %rax
    swapgs
    syscall
    ud2
    .p2align 6, 0xf4
    hlt
    .p2align 4, 0xf4
    rdmsr
    shlq $32, %rdx
    orq %rdx, %rax
    hlt
    .p2align 4, 0xf4
    movq %rax, %dr0
    hlt
    .p2align 4, 0xf4
    wrmsr
    hlt
    .p2align 4, 0xf4
    rdtsc
    shlq $32, %rdx
    orq %rdx, %rax
    hlt
_guest_long_end:

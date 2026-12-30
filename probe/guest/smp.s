# 32-bit protected mode helpers for SMP and multi-VM probe tests.
    .section __DATA,__const

# Atomically increments the uint32_t at (%esi), %ecx times, then halts.
    .globl _guest_smp_xadd_start, _guest_smp_xadd_end
_guest_smp_xadd_start:
    .code32
1:  movl $1, %eax
    lock xaddl %eax, (%esi)
    decl %ecx
    jnz 1b
    hlt
_guest_smp_xadd_end:

# Reads TSC and stores the 64-bit value at (%esi) (lo) and 4(%esi) (hi), then halts.
    .globl _guest_smp_rdtsc_start, _guest_smp_rdtsc_end
_guest_smp_rdtsc_start:
    .code32
    rdtsc
    movl %eax, (%esi)
    movl %edx, 4(%esi)
    hlt
_guest_smp_rdtsc_end:

# 32-bit infinite spin loop; exits only on host interrupt or kick.
    .globl _guest_smp_spin_start, _guest_smp_spin_end
_guest_smp_spin_start:
    .code32
1:  jmp 1b
_guest_smp_spin_end:

#include "hvf_int.h"

/* ---- VM entry and exit ------------------------------------------------ */

struct hvf_dtr { uint16_t limit; uint64_t base; } __attribute__((packed));

#define RD_CR(n) static inline uint64_t rd_cr##n(void) { \
    uint64_t v; __asm__ __volatile__("mov %%cr" #n ", %0" : "=r"(v)); return v; }
RD_CR(0) RD_CR(2) RD_CR(3) RD_CR(4)
static inline void wr_cr2(uint64_t v) { __asm__ __volatile__("mov %0, %%cr2" : : "r"(v)); }
static inline void wr_cr0(uint64_t v) { __asm__ __volatile__("mov %0, %%cr0" : : "r"(v)); }
static inline uint64_t rd_cr8(void) { uint64_t v; __asm__ __volatile__("mov %%cr8, %0" : "=r"(v)); return v; }
static inline void wr_cr8(uint64_t v) { __asm__ __volatile__("mov %0, %%cr8" : : "r"(v)); }
#define RW_DR(n) static inline uint64_t rd_dr##n(void) { \
    uint64_t v; __asm__ __volatile__("mov %%dr" #n ", %0" : "=r"(v)); return v; } \
static inline void wr_dr##n(uint64_t v) { __asm__ __volatile__("mov %0, %%dr" #n : : "r"(v)); }
RW_DR(0) RW_DR(1) RW_DR(2) RW_DR(3) RW_DR(6) RW_DR(7)
static inline uint64_t rd_xcr0(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return ((uint64_t)hi << 32) | lo;
}
#define RD_SEG(s) static inline uint16_t rd_##s(void) { \
    uint16_t v; __asm__ __volatile__("movw %%" #s ", %0" : "=r"(v)); return v; }
RD_SEG(cs) RD_SEG(ss) RD_SEG(ds) RD_SEG(es) RD_SEG(fs) RD_SEG(gs)
static inline uint16_t rd_tr(void)   { uint16_t v; __asm__ __volatile__("str %0"  : "=r"(v)); return v; }
static inline uint16_t rd_ldtr(void) { uint16_t v; __asm__ __volatile__("sldt %0" : "=r"(v)); return v; }

/* int hvf_vmx_enter(uint64_t *gpr, int resume)
   gpr is the vcpu's shadow array, indexed by hv_x86_reg_t (slot * 8 below).
   Records the stack pointer and the exit label as the host's RSP and RIP,
   loads the guest's general registers and enters with VMRESUME when resume
   is nonzero, else VMLAUNCH. Returns 0 after a VM exit with the guest's
   registers stored back, 1 if the entry itself failed (VMfail). */
int hvf_vmx_enter(uint64_t *gpr, int resume);
__asm__(
"    .text\n"
"    .globl _hvf_vmx_enter\n"
"    .p2align 4\n"
"_hvf_vmx_enter:\n"
"    pushq %rbp\n"
"    pushq %rbx\n"
"    pushq %r12\n"
"    pushq %r13\n"
"    pushq %r14\n"
"    pushq %r15\n"
"    pushq %rdi\n"                      /* the exit path finds gpr here */
"    movl  $0x6c14, %eax\n"             /* HOST_RSP */
"    vmwrite %rsp, %rax\n"
"    jna   Lhvf_vmx_fail\n"
"    leaq  Lhvf_vmx_exit(%rip), %rcx\n"
"    movl  $0x6c16, %eax\n"             /* HOST_RIP */
"    vmwrite %rcx, %rax\n"
"    jna   Lhvf_vmx_fail\n"
"    testl %esi, %esi\n"
"    jnz   Lhvf_vmx_do_resume\n"
"    movq  16(%rdi), %rax\n"
"    movq  24(%rdi), %rcx\n"
"    movq  32(%rdi), %rdx\n"
"    movq  40(%rdi), %rbx\n"
"    movq  48(%rdi), %rsi\n"
"    movq  72(%rdi), %rbp\n"
"    movq  80(%rdi), %r8\n"
"    movq  88(%rdi), %r9\n"
"    movq  96(%rdi), %r10\n"
"    movq  104(%rdi), %r11\n"
"    movq  112(%rdi), %r12\n"
"    movq  120(%rdi), %r13\n"
"    movq  128(%rdi), %r14\n"
"    movq  136(%rdi), %r15\n"
"    movq  56(%rdi), %rdi\n"
"    vmlaunch\n"
"    jmp   Lhvf_vmx_fail\n"
"Lhvf_vmx_do_resume:\n"
"    movq  16(%rdi), %rax\n"
"    movq  24(%rdi), %rcx\n"
"    movq  32(%rdi), %rdx\n"
"    movq  40(%rdi), %rbx\n"
"    movq  48(%rdi), %rsi\n"
"    movq  72(%rdi), %rbp\n"
"    movq  80(%rdi), %r8\n"
"    movq  88(%rdi), %r9\n"
"    movq  96(%rdi), %r10\n"
"    movq  104(%rdi), %r11\n"
"    movq  112(%rdi), %r12\n"
"    movq  120(%rdi), %r13\n"
"    movq  128(%rdi), %r14\n"
"    movq  136(%rdi), %r15\n"
"    movq  56(%rdi), %rdi\n"
"    vmresume\n"
"Lhvf_vmx_fail:\n"                      /* VMLAUNCH/VMRESUME fell through */
"    popq  %rdi\n"
"    popq  %r15\n"
"    popq  %r14\n"
"    popq  %r13\n"
"    popq  %r12\n"
"    popq  %rbx\n"
"    popq  %rbp\n"
"    movl  $1, %eax\n"
"    ret\n"
"Lhvf_vmx_exit:\n"                      /* VM exit: RSP is HOST_RSP */
"    xchgq %rdi, (%rsp)\n"              /* rdi = gpr, stack top = guest RDI */
"    movq  %rax, 16(%rdi)\n"
"    movq  %rcx, 24(%rdi)\n"
"    movq  %rdx, 32(%rdi)\n"
"    movq  %rbx, 40(%rdi)\n"
"    movq  %rsi, 48(%rdi)\n"
"    movq  %rbp, 72(%rdi)\n"
"    movq  %r8,  80(%rdi)\n"
"    movq  %r9,  88(%rdi)\n"
"    movq  %r10, 96(%rdi)\n"
"    movq  %r11, 104(%rdi)\n"
"    movq  %r12, 112(%rdi)\n"
"    movq  %r13, 120(%rdi)\n"
"    movq  %r14, 128(%rdi)\n"
"    movq  %r15, 136(%rdi)\n"
"    popq  56(%rdi)\n"                  /* guest RDI */
"    popq  %r15\n"
"    popq  %r14\n"
"    popq  %r13\n"
"    popq  %r12\n"
"    popq  %rbx\n"
"    popq  %rbp\n"
"    xorl  %eax, %eax\n"
"    ret\n"
);

/* Caller has the VMCS loaded and interrupts off. Host state is read live on
   every entry: CR3 belongs to the calling task, CR0.TS follows FPU use, and
   the GDT, TSS and GS base are this CPU's. Wrong values here do not fail the
   entry, they reset the machine at the exit. */
static int host_state_write(void) {
    struct hvf_dtr gdtr, idtr;
    uint16_t tr = rd_tr();
    const uint64_t *tss_desc;
    uint64_t tr_base;
    int bad = 0;

    __asm__ __volatile__("sgdt %0" : "=m"(gdtr));
    __asm__ __volatile__("sidt %0" : "=m"(idtr));
    /* In long mode a TSS descriptor is 16 bytes: base 23:0 and 31:24 in the
       first quadword, base 63:32 in the low half of the second. */
    tss_desc = (const uint64_t *)(gdtr.base + (tr & ~7u));
    tr_base = ((tss_desc[0] >> 16) & 0xffffffull)
            | (((tss_desc[0] >> 56) & 0xffull) << 24)
            | ((tss_desc[1] & 0xffffffffull) << 32);

    bad |= vmx_vmwrite(0x6c00, rd_cr0());
    bad |= vmx_vmwrite(0x6c02, rd_cr3());
    bad |= vmx_vmwrite(0x6c04, rd_cr4());
    /* Host selector fields must have RPL 0 and TI 0. */
    bad |= vmx_vmwrite(0x0c00, rd_es() & ~7u);
    bad |= vmx_vmwrite(0x0c02, rd_cs() & ~7u);
    bad |= vmx_vmwrite(0x0c04, rd_ss() & ~7u);
    bad |= vmx_vmwrite(0x0c06, rd_ds() & ~7u);
    bad |= vmx_vmwrite(0x0c08, rd_fs() & ~7u);
    bad |= vmx_vmwrite(0x0c0a, rd_gs() & ~7u);
    bad |= vmx_vmwrite(0x0c0c, tr & ~7u);
    bad |= vmx_vmwrite(0x6c06, hvf_rdmsr(MSR_FS_BASE));
    bad |= vmx_vmwrite(0x6c08, hvf_rdmsr(MSR_GS_BASE));
    bad |= vmx_vmwrite(0x6c0a, tr_base);
    bad |= vmx_vmwrite(0x6c0c, gdtr.base);
    bad |= vmx_vmwrite(0x6c0e, idtr.base);
    bad |= vmx_vmwrite(0x4c00, hvf_rdmsr(MSR_SYSENTER_CS));
    bad |= vmx_vmwrite(0x6c10, hvf_rdmsr(MSR_SYSENTER_ESP));
    bad |= vmx_vmwrite(0x6c12, hvf_rdmsr(MSR_SYSENTER_EIP));
    if (hvf_ctl_has_efer()) bad |= vmx_vmwrite(0x2c02, hvf_rdmsr(MSR_EFER));
    return bad;
}

/* Everything a VM exit loads or resets on the host, read back so a wrong
   host-state field or a forgotten restore is seen here, not as corruption
   later. Taken twice with interrupts off on one CPU: just before entry and
   after the restores. Any difference stops all further entries. */
static const char *const host_item_name[] = {
    "GDTR base", "GDTR limit", "IDTR base", "IDTR limit", "LDTR", "TR",
    "CS", "SS", "DS", "ES", "FS", "GS", "CR0", "CR2", "CR3", "CR4",
    "DR0", "DR1", "DR2", "DR3", "DR6", "DR7", "XCR0", "CR8",
    "EFER", "FS base", "GS base", "KERNEL_GS base",
    "SYSENTER_CS", "SYSENTER_ESP", "SYSENTER_EIP", "STAR", "LSTAR", "CSTAR",
    "FMASK", "TSC_AUX", "DEBUGCTL",
};
/* The items from "EFER" on are MSRs, in this order. */
#define HVF_HOST_FIRST_MSR 24
#define HVF_HOST_CR0 12
#define HVF_HOST_CR8 23
static const uint32_t host_item_msr[] = {
    MSR_EFER, MSR_FS_BASE, MSR_GS_BASE, MSR_KERNEL_GS_BASE,
    MSR_SYSENTER_CS, MSR_SYSENTER_ESP, MSR_SYSENTER_EIP, MSR_STAR, MSR_LSTAR, MSR_CSTAR,
    MSR_FMASK, MSR_TSC_AUX, MSR_DEBUGCTL,
};
#define HVF_NHOST (sizeof(host_item_name) / sizeof(host_item_name[0]))
_Static_assert(HVF_NHOST - HVF_HOST_FIRST_MSR == sizeof(host_item_msr) / sizeof(host_item_msr[0]),
               "host_item_msr must match the tail of host_item_name");
struct host_snap { uint64_t item[HVF_NHOST]; };

static void host_snap_take(struct host_snap *h) {
    struct hvf_dtr gdtr, idtr;
    uint64_t *p = h->item;
    __asm__ __volatile__("sgdt %0" : "=m"(gdtr));
    __asm__ __volatile__("sidt %0" : "=m"(idtr));
    *p++ = gdtr.base; *p++ = gdtr.limit; *p++ = idtr.base; *p++ = idtr.limit;
    *p++ = rd_ldtr(); *p++ = rd_tr();
    *p++ = rd_cs(); *p++ = rd_ss(); *p++ = rd_ds(); *p++ = rd_es();
    *p++ = rd_fs(); *p++ = rd_gs();
    *p++ = rd_cr0(); *p++ = rd_cr2(); *p++ = rd_cr3(); *p++ = rd_cr4();
    *p++ = rd_dr0(); *p++ = rd_dr1(); *p++ = rd_dr2(); *p++ = rd_dr3();
    *p++ = rd_dr6(); *p++ = rd_dr7();
    *p++ = rd_xcr0();
    *p++ = rd_cr8();
    *p++ = hvf_rdmsr(MSR_EFER);
    *p++ = hvf_rdmsr(MSR_FS_BASE); *p++ = hvf_rdmsr(MSR_GS_BASE);
    *p++ = hvf_rdmsr(MSR_KERNEL_GS_BASE);
    *p++ = hvf_rdmsr(MSR_SYSENTER_CS); *p++ = hvf_rdmsr(MSR_SYSENTER_ESP);
    *p++ = hvf_rdmsr(MSR_SYSENTER_EIP);
    *p++ = hvf_rdmsr(MSR_STAR); *p++ = hvf_rdmsr(MSR_LSTAR);
    *p++ = hvf_rdmsr(MSR_CSTAR); *p++ = hvf_rdmsr(MSR_FMASK);
    *p++ = hvf_has_rdtscp() ? hvf_rdmsr(MSR_TSC_AUX) : 0;
    *p++ = hvf_rdmsr(MSR_DEBUGCTL);
}

/* Set when the host did not come back from a VM exit as it went in. */
static int hvf_host_damaged = 0;

/* The limit in the GDT descriptor a selector names; ~0 if it names none. */
static inline uint32_t seg_desc_limit(uint16_t sel) {
    uint32_t lim = 0, s = sel;
    uint8_t ok;
    __asm__ __volatile__("lsl %2, %0; setz %1" : "+r"(lim), "=&q"(ok) : "r"(s) : "cc");
    return ok ? lim : ~0u;
}

/* Per-VM kick flags live in caller-owned arrays (or vm's fallback arrays)
   so a kick needs no lock and cannot touch freed memory. */
void hvf_vmx_vcpu_kick_slot(volatile uint32_t *kick_flag, volatile int *in_run,
                            uint32_t vcpu) {
    if (!kick_flag || vcpu >= HVF_MAX_VCPU) return;
    hvf_count_kick(in_run ? in_run[vcpu] : 0);
    (void)OSCompareAndSwap(0, 1, (volatile UInt32 *)&kick_flag[vcpu]);
}
void hvf_vmx_vcpu_kick(struct hvf_vm *vm, uint32_t vcpu) {
    if (!vm) return;
    hvf_vmx_vcpu_kick_slot(vm->kick_flag, vm->in_run, vcpu);
}
void hvf_kick_reset(struct hvf_vm *vm, uint32_t vcpu) {
    if (!vm || !vm->kick_flag || vcpu >= HVF_MAX_VCPU) return;
    (void)OSCompareAndSwap(1, 0, (volatile UInt32 *)&vm->kick_flag[vcpu]);
}

/* A kick found before the first entry of a run: report what the CPU would
   have reported had a host interrupt arrived as the entry completed. That is
   exit reason 1, and an event that was due to be injected shows up as cut
   short (IDT-vectoring information) and is no longer due (SDM 27.2.4). The
   client reads these through hvf_vmx_vmcs_read. Caller has the VMCS loaded. */
static void synth_host_intr_exit(struct hvf_vcpu *v) {
    uint64_t info = 0, err = 0, len = 0;
    (void)vmx_vmread(VMCS_ENTRY_INTR_INFO, &info);
    (void)vmx_vmread(VMCS_ENTRY_EXC_ERR, &err);
    (void)vmx_vmread(VMCS_ENTRY_INSTR_LEN, &len);
    v->synth = 1;
    v->synth_idt = (info & (1ull << 31)) ? (uint32_t)info : 0;
    v->synth_err = (uint32_t)err;
    v->synth_len = (uint32_t)len;
    if (info & (1ull << 31)) (void)vmx_vmwrite(VMCS_ENTRY_INTR_INFO, info & ~(1ull << 31));
}
int hvf_synth_read(struct hvf_vcpu *v, uint32_t field, uint64_t *val) {
    if (!v->synth) return 0;
    switch (field) {
    case 0x4402: *val = 1; return 1;                /* exit reason */
    case 0x4404: case 0x4406: *val = 0; return 1;   /* exit interruption info, error code */
    case 0x4408: *val = v->synth_idt; return 1;     /* IDT-vectoring info */
    case 0x440a: *val = v->synth_err; return 1;     /* IDT-vectoring error code */
    case 0x440c: *val = v->synth_len; return 1;     /* exit instruction length */
    case 0x6400: *val = 0; return 1;                /* exit qualification */
    default: return 0;
    }
}

/* For messages a client can cause at will: true at most once a second, so a
   client cannot fill the kernel log. Two CPUs that race here may both log. */
static int log_now(void) {
    static uint64_t last;
    uint64_t now = mach_absolute_time(), second;
    nanoseconds_to_absolutetime(1000000000ull, &second);
    if (last && now - last < second) return 0;
    last = now;
    return 1;
}

/* One VM entry and its exit. entered: entries this run has already made.
   Returns 0 with *kicked set and no entry made if a kick was waiting. */
static int run_entry(struct hvf_vm *vm, uint32_t vcpu, unsigned entered,
                     uint32_t *exit_reason, uint64_t *qualification, uint32_t *kicked) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    struct hvf_dtr gdtr, idtr;
    uint16_t ldtr, ds, es, fs, gs;
    uint64_t dr7, debugctl, eptp, reason = 0, qual = 0, info = 0, err = 0;
    uint64_t invept_type, activity = 0, excbm = 0, cr0 = 0, cr0mask = 0, host_cr2;
    uint64_t host_dr[4], host_dr6, t0, guest_abs = 0;
    struct host_snap before, after;
    uint32_t tr_limit;
    int bad = 0, fail, differ = -1, fpu_differs;

    if (!v) return 1;
    if (hvf_host_damaged) return 1;
    /* A VM exit sets the TR limit to 0x67 and this kext does not reload TR.
       That is only right if 0x67 is what the host's TSS descriptor says. */
    tr_limit = seg_desc_limit(rd_tr());
    if (tr_limit != 0x67) {
        if (log_now()) printf("hvf: refusing entry, host TSS limit is %#x, not 0x67\n", tr_limit);
        return 1;
    }
    eptp = hvf_ept_pointer(&vm->ept);
    invept_type = (hvf_rdmsr(MSR_VMX_EPT_VPID_CAP) & (1ull << 26)) ? 2 : 1;

    if (hvf_vmcs_enter(v)) return 1;

    /* Interrupts are off from here to the entry, so a kick that arrives
       after this check and interrupts this CPU is pending at the entry and
       ends it at once. One that does not interrupt is seen after the next
       host interrupt. */
    if (OSCompareAndSwap(1, 0, (volatile UInt32 *)&vm->kick_flag[vcpu])) {
        /* After an entry, the VMCS already describes a host-interrupt exit. */
        if (!entered) {
            synth_host_intr_exit(v);
            *exit_reason = 1;
            *qualification = 0;
        }
        hvf_vmcs_leave(v);
        *kicked = HVF_RUN_KICKED;
        return 0;
    }

    /* A VM exit leaves DS, ES, FS and GS holding the host selector fields,
       which cannot carry RPL or TI bits. DS and ES are put back below. FS and
       GS cannot be reloaded without wiping their bases, and GS's base is this
       CPU's kernel data, so a caller whose FS or GS would change is refused. */
    ds = rd_ds(); es = rd_es(); fs = rd_fs(); gs = rd_gs();
    /* A DS or ES that selects from the LDT is refused too: reloading it
       after the exit would fault, with interrupts off, if the LDT entry it
       was loaded from has since changed. */
    if ((fs & 7) || (gs & 7) || (ds & 4) || (es & 4)) {
        hvf_vmcs_leave(v);
        if (log_now()) printf("hvf: refusing entry with ds=%#x es=%#x fs=%#x gs=%#x\n", ds, es, fs, gs);
        return 1;
    }

    bad |= hvf_tsc_sync(v);
    /* spec: HYPERVISOR.md -- constant VMCS fields survive VMCLEAR/VMPTRLD, and
       hvf_vmx_vmcs_write enforces all kext-owned/forced bits on client writes. */
    if (!v->vmcs_inited) {
        bad |= hvf_ctl_apply_all();
        /* Same rules as hvf_vmx_vmcs_write, for fields never written. */
        bad |= vmx_vmread(VMCS_ACTIVITY, &activity);
        bad |= activity > 1;
        bad |= vmx_vmread(VMCS_EXC_BITMAP, &excbm);
        bad |= vmx_vmwrite(VMCS_EXC_BITMAP, excbm | EXC_BITMAP_FORCED);
        bad |= vmx_vmread(VMCS_CR0_MASK, &cr0mask);
        bad |= vmx_vmwrite(VMCS_CR0_MASK, cr0mask | CR0_NW_CD);
        bad |= vmx_vmread(VMCS_GUEST_CR0, &cr0);
        bad |= vmx_vmwrite(VMCS_GUEST_CR0, cr0 & ~CR0_NW_CD);
        bad |= vmx_vmwrite(VMCS_MSR_BITMAP, v->msr_bitmap.pa);
        /* The field exists only where the TPR shadow does; without the shadow
           nothing reads it. */
        (void)vmx_vmwrite(VMCS_VAPIC_PAGE, v->vapic.pa);
        bad |= vmx_vmwrite(0x201a, eptp);       /* EPT pointer */
        bad |= vmx_vmwrite(0x2800, ~0ull);      /* VMCS link pointer: none */
        bad |= vmx_vmwrite(0x400a, 0);          /* CR3-target count */
        bad |= vmx_vmwrite(0x400e, 0);          /* exit MSR-store count */
        bad |= vmx_vmwrite(0x4010, 0);          /* exit MSR-load count */
        bad |= vmx_vmwrite(0x4014, 0);          /* entry MSR-load count */
        if (!bad) v->vmcs_inited = 1;
    } else if (v->last_eptp != eptp) {
        bad |= vmx_vmwrite(0x201a, eptp);       /* EPT pointer */
    }
    bad |= host_state_write();
    /* spec: HYPERVISOR.md -- skip INVEPT when EPTP, EPT generation, and
       logical CPU match the last invalidation on this vcpu. */
    {
        uint32_t ca = 1, cb, cc = 0, cd;
        int apic;
        __asm__ __volatile__("cpuid" : "+a"(ca), "=b"(cb), "+c"(cc), "=d"(cd));
        apic = (int)(cb >> 24);
        if (v->tlb_flush || v->last_apic != apic || v->last_eptp != eptp || v->last_ept_gen != vm->ept.gen) {
            bad |= vmx_invept(invept_type, eptp);
            if (!bad) {
                v->last_eptp = eptp;
                v->last_ept_gen = vm->ept.gen;
                v->last_apic = apic;
                v->tlb_flush = 0;
            }
        }
    }
    if (bad) {
        hvf_vmcs_leave(v);
        if (log_now()) printf("hvf: entry setup failed\n");
        return 1;
    }

    /* What a VM exit destroys: both descriptor-table limits become 0xffff,
       LDTR becomes null, DR7 becomes 0x400, IA32_DEBUGCTL becomes 0. */
    __asm__ __volatile__("sgdt %0" : "=m"(gdtr));
    __asm__ __volatile__("sidt %0" : "=m"(idtr));
    ldtr = rd_ldtr();
    dr7 = rd_dr7();
    debugctl = hvf_rdmsr(MSR_DEBUGCTL);
    host_snap_take(&before);
    host_cr2 = rd_cr2();
    wr_cr2(v->cr2);
    /* The guest reads and writes DR0 to DR3 and DR6 without exiting. DR7
       comes from the VMCS on entry and is 0x400 after the exit, so the
       host's breakpoints are off while the guest's addresses are loaded. */
    host_dr[0] = rd_dr0(); host_dr[1] = rd_dr1(); host_dr[2] = rd_dr2(); host_dr[3] = rd_dr3();
    host_dr6 = rd_dr6();
    wr_dr7(0x400);
    wr_dr0(v->dr[0]); wr_dr1(v->dr[1]); wr_dr2(v->dr[2]); wr_dr3(v->dr[3]);
    wr_dr6(v->dr6);
    hvf_msr_guest_load(v);
    hvf_fpu_guest_load(v);
    t0 = mach_absolute_time();

    {
        int was_resume = v->launched;
        fail = hvf_vmx_enter(v->gpr, was_resume);
        if (!fail && was_resume) hvf_count_resume();
    }

    if (!fail) {
        if (v->vmcs_keep) v->launched = 1;
        guest_abs = mach_absolute_time() - t0;
        v->exec_abs += guest_abs;
        v->cr2 = rd_cr2();
        v->dr[0] = rd_dr0(); v->dr[1] = rd_dr1(); v->dr[2] = rd_dr2(); v->dr[3] = rd_dr3();
        v->dr6 = rd_dr6();
        v->synth = 0;
    }
    wr_cr2(host_cr2);
    wr_dr0(host_dr[0]); wr_dr1(host_dr[1]); wr_dr2(host_dr[2]); wr_dr3(host_dr[3]);
    wr_dr6(host_dr6);
    hvf_msr_host_restore(v, !fail);
    fpu_differs = hvf_fpu_host_restore(v);
    if (fpu_differs) hvf_host_damaged = 1;
    if (fail) wr_dr7(dr7);

    if (!fail) {
        __asm__ __volatile__("lgdt %0" : : "m"(gdtr));
        __asm__ __volatile__("lidt %0" : : "m"(idtr));
        /* LDTR first: the saved DS or ES may select from the LDT. */
        __asm__ __volatile__("lldt %0" : : "r"(ldtr));
        __asm__ __volatile__("movw %0, %%ds" : : "r"(ds));
        __asm__ __volatile__("movw %0, %%es" : : "r"(es));
        wr_dr7(dr7);
        if (debugctl) hvf_wrmsr(MSR_DEBUGCTL, debugctl);
        host_snap_take(&after);
        for (unsigned i = 0; i < HVF_NHOST; i++)
            if (before.item[i] != after.item[i]) { differ = (int)i; break; }
        hvf_count_selfcheck();
        if (differ >= 0) {
            hvf_host_damaged = 1;
            /* A bug in this kext, reported below. An MSR left wrong is
               fatal as soon as interrupts are on (the next system call
               goes to the guest's LSTAR), so put those back from the
               snapshot; the report then gets out. CR0 likewise: with its
               CD bit set this CPU would run without caches from here on. */
            if (before.item[HVF_HOST_CR0] != after.item[HVF_HOST_CR0])
                wr_cr0(before.item[HVF_HOST_CR0]);
            /* A raised CR8 would keep interrupts from this CPU. */
            if (before.item[HVF_HOST_CR8] != after.item[HVF_HOST_CR8])
                wr_cr8(before.item[HVF_HOST_CR8]);
            for (unsigned i = HVF_HOST_FIRST_MSR; i < HVF_NHOST; i++)
                if (before.item[i] != after.item[i]
                    && (host_item_msr[i - HVF_HOST_FIRST_MSR] != MSR_TSC_AUX || hvf_has_rdtscp()))
                    hvf_wrmsr(host_item_msr[i - HVF_HOST_FIRST_MSR], before.item[i]);
        }
        (void)vmx_vmread(0x4402, &reason);
        (void)vmx_vmread(0x6400, &qual);
        /* NMI exiting took an NMI meant for the host. Deliver it: valid bit
           31, type (bits 10:8) 2. */
        if ((reason & 0xffff) == 0 && !(reason & (1ull << 31))) {
            (void)vmx_vmread(0x4404, &info);
            if ((info & (1ull << 31)) && ((info >> 8) & 7) == 2)
                __asm__ __volatile__("int $2");
            /* Likewise a machine check (hardware exception, vector 18) that
               the exception bitmap turned into an exit. */
            if ((info & (1ull << 31)) && ((info >> 8) & 7) == 3 && (info & 0xff) == 18)
                __asm__ __volatile__("int $18");
        }
        /* Reason 41: a machine check during the entry itself. */
        if ((reason & 0xffff) == 41) __asm__ __volatile__("int $18");
        /* A host interrupt during the delivery of a guest event: entering
           again without injecting the event again would lose it. */
        if (reason == 1) {
            (void)vmx_vmread(0x4408, &info);
            if (info & (1ull << 31)) *kicked = HVF_RUN_EVENT;
        }
    } else {
        v->launched = 0;
        (void)vmx_vmread(0x4400, &err);     /* VM-instruction error */
    }
    /* Turns interrupts back on, which delivers the external interrupt that
       caused a reason-1 exit. */
    hvf_vmcs_leave(v);
    if (!fail) hvf_count_entry((uint32_t)reason, v->irqoff_to - v->irqoff_from - guest_abs);

    if (fail) {
        if (log_now()) printf("hvf: VMLAUNCH failed, VM-instruction error %llu\n", err);
        return 1;
    }
    if (fpu_differs) {
        printf("hvf: host extended state (FPU, SSE, AVX) was not the same after VM entry; no more entries\n");
        return 1;
    }
    if (differ >= 0) {
        printf("hvf: host %s was %#llx before VM entry and %#llx after; no more entries\n",
               host_item_name[differ], before.item[differ], after.item[differ]);
        return 1;
    }
    *exit_reason = (uint32_t)reason;
    *qualification = qual;
    return 0;
}

/* The EPT stays as it is for the length of one entry. Whoever wants to take
   memory from the guest waits for this vcpu's next exit, which a host
   interrupt brings if nothing else does, and gets in before it re-enters. */
static int run_once(struct hvf_vm *vm, uint32_t vcpu, unsigned entered,
                    uint32_t *exit_reason, uint64_t *qualification, uint32_t *kicked) {
    int r;
    if (!vm) return 1;
    lck_rw_lock_shared(vm->ept_lock);
    r = run_entry(vm, vcpu, entered, exit_reason, qualification, kicked);
    lck_rw_unlock_shared(vm->ept_lock);
    return r;
}

int hvf_vmx_vcpu_run(struct hvf_vm *vm, uint32_t vcpu, uint32_t reenter,
                     uint32_t *exit_reason, uint64_t *qualification, uint32_t *kicked) {
    int r;
    *exit_reason = 0;
    *qualification = 0;
    *kicked = HVF_RUN_HOSTINTR;
    if (!vm || vcpu >= HVF_MAX_VCPU) return 1;
    if (reenter > 64) reenter = 64;
    /* Interrupts are on between entries, so the host handles the interrupt
       that ended each one, and may run another thread here. Returning after
       a bounded number lets signals reach the caller. */
    vm->in_run[vcpu] = 1;
    for (unsigned n = 0;; n++) {
        r = run_once(vm, vcpu, n, exit_reason, qualification, kicked);
        if (r || *exit_reason != 1 || *kicked != HVF_RUN_HOSTINTR || n >= reenter) break;
    }
    vm->in_run[vcpu] = 0;
    return r;
}

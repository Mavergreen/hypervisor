#include "hvf_int.h"

/* Fields only the kext may write: host state, and the fields that point the
   CPU at host memory or select host-wide behaviour. A client write to one is
   accepted and dropped. Bits 11:10 of an encoding are the field type; 3 is
   host state. In the 64-bit group (0x2xxx) an odd encoding is the upper half
   of the even one below it. */
int hvf_field_is_kext_owned(uint32_t field) {
    uint32_t f;
    if (((field >> 10) & 3) == 3) return 1;
    if (field == 0x0000) return 1;                     /* VPID */
    f = field & ~1u;
    switch (f) {
    case 0x2000: case 0x2002:                          /* I/O bitmaps A, B */
    case 0x2004:                                       /* MSR bitmap */
    case 0x2006: case 0x2008: case 0x200a:             /* MSR store/load areas */
    case 0x2012:                                       /* virtual-APIC page */
    case 0x201a:                                       /* EPT pointer */
    case 0x2800:                                       /* VMCS link pointer */
        return 1;
    }
    switch (field) {
    case 0x400a:                                       /* CR3-target count */
    case 0x400e: case 0x4010: case 0x4014:             /* MSR store/load counts */
        return 1;
    }
    return 0;
}

/* Execution, entry and exit controls. For each control field: the bits the
   host's safety depends on (on), bits forced on only if the CPU has all of
   them (the IA32_EFER switch), and the bits a client may choose (client).
   Every other bit is off unless the CPU demands it: those are features whose
   VMCS fields point at host memory, or that the kext does not implement. */
struct ctl_rule { uint32_t field, cap, on, efer, client, efer_client; };
static const struct ctl_rule ctl_rules[] = {
    /* pin: external-interrupt and NMI exiting; client: virtual NMIs */
    { VMCS_PIN_CTLS, 0, (1u << 0) | (1u << 3), 0, (1u << 5), 0 },
    /* primary: MWAIT, RDPMC, unconditional I/O and MONITOR exiting, MSR
       bitmaps (the kext's own page, hvf_msr.c), secondary controls. MOV-DR exiting (23) is off for everyone: the debug registers
       are switched around each entry instead. Use-I/O-bitmaps (25) stays
       off, so all port I/O exits. CR8 accesses exit (19, 20) or, with the
       TPR shadow (21), go to the vcpu's virtual-APIC page: see ctl_clamp.
       client: interrupt window, TSC offsetting, HLT, INVLPG, RDTSC, CR3
       load/store, CR8 load/store, TPR shadow, NMI window, monitor trap
       flag, PAUSE. */
    { VMCS_PROC_CTLS, 1,
      (1u << 10) | (1u << 11) | (1u << 24)
      | (1u << 28) | (1u << 29) | (1u << 31), 0,
      (1u << 2) | (1u << 3) | (1u << 7) | (1u << 9) | (1u << 12) | (1u << 15)
      | (1u << 16) | (1u << 19) | (1u << 20) | (1u << 21) | (1u << 22) | (1u << 27)
      | (1u << 30), 0 },
    /* secondary: EPT, unrestricted guest (QEMU starts its guest in real mode
       and never asks for it). client: descriptor-table exiting, RDTSCP,
       WBINVD exiting, RDRAND exiting, INVPCID, RDSEED exiting. */
    { VMCS_PROC2_CTLS, 2, (1u << 1) | (1u << 7), 0,
      (1u << 2) | (1u << 3) | (1u << 6) | (1u << 11) | (1u << 12) | (1u << 16), 0 },
    /* entry: load debug controls (the guest's DR0 to DR3 are loaded, so its
       DR7 must be too, never the host's); load IA32_EFER. client, only on a
       CPU with the EFER controls: IA-32e mode guest (bit 9). The MSRs a
       64-bit guest's SWAPGS and SYSCALL use are switched in hvf_msr.c. */
    { VMCS_ENTRY_CTLS, 3, (1u << 2), (1u << 15), 0, (1u << 9) },
    /* exit: save debug controls; host address-space size; save and load
       IA32_EFER. */
    { VMCS_EXIT_CTLS, 4, (1u << 2) | (1u << 9), (1u << 20) | (1u << 21), 0, 0 },
};
#define HVF_NCTL (sizeof(ctl_rules) / sizeof(ctl_rules[0]))

static uint64_t ctl_raw_cap(uint32_t cap) {
    int has_true = (hvf_rdmsr(MSR_VMX_BASIC) >> 55) & 1;
    switch (cap) {
    case 0: return hvf_rdmsr(has_true ? MSR_VMX_TRUE_PINBASED  : MSR_VMX_PINBASED);
    case 1: return hvf_rdmsr(has_true ? MSR_VMX_TRUE_PROCBASED : MSR_VMX_PROCBASED);
    case 2:
        /* The secondary-controls MSR exists only if primary bit 31 may be 1. */
        if (!((hvf_rdmsr(MSR_VMX_PROCBASED) >> 63) & 1)) return 0;
        return hvf_rdmsr(MSR_VMX_PROCBASED2);
    case 3: return hvf_rdmsr(has_true ? MSR_VMX_TRUE_ENTRY : MSR_VMX_ENTRY);
    default: return hvf_rdmsr(has_true ? MSR_VMX_TRUE_EXIT : MSR_VMX_EXIT);
    }
}

/* The EFER switch needs all three controls: load on entry, save and load on
   exit. With only some of them a guest's EFER could outlive the exit. */
int hvf_ctl_has_efer(void) {
    return ((ctl_raw_cap(3) >> 32) & (1u << 15))
        && ((ctl_raw_cap(4) >> 32) & ((1u << 20) | (1u << 21))) == ((1u << 20) | (1u << 21));
}

/* must1: bits that will be 1 whatever the client asks. may1: bits that can be
   1. Returns non-zero if the CPU lacks a control the host's safety needs. */
static int ctl_limits(const struct ctl_rule *r, uint32_t *must1, uint32_t *may1) {
    uint64_t raw = ctl_raw_cap(r->cap);
    uint32_t allowed0 = (uint32_t)raw, allowed1 = (uint32_t)(raw >> 32);
    uint32_t on = r->on | (hvf_ctl_has_efer() ? r->efer : 0);
    *must1 = allowed0 | (on & allowed1);
    *may1  = allowed1 & (*must1 | r->client | (hvf_ctl_has_efer() ? r->efer_client : 0));
    return (on & ~allowed1) != 0;
}

static const struct ctl_rule *ctl_rule_for(uint32_t field) {
    for (unsigned i = 0; i < HVF_NCTL; i++)
        if (ctl_rules[i].field == field) return &ctl_rules[i];
    return NULL;
}

/* Without the TPR shadow a guest's MOV to CR8 must exit: otherwise it sets
   the host CPU's own task priority, and holds off the host's interrupts. */
#define PROC_CR8_EXITS  ((1u << 19) | (1u << 20))
#define PROC_TPR_SHADOW (1u << 21)

static int ctl_clamp(const struct ctl_rule *r, uint64_t *val) {
    uint32_t must1, may1, v;
    if (ctl_limits(r, &must1, &may1)) return 1;
    v = ((uint32_t)*val & may1) | must1;
    if (r->field == VMCS_PROC_CTLS && !(v & PROC_TPR_SHADOW)) {
        if ((may1 & PROC_CR8_EXITS) != PROC_CR8_EXITS) return 1;
        v |= PROC_CR8_EXITS;
    }
    *val = v;
    return 0;
}

int hvf_ctl_clamp(uint32_t field, uint64_t *val) {
    const struct ctl_rule *r = ctl_rule_for(field);
    return r ? ctl_clamp(r, val) : 0;
}

/* Caller has the VMCS loaded. Re-clamps every control field, including ones
   the client never wrote. */
int hvf_ctl_apply_all(void) {
    for (unsigned i = 0; i < HVF_NCTL; i++) {
        uint64_t v = 0;
        if (vmx_vmread(ctl_rules[i].field, &v)) return 1;
        if (ctl_clamp(&ctl_rules[i], &v)) return 1;
        if (vmx_vmwrite(ctl_rules[i].field, v)) return 1;
    }
    return 0;
}

/* Value layout is the MSR's and Apple's: low dword = bits that must be 1,
   high dword = bits that may be 1. Both are what this kext will actually
   program, not what the CPU could do. */
int hvf_vmx_cap_read(uint32_t field, uint64_t *val) {
    uint32_t must1, may1;
    for (unsigned i = 0; i < HVF_NCTL; i++) {
        if (ctl_rules[i].cap != field) continue;
        (void)ctl_limits(&ctl_rules[i], &must1, &may1);
        *val = ((uint64_t)may1 << 32) | must1;
        return 0;
    }
    return 1;
}


#include "hvf_vmx.h"
#include "hvf_ioctl.h"
#include "hvf_ept.h"
#include <libkern/libkern.h>
#include <sys/malloc.h>
#include <string.h>
#include <i386/vmx.h>
#include <i386/machine_routines.h>
#include "hvf_mem.h"

#define HVF_MAX_VCPU 4
#define HVF_MAX_PINS 16
/* Indices into Apple's hv_x86_reg_t (shim hv.h). RIP, RFLAGS and RSP live in
   the VMCS; RAX..R15 live in the shadow array, which is indexed the same way. */
#define REG_RIP    0
#define REG_RFLAGS 1
#define REG_RAX    2
#define REG_RSP    8
#define REG_R15    17
#define REG_CR2    38
#define HVF_NGPR   (REG_R15 + 1)

#define VMCS_PIN_CTLS      0x4000
#define VMCS_PROC_CTLS     0x4002
#define VMCS_EXIT_CTLS     0x400c
#define VMCS_ENTRY_CTLS    0x4012
#define VMCS_PROC2_CTLS    0x401e
#define VMCS_GUEST_EFER    0x2806
#define VMCS_EXC_BITMAP    0x4004
#define VMCS_ACTIVITY      0x4826
/* #DB (1) and #AC (17) are always intercepted: delivered to a guest that
   keeps re-raising them, they loop inside the CPU with no instruction
   boundary, so no interrupt could ever force an exit. */
#define EXC_BITMAP_FORCED  ((1u << 1) | (1u << 17))
#define VMCS_GUEST_RSP    0x681c
#define VMCS_GUEST_RIP    0x681e
#define VMCS_GUEST_RFLAGS 0x6820

#define MSR_VMX_BASIC          0x480
#define MSR_VMX_PINBASED       0x481
#define MSR_VMX_PROCBASED      0x482
#define MSR_VMX_EXIT           0x483
#define MSR_VMX_ENTRY          0x484
#define MSR_VMX_PROCBASED2     0x48b
#define MSR_VMX_EPT_VPID_CAP   0x48c
#define MSR_VMX_TRUE_PINBASED  0x48d
#define MSR_VMX_TRUE_PROCBASED 0x48e
#define MSR_VMX_TRUE_EXIT      0x48f
#define MSR_VMX_TRUE_ENTRY     0x490
#define MSR_SYSENTER_CS        0x174
#define MSR_SYSENTER_ESP       0x175
#define MSR_SYSENTER_EIP       0x176
#define MSR_DEBUGCTL           0x1d9
#define MSR_EFER               0xc0000080
#define MSR_STAR               0xc0000081
#define MSR_LSTAR              0xc0000082
#define MSR_FS_BASE            0xc0000100
#define MSR_GS_BASE            0xc0000101
#define MSR_KERNEL_GS_BASE     0xc0000102

struct hvf_vcpu {
    int             used;
    struct hvf_page vmcs;
    uint64_t        gpr[HVF_NGPR];
    uint64_t        cr2;            /* not a VMCS field: carried by hand */
    /* Valid between vmcs_enter and vmcs_leave. */
    boolean_t       saved_intr;
    uint64_t        prev_vmcs;
};

struct hvf_vm {
    struct hvf_vcpu vcpu[HVF_MAX_VCPU];
    struct hvf_ept  ept;
    struct hvf_pin  pin[HVF_MAX_PINS];   /* guest memory, wired while mapped */
    uint64_t        pin_gpa[HVF_MAX_PINS], pin_size[HVF_MAX_PINS];
    int             npins;
};

static inline uint64_t hvf_rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ __volatile__("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static inline void hvf_wrmsr(uint32_t msr, uint64_t val) {
    __asm__ __volatile__("wrmsr" : : "c"(msr), "a"((uint32_t)val), "d"((uint32_t)(val >> 32)));
}

/* VMX instructions. Each returns non-zero on VMfail (CF or ZF set). */
static inline int vmx_vmptrld(uint64_t pa) {
    uint8_t fail;
    __asm__ __volatile__("vmptrld %1; setna %0" : "=q"(fail) : "m"(pa) : "cc", "memory");
    return fail;
}
static inline int vmx_vmclear(uint64_t pa) {
    uint8_t fail;
    __asm__ __volatile__("vmclear %1; setna %0" : "=q"(fail) : "m"(pa) : "cc", "memory");
    return fail;
}
static inline uint64_t vmx_vmptrst(void) {
    uint64_t pa = ~0ull;
    __asm__ __volatile__("vmptrst %0" : "=m"(pa) : : "cc", "memory");
    return pa;
}
static inline int vmx_vmread(uint64_t field, uint64_t *val) {
    uint8_t fail; uint64_t v = 0;
    __asm__ __volatile__("vmread %2, %1; setna %0"
                         : "=&q"(fail), "+r"(v) : "r"(field) : "cc");
    *val = v;
    return fail;
}
static inline int vmx_vmwrite(uint64_t field, uint64_t val) {
    uint8_t fail;
    __asm__ __volatile__("vmwrite %1, %2; setna %0"
                         : "=&q"(fail) : "r"(val), "r"(field) : "cc");
    return fail;
}

/* type 1 flushes mappings made with one EPTP, type 2 with all of them. */
static inline int vmx_invept(uint64_t type, uint64_t eptp) {
    struct { uint64_t eptp, zero; } desc = { eptp, 0 };
    uint8_t fail;
    __asm__ __volatile__("invept %1, %2; setna %0"
                         : "=&q"(fail) : "m"(desc), "r"(type) : "cc", "memory");
    return fail;
}

/* A VMCS may be current on one CPU only, and another hypervisor kext may have
   left its own VMCS current on this one. So: interrupts off (no preemption, no
   migration), remember the other VMCS, load ours. vmcs_leave undoes all three.
   No blocking call is allowed between the two. */
static int vmcs_enter(struct hvf_vcpu *v) {
    v->saved_intr = ml_set_interrupts_enabled(FALSE);
    v->prev_vmcs = vmx_vmptrst();
    if (vmx_vmptrld(v->vmcs.pa)) {
        if (v->prev_vmcs != ~0ull) (void)vmx_vmptrld(v->prev_vmcs);
        (void)ml_set_interrupts_enabled(v->saved_intr);
        return 1;
    }
    return 0;
}
static void vmcs_leave(struct hvf_vcpu *v) {
    (void)vmx_vmclear(v->vmcs.pa);
    if (v->prev_vmcs != ~0ull) (void)vmx_vmptrld(v->prev_vmcs);
    (void)ml_set_interrupts_enabled(v->saved_intr);
}

static struct hvf_vcpu *vcpu_get(struct hvf_vm *vm, uint32_t vcpu) {
    if (!vm || vcpu >= HVF_MAX_VCPU || !vm->vcpu[vcpu].used) return NULL;
    return &vm->vcpu[vcpu];
}

/* Fields only the kext may write: host state, and the fields that point the
   CPU at host memory or select host-wide behaviour. A client write to one is
   accepted and dropped. Bits 11:10 of an encoding are the field type; 3 is
   host state. In the 64-bit group (0x2xxx) an odd encoding is the upper half
   of the even one below it. */
static int field_is_kext_owned(uint32_t field) {
    uint32_t f;
    if (((field >> 10) & 3) == 3) return 1;
    if (field == 0x0000) return 1;                     /* VPID */
    f = field & ~1u;
    switch (f) {
    case 0x2000: case 0x2002:                          /* I/O bitmaps A, B */
    case 0x2004:                                       /* MSR bitmap */
    case 0x2006: case 0x2008: case 0x200a:             /* MSR store/load areas */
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
struct ctl_rule { uint32_t field, cap, on, efer, client; };
static const struct ctl_rule ctl_rules[] = {
    /* pin: external-interrupt and NMI exiting; client: virtual NMIs */
    { VMCS_PIN_CTLS, 0, (1u << 0) | (1u << 3), 0, (1u << 5) },
    /* primary: MWAIT, RDPMC, CR8 load/store, MOV-DR, unconditional I/O and
       MONITOR exiting, secondary controls. Use-I/O-bitmaps (25), use-MSR-
       bitmaps (28) and TPR shadow (21) stay off, so all port I/O and every
       RDMSR/WRMSR exits.
       client: interrupt window, TSC offsetting, HLT, INVLPG, RDTSC, CR3
       load/store, NMI window, monitor trap flag, PAUSE. */
    { VMCS_PROC_CTLS, 1,
      (1u << 10) | (1u << 11) | (1u << 19) | (1u << 20) | (1u << 23) | (1u << 24)
      | (1u << 29) | (1u << 31), 0,
      (1u << 2) | (1u << 3) | (1u << 7) | (1u << 9) | (1u << 12) | (1u << 15)
      | (1u << 16) | (1u << 22) | (1u << 27) | (1u << 30) },
    /* secondary: EPT. client: descriptor-table exiting, RDTSCP, WBINVD
       exiting, unrestricted guest, RDRAND exiting, INVPCID, RDSEED exiting. */
    { VMCS_PROC2_CTLS, 2, (1u << 1), 0,
      (1u << 2) | (1u << 3) | (1u << 6) | (1u << 7) | (1u << 11) | (1u << 12) | (1u << 16) },
    /* entry: load IA32_EFER. client: load debug controls. IA-32e mode guest
       (bit 9) is withheld until IA32_KERNEL_GS_BASE is switched around entry:
       a 64-bit guest's SWAPGS would otherwise rewrite the caller's. */
    { VMCS_ENTRY_CTLS, 3, 0, (1u << 15), (1u << 2) },
    /* exit: host address-space size; save and load IA32_EFER.
       client: save debug controls. */
    { VMCS_EXIT_CTLS, 4, (1u << 9), (1u << 20) | (1u << 21), (1u << 2) },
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
static int ctl_has_efer(void) {
    return ((ctl_raw_cap(3) >> 32) & (1u << 15))
        && ((ctl_raw_cap(4) >> 32) & ((1u << 20) | (1u << 21))) == ((1u << 20) | (1u << 21));
}

/* must1: bits that will be 1 whatever the client asks. may1: bits that can be
   1. Returns non-zero if the CPU lacks a control the host's safety needs. */
static int ctl_limits(const struct ctl_rule *r, uint32_t *must1, uint32_t *may1) {
    uint64_t raw = ctl_raw_cap(r->cap);
    uint32_t allowed0 = (uint32_t)raw, allowed1 = (uint32_t)(raw >> 32);
    uint32_t on = r->on | (ctl_has_efer() ? r->efer : 0);
    *must1 = allowed0 | (on & allowed1);
    *may1  = allowed1 & (*must1 | r->client);
    return (on & ~allowed1) != 0;
}

static const struct ctl_rule *ctl_rule_for(uint32_t field) {
    for (unsigned i = 0; i < HVF_NCTL; i++)
        if (ctl_rules[i].field == field) return &ctl_rules[i];
    return NULL;
}

/* Caller has the VMCS loaded. Re-clamps every control field, including ones
   the client never wrote. */
static int ctl_apply_all(void) {
    for (unsigned i = 0; i < HVF_NCTL; i++) {
        uint32_t must1, may1;
        uint64_t v = 0;
        if (ctl_limits(&ctl_rules[i], &must1, &may1)) return 1;
        if (vmx_vmread(ctl_rules[i].field, &v)) return 1;
        if (vmx_vmwrite(ctl_rules[i].field, ((uint32_t)v & may1) | must1)) return 1;
    }
    return 0;
}

int hvf_vmx_cap_read(uint32_t field, uint64_t *val);

int hvf_vmx_global_init(void) {
    return host_vmxon(FALSE) == VMX_OK ? 0 : 1;
}
void hvf_vmx_global_fini(void) { host_vmxoff(); }

int hvf_vmx_vm_create(struct hvf_vm **vm) {
    struct hvf_vm *p;
    uint64_t cap, cap2 = 0;
    /* Need EPT with a 4-level walk (bit 6) and write-back structures (bit 14). */
    if (hvf_vmx_cap_read(2, &cap2) || !((cap2 >> 32) & (1u << 1))) return 1;
    cap = hvf_rdmsr(MSR_VMX_EPT_VPID_CAP);
    if (!(cap & (1ull << 6)) || !(cap & (1ull << 14))) return 1;
    /* INVEPT (bit 20) with at least one of its two types (bits 25, 26). */
    if (!(cap & (1ull << 20)) || !(cap & (3ull << 25))) return 1;
    p = (struct hvf_vm *)_MALLOC(sizeof(*p), M_TEMP, M_WAITOK | M_ZERO);
    if (!p) return 1;
    if (hvf_ept_init(&p->ept)) { _FREE(p, M_TEMP); return 1; }
    *vm = p;
    return 0;
}
void hvf_vmx_vm_destroy(struct hvf_vm *vm) {
    if (!vm) return;
    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++) hvf_vmx_vcpu_destroy(vm, i);
    hvf_ept_destroy(&vm->ept);
    for (int i = 0; i < vm->npins; i++) hvf_user_unpin(&vm->pin[i]);
    _FREE(vm, M_TEMP);
}

int hvf_vmx_vm_map(struct hvf_vm *vm, uint64_t uva, uint64_t gpa,
                   uint64_t size, uint32_t flags, task_t task) {
    struct hvf_pin *pin;
    uint32_t perms = 0;
    if (!vm || !size || ((uva | gpa | size) & 0xfff)) return 1;
    if (gpa + size < gpa) return 1;
    /* Apple's flag bits happen to be EPT's: read 1, write 2, execute 4. */
    if (flags & 1) perms |= HVF_EPT_R;
    if (flags & 2) perms |= HVF_EPT_W;
    if (flags & 4) perms |= HVF_EPT_X;
    if ((flags & ~7u) || !(perms & HVF_EPT_R)) return 1;
    if (vm->npins >= HVF_MAX_PINS) return 1;
    /* There is no unmap yet, so a second mapping of a guest page would
       leave the first one's memory wired with nothing pointing at it. */
    for (int i = 0; i < vm->npins; i++)
        if (gpa < vm->pin_gpa[i] + vm->pin_size[i] && vm->pin_gpa[i] < gpa + size)
            return 1;
    /* Each remaining table maps at most 2 MiB. Refuse what cannot fit
       before wiring it; the exact check is the rollback below. */
    if ((size >> 21) > (uint64_t)(HVF_EPT_MAX_TABLES - vm->ept.ntables)) return 1;
    pin = &vm->pin[vm->npins];
    if (hvf_user_pin(pin, task, uva, size)) return 1;
    for (uint64_t off = 0; off < size; off += 0x1000) {
        uint64_t hpa = hvf_user_pin_phys(pin, off);
        if (!hpa || hvf_ept_map_page(&vm->ept, gpa + off, hpa, perms)) {
            /* Take back what this call installed before letting the pages
               go, or the guest keeps access to memory nobody holds. Cached
               translations go at the INVEPT before the next entry. */
            for (uint64_t undo = 0; undo < off; undo += 0x1000)
                hvf_ept_unmap_page(&vm->ept, gpa + undo);
            hvf_user_unpin(pin);
            return 1;
        }
    }
    vm->pin_gpa[vm->npins] = gpa;
    vm->pin_size[vm->npins] = size;
    vm->npins++;
    return 0;
}

int hvf_vmx_vcpu_create(struct hvf_vm *vm, uint32_t *vcpuid) {
    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++) {
        struct hvf_vcpu *v = &vm->vcpu[i];
        boolean_t intr;
        int fail;
        if (v->used) continue;
        memset(v, 0, sizeof(*v));
        if (hvf_page_alloc(&v->vmcs)) return 1;
        /* The region starts with the VMCS revision identifier. */
        *(uint32_t *)v->vmcs.va = (uint32_t)hvf_rdmsr(MSR_VMX_BASIC) & 0x7fffffffu;
        /* VMCLEAR must precede the first VMPTRLD of a region. */
        intr = ml_set_interrupts_enabled(FALSE);
        fail = vmx_vmclear(v->vmcs.pa);
        (void)ml_set_interrupts_enabled(intr);
        if (fail) { hvf_page_free(&v->vmcs); return 1; }
        /* Guest IA32_EFER is loaded on every entry, so it must not start out
           as whatever the region held. The field exists only with the EFER
           controls; without them the write fails and nothing reads it. */
        if (vmcs_enter(v)) { hvf_page_free(&v->vmcs); return 1; }
        (void)vmx_vmwrite(VMCS_GUEST_EFER, 0);
        vmcs_leave(v);
        v->used = 1;
        *vcpuid = i;
        return 0;
    }
    return 1;
}
void hvf_vmx_vcpu_destroy(struct hvf_vm *vm, uint32_t vcpu) {
    struct hvf_vcpu *v = vcpu_get(vm, vcpu);
    if (!v) return;
    /* Every path leaves the VMCS clear, so the page is free to go. */
    hvf_page_free(&v->vmcs);
    v->used = 0;
}

int hvf_vmx_vmcs_read(struct hvf_vm *vm, uint32_t vcpu, uint32_t field, uint64_t *val) {
    struct hvf_vcpu *v = vcpu_get(vm, vcpu);
    int fail;
    if (!v) return 1;
    /* Host state and the EPT pointer are kernel addresses. */
    if (field_is_kext_owned(field)) { *val = 0; return 0; }
    if (vmcs_enter(v)) return 1;
    fail = vmx_vmread(field, val);
    vmcs_leave(v);
    return fail;
}
int hvf_vmx_vmcs_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t field, uint64_t val) {
    struct hvf_vcpu *v = vcpu_get(vm, vcpu);
    int fail;
    const struct ctl_rule *r = ctl_rule_for(field);
    if (!v) return 1;
    if (field_is_kext_owned(field)) return 0;
    if (r) {
        uint32_t must1, may1;
        if (ctl_limits(r, &must1, &may1)) return 1;
        val = ((uint32_t)val & may1) | must1;
    }
    /* Only active (0) and HLT (1). In shutdown and wait-for-SIPI the CPU
       ignores the interrupts that are the host's only way back. */
    if (field == VMCS_ACTIVITY && val > 1) return 1;
    if (field == VMCS_EXC_BITMAP) val |= EXC_BITMAP_FORCED;
    /* STAR and LSTAR are not switched, so a guest SYSCALL would use the
       host's. With SCE clear it is #UD in the guest instead. */
    if (field == VMCS_GUEST_EFER) val &= ~1ull;
    if (vmcs_enter(v)) return 1;
    fail = vmx_vmwrite(field, val);
    vmcs_leave(v);
    return fail;
}

static uint32_t reg_vmcs_field(uint32_t reg) {
    switch (reg) {
    case REG_RIP:    return VMCS_GUEST_RIP;
    case REG_RFLAGS: return VMCS_GUEST_RFLAGS;
    case REG_RSP:    return VMCS_GUEST_RSP;
    default:         return 0;
    }
}
int hvf_vmx_reg_read(struct hvf_vm *vm, uint32_t vcpu, uint32_t reg, uint64_t *val) {
    struct hvf_vcpu *v = vcpu_get(vm, vcpu);
    uint32_t field = reg_vmcs_field(reg);
    if (!v) return 1;
    if (field) return hvf_vmx_vmcs_read(vm, vcpu, field, val);
    if (reg == REG_CR2) { *val = v->cr2; return 0; }
    if (reg < REG_RAX || reg > REG_R15) return 1;
    *val = v->gpr[reg];
    return 0;
}
int hvf_vmx_reg_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t reg, uint64_t val) {
    struct hvf_vcpu *v = vcpu_get(vm, vcpu);
    uint32_t field = reg_vmcs_field(reg);
    if (!v) return 1;
    if (field) return hvf_vmx_vmcs_write(vm, vcpu, field, val);
    if (reg == REG_CR2) { v->cr2 = val; return 0; }
    if (reg < REG_RAX || reg > REG_R15) return 1;
    v->gpr[reg] = val;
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

/* The capability MSRs as the CPU reports them. An MSR that does not exist
   faults when read, so each is read only if the SDM says it is there. */
int hvf_vmx_raw_caps(struct hvf_rawcaps *out) {
    uint32_t a, b, c, d;
    uint64_t basic, proc, proc2 = 0;
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 0; i <= 0x0a; i++) out->msr[i] = hvf_rdmsr(0x480 + i);
    basic = out->msr[0];
    proc = out->msr[2];
    if (proc >> 63) proc2 = out->msr[0x0b] = hvf_rdmsr(0x48b);
    /* EPT/VPID capabilities: if either EPT (bit 1) or VPID (bit 5) may be 1. */
    if ((proc2 >> 32) & ((1u << 1) | (1u << 5))) out->msr[0x0c] = hvf_rdmsr(0x48c);
    if ((basic >> 55) & 1)
        for (uint32_t i = 0x0d; i <= 0x10; i++) out->msr[i] = hvf_rdmsr(0x480 + i);
    /* VM functions: if secondary bit 13 may be 1. */
    if ((proc2 >> 32) & (1u << 13)) out->msr[0x11] = hvf_rdmsr(0x491);
    a = 1; c = 0;
    __asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    out->cpuid1_ecx = c;
    if (c & (1u << 27)) {               /* OSXSAVE: XGETBV is usable */
        uint32_t lo, hi;
        __asm__ __volatile__("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
        out->xcr0 = ((uint64_t)hi << 32) | lo;
    }
    a = 7; c = 0;
    __asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    out->cpuid7_ebx = b;
    (void)d;
    return 0;
}

/* ---- VM entry and exit ------------------------------------------------ */

struct hvf_dtr { uint16_t limit; uint64_t base; } __attribute__((packed));

#define RD_CR(n) static inline uint64_t rd_cr##n(void) { \
    uint64_t v; __asm__ __volatile__("mov %%cr" #n ", %0" : "=r"(v)); return v; }
RD_CR(0) RD_CR(2) RD_CR(3) RD_CR(4)
static inline void wr_cr2(uint64_t v) { __asm__ __volatile__("mov %0, %%cr2" : : "r"(v)); }
static inline uint64_t rd_dr6(void)  { uint64_t v; __asm__ __volatile__("mov %%dr6, %0" : "=r"(v)); return v; }
#define RD_SEG(s) static inline uint16_t rd_##s(void) { \
    uint16_t v; __asm__ __volatile__("movw %%" #s ", %0" : "=r"(v)); return v; }
RD_SEG(cs) RD_SEG(ss) RD_SEG(ds) RD_SEG(es) RD_SEG(fs) RD_SEG(gs)
static inline uint16_t rd_tr(void)   { uint16_t v; __asm__ __volatile__("str %0"  : "=r"(v)); return v; }
static inline uint16_t rd_ldtr(void) { uint16_t v; __asm__ __volatile__("sldt %0" : "=r"(v)); return v; }
static inline uint64_t rd_dr7(void)  { uint64_t v; __asm__ __volatile__("mov %%dr7, %0" : "=r"(v)); return v; }
static inline void wr_dr7(uint64_t v) { __asm__ __volatile__("mov %0, %%dr7" : : "r"(v)); }

/* int hvf_vmx_enter(uint64_t *gpr)
   gpr is the vcpu's shadow array, indexed by hv_x86_reg_t (slot * 8 below).
   Records the stack pointer and the exit label as the host's RSP and RIP,
   loads the guest's general registers and enters. Returns 0 after a VM exit
   with the guest's registers stored back, 1 if the entry itself failed
   (VMfail: nothing ran, nothing changed). Shape follows NetBSD NVMM's
   vmx_vmlaunch / vmx_resume_rip; no code is taken from it. */
int hvf_vmx_enter(uint64_t *gpr);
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
"Lhvf_vmx_fail:\n"                      /* VMLAUNCH fell through */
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
    if (ctl_has_efer()) bad |= vmx_vmwrite(0x2c02, hvf_rdmsr(MSR_EFER));
    return bad;
}

/* Everything a VM exit loads or resets on the host, read back so a wrong
   host-state field or a forgotten restore is seen here, not as corruption
   later. Taken twice with interrupts off on one CPU: just before entry and
   after the restores. Any difference stops all further entries. */
static const char *const host_item_name[] = {
    "GDTR base", "GDTR limit", "IDTR base", "IDTR limit", "LDTR", "TR",
    "CS", "SS", "DS", "ES", "FS", "GS", "CR0", "CR2", "CR3", "CR4", "DR6", "DR7",
    "EFER", "FS base", "GS base", "KERNEL_GS base",
    "SYSENTER_CS", "SYSENTER_ESP", "SYSENTER_EIP", "STAR", "LSTAR", "DEBUGCTL",
};
#define HVF_NHOST (sizeof(host_item_name) / sizeof(host_item_name[0]))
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
    *p++ = rd_dr6(); *p++ = rd_dr7();
    *p++ = hvf_rdmsr(MSR_EFER);
    *p++ = hvf_rdmsr(MSR_FS_BASE); *p++ = hvf_rdmsr(MSR_GS_BASE);
    *p++ = hvf_rdmsr(MSR_KERNEL_GS_BASE);
    *p++ = hvf_rdmsr(MSR_SYSENTER_CS); *p++ = hvf_rdmsr(MSR_SYSENTER_ESP);
    *p++ = hvf_rdmsr(MSR_SYSENTER_EIP);
    *p++ = hvf_rdmsr(MSR_STAR); *p++ = hvf_rdmsr(MSR_LSTAR);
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

int hvf_vmx_vcpu_run(struct hvf_vm *vm, uint32_t vcpu,
                     uint32_t *exit_reason, uint64_t *qualification) {
    struct hvf_vcpu *v = vcpu_get(vm, vcpu);
    struct hvf_dtr gdtr, idtr;
    uint16_t ldtr, ds, es, fs, gs;
    uint64_t dr7, debugctl, eptp, reason = 0, qual = 0, info = 0, err = 0;
    uint64_t invept_type, activity = 0, excbm = 0, efer = 0, host_cr2;
    struct host_snap before, after;
    uint32_t tr_limit;
    int bad = 0, fail, differ = -1;

    *exit_reason = 0;
    *qualification = 0;
    if (!v) return 1;
    if (hvf_host_damaged) return 1;
    /* A VM exit sets the TR limit to 0x67 and this kext does not reload TR.
       That is only right if 0x67 is what the host's TSS descriptor says. */
    tr_limit = seg_desc_limit(rd_tr());
    if (tr_limit != 0x67) {
        printf("hvf: refusing entry, host TSS limit is %#x, not 0x67\n", tr_limit);
        return 1;
    }
    eptp = hvf_ept_pointer(&vm->ept);
    invept_type = (hvf_rdmsr(MSR_VMX_EPT_VPID_CAP) & (1ull << 26)) ? 2 : 1;

    if (vmcs_enter(v)) return 1;

    /* A VM exit leaves DS, ES, FS and GS holding the host selector fields,
       which cannot carry RPL or TI bits. DS and ES are put back below. FS and
       GS cannot be reloaded without wiping their bases, and GS's base is this
       CPU's kernel data, so a caller whose FS or GS would change is refused. */
    ds = rd_ds(); es = rd_es(); fs = rd_fs(); gs = rd_gs();
    /* A DS or ES that selects from the LDT is refused too: reloading it
       after the exit would fault, with interrupts off, if the LDT entry it
       was loaded from has since changed. */
    if ((fs & 7) || (gs & 7) || (ds & 4) || (es & 4)) {
        vmcs_leave(v);
        printf("hvf: refusing entry with ds=%#x es=%#x fs=%#x gs=%#x\n", ds, es, fs, gs);
        return 1;
    }

    bad |= ctl_apply_all();
    /* Same rules as hvf_vmx_vmcs_write, for fields never written. */
    bad |= vmx_vmread(VMCS_ACTIVITY, &activity);
    bad |= activity > 1;
    bad |= vmx_vmread(VMCS_EXC_BITMAP, &excbm);
    bad |= vmx_vmwrite(VMCS_EXC_BITMAP, excbm | EXC_BITMAP_FORCED);
    if (ctl_has_efer()) {
        bad |= vmx_vmread(VMCS_GUEST_EFER, &efer);
        bad |= vmx_vmwrite(VMCS_GUEST_EFER, efer & ~1ull);
    }
    bad |= vmx_vmwrite(0x201a, eptp);       /* EPT pointer */
    bad |= vmx_vmwrite(0x2800, ~0ull);      /* VMCS link pointer: none */
    bad |= vmx_vmwrite(0x400a, 0);          /* CR3-target count */
    bad |= vmx_vmwrite(0x400e, 0);          /* exit MSR-store count */
    bad |= vmx_vmwrite(0x4010, 0);          /* exit MSR-load count */
    bad |= vmx_vmwrite(0x4014, 0);          /* entry MSR-load count */
    bad |= host_state_write();
    /* The paging-structure pages may have belonged to an earlier VM with the
       same PML4 address, so cached guest-physical mappings cannot be trusted. */
    bad |= vmx_invept(invept_type, eptp);
    if (bad) {
        vmcs_leave(v);
        printf("hvf: entry setup failed\n");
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

    fail = hvf_vmx_enter(v->gpr);

    if (!fail) v->cr2 = rd_cr2();
    wr_cr2(host_cr2);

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
        if (differ >= 0) hvf_host_damaged = 1;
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
    } else {
        (void)vmx_vmread(0x4400, &err);     /* VM-instruction error */
    }
    /* Turns interrupts back on, which delivers the external interrupt that
       caused a reason-1 exit. */
    vmcs_leave(v);

    if (fail) {
        printf("hvf: VMLAUNCH failed, VM-instruction error %llu\n", err);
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

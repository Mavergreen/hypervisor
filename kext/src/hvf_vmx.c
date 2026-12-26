#include "hvf_vmx.h"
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
#define HVF_NGPR   (REG_R15 + 1)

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

struct hvf_vcpu {
    int             used;
    struct hvf_page vmcs;
    uint64_t        gpr[HVF_NGPR];
    /* Valid between vmcs_enter and vmcs_leave. */
    boolean_t       saved_intr;
    uint64_t        prev_vmcs;
};

struct hvf_vm {
    struct hvf_vcpu vcpu[HVF_MAX_VCPU];
    struct hvf_ept  ept;
    struct hvf_pin  pin[HVF_MAX_PINS];   /* guest memory, wired while mapped */
    int             npins;
};

static inline uint64_t hvf_rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ __volatile__("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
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
    pin = &vm->pin[vm->npins];
    if (hvf_user_pin(pin, task, uva, size)) return 1;
    for (uint64_t off = 0; off < size; off += 0x1000) {
        uint64_t hpa = hvf_user_pin_phys(pin, off);
        if (!hpa || hvf_ept_map_page(&vm->ept, gpa + off, hpa, perms)) {
            /* Entries already installed stay, pointing at pages about to be
               unwired. Nothing can run yet; Task 8 flushes before entry. */
            hvf_user_unpin(pin);
            return 1;
        }
    }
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
    if (!v || vmcs_enter(v)) return 1;
    fail = vmx_vmread(field, val);
    vmcs_leave(v);
    return fail;
}
int hvf_vmx_vmcs_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t field, uint64_t val) {
    struct hvf_vcpu *v = vcpu_get(vm, vcpu);
    int fail;
    if (!v) return 1;
    if (field_is_kext_owned(field)) return 0;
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
    if (reg < REG_RAX || reg > REG_R15) return 1;
    *val = v->gpr[reg];
    return 0;
}
int hvf_vmx_reg_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t reg, uint64_t val) {
    struct hvf_vcpu *v = vcpu_get(vm, vcpu);
    uint32_t field = reg_vmcs_field(reg);
    if (!v) return 1;
    if (field) return hvf_vmx_vmcs_write(vm, vcpu, field, val);
    if (reg < REG_RAX || reg > REG_R15) return 1;
    v->gpr[reg] = val;
    return 0;
}

/* Value layout is the MSR's and Apple's: low dword = bits that must be 1,
   high dword = bits that may be 1. */
int hvf_vmx_cap_read(uint32_t field, uint64_t *val) {
    int has_true = (hvf_rdmsr(MSR_VMX_BASIC) >> 55) & 1;
    switch (field) {
    case 0: *val = hvf_rdmsr(has_true ? MSR_VMX_TRUE_PINBASED  : MSR_VMX_PINBASED);  return 0;
    case 1: *val = hvf_rdmsr(has_true ? MSR_VMX_TRUE_PROCBASED : MSR_VMX_PROCBASED); return 0;
    case 2:
        /* The secondary-controls MSR exists only if primary bit 31 may be 1. */
        if (!((hvf_rdmsr(MSR_VMX_PROCBASED) >> 63) & 1)) { *val = 0; return 0; }
        *val = hvf_rdmsr(MSR_VMX_PROCBASED2);
        return 0;
    case 3: *val = hvf_rdmsr(has_true ? MSR_VMX_TRUE_ENTRY : MSR_VMX_ENTRY); return 0;
    case 4: *val = hvf_rdmsr(has_true ? MSR_VMX_TRUE_EXIT  : MSR_VMX_EXIT);  return 0;
    default: return 1;
    }
}

int hvf_vmx_vcpu_run(struct hvf_vm *vm, uint32_t vcpu,
                     uint32_t *exit_reason, uint64_t *qualification) {
    (void)vm; (void)vcpu;
    *exit_reason = 0;
    *qualification = 0;
    return 0;
}

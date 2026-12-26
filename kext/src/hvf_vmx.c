#include "hvf_vmx.h"
#include "hvf_ept.h"
#include <libkern/libkern.h>
#include <sys/malloc.h>
#include <string.h>
#include <i386/vmx.h>

#define HVF_MAX_VCPU 4
#define HVF_NREG     51      /* HV_X86_REGISTERS_MAX in the shim's hv.h */

#define MSR_VMX_BASIC          0x480
#define MSR_VMX_PINBASED       0x481
#define MSR_VMX_PROCBASED      0x482
#define MSR_VMX_EXIT           0x483
#define MSR_VMX_ENTRY          0x484
#define MSR_VMX_PROCBASED2     0x48b
#define MSR_VMX_TRUE_PINBASED  0x48d
#define MSR_VMX_TRUE_PROCBASED 0x48e
#define MSR_VMX_TRUE_EXIT      0x48f
#define MSR_VMX_TRUE_ENTRY     0x490

struct hvf_vcpu {
    int      used;
    uint64_t regs[HVF_NREG];
};

struct hvf_vm {
    struct hvf_vcpu vcpu[HVF_MAX_VCPU];
};

static inline uint64_t hvf_rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ __volatile__("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

int hvf_vmx_global_init(void) {
    return host_vmxon(FALSE) == VMX_OK ? 0 : 1;
}
void hvf_vmx_global_fini(void) { host_vmxoff(); }

int hvf_vmx_vm_create(struct hvf_vm **vm) {
    struct hvf_vm *p = (struct hvf_vm *)_MALLOC(sizeof(*p), M_TEMP, M_WAITOK | M_ZERO);
    if (!p) return 1;
    *vm = p;
    return 0;
}
void hvf_vmx_vm_destroy(struct hvf_vm *vm) { if (vm) _FREE(vm, M_TEMP); }

int hvf_vmx_vm_map(struct hvf_vm *vm, uint64_t uva, uint64_t gpa,
                   uint64_t size, uint32_t flags, task_t task) {
    (void)vm; (void)uva; (void)gpa; (void)size; (void)flags; (void)task;
    return 0;
}

int hvf_vmx_vcpu_create(struct hvf_vm *vm, uint32_t *vcpuid) {
    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++) {
        if (!vm->vcpu[i].used) {
            memset(&vm->vcpu[i], 0, sizeof(vm->vcpu[i]));
            vm->vcpu[i].used = 1;
            *vcpuid = i;
            return 0;
        }
    }
    return 1;
}
void hvf_vmx_vcpu_destroy(struct hvf_vm *vm, uint32_t vcpu) {
    if (vcpu < HVF_MAX_VCPU) vm->vcpu[vcpu].used = 0;
}

int hvf_vmx_reg_read(struct hvf_vm *vm, uint32_t vcpu, uint32_t reg, uint64_t *val) {
    if (vcpu >= HVF_MAX_VCPU || !vm->vcpu[vcpu].used || reg >= HVF_NREG) return 1;
    *val = vm->vcpu[vcpu].regs[reg];
    return 0;
}
int hvf_vmx_reg_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t reg, uint64_t val) {
    if (vcpu >= HVF_MAX_VCPU || !vm->vcpu[vcpu].used || reg >= HVF_NREG) return 1;
    vm->vcpu[vcpu].regs[reg] = val;
    return 0;
}

int hvf_vmx_vmcs_read(struct hvf_vm *vm, uint32_t vcpu, uint32_t field, uint64_t *val) {
    (void)vm; (void)vcpu; (void)field;
    *val = 0;
    return 0;
}
int hvf_vmx_vmcs_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t field, uint64_t val) {
    (void)vm; (void)vcpu; (void)field; (void)val;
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

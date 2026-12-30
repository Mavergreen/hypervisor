#include "hvf_vmx.h"
#include "hvf_ioctl.h"
#include <libkern/libkern.h>
#include <sys/malloc.h>
#include <sys/errno.h>
#include <string.h>

#define HVF_MOCK_MAX_VCPU HVF_MAX_VCPU
#define HVF_MOCK_NREG     HV_X86_REG_MAX_LOCAL
#define HV_X86_REG_MAX_LOCAL 51   /* mirrors hv.h HV_X86_REGISTERS_MAX */
#define HVF_MOCK_MAX_VMCS 0x6c02  /* covers standard VMCS field encodings */

struct hvf_vcpu_mock {
    int      used;
    uint64_t regs[HVF_MOCK_NREG];
    /* sparse VMCS store: small assoc list keeps the mock simple */
    uint32_t vmcs_field[64];
    uint64_t vmcs_value[64];
    int      vmcs_count;
};

struct hvf_vm {
    struct hvf_vcpu_mock vcpu[HVF_MOCK_MAX_VCPU];
    int mapped;   /* count of successful hvf_vmx_vm_map calls */
};

int hvf_vmx_lock_check(void) { return 0; }
int hvf_vmx_global_init(void) { return 0; }
void hvf_vmx_global_fini(void) {}

int hvf_vmx_vm_create(struct hvf_vm **vm, volatile uint32_t *kick_flag,
                      volatile int *in_run) {
    struct hvf_vm *p = (struct hvf_vm *)_MALLOC(sizeof(*p), M_TEMP, M_WAITOK | M_ZERO);
    (void)kick_flag; (void)in_run;
    if (!p) return 1;
    *vm = p;
    return 0;
}
void hvf_vmx_vm_destroy(struct hvf_vm *vm) { if (vm) _FREE(vm, M_TEMP); }

int hvf_vmx_vm_map(struct hvf_vm *vm, uint64_t uva, uint64_t gpa,
                   uint64_t size, uint32_t flags, task_t task) {
    (void)uva; (void)gpa; (void)size; (void)flags; (void)task;
    if (!vm) return EINVAL;
    vm->mapped++;
    return 0;
}

int hvf_vmx_vcpu_create(struct hvf_vm *vm, uint32_t *vcpuid) {
    for (uint32_t i = 0; i < HVF_MOCK_MAX_VCPU; i++) {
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
    if (vcpu < HVF_MOCK_MAX_VCPU) vm->vcpu[vcpu].used = 0;
}

int hvf_vmx_reg_read(struct hvf_vm *vm, uint32_t vcpu, uint32_t reg, uint64_t *val) {
    if (vcpu >= HVF_MOCK_MAX_VCPU || reg >= HVF_MOCK_NREG) return 1;
    *val = vm->vcpu[vcpu].regs[reg];
    return 0;
}
int hvf_vmx_reg_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t reg, uint64_t val) {
    if (vcpu >= HVF_MOCK_MAX_VCPU || reg >= HVF_MOCK_NREG) return 1;
    vm->vcpu[vcpu].regs[reg] = val;
    return 0;
}

int hvf_vmx_vmcs_read(struct hvf_vm *vm, uint32_t vcpu, uint32_t field, uint64_t *val) {
    if (vcpu >= HVF_MOCK_MAX_VCPU) return 1;
    struct hvf_vcpu_mock *v = &vm->vcpu[vcpu];
    for (int i = 0; i < v->vmcs_count; i++)
        if (v->vmcs_field[i] == field) { *val = v->vmcs_value[i]; return 0; }
    *val = 0;   /* unset field reads as 0 */
    return 0;
}
int hvf_vmx_vmcs_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t field, uint64_t val) {
    if (vcpu >= HVF_MOCK_MAX_VCPU) return 1;
    struct hvf_vcpu_mock *v = &vm->vcpu[vcpu];
    for (int i = 0; i < v->vmcs_count; i++)
        if (v->vmcs_field[i] == field) { v->vmcs_value[i] = val; return 0; }
    if (v->vmcs_count >= 64) return 1;
    v->vmcs_field[v->vmcs_count] = field;
    v->vmcs_value[v->vmcs_count] = val;
    v->vmcs_count++;
    return 0;
}

int hvf_vmx_cap_read(uint32_t field, uint64_t *val) {
    /* A sentinel no CPU reports ("MOCK" in the allowed-1 dword), so the probe
       can tell mock from hardware. */
    (void)field;
    *val = 0x4d4f434b00000000ull;
    return 0;
}

int hvf_vmx_raw_caps(struct hvf_rawcaps *out) {
    memset(out, 0, sizeof(*out));
    return 0;
}

int hvf_vmx_vm_unmap(struct hvf_vm *vm, uint64_t gpa, uint64_t size) {
    (void)vm; (void)gpa; (void)size;
    return 0;
}
int hvf_vmx_vm_protect(struct hvf_vm *vm, uint64_t gpa, uint64_t size, uint32_t flags) {
    (void)vm; (void)gpa; (void)size; (void)flags;
    return 0;
}

int hvf_vmx_invalidate_tlb(struct hvf_vm *vm, uint32_t vcpu) { (void)vm; (void)vcpu; return 0; }
int hvf_vmx_exec_time(struct hvf_vm *vm, uint32_t vcpu, uint64_t *ns) {
    (void)vm; (void)vcpu;
    *ns = 0;
    return 0;
}

int hvf_vmx_msr_read(struct hvf_vm *vm, uint32_t vcpu, uint32_t msr, uint64_t *val) {
    (void)vm; (void)vcpu; (void)msr;
    *val = 0;
    return 0;
}
int hvf_vmx_msr_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t msr, uint64_t val) {
    (void)vm; (void)vcpu; (void)msr; (void)val;
    return 0;
}
int hvf_vmx_msr_native(struct hvf_vm *vm, uint32_t vcpu, uint32_t msr, int enable) {
    (void)vm; (void)vcpu; (void)msr; (void)enable;
    return 0;
}

int hvf_vmx_fpstate_read(struct hvf_vm *vm, uint32_t vcpu, void *buf, uint32_t size) {
    (void)vm; (void)vcpu;
    memset(buf, 0, size);
    return 0;
}
int hvf_vmx_fpstate_write(struct hvf_vm *vm, uint32_t vcpu, const void *buf, uint32_t size) {
    (void)vm; (void)vcpu; (void)buf; (void)size;
    return 0;
}

void hvf_vmx_vcpu_kick(struct hvf_vm *vm, uint32_t vcpu) { (void)vm; (void)vcpu; }
void hvf_vmx_vcpu_kick_slot(volatile uint32_t *kick_flag, volatile int *in_run,
                            uint32_t vcpu) {
    (void)kick_flag; (void)in_run; (void)vcpu;
}
void hvf_vmx_vm_clear_all(struct hvf_vm *vm) { (void)vm; }
void hvf_vmx_set_sleeping(int sleeping) { (void)sleeping; }

int hvf_vmx_vcpu_run(struct hvf_vm *vm, uint32_t vcpu, uint32_t reenter,
                     uint32_t *exit_reason, uint64_t *qualification, uint32_t *kicked) {
    (void)vm; (void)vcpu; (void)reenter;
    *kicked = 0;
    *exit_reason = 10;     /* 10 == EXIT_REASON_CPUID (mock pretends the guest hit CPUID) */
    *qualification = 0;
    return 0;
}

#ifndef HVF_VMX_H
#define HVF_VMX_H
#include <stdint.h>
#include <mach/mach_types.h>   /* task_t */

#ifdef __cplusplus
extern "C" {
#endif

struct hvf_vm;
#define HVF_MAX_VCPU 16
#define HVF_MAX_VM   64

/* Bare-metal safety gate run in kmod_start before IOKit matching.
 * Returns 0 if allowed to load, non-zero if refused. */
int  hvf_vmx_lock_check(void);

/* Returns 0 on success, non-zero errno-style on failure.
 * Mock (Phase 1) and real (Phase 2) both implement this exact interface. */
int  hvf_vmx_global_init(void);
void hvf_vmx_global_fini(void);

int  hvf_vmx_vm_create(struct hvf_vm **vm, volatile uint32_t *kick_flag,
                       volatile int *in_run);
void hvf_vmx_vm_destroy(struct hvf_vm *vm);
int  hvf_vmx_vm_map(struct hvf_vm *vm, uint64_t uva, uint64_t gpa,
                    uint64_t size, uint32_t flags, task_t task);
/* Unmapping what was never mapped succeeds. Either may cover part of a range. */
int  hvf_vmx_vm_unmap(struct hvf_vm *vm, uint64_t gpa, uint64_t size);
int  hvf_vmx_vm_protect(struct hvf_vm *vm, uint64_t gpa, uint64_t size, uint32_t flags);
int  hvf_vmx_vcpu_create(struct hvf_vm *vm, uint32_t *vcpuid);
void hvf_vmx_vcpu_destroy(struct hvf_vm *vm, uint32_t vcpuid);
int  hvf_vmx_reg_read (struct hvf_vm *vm, uint32_t vcpu, uint32_t reg,   uint64_t *val);
int  hvf_vmx_reg_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t reg,   uint64_t  val);
int  hvf_vmx_vmcs_read (struct hvf_vm *vm, uint32_t vcpu, uint32_t field, uint64_t *val);
int  hvf_vmx_vmcs_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t field, uint64_t  val);
int  hvf_vmx_cap_read(uint32_t field, uint64_t *val);
struct hvf_rawcaps;
int  hvf_vmx_raw_caps(struct hvf_rawcaps *out);
/* The MSRs kept for a guest: STAR, LSTAR, CSTAR, FMASK, KERNEL_GS_BASE,
   TSC_AUX, FS and GS base, SYSENTER_CS/ESP/EIP, EFER and TSC. A value the CPU
   would fault on, or any other MSR, is refused. "Native" lets the guest read
   and write one without an exit (TSC: read only; EFER: never). */
int  hvf_vmx_msr_read(struct hvf_vm *vm, uint32_t vcpu, uint32_t msr, uint64_t *val);
int  hvf_vmx_msr_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t msr, uint64_t val);
int  hvf_vmx_msr_native(struct hvf_vm *vm, uint32_t vcpu, uint32_t msr, int enable);
/* The guest's extended state as a standard-format XSAVE area, 512 to 4096
   bytes. A write that XRSTOR would fault on is refused. */
int  hvf_vmx_fpstate_read(struct hvf_vm *vm, uint32_t vcpu, void *buf, uint32_t size);
int  hvf_vmx_fpstate_write(struct hvf_vm *vm, uint32_t vcpu, const void *buf, uint32_t size);
/* Translations are flushed before every entry as it is, so this only checks
   the vcpu. */
int  hvf_vmx_invalidate_tlb(struct hvf_vm *vm, uint32_t vcpu);
/* Nanoseconds the vcpu has spent between VM entry and VM exit. */
int  hvf_vmx_exec_time(struct hvf_vm *vm, uint32_t vcpu, uint64_t *ns);
/* reenter and *kicked: see struct hvf_run_args. */
int  hvf_vmx_vcpu_run(struct hvf_vm *vm, uint32_t vcpu, uint32_t reenter,
                      uint32_t *exit_reason, uint64_t *qualification, uint32_t *kicked);
/* Makes the vcpu's current run, or else its next one, return. The _slot
   variant takes no lock and does not touch the VM, so it is safe against a
   concurrent destroy when the caller owns kick_flag and in_run. */
void hvf_vmx_vcpu_kick(struct hvf_vm *vm, uint32_t vcpu);
void hvf_vmx_vcpu_kick_slot(volatile uint32_t *kick_flag, volatile int *in_run,
                            uint32_t vcpu);
/* Clears any persistent VMCS state for all vcpus in the VM (e.g. before sleep). */
void hvf_vmx_vm_clear_all(struct hvf_vm *vm);
/* Disable persistent VMCS across ioctls while transitioning into sleep. */
void hvf_vmx_set_sleeping(int sleeping);

#ifdef __cplusplus
}
#endif

#endif

#ifndef HVF_COUNT_H
#define HVF_COUNT_H
#include <stdint.h>
/* Counters under kern.hvf, read-only, zero at load. The updates neither
   allocate, log nor block: they run without a lock, some with interrupts off. */
int  hvf_count_init(void);
void hvf_count_fini(void);
/* One VM entry that ran, by its exit reason, and how long (in mach absolute
   time) it kept interrupts off, the guest's own time left out. */
void hvf_count_entry(uint32_t reason, uint64_t irqoff_abs);
/* The host's state was compared after an entry. */
void hvf_count_selfcheck(void);
/* running: the kick found its vcpu inside a run call. */
void hvf_count_kick(int running);
/* A VM entry used VMRESUME instead of VMLAUNCH. */
void hvf_count_resume(void);
/* hvf_vmcs_enter found another hypervisor's VMCS current and fell back. */
void hvf_count_vmcs_fallback(void);
#endif

#ifndef PROBE_HARNESS_H
#define PROBE_HARNESS_H
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include <Hypervisor/hv.h>
#include <Hypervisor/hv_vmx.h>
#include "hvf_private.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int failures;
extern int oracle;   /* --oracle: Apple's framework; skip checks of our kext's own limits */
extern int mock;     /* the kext is the Phase 1 mock: only the call protocol is real */
extern int quiet;    /* repeat runs print failures only */
/* How long, in ms, something may take that should be prompt: ms on a single
   run; 2 s when iterating, which is done under load. With no VM at all, a
   spinning thread in the dev guest was seen to lose the CPU for 331 ms (two
   `yes` and an awk beside it). */
extern int soak;
extern const char *probe_path;  /* this program, for tests that need a second process */
#define PROMPT(ms) (soak ? 2000 : (ms))

double ms_since(uint64_t t0);    /* t0 from mach_absolute_time() */

#define CHECK(cond, msg) do { \
    if (cond) { if (!quiet) printf("PASS: %s\n", msg); } \
    else { printf("FAIL: %s\n", msg); failures++; } \
} while (0)
#define OK(expr) ((expr) == HV_SUCCESS)

#define RWX (HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC)

/* A guest program assembled into the probe from probe/guest/NAME.s. */
#define GUEST(name) extern const unsigned char guest_##name##_start[], guest_##name##_end[]
void guest_load(void *page, const void *start, const void *end);

/* VMWRITE that counts a failure and names the field. Silent on success. */
void vmw(hv_vcpuid_t vcpu, uint32_t field, uint64_t val);
uint32_t cap2ctrl(uint64_t cap, uint32_t want);

/* Complete guest state for a vcpu, written through the VMCS. RIP, RSP and the
   general registers are the caller's. */
void guest_state_real(hv_vcpuid_t vcpu);      /* 16-bit real mode */
void guest_state_prot32(hv_vcpuid_t vcpu);    /* flat 32-bit protected mode, paging off */
void guest_state_long(hv_vcpuid_t vcpu, uint64_t cr3);  /* 64-bit mode, paging through cr3 */

/* Page tables for guest_state_long at GPA 0x1000 to 0x3fff of mem: the first
   2 MiB mapped onto itself. Pass 0x1000 as cr3. */
void long_tables(void *mem);

/* Runs until an exit that is not a host interrupt. Returns the exit reason
   field, or ~0 if the run call itself failed. */
uint64_t run_to_exit(hv_vcpuid_t vcpu);

/* The guest program guest/long.s and its data under long_tables: guest memory
   of LONG_MEM bytes at GPA 0. */
#define LONG_MEM  0x10000
#define LONG_CODE 0x4000ull
#define LONG_DATA 0x5000ull

/* One VM with one vcpu and one page of guest memory mapped RWX at gpa. */
struct testvm { hv_vcpuid_t vcpu; void *page; uint64_t gpa; int ok; };
int  testvm_open(struct testvm *t, uint64_t gpa);
void testvm_close(struct testvm *t);

/* Segment register field encodings, for state setup and --dump. */
struct segfields { uint32_t sel, base, lim, ar; };
extern const struct segfields seg_fields[8];  /* CS ES SS DS FS GS LDTR TR */

/* Tests. */
void t_skeleton(int dump);
void t_prot32(void);
void t_kick(void);
void t_mem(void);
void t_largemap(void);
void t_regs(void);
void t_long(void);
void t_fpu(void);
void t_irq(void);
void t_count(void);
void t_smp(void);
void t_multivm(void);
void t_wiredcap(void);
int  multivm_worker(const char *mode);
int  fresh_dump(void);           /* create, dump the VMCS, destroy; never enters */
int  risky(const char *step);    /* values real CPUs may refuse; 2 = no such step */
int  spin_forever(void);
int  bad_entries(long n);
int  kick_latency(int n);

#endif

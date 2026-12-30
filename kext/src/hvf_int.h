#ifndef HVF_INT_H
#define HVF_INT_H
/* Shared by the files that make up the real VMX core. Nothing outside the
   kext includes this. */
#include "hvf_vmx.h"
#include "hvf_ioctl.h"
#include <libkern/OSAtomic.h>
#include "hvf_ept.h"
#include "hvf_count.h"
#include <libkern/libkern.h>
#include <sys/malloc.h>
#include <sys/errno.h>
#include <string.h>
#include <i386/vmx.h>
#include <i386/machine_routines.h>
#include "hvf_mem.h"
#include <kern/locks.h>
#include <kern/task.h>
#include <kern/clock.h>
#include <mach/vm_param.h>
/* Indices into Apple's hv_x86_reg_t (shim hv.h). RIP, RFLAGS and RSP live in
   the VMCS; RAX..R15 live in the shadow array, which is indexed the same way. */
#define REG_RIP    0
#define REG_RFLAGS 1
#define REG_RAX    2
#define REG_RSP    8
#define REG_R15    17
#define REG_CS     18
#define REG_TSS_AR 35
#define REG_CR0    36
#define REG_CR2    38
#define REG_CR3    39
#define REG_CR4    40
#define REG_DR0    41
#define REG_DR3    44
#define REG_DR4    45
#define REG_DR5    46
#define REG_DR6    47
#define REG_DR7    48
#define REG_TPR    49
#define REG_XCR0   50
/* What MOV to DR6 keeps: B0 to B3, BD, BS, BT. Bits 4 to 11 and 16 to 31
   read as 1 (bit 16 is RTM's, on CPUs that have it; none of ours does). */
#define DR6_WRITABLE 0xe00full
#define DR6_FIXED1   0xffff0ff0ull
#define HVF_NGPR   (REG_R15 + 1)
#define HVF_MAX_CPU 64
/* Wired pages owned by one vCPU: vmcs, msr_bitmap, 3 fpu pages, vapic. */
#define HVF_VCPU_WIRED_BYTES (6ull * PAGE_SIZE)

#define VMCS_PIN_CTLS      0x4000
#define VMCS_PROC_CTLS     0x4002
#define VMCS_EXIT_CTLS     0x400c
#define VMCS_ENTRY_CTLS    0x4012
#define VMCS_PROC2_CTLS    0x401e
#define VMCS_GUEST_EFER    0x2806
#define VMCS_EXC_BITMAP    0x4004
#define VMCS_ACTIVITY      0x4826
#define VMCS_ENTRY_INTR_INFO 0x4016
#define VMCS_ENTRY_EXC_ERR   0x4018
#define VMCS_ENTRY_INSTR_LEN 0x401a
/* #DB (1) and #AC (17) are always intercepted: delivered to a guest that
   keeps re-raising them, they loop inside the CPU with no instruction
   boundary, so no interrupt could ever force an exit. #MC (18) is the
   host's to handle, whoever was running. */
#define EXC_BITMAP_FORCED  ((1u << 1) | (1u << 17) | (1u << 18))
/* CR0.NW and CD pass through both VM entry and VM exit unchanged, so a guest
   that set them would leave the host's caches off (measured under Fusion:
   host CR0 0x80010033 before, 0xc0010033 after). The guest never owns them. */
#define VMCS_CR0_MASK      0x6000
#define VMCS_GUEST_CR0     0x6800
#define CR0_NW_CD          0x60000000ull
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
#define MSR_CSTAR              0xc0000083
#define MSR_FMASK              0xc0000084
#define MSR_TSC_AUX            0xc0000103
#define MSR_TSC                0x10
#define VMCS_TSC_OFFSET        0x2010
#define VMCS_MSR_BITMAP        0x2004
#define VMCS_VAPIC_PAGE        0x2012
#define VMCS_TPR_THRESHOLD     0x401c
#define VAPIC_TPR              0x80
#define HVF_NSWMSR             6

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

#include "hvf_tsc.h"

struct hvf_vcpu {
    struct hvf_tsc tsc;
    int             used;
    struct hvf_page vmcs;
    uint64_t        gpr[HVF_NGPR];
    uint64_t        cr2;            /* not a VMCS field: carried by hand */
    /* Valid between vmcs_enter and vmcs_leave. */
    boolean_t       saved_intr;
    /* hvf_msr.c: the guest's and, during an entry, the host's values of the
       MSRs swapped by hand; which of them the guest may write itself; and
       the MSR bitmap page. */
    uint64_t        msr_guest[HVF_NSWMSR], msr_host[HVF_NSWMSR];
    uint32_t        msr_native;
    struct hvf_page msr_bitmap;
    /* hvf_fpu.c: the guest's extended state and XCR0; the host's state
       while the guest's is loaded; a second save of the host's for the
       self-check; and what the host's XCR0 and CR0.TS were. */
    struct hvf_page fpu_guest, fpu_host, fpu_check;
    uint64_t        xcr0, fpu_host_xcr0, fpu_host_ts;
    /* Debug registers the guest owns between entries. DR7 is in the VMCS. */
    uint64_t        dr[4], dr6;
    uint64_t        dr45[2];        /* DR4, DR5: kept for the client, never loaded */
    /* The virtual-APIC page. Only the task priority, the byte at 0x80, is
       used: with the TPR shadow, CR8 accesses go there. */
    struct hvf_page vapic;
    uint64_t        exec_abs;       /* mach absolute time spent in the guest */
    /* The last run returned for a kick without entering the guest; these
       stand in for the exit fields. See synth_host_intr_exit. */
    uint32_t        synth, synth_idt, synth_err, synth_len;
    uint64_t        prev_vmcs;
    uint64_t        last_eptp, last_ept_gen;
    int             last_apic, tlb_flush, vmcs_inited;
    volatile int    loaded_cpu;
    int             launched, vmcs_keep;
    uint64_t        irqoff_from, irqoff_to;     /* set by vmcs_enter and vmcs_leave */
};

struct hvf_vm {
    struct hvf_vcpu vcpu[HVF_MAX_VCPU];
    struct hvf_ept  ept;
    /* Guest memory, wired while mapped: ranges that do not overlap, in no
       order. A vcpu holds ept_lock shared across each single VM entry;
       whoever changes the EPT or the ranges holds it exclusively, so no
       vcpu is in the guest while a page is taken away. */
    struct hvf_range *ranges;
    lck_rw_t        *ept_lock;
    lck_mtx_t       *vm_lock;
    lck_mtx_t       *vcpu_lock[HVF_MAX_VCPU];
    volatile int     dying[HVF_MAX_VCPU];
    volatile uint32_t kick_flag_buf[HVF_MAX_VCPU];
    volatile int     in_run_buf[HVF_MAX_VCPU];
    volatile uint32_t *kick_flag;
    volatile int    *in_run;
    struct hvf_tsc   tsc_base;
};

static inline int hvf_canonical(uint64_t v) { return (uint64_t)((int64_t)(v << 16) >> 16) == v; }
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
/* type 1 flushes mappings made with one EPTP, type 2 with all of them. */
static inline int vmx_invept(uint64_t type, uint64_t eptp) {
    struct { uint64_t eptp, zero; } desc = { eptp, 0 };
    uint8_t fail;
    __asm__ __volatile__("invept %1, %2; setna %0"
                         : "=&q"(fail) : "m"(desc), "r"(type) : "cc", "memory");
    return fail;
}


static inline struct hvf_vcpu *hvf_vcpu_get(struct hvf_vm *vm, uint32_t vcpu) {
    if (!vm || vcpu >= HVF_MAX_VCPU || !vm->vcpu[vcpu].used) return NULL;
    return &vm->vcpu[vcpu];
}

/* hvf_vmx.c */
int  hvf_tsc_sync(struct hvf_vcpu *v);
int  hvf_tsc_msr(struct hvf_vcpu *v, uint64_t *value, int write);
int  hvf_vmcs_enter(struct hvf_vcpu *v);
void hvf_vmcs_leave(struct hvf_vcpu *v);
void hvf_vmcs_clear(struct hvf_vcpu *v);
void hvf_vmcs_clear_all(struct hvf_vm *vm);

/* hvf_run.c */
void hvf_kick_reset(struct hvf_vm *vm, uint32_t vcpu);
/* 1 and *val set if the field is one a kick-only return stands in for. */
int  hvf_synth_read(struct hvf_vcpu *v, uint32_t field, uint64_t *val);

/* hvf_msr.c */
int  hvf_has_rdtscp(void);
int  hvf_msr_init(struct hvf_vcpu *v);
void hvf_msr_fini(struct hvf_vcpu *v);
/* Both inside the interrupts-off window around an entry. */
void hvf_msr_guest_load(struct hvf_vcpu *v);
void hvf_msr_host_restore(struct hvf_vcpu *v, int entered);

/* hvf_fpu.c */
int  hvf_fpu_usable(void);
int  hvf_fpu_init(struct hvf_vcpu *v);
void hvf_fpu_fini(struct hvf_vcpu *v);
int  hvf_fpu_xcr0_ok(uint64_t xcr0);
/* Both inside the interrupts-off window around an entry. The restore
   returns non-zero if the host's state did not come back as it was. */
void hvf_fpu_guest_load(struct hvf_vcpu *v);
int  hvf_fpu_host_restore(struct hvf_vcpu *v);

/* hvf_ctl.c */
int  hvf_field_is_kext_owned(uint32_t field);
/* Makes *val a value this kext will program for a control field; any other
   field is left alone. Non-zero if the CPU lacks a control the host's safety
   needs. */
int  hvf_ctl_clamp(uint32_t field, uint64_t *val);
int  hvf_ctl_apply_all(void);      /* caller has the VMCS loaded */
int  hvf_ctl_has_efer(void);

#endif

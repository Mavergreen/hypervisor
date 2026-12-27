/* The guest's own copies of the MSRs a 64-bit kernel uses, and the bitmap
   that says which of them it may touch without an exit. Written from Intel
   SDM Vol 3C ("MSR-Bitmap Address") and Vol 4. */
#include "hvf_int.h"

/* Swapped by hand around every entry: nothing in the VMCS carries them. */
enum { SW_STAR, SW_LSTAR, SW_CSTAR, SW_FMASK, SW_KGS, SW_TSC_AUX, SW_N };
static const uint32_t sw_msr[SW_N] = {
    MSR_STAR, MSR_LSTAR, MSR_CSTAR, MSR_FMASK, MSR_KERNEL_GS_BASE, MSR_TSC_AUX,
};
_Static_assert(SW_N == HVF_NSWMSR, "hvf_int.h has the wrong count");

/* IA32_TSC_AUX exists only with RDTSCP; touching it otherwise faults. */
int hvf_has_rdtscp(void) {
    uint32_t a = 0x80000001, b, c = 0, d;
    __asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    (void)a; (void)b; (void)c;
    return (d >> 27) & 1;
}
static int sw_index(uint32_t msr) {
    for (int i = 0; i < SW_N; i++)
        if (sw_msr[i] == msr) return (i == SW_TSC_AUX && !hvf_has_rdtscp()) ? -1 : i;
    return -1;
}
/* The guest-state field that holds an MSR, 0 if none does. */
static uint32_t msr_field(uint32_t msr) {
    switch (msr) {
    case MSR_FS_BASE:      return 0x680e;
    case MSR_GS_BASE:      return 0x6810;
    case MSR_SYSENTER_CS:  return 0x482a;
    case MSR_SYSENTER_ESP: return 0x6824;
    case MSR_SYSENTER_EIP: return 0x6826;
    case MSR_EFER:         return hvf_ctl_has_efer() ? VMCS_GUEST_EFER : 0;
    default:               return 0;
    }
}
/* Whether the CPU would take this value in WRMSR. The swapped MSRs are
   written in the kernel with interrupts off, where a fault is a panic; the
   rest would fail the VM entry. */
static int msr_value_ok(uint32_t msr, uint64_t v) {
    switch (msr) {
    case MSR_LSTAR: case MSR_CSTAR: case MSR_KERNEL_GS_BASE:
    case MSR_FS_BASE: case MSR_GS_BASE: case MSR_SYSENTER_ESP: case MSR_SYSENTER_EIP:
        return hvf_canonical(v);
    case MSR_STAR:
        /* The low half is reserved on Intel CPUs. Under Fusion a guest's
           WRMSR of bits there was accepted, and so was the kext's reload;
           on a real CPU that is UNVERIFIED, so no client may start it. */
        return !(uint32_t)v;
    case MSR_FMASK: case MSR_TSC_AUX: case MSR_SYSENTER_CS:
        return !(v >> 32);
    case MSR_EFER:
        /* SCE, LME, LMA, NXE. LME without LMA is long mode enabled with
           paging still off; the other way round does not exist. */
        return !(v & ~0xd01ull) && ((v & (1u << 8)) || !(v & (1u << 10)));
    default:
        return 1;
    }
}

static inline uint64_t rdtsc(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

int hvf_msr_init(struct hvf_vcpu *v) {
    if (hvf_page_alloc(&v->msr_bitmap)) return 1;
    memset(v->msr_bitmap.va, 0xff, 0x1000);     /* every RDMSR and WRMSR exits */
    return 0;
}
void hvf_msr_fini(struct hvf_vcpu *v) { hvf_page_free(&v->msr_bitmap); }

/* Interrupts are off from the load to the restore. SYSCALL and SWAPGS are
   not used by the kernel in between, so the guest's values are harmless
   there; with interrupts on they would be fatal. */
void hvf_msr_guest_load(struct hvf_vcpu *v) {
    for (int i = 0; i < SW_N; i++) {
        if (i == SW_TSC_AUX && !hvf_has_rdtscp()) continue;
        v->msr_host[i] = hvf_rdmsr(sw_msr[i]);
        if (v->msr_guest[i] != v->msr_host[i]) hvf_wrmsr(sw_msr[i], v->msr_guest[i]);
    }
}
void hvf_msr_host_restore(struct hvf_vcpu *v, int entered) {
    for (int i = 0; i < SW_N; i++) {
        if (i == SW_TSC_AUX && !hvf_has_rdtscp()) continue;
        /* The guest changes KERNEL_GS_BASE with SWAPGS, and any MSR handed
           to it with WRMSR. Whatever the CPU let it store, the CPU takes back. */
        if (entered && (i == SW_KGS || (v->msr_native & (1u << i))))
            v->msr_guest[i] = hvf_rdmsr(sw_msr[i]);
        if (v->msr_guest[i] != v->msr_host[i]) hvf_wrmsr(sw_msr[i], v->msr_host[i]);
    }
}

int hvf_vmx_msr_read(struct hvf_vm *vm, uint32_t vcpu, uint32_t msr, uint64_t *val) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    int i = sw_index(msr);
    uint32_t field = msr_field(msr);
    if (!v) return 1;
    if (i >= 0) { *val = v->msr_guest[i]; return 0; }
    if (field) return hvf_vmx_vmcs_read(vm, vcpu, field, val);
    if (msr == MSR_TSC) {
        if (hvf_vmx_vmcs_read(vm, vcpu, VMCS_TSC_OFFSET, val)) return 1;
        *val += rdtsc();
        return 0;
    }
    return 1;
}
int hvf_vmx_msr_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t msr, uint64_t val) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    int i = sw_index(msr);
    uint32_t field = msr_field(msr);
    if (!v) return 1;
    /* What the guest stored itself, a client may write back as it read it. */
    if (!msr_value_ok(msr, val) && !(i >= 0 && val == v->msr_guest[i])) return 1;
    if (i >= 0) { v->msr_guest[i] = val; return 0; }
    if (field) return hvf_vmx_vmcs_write(vm, vcpu, field, val);
    /* Takes effect if the client turns TSC offsetting on. */
    if (msr == MSR_TSC) return hvf_vmx_vmcs_write(vm, vcpu, VMCS_TSC_OFFSET, val - rdtsc());
    return 1;
}

/* Bitmap layout: read bits for MSRs 0 to 0x1fff, read bits for 0xc0000000
   to 0xc0001fff, then the same two ranges for writes; 1024 bytes each. A
   set bit means exit. */
static void bitmap_set(struct hvf_vcpu *v, uint32_t msr, int write, int exits) {
    uint8_t *p = (uint8_t *)v->msr_bitmap.va + (write ? 2048 : 0) + (msr >= 0xc0000000u ? 1024 : 0);
    uint32_t bit = msr & 0x1fff;
    if (exits) p[bit / 8] |= (uint8_t)(1u << (bit % 8));
    else       p[bit / 8] &= (uint8_t)~(1u << (bit % 8));
}
int hvf_vmx_msr_native(struct hvf_vm *vm, uint32_t vcpu, uint32_t msr, int enable) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    int i = sw_index(msr);
    uint32_t field = msr_field(msr);
    if (!v) return 1;
    if (msr == MSR_TSC) {
        /* Reads only: they see the host's count plus the VMCS offset. A
           write let through would move the host's own clock. */
        bitmap_set(v, msr, 0, !enable);
        return 0;
    }
    /* EFER stays intercepted: the kext must see every change of mode. */
    if (msr == MSR_EFER || (i < 0 && !field)) return 1;
    bitmap_set(v, msr, 0, !enable);
    bitmap_set(v, msr, 1, !enable);
    if (i >= 0) {
        if (enable) v->msr_native |= 1u << i;
        else        v->msr_native &= ~(1u << i);
    }
    return 0;
}

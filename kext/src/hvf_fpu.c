/* The guest's x87, SSE and AVX state, and its XCR0. Written from Intel SDM
   Vol 1 ch. 13 ("Managing State Using the XSAVE Feature Set"). 10.9 exports
   no FPU KPI to kexts (nm of the KPI lists shows none), so this uses XSAVE
   and XRSTOR directly, inside the interrupts-off window around an entry. */
#include "hvf_int.h"

#define CR0_TS 8ull
#define XSAVE_HDR 512           /* XSTATE_BV, XCOMP_BV, 48 reserved bytes */

static inline uint64_t xgetbv0(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return ((uint64_t)hi << 32) | lo;
}
static inline void xsetbv0(uint64_t v) {
    __asm__ __volatile__("xsetbv" : : "a"((uint32_t)v), "d"((uint32_t)(v >> 32)), "c"(0));
}
/* All state the current XCR0 enables. The 64-bit forms keep the x87
   instruction and operand pointers whole. */
static inline void xsave_all(void *area) {
    /* xsave64 (%rdi): this assembler has no mnemonic for it */
    __asm__ __volatile__(".byte 0x48, 0x0f, 0xae, 0x27"
                         : : "D"(area), "a"(0xffffffffu), "d"(0xffffffffu) : "memory");
}
static inline void xrstor_all(const void *area) {
    /* xrstor64 (%rdi) */
    __asm__ __volatile__(".byte 0x48, 0x0f, 0xae, 0x2f"
                         : : "D"(area), "a"(0xffffffffu), "d"(0xffffffffu), "m"(*(const char *)area));
}
static inline uint64_t fpu_rd_cr0(void) { uint64_t v; __asm__ __volatile__("mov %%cr0, %0" : "=r"(v)); return v; }
static inline void fpu_wr_cr0(uint64_t v) { __asm__ __volatile__("mov %0, %%cr0" : : "r"(v)); }

static void cpuid_count(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    *a = leaf; *c = sub;
    __asm__ __volatile__("cpuid" : "+a"(*a), "=b"(*b), "+c"(*c), "=d"(*d));
}

/* The host must have XSAVE turned on (10.9 does that only on CPUs with AVX;
   without it this kext has no way to switch the state, and refuses to make
   a VM), and the area for what it has enabled must fit our one page. */
static uint32_t xsave_size;     /* bytes XSAVE writes with the host's XCR0 */
static uint32_t mxcsr_mask;
int hvf_fpu_usable(void) {
    uint32_t a, b, c, d;
    cpuid_count(1, 0, &a, &b, &c, &d);
    if (!(c & (1u << 26)) || !(c & (1u << 27))) return 0;
    cpuid_count(0xd, 0, &a, &b, &c, &d);
    return b >= 576 && b <= 0x1000;
}

int hvf_fpu_init(struct hvf_vcpu *v) {
    uint32_t a, b, c, d;
    if (hvf_page_alloc(&v->fpu_guest)) return 1;
    if (hvf_page_alloc(&v->fpu_host)) { hvf_page_free(&v->fpu_guest); return 1; }
    if (hvf_page_alloc(&v->fpu_check)) {
        hvf_page_free(&v->fpu_host); hvf_page_free(&v->fpu_guest); return 1;
    }
    cpuid_count(0xd, 0, &a, &b, &c, &d);
    xsave_size = b;
    if (!mxcsr_mask) {
        /* MXCSR_MASK comes from a saved image. Only with interrupts off are
           the registers ours to save; the image is wiped again so that
           fpu_check and fpu_host stay alike. */
        boolean_t intr = ml_set_interrupts_enabled(FALSE);
        uint64_t ts = fpu_rd_cr0() & CR0_TS;
        __asm__ __volatile__("clts");
        xsave_all(v->fpu_check.va);
        if (ts) fpu_wr_cr0(fpu_rd_cr0() | CR0_TS);
        (void)ml_set_interrupts_enabled(intr);
        mxcsr_mask = *(uint32_t *)((char *)v->fpu_check.va + 28);
        if (!mxcsr_mask) mxcsr_mask = 0xffbf;       /* SDM: 0 means this default */
        memset(v->fpu_check.va, 0, 0x1000);
    }
    /* The processor's state after reset. */
    *(uint16_t *)v->fpu_guest.va = 0x37f;                       /* FCW */
    *(uint32_t *)((char *)v->fpu_guest.va + 24) = 0x1f80;       /* MXCSR */
    v->xcr0 = 1;
    return 0;
}
void hvf_fpu_fini(struct hvf_vcpu *v) {
    hvf_page_free(&v->fpu_check);
    hvf_page_free(&v->fpu_host);
    hvf_page_free(&v->fpu_guest);
}

/* Interrupts are off from the load to the restore, so no context switch
   comes between and the kernel itself uses none of this state. Whatever is
   in the registers goes to fpu_host and comes back, whether it is this
   thread's live state or (CR0.TS set) left over from another's.

   The guest's area is saved and loaded under the host's XCR0, so that SSE
   state is kept for a guest whose own XCR0 is still 1; the guest's XCR0 is
   in force only while it runs. */
void hvf_fpu_guest_load(struct hvf_vcpu *v) {
    v->fpu_host_ts = fpu_rd_cr0() & CR0_TS;
    __asm__ __volatile__("clts");
    v->fpu_host_xcr0 = xgetbv0();
    xsave_all(v->fpu_host.va);
    xrstor_all(v->fpu_guest.va);
    if (v->xcr0 != v->fpu_host_xcr0) xsetbv0(v->xcr0);
}
/* Returns non-zero if the host's state did not come back as it was saved. */
int hvf_fpu_host_restore(struct hvf_vcpu *v) {
    int differs;
    /* The exit loaded the host CR0 recorded before the load, TS and all. */
    __asm__ __volatile__("clts");
    if (v->xcr0 != v->fpu_host_xcr0) xsetbv0(v->fpu_host_xcr0);
    xsave_all(v->fpu_guest.va);
    xrstor_all(v->fpu_host.va);
    /* Self-check: saving again must give the same bytes. Both areas began
       zeroed and are only ever written as a pair, so bytes XSAVE leaves
       alone match too. */
    xsave_all(v->fpu_check.va);
    differs = memcmp(v->fpu_host.va, v->fpu_check.va, xsave_size) != 0;
    if (v->fpu_host_ts) fpu_wr_cr0(fpu_rd_cr0() | CR0_TS);
    return differs;
}

/* What XSETBV would fault on: x87 off, AVX without SSE, anything the host
   has not enabled. */
int hvf_fpu_xcr0_ok(uint64_t xcr0) {
    uint64_t host = xgetbv0();
    return (xcr0 & 1) && !(xcr0 & ~host) && (!(xcr0 & 4) || (xcr0 & 2));
}

int hvf_vmx_fpstate_read(struct hvf_vm *vm, uint32_t vcpu, void *buf, uint32_t size) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    if (!v || size < 512 || size > 0x1000) return 1;
    memcpy(buf, v->fpu_guest.va, size);
    return 0;
}
/* XRSTOR of the area runs in the kernel with interrupts off, so everything
   it faults on is refused here: the compacted format, set reserved header
   bytes, state for a feature the host has not enabled, reserved MXCSR bits. */
int hvf_vmx_fpstate_write(struct hvf_vm *vm, uint32_t vcpu, const void *buf, uint32_t size) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    const uint8_t *p = (const uint8_t *)buf;
    uint64_t bv = 3;            /* an area with no header is x87 and SSE */
    if (!v || size < 512 || size > 0x1000) return 1;
    if (*(const uint32_t *)(p + 24) & ~mxcsr_mask) return 1;
    if (size >= XSAVE_HDR + 64) {
        bv = *(const uint64_t *)(p + XSAVE_HDR);
        if (bv & ~xgetbv0()) return 1;
        for (int i = 8; i < 64; i++) if (p[XSAVE_HDR + i]) return 1;
    } else {
        size = 512;
    }
    memset(v->fpu_guest.va, 0, 0x1000);
    memcpy(v->fpu_guest.va, p, size);
    *(uint64_t *)((char *)v->fpu_guest.va + XSAVE_HDR) = bv;
    return 0;
}

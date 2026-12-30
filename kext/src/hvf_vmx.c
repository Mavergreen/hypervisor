#include "hvf_lock.h"
#include "hvf_int.h"
#include "hvf_count.h"

/* spec: .superpowers/specs/2026-12-30-hvf-persistent-vmcs-design.md --
   keep a vcpu's VMCS current and launched across ioctls on its last CPU.
   Clear remotely via mp_rendezvous_no_intrs on migration, destroy, unload,
   or sleep. Fall back to save/restore + VMCLEAR if another hypervisor's
   VMCS is current on this CPU. */
extern int cpu_number(void);
extern void mp_rendezvous_no_intrs(void (*action_func)(void *), void *arg);

static volatile int g_vmcs_sleeping = 0;
/* Per-CPU VMCS ownership: accessed ONLY with interrupts disabled on cpu_number(). */
static struct hvf_vcpu *g_cpu_vmcs[HVF_MAX_CPU];

void hvf_vmx_set_sleeping(int sleeping) {
    g_vmcs_sleeping = sleeping ? 1 : 0;
}

struct hvf_vmclear_req {
    struct hvf_vcpu *v;
    uint64_t         pa;
    int              target_cpu;
    volatile int     ran;
    volatile int     fail;
};
static void vmclear_ipi_cb(void *arg) {
    struct hvf_vmclear_req *req = (struct hvf_vmclear_req *)arg;
    int cpu = cpu_number();
    if (cpu != req->target_cpu) return;
    req->ran = 1;
    if (cpu >= 0 && cpu < HVF_MAX_CPU && g_cpu_vmcs[cpu] == req->v) {
        req->fail = vmx_vmclear(req->pa);
        g_cpu_vmcs[cpu] = NULL;
    }
}

void hvf_vmcs_clear(struct hvf_vcpu *v) {
    boolean_t intr;
    int cpu, target, fail;
    if (!v || !v->vmcs.pa) return;
    intr = ml_set_interrupts_enabled(FALSE);
    cpu = cpu_number();
    target = v->loaded_cpu;
    if (target < 0) {
        (void)ml_set_interrupts_enabled(intr);
        return;
    }
    if (target == cpu) {
        fail = 0;
        if (cpu >= 0 && cpu < HVF_MAX_CPU) {
            if (g_cpu_vmcs[cpu] == v) {
                fail = vmx_vmclear(v->vmcs.pa);
                g_cpu_vmcs[cpu] = NULL;
            }
        } else {
            fail = vmx_vmclear(v->vmcs.pa);
        }
        v->launched = 0;
        __asm__ __volatile__("" ::: "memory");
        v->loaded_cpu = -1;
        (void)ml_set_interrupts_enabled(intr);
        if (fail) printf("hvf: local vmclear failed on cpu %d\n", target);
        return;
    }
    (void)ml_set_interrupts_enabled(intr);
    {
        struct hvf_vmclear_req req;
        req.v = v;
        req.pa = v->vmcs.pa;
        req.target_cpu = target;
        req.ran = 0;
        req.fail = 0;
        mp_rendezvous_no_intrs(vmclear_ipi_cb, &req);
        if (!req.ran || req.fail)
            printf("hvf: remote vmclear target=%d ran=%d fail=%d\n",
                   target, req.ran, req.fail);
    }
    v->launched = 0;
    __asm__ __volatile__("" ::: "memory");
    v->loaded_cpu = -1;
}

void hvf_vmcs_clear_all(struct hvf_vm *vm) {
    if (!vm) return;
    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++) {
        if (vm->vcpu[i].used) hvf_vmcs_clear(&vm->vcpu[i]);
    }
}
void hvf_vmx_vm_clear_all(struct hvf_vm *vm) {
    hvf_vmcs_clear_all(vm);
}

int hvf_vmcs_enter(struct hvf_vcpu *v) {
    int cpu, cpu_ok, keep;
    uint64_t prev;
    for (;;) {
        v->saved_intr = ml_set_interrupts_enabled(FALSE);
        cpu = cpu_number();
        if (v->loaded_cpu >= 0 && v->loaded_cpu != cpu) {
            (void)ml_set_interrupts_enabled(v->saved_intr);
            hvf_vmcs_clear(v);
            continue;
        }
        break;
    }
    v->irqoff_from = mach_absolute_time();
    cpu_ok = (cpu >= 0 && cpu < HVF_MAX_CPU);
    keep = (cpu_ok && !g_vmcs_sleeping) ? 1 : 0;
    prev = vmx_vmptrst();
    v->prev_vmcs = ~0ull;

    if (prev == v->vmcs.pa) {
        if (!v->launched) {
            /* Current VMCS could still be launched if a prior clear missed. */
            if (vmx_vmclear(v->vmcs.pa) || vmx_vmptrld(v->vmcs.pa)) {
                if (cpu_ok && g_cpu_vmcs[cpu] == v) g_cpu_vmcs[cpu] = NULL;
                v->launched = 0;
                __asm__ __volatile__("" ::: "memory");
                v->loaded_cpu = -1;
                (void)ml_set_interrupts_enabled(v->saved_intr);
                return 1;
            }
        }
        if (cpu_ok) g_cpu_vmcs[cpu] = v;
        v->loaded_cpu = cpu;
        v->vmcs_keep = keep;
        return 0;
    }

    if (prev != ~0ull && cpu_ok && g_cpu_vmcs[cpu] && g_cpu_vmcs[cpu]->vmcs.pa == prev) {
        /* Same-kext eviction: another of our vCPUs owns this CPU's VMCS.
           Interrupts are off on cpu, so hvf_vmcs_clear(other) cannot finish
           until we re-enable interrupts; other is guaranteed alive here. */
        struct hvf_vcpu *other = g_cpu_vmcs[cpu];
        if (vmx_vmclear(prev)) {
            (void)ml_set_interrupts_enabled(v->saved_intr);
            return 1;
        }
        g_cpu_vmcs[cpu] = NULL;
        other->launched = 0;
        __asm__ __volatile__("" ::: "memory");
        other->loaded_cpu = -1;
        if (vmx_vmptrld(v->vmcs.pa)) {
            (void)ml_set_interrupts_enabled(v->saved_intr);
            return 1;
        }
        g_cpu_vmcs[cpu] = v;
        v->loaded_cpu = cpu;
        v->launched = 0;
        v->vmcs_keep = keep;
        return 0;
    }

    if (prev != ~0ull) {
        /* Foreign hypervisor (e.g. VMware Fusion) owns prev: save and restore on leave. */
        if (cpu_ok && g_cpu_vmcs[cpu] == v) {
            (void)vmx_vmclear(v->vmcs.pa);
            g_cpu_vmcs[cpu] = NULL;
            v->launched = 0;
            __asm__ __volatile__("" ::: "memory");
            v->loaded_cpu = -1;
        }
        if (vmx_vmptrld(v->vmcs.pa)) {
            (void)vmx_vmptrld(prev);
            (void)ml_set_interrupts_enabled(v->saved_intr);
            return 1;
        }
        v->prev_vmcs = prev;
        v->loaded_cpu = cpu;
        v->launched = 0;
        v->vmcs_keep = 0;
        hvf_count_vmcs_fallback();
        return 0;
    }

    /* Empty CPU (prev == ~0ull). If a prior owner was left active-not-current
       (e.g. foreign hypervisor loaded and cleared its own VMCS), flush it first. */
    if (cpu_ok && g_cpu_vmcs[cpu]) {
        struct hvf_vcpu *other = g_cpu_vmcs[cpu];
        (void)vmx_vmclear(other->vmcs.pa);
        g_cpu_vmcs[cpu] = NULL;
        other->launched = 0;
        __asm__ __volatile__("" ::: "memory");
        other->loaded_cpu = -1;
    }
    if (vmx_vmptrld(v->vmcs.pa)) {
        (void)ml_set_interrupts_enabled(v->saved_intr);
        return 1;
    }
    if (cpu_ok) g_cpu_vmcs[cpu] = v;
    v->loaded_cpu = cpu;
    v->launched = 0;
    v->vmcs_keep = keep;
    return 0;
}
void hvf_vmcs_leave(struct hvf_vcpu *v) {
    if (!v->vmcs_keep) {
        int cpu = cpu_number();
        (void)vmx_vmclear(v->vmcs.pa);
        if (cpu >= 0 && cpu < HVF_MAX_CPU && g_cpu_vmcs[cpu] == v)
            g_cpu_vmcs[cpu] = NULL;
        v->launched = 0;
        __asm__ __volatile__("" ::: "memory");
        v->loaded_cpu = -1;
        if (v->prev_vmcs != ~0ull && v->prev_vmcs != v->vmcs.pa)
            (void)vmx_vmptrld(v->prev_vmcs);
    }
    v->irqoff_to = mach_absolute_time();
    (void)ml_set_interrupts_enabled(v->saved_intr);
}

/* Mavericks x86_64, xnu-2422 osfmk/i386/tsc.c. Verified with
   otool -tvV -p _tsc_get_info /mach_kernel on 13F34 and 13F1911:
   frequency at 0x10, nanoseconds-to-ticks at 0x20, last store 0x48. */
struct tsc_info {
    uint64_t bus_t2n, bus_n2t, hz, t2n, n2t, granularity, bus2tsc, bus_hz;
    uint32_t ratio, min_ratio, max_ratio;
};
extern void tsc_get_info(struct tsc_info *);
static uint64_t ticks_per_ms, ns_to_ticks;

static uint64_t ordered_tsc(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("lfence; rdtsc; lfence" : "=a"(lo), "=d"(hi) :: "memory");
    return ((uint64_t)hi << 32) | lo;
}

/* The host may restart its TSC at wake. Mach time excludes sleep.
   Use a bounded sample while this CPU cannot sleep or migrate. */
int hvf_tsc_sync(struct hvf_vcpu *v) {
    for (int i = 0; i < 3; i++) {
        uint64_t before = ordered_tsc();
        uint64_t ns = mach_absolute_time();
        uint64_t after = ordered_tsc();
        if (after - before < ticks_per_ms)
            return hvf_tsc_update(&v->tsc, ns_to_ticks, ticks_per_ms, before, ns, after);
    }
    return 1;
}

static int tsc_sample_base(struct hvf_tsc *base) {
    boolean_t intr = ml_set_interrupts_enabled(FALSE);
    int fail = 1;
    base->bias = 0;
    base->valid = 0;
    for (int i = 0; i < 3; i++) {
        uint64_t before = ordered_tsc();
        uint64_t ns = mach_absolute_time();
        uint64_t after = ordered_tsc();
        if (after - before < ticks_per_ms) {
            fail = hvf_tsc_update(base, ns_to_ticks, ticks_per_ms, before, ns, after);
            break;
        }
    }
    (void)ml_set_interrupts_enabled(intr);
    return fail;
}

int hvf_tsc_msr(struct hvf_vcpu *v, uint64_t *value, int write) {
    if (hvf_vmcs_enter(v)) return 1;
    int fail = hvf_tsc_sync(v);
    if (!fail && write) fail = vmx_vmwrite(VMCS_TSC_OFFSET, *value - ordered_tsc());
    if (!fail && !write) {
        fail = vmx_vmread(VMCS_TSC_OFFSET, value);
        if (!fail) *value += ordered_tsc();
    }
    hvf_vmcs_leave(v);
    return fail;
}

static lck_grp_t *hvf_grp;

int hvf_vmx_global_init(void) {
    if (!hvf_lock_open()) return 1;     /* before anything touches VMX */
    struct tsc_info info;
    tsc_get_info(&info);
    ticks_per_ms = info.hz / 1000;
    ns_to_ticks = info.n2t;
    if (!ticks_per_ms || !ns_to_ticks) return 1;
    {
        const uint64_t two_gib = 2ull << 30;
        uint64_t limit = (max_mem / 4) * 3;
        if (max_mem > two_gib && max_mem - two_gib < limit)
            limit = max_mem - two_gib;
        if (limit < max_mem / 2)
            limit = max_mem / 2;
        hvf_wired_set_limit(limit);
    }
    hvf_grp = lck_grp_alloc_init("hvf.vm", LCK_GRP_ATTR_NULL);
    if (!hvf_grp) return 1;
    if (host_vmxon(FALSE) != VMX_OK) { lck_grp_free(hvf_grp); hvf_grp = NULL; return 1; }
    return 0;
}
void hvf_vmx_global_fini(void) {
    host_vmxoff();
    if (hvf_grp) { lck_grp_free(hvf_grp); hvf_grp = NULL; }
}

/* One hv_vm_map call's worth of guest memory, or what is left of it. */
struct hvf_range {
    struct hvf_range *next;
    uint64_t          gpa, size, uva;
    struct hvf_pin    pin;
};

static struct hvf_range *range_alloc(uint64_t uva, uint64_t gpa, uint64_t size,
                                     int charge, int *errp) {
    struct hvf_range *r;
    if (charge && hvf_wired_reserve(size)) {
        if (errp) *errp = ENOMEM;
        return NULL;
    }
    r = (struct hvf_range *)_MALLOC(sizeof(*r), M_TEMP, M_WAITOK | M_ZERO);
    if (!r) {
        if (charge) hvf_wired_release(size);
        if (errp) *errp = ENOMEM;
        return NULL;
    }
    r->gpa = gpa; r->size = size; r->uva = uva;
    if (hvf_user_pin(&r->pin, current_task(), uva, size)) {
        _FREE(r, M_TEMP);
        if (charge) hvf_wired_release(size);
        if (errp) *errp = EINVAL;
        return NULL;
    }
    if (errp) *errp = 0;
    return r;
}
static void range_free_raw(struct hvf_range *r) {
    if (!r) return;
    hvf_user_unpin(&r->pin);
    _FREE(r, M_TEMP);
}
static void range_free(struct hvf_range *r) {
    if (!r) return;
    uint64_t size = r->size;
    range_free_raw(r);
    hvf_wired_release(size);
}

/* Calls fn(vm, gpa, hpa, arg) for each page of the range, with the physical
   page its pin holds. Stops at the first non-zero return, or returns 1 where
   the pin has no page; *done is how many bytes were visited. */
static int range_each_page(struct hvf_vm *vm, struct hvf_range *r, uint64_t *done,
                           int (*fn)(struct hvf_vm *, uint64_t, uint64_t, uint32_t),
                           uint32_t arg) {
    uint64_t off = 0;
    while (off < r->size) {
        uint64_t len = 0, pa = hvf_user_pin_phys(&r->pin, off, &len);
        if (!pa || (pa & 0xfff) || len < 0x1000) { *done = off; return 1; }
        for (; len >= 0x1000 && off < r->size; len -= 0x1000, off += 0x1000, pa += 0x1000)
            if (fn(vm, r->gpa + off, pa, arg)) { *done = off; return 1; }
    }
    *done = off;
    return 0;
}
static int page_install(struct hvf_vm *vm, uint64_t gpa, uint64_t hpa, uint32_t perms) {
    return hvf_ept_map_page(&vm->ept, gpa, hpa, perms);
}
static int page_is_mapped_to(struct hvf_vm *vm, uint64_t gpa, uint64_t hpa, uint32_t unused) {
    (void)unused;
    return hvf_ept_lookup(&vm->ept, gpa) != hpa;
}

/* A fresh pin on part of a range that is already mapped, for when the rest
   of it goes away. The caller's address space may have changed since the
   map call, so the new pin must hold the very pages the guest is using.
   No new wired reservation is taken: these pages are already accounted for
   by the parent range being split. */
static struct hvf_range *range_part(struct hvf_vm *vm, struct hvf_range *r,
                                    uint64_t gpa, uint64_t size, int *errp) {
    uint64_t done;
    struct hvf_range *n = range_alloc(r->uva + (gpa - r->gpa), gpa, size, 0, errp);
    if (n && range_each_page(vm, n, &done, page_is_mapped_to, 0)) {
        range_free_raw(n);
        n = NULL;
        if (errp) *errp = EINVAL;
    }
    return n;
}

/* Take [gpa, gpa + size) out of the guest: unmap it and let its memory go.
   A range that only partly lies inside is split. Either everything happens
   or, on failure, nothing. Caller holds ept_lock exclusively. */
static int carve(struct hvf_vm *vm, uint64_t gpa, uint64_t size) {
    uint64_t end = gpa + size;
    uint64_t carved = 0;
    int err = 0;
    struct hvf_range *r, **pp, *left = NULL, *right = NULL;
    for (r = vm->ranges; r; r = r->next) {
        uint64_t rend = r->gpa + r->size;
        if (r->gpa < gpa && gpa < rend
            && !(left = range_part(vm, r, r->gpa, gpa - r->gpa, &err)))
            goto fail;
        if (r->gpa < end && end < rend
            && !(right = range_part(vm, r, end, rend - end, &err)))
            goto fail;
    }
    for (pp = &vm->ranges; (r = *pp); ) {
        uint64_t rend = r->gpa + r->size;
        if (r->gpa < end && gpa < rend) {
            uint64_t lo = r->gpa > gpa ? r->gpa : gpa, hi = rend < end ? rend : end;
            carved += hi - lo;
            /* Cached translations go at the INVEPT before the next entry. */
            for (; lo < hi; lo += 0x1000) hvf_ept_unmap_page(&vm->ept, lo);
            *pp = r->next;
            range_free_raw(r);
        } else {
            pp = &r->next;
        }
    }
    if (carved) hvf_wired_release(carved);
    if (left)  { left->next = vm->ranges;  vm->ranges = left; }
    if (right) { right->next = vm->ranges; vm->ranges = right; }
    return 0;
fail:
    range_free_raw(left);
    range_free_raw(right);
    return err ? err : EINVAL;
}

static void vm_locks_free(struct hvf_vm *vm) {
    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++) {
        if (vm->vcpu_lock[i]) {
            lck_mtx_free(vm->vcpu_lock[i], hvf_grp);
            vm->vcpu_lock[i] = NULL;
        }
    }
    if (vm->vm_lock) { lck_mtx_free(vm->vm_lock, hvf_grp); vm->vm_lock = NULL; }
    if (vm->ept_lock) { lck_rw_free(vm->ept_lock, hvf_grp); vm->ept_lock = NULL; }
}

int hvf_vmx_vm_create(struct hvf_vm **vm, volatile uint32_t *kick_flag,
                      volatile int *in_run) {
    struct hvf_vm *p;
    uint64_t cap, cap2 = 0;
    /* Need EPT with a 4-level walk (bit 6) and write-back structures (bit 14). */
    if (hvf_vmx_cap_read(2, &cap2) || !((cap2 >> 32) & (1u << 1))) return 1;
    cap = hvf_rdmsr(MSR_VMX_EPT_VPID_CAP);
    if (!(cap & (1ull << 6)) || !(cap & (1ull << 14))) return 1;
    /* INVEPT (bit 20) with at least one of its two types (bits 25, 26). */
    if (!(cap & (1ull << 20)) || !(cap & (3ull << 25))) return 1;
    if (!hvf_fpu_usable()) {
        printf("hvf: this host does not have XSAVE turned on; no VM\n");
        return 1;
    }
    p = (struct hvf_vm *)_MALLOC(sizeof(*p), M_TEMP, M_WAITOK | M_ZERO);
    if (!p) return 1;
    p->kick_flag = kick_flag ? kick_flag : p->kick_flag_buf;
    p->in_run = in_run ? in_run : p->in_run_buf;
    p->ept_lock = lck_rw_alloc_init(hvf_grp, LCK_ATTR_NULL);
    p->vm_lock = lck_mtx_alloc_init(hvf_grp, LCK_ATTR_NULL);
    if (!p->ept_lock || !p->vm_lock) { vm_locks_free(p); _FREE(p, M_TEMP); return 1; }
    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++) {
        p->vcpu_lock[i] = lck_mtx_alloc_init(hvf_grp, LCK_ATTR_NULL);
        if (!p->vcpu_lock[i]) { vm_locks_free(p); _FREE(p, M_TEMP); return 1; }
    }
    if (hvf_ept_init(&p->ept)) { vm_locks_free(p); _FREE(p, M_TEMP); return 1; }
    if (tsc_sample_base(&p->tsc_base)) {
        hvf_ept_destroy(&p->ept);
        vm_locks_free(p);
        _FREE(p, M_TEMP);
        return 1;
    }
    *vm = p;
    return 0;
}
void hvf_vmx_vm_destroy(struct hvf_vm *vm) {
    struct hvf_range *r;
    if (!vm) return;
    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++) hvf_vmx_vcpu_destroy(vm, i);
    hvf_ept_destroy(&vm->ept);
    while ((r = vm->ranges)) { vm->ranges = r->next; range_free(r); }
    vm_locks_free(vm);
    _FREE(vm, M_TEMP);
}

/* Apple's flag bits happen to be EPT's: read 1, write 2, execute 4. */
static int flags_to_perms(uint32_t flags, uint32_t *perms) {
    if ((flags & ~7u) || !(flags & 1)) return 1;    /* EPT cannot do write without read */
    *perms = flags;
    return 0;
}
static int gpa_range_bad(uint64_t gpa, uint64_t size) {
    return !size || ((gpa | size) & 0xfff) || gpa + size < gpa
        || gpa + size > (1ull << 48);
}

int hvf_vmx_vm_map(struct hvf_vm *vm, uint64_t uva, uint64_t gpa,
                   uint64_t size, uint32_t flags, task_t task) {
    struct hvf_range *r;
    uint32_t perms = 0;
    uint64_t done = 0;
    int err = 0;
    if (!vm || task != current_task() || gpa_range_bad(gpa, size) || (uva & 0xfff)) return EINVAL;
    if (flags_to_perms(flags, &perms)) return EINVAL;
    /* Everything that can fail for want of memory comes before the old
       mapping is touched. */
    r = range_alloc(uva, gpa, size, 1, &err);
    if (!r) return err;
    lck_rw_lock_exclusive(vm->ept_lock);
    if (hvf_ept_reserve(&vm->ept, gpa, size)) { err = ENOMEM; goto fail; }
    if ((err = carve(vm, gpa, size)) != 0) goto fail;
    if (range_each_page(vm, r, &done, page_install, perms)) {
        /* The pin has a hole. Take back what this call installed before
           letting the pages go, or the guest keeps access to memory nobody
           holds. What was mapped here before is gone. */
        for (uint64_t undo = 0; undo < done; undo += 0x1000)
            hvf_ept_unmap_page(&vm->ept, gpa + undo);
        err = EINVAL;
        goto fail;
    }
    r->next = vm->ranges;
    vm->ranges = r;
    lck_rw_unlock_exclusive(vm->ept_lock);
    return 0;
fail:
    lck_rw_unlock_exclusive(vm->ept_lock);
    range_free(r);
    return err;
}

int hvf_vmx_vm_unmap(struct hvf_vm *vm, uint64_t gpa, uint64_t size) {
    int r;
    if (!vm || gpa_range_bad(gpa, size)) return EINVAL;
    lck_rw_lock_exclusive(vm->ept_lock);
    r = carve(vm, gpa, size);
    lck_rw_unlock_exclusive(vm->ept_lock);
    return r;
}

int hvf_vmx_vm_protect(struct hvf_vm *vm, uint64_t gpa, uint64_t size, uint32_t flags) {
    uint32_t perms = 0;
    if (!vm || gpa_range_bad(gpa, size) || flags_to_perms(flags, &perms)) return 1;
    lck_rw_lock_exclusive(vm->ept_lock);
    /* Only what is mapped: the size is the caller's, and nothing can
       interrupt this loop. */
    for (struct hvf_range *r = vm->ranges; r; r = r->next) {
        uint64_t end = gpa + size, rend = r->gpa + r->size;
        uint64_t lo = r->gpa > gpa ? r->gpa : gpa, hi = rend < end ? rend : end;
        for (; lo < hi; lo += 0x1000) hvf_ept_protect_page(&vm->ept, lo, perms);
    }
    lck_rw_unlock_exclusive(vm->ept_lock);
    return 0;
}

int hvf_vmx_vcpu_create(struct hvf_vm *vm, uint32_t *vcpuid) {
    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++) {
        struct hvf_vcpu *v = &vm->vcpu[i];
        boolean_t intr;
        int fail;
        if (v->used) continue;
        memset(v, 0, sizeof(*v));
        hvf_kick_reset(vm, i);      /* a kick meant for the slot's last owner */
        v->tsc = vm->tsc_base;
        v->dr6 = DR6_FIXED1;
        v->last_apic = -1;
        v->tlb_flush = 1;
        v->loaded_cpu = -1;
        if (hvf_wired_reserve(HVF_VCPU_WIRED_BYTES)) return 1;
        if (hvf_page_alloc(&v->vmcs)) goto fail_reserve;
        /* The region starts with the VMCS revision identifier. */
        *(uint32_t *)v->vmcs.va = (uint32_t)hvf_rdmsr(MSR_VMX_BASIC) & 0x7fffffffu;
        /* VMCLEAR must precede the first VMPTRLD of a region. */
        intr = ml_set_interrupts_enabled(FALSE);
        fail = vmx_vmclear(v->vmcs.pa);
        (void)ml_set_interrupts_enabled(intr);
        if (fail) goto fail_vmcs_alloc;
        /* Guest IA32_EFER is loaded on every entry, so it must not start out
           as whatever the region held. The field exists only with the EFER
           controls; without them the write fails and nothing reads it. */
        if (hvf_vmcs_enter(v)) goto fail_vmcs_alloc;
        (void)vmx_vmwrite(VMCS_GUEST_EFER, 0);
        fail = vmx_vmwrite(VMCS_TSC_OFFSET, 0) || hvf_tsc_sync(v);
        hvf_vmcs_leave(v);
        if (fail) goto fail_vmcs_enter;
        if (hvf_msr_init(v)) goto fail_vmcs_enter;
        if (hvf_fpu_init(v)) goto fail_msr;
        if (hvf_page_alloc(&v->vapic)) goto fail_fpu;
        v->used = 1;
        *vcpuid = i;
        return 0;
    fail_fpu:
        hvf_fpu_fini(v);
    fail_msr:
        hvf_msr_fini(v);
    fail_vmcs_enter:
        hvf_vmcs_clear(v);
    fail_vmcs_alloc:
        hvf_page_free(&v->vmcs);
    fail_reserve:
        hvf_wired_release(HVF_VCPU_WIRED_BYTES);
        return 1;
    }
    return 1;
}
void hvf_vmx_vcpu_destroy(struct hvf_vm *vm, uint32_t vcpu) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    if (!v) return;
    hvf_vmcs_clear(v);
    hvf_page_free(&v->vmcs);
    hvf_msr_fini(v);
    hvf_fpu_fini(v);
    hvf_page_free(&v->vapic);
    hvf_wired_release(HVF_VCPU_WIRED_BYTES);
    v->used = 0;
}

int hvf_vmx_vmcs_read(struct hvf_vm *vm, uint32_t vcpu, uint32_t field, uint64_t *val) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    int fail;
    if (!v) return 1;
    /* Host state and the EPT pointer are kernel addresses. */
    if (hvf_field_is_kext_owned(field)) { *val = 0; return 0; }
    if (hvf_synth_read(v, field, val)) return 0;
    if (hvf_vmcs_enter(v)) return 1;
    fail = ((field & ~1u) == VMCS_TSC_OFFSET && hvf_tsc_sync(v))
        || vmx_vmread(field, val);
    hvf_vmcs_leave(v);
    return fail;
}
int hvf_vmx_vmcs_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t field, uint64_t val) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    int fail;
    if (!v) return 1;
    if (hvf_field_is_kext_owned(field)) return 0;
    if (hvf_ctl_clamp(field, &val)) return 1;
    if (field == VMCS_TPR_THRESHOLD) val &= 0xf;    /* the rest must be 0 */
    /* Only active (0) and HLT (1). In shutdown and wait-for-SIPI the CPU
       ignores the interrupts that are the host's only way back. */
    if (field == VMCS_ACTIVITY && val > 1) return 1;
    if (field == VMCS_EXC_BITMAP) val |= EXC_BITMAP_FORCED;
    if (field == VMCS_CR0_MASK) val |= CR0_NW_CD;
    if (field == VMCS_GUEST_CR0) val &= ~CR0_NW_CD;
    if (hvf_vmcs_enter(v)) return 1;
    fail = ((field & ~1u) == VMCS_TSC_OFFSET && hvf_tsc_sync(v))
        || vmx_vmwrite(field, val);
    hvf_vmcs_leave(v);
    return fail;
}

/* The guest-state field behind a register, 0 if it is not kept in the VMCS.
   Indexed from REG_CS: selectors, then the descriptor tables, LDTR and TR. */
static const uint16_t seg_reg_field[REG_TSS_AR - REG_CS + 1] = {
    0x0802, 0x0804, 0x0806, 0x0800, 0x0808, 0x080a,     /* CS SS DS ES FS GS */
    0x6818, 0x4812, 0x6816, 0x4810,                     /* IDT base, limit; GDT base, limit */
    0x080c, 0x6812, 0x480c, 0x4820,                     /* LDTR, base, limit, access rights */
    0x080e, 0x6814, 0x480e, 0x4822,                     /* TR, base, limit, access rights */
};
static uint32_t reg_vmcs_field(uint32_t reg) {
    if (reg >= REG_CS && reg <= REG_TSS_AR) return seg_reg_field[reg - REG_CS];
    switch (reg) {
    case REG_RIP:    return VMCS_GUEST_RIP;
    case REG_RFLAGS: return VMCS_GUEST_RFLAGS;
    case REG_RSP:    return VMCS_GUEST_RSP;
    case REG_CR0:    return VMCS_GUEST_CR0;
    case REG_CR3:    return 0x6802;
    case REG_CR4:    return 0x6804;
    case REG_DR7:    return 0x681a;
    default:         return 0;
    }
}
/* Where a register lives when it is not in the VMCS; NULL for CR1 and
   anything not yet supported. DR4 and DR5 are other names for DR6 and DR7
   on a real CPU; here they are two values QEMU stores and reads back. */
static uint64_t *reg_slot(struct hvf_vcpu *v, uint32_t reg) {
    if (reg >= REG_RAX && reg <= REG_R15) return &v->gpr[reg];
    if (reg >= REG_DR0 && reg <= REG_DR3) return &v->dr[reg - REG_DR0];
    if (reg == REG_DR4 || reg == REG_DR5) return &v->dr45[reg - REG_DR4];
    switch (reg) {
    case REG_CR2: return &v->cr2;
    case REG_DR6: return &v->dr6;
    case REG_XCR0: return &v->xcr0;
    default:      return NULL;
    }
}
int hvf_vmx_reg_read(struct hvf_vm *vm, uint32_t vcpu, uint32_t reg, uint64_t *val) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    uint32_t field = reg_vmcs_field(reg);
    uint64_t *slot;
    if (!v) return 1;
    if (field) return hvf_vmx_vmcs_read(vm, vcpu, field, val);
    if (reg == REG_TPR) { *val = ((uint8_t *)v->vapic.va)[VAPIC_TPR]; return 0; }
    slot = reg_slot(v, reg);
    if (!slot) return 1;
    *val = *slot;
    return 0;
}
int hvf_vmx_reg_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t reg, uint64_t val) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    uint32_t field = reg_vmcs_field(reg);
    uint64_t *slot;
    if (!v) return 1;
    if (field) return hvf_vmx_vmcs_write(vm, vcpu, field, val);
    if (reg == REG_TPR) {
        if (val > 0xff) return 1;
        ((uint8_t *)v->vapic.va)[VAPIC_TPR] = (uint8_t)val;
        return 0;
    }
    slot = reg_slot(v, reg);
    if (!slot) return 1;
    /* DR6 is loaded into the CPU's own register before entry, in the kernel
       with interrupts off, where a fault is a panic: MOV to DR6 faults on a
       set bit above 31. Under Fusion DR0 to DR3 take any value, 1 << 63
       too; on a real CPU that is UNVERIFIED, so a client may only write back
       a non-canonical value the guest stored there itself. */
    if (reg >= REG_DR0 && reg <= REG_DR3 && !hvf_canonical(val) && val != *slot) return 1;
    if (reg == REG_DR6) {
        if (val >> 32) return 1;
        val = (val & DR6_WRITABLE) | DR6_FIXED1;
    }
    /* Loaded with XSETBV before entry, in the same window. */
    if (reg == REG_XCR0 && !hvf_fpu_xcr0_ok(val)) return 1;
    *slot = val;
    return 0;
}

int hvf_vmx_invalidate_tlb(struct hvf_vm *vm, uint32_t vcpu) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    if (!v) return 1;
    v->tlb_flush = 1;
    return 0;
}
int hvf_vmx_exec_time(struct hvf_vm *vm, uint32_t vcpu, uint64_t *ns) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    if (!v) return 1;
    absolutetime_to_nanoseconds(v->exec_abs, ns);
    return 0;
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

#include "hvf_int.h"

/* A VMCS may be current on one CPU only, and another hypervisor kext may have
   left its own VMCS current on this one. So: interrupts off (no preemption, no
   migration), remember the other VMCS, load ours. hvf_vmcs_leave undoes all three.
   No blocking call is allowed between the two. */
int hvf_vmcs_enter(struct hvf_vcpu *v) {
    v->saved_intr = ml_set_interrupts_enabled(FALSE);
    v->prev_vmcs = vmx_vmptrst();
    if (vmx_vmptrld(v->vmcs.pa)) {
        if (v->prev_vmcs != ~0ull) (void)vmx_vmptrld(v->prev_vmcs);
        (void)ml_set_interrupts_enabled(v->saved_intr);
        return 1;
    }
    return 0;
}
void hvf_vmcs_leave(struct hvf_vcpu *v) {
    (void)vmx_vmclear(v->vmcs.pa);
    if (v->prev_vmcs != ~0ull) (void)vmx_vmptrld(v->prev_vmcs);
    (void)ml_set_interrupts_enabled(v->saved_intr);
}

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
    /* INVEPT (bit 20) with at least one of its two types (bits 25, 26). */
    if (!(cap & (1ull << 20)) || !(cap & (3ull << 25))) return 1;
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
    /* There is no unmap yet, so a second mapping of a guest page would
       leave the first one's memory wired with nothing pointing at it. */
    for (int i = 0; i < vm->npins; i++)
        if (gpa < vm->pin_gpa[i] + vm->pin_size[i] && vm->pin_gpa[i] < gpa + size)
            return 1;
    /* Each remaining table maps at most 2 MiB. Refuse what cannot fit
       before wiring it; the exact check is the rollback below. */
    if ((size >> 21) > (uint64_t)(HVF_EPT_MAX_TABLES - vm->ept.ntables)) return 1;
    pin = &vm->pin[vm->npins];
    if (hvf_user_pin(pin, task, uva, size)) return 1;
    for (uint64_t off = 0; off < size; off += 0x1000) {
        uint64_t hpa = hvf_user_pin_phys(pin, off);
        if (!hpa || hvf_ept_map_page(&vm->ept, gpa + off, hpa, perms)) {
            /* Take back what this call installed before letting the pages
               go, or the guest keeps access to memory nobody holds. Cached
               translations go at the INVEPT before the next entry. */
            for (uint64_t undo = 0; undo < off; undo += 0x1000)
                hvf_ept_unmap_page(&vm->ept, gpa + undo);
            hvf_user_unpin(pin);
            return 1;
        }
    }
    vm->pin_gpa[vm->npins] = gpa;
    vm->pin_size[vm->npins] = size;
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
        hvf_kick_reset(i);          /* a kick meant for the slot's last owner */
        if (hvf_page_alloc(&v->vmcs)) return 1;
        /* The region starts with the VMCS revision identifier. */
        *(uint32_t *)v->vmcs.va = (uint32_t)hvf_rdmsr(MSR_VMX_BASIC) & 0x7fffffffu;
        /* VMCLEAR must precede the first VMPTRLD of a region. */
        intr = ml_set_interrupts_enabled(FALSE);
        fail = vmx_vmclear(v->vmcs.pa);
        (void)ml_set_interrupts_enabled(intr);
        if (fail) { hvf_page_free(&v->vmcs); return 1; }
        /* Guest IA32_EFER is loaded on every entry, so it must not start out
           as whatever the region held. The field exists only with the EFER
           controls; without them the write fails and nothing reads it. */
        if (hvf_vmcs_enter(v)) { hvf_page_free(&v->vmcs); return 1; }
        (void)vmx_vmwrite(VMCS_GUEST_EFER, 0);
        hvf_vmcs_leave(v);
        v->used = 1;
        *vcpuid = i;
        return 0;
    }
    return 1;
}
void hvf_vmx_vcpu_destroy(struct hvf_vm *vm, uint32_t vcpu) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    if (!v) return;
    /* Every path leaves the VMCS clear, so the page is free to go. */
    hvf_page_free(&v->vmcs);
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
    fail = vmx_vmread(field, val);
    hvf_vmcs_leave(v);
    return fail;
}
int hvf_vmx_vmcs_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t field, uint64_t val) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    int fail;
    uint32_t must1 = 0, may1 = 0;
    int ctl;
    if (!v) return 1;
    if (hvf_field_is_kext_owned(field)) return 0;
    ctl = hvf_ctl_limits(field, &must1, &may1);
    if (ctl > 0) return 1;
    if (ctl == 0) val = ((uint32_t)val & may1) | must1;
    /* Only active (0) and HLT (1). In shutdown and wait-for-SIPI the CPU
       ignores the interrupts that are the host's only way back. */
    if (field == VMCS_ACTIVITY && val > 1) return 1;
    if (field == VMCS_EXC_BITMAP) val |= EXC_BITMAP_FORCED;
    /* STAR and LSTAR are not switched, so a guest SYSCALL would use the
       host's. With SCE clear it is #UD in the guest instead. */
    if (field == VMCS_GUEST_EFER) val &= ~1ull;
    if (hvf_vmcs_enter(v)) return 1;
    fail = vmx_vmwrite(field, val);
    hvf_vmcs_leave(v);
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
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    uint32_t field = reg_vmcs_field(reg);
    if (!v) return 1;
    if (field) return hvf_vmx_vmcs_read(vm, vcpu, field, val);
    if (reg == REG_CR2) { *val = v->cr2; return 0; }
    if (reg < REG_RAX || reg > REG_R15) return 1;
    *val = v->gpr[reg];
    return 0;
}
int hvf_vmx_reg_write(struct hvf_vm *vm, uint32_t vcpu, uint32_t reg, uint64_t val) {
    struct hvf_vcpu *v = hvf_vcpu_get(vm, vcpu);
    uint32_t field = reg_vmcs_field(reg);
    if (!v) return 1;
    if (field) return hvf_vmx_vmcs_write(vm, vcpu, field, val);
    if (reg == REG_CR2) { v->cr2 = val; return 0; }
    if (reg < REG_RAX || reg > REG_R15) return 1;
    v->gpr[reg] = val;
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

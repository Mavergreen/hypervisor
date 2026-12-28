#include "harness.h"
#include <mach/mach_time.h>

int failures = 0, oracle = 0, mock = 0, quiet = 0, soak = 0;
const char *probe_path;

const struct segfields seg_fields[8] = {
    {0x802, 0x6808, 0x4802, 0x4816},   /* CS */
    {0x800, 0x6806, 0x4800, 0x4814},   /* ES */
    {0x804, 0x680a, 0x4804, 0x4818},   /* SS */
    {0x806, 0x680c, 0x4806, 0x481a},   /* DS */
    {0x808, 0x680e, 0x4808, 0x481c},   /* FS */
    {0x80a, 0x6810, 0x480a, 0x481e},   /* GS */
    {0x80c, 0x6812, 0x480c, 0x4820},   /* LDTR */
    {0x80e, 0x6814, 0x480e, 0x4822},   /* TR */
};

double ms_since(uint64_t t0) {
    uint64_t end = mach_absolute_time();
    mach_timebase_info_data_t tb = {0, 0};
    kern_return_t kr = mach_timebase_info(&tb);
    if (kr != KERN_SUCCESS || !tb.numer || !tb.denom) {
        fprintf(stderr, "FAIL: mach_timebase_info returned %d (%u/%u)\n",
                kr, tb.numer, tb.denom);
        exit(EXIT_FAILURE);
    }
    return (double)(end - t0) * tb.numer / tb.denom / 1e6;
}

void guest_load(void *page, const void *start, const void *end) {
    memcpy(page, start, (size_t)((const char *)end - (const char *)start));
}

void vmw(hv_vcpuid_t vcpu, uint32_t field, uint64_t val) {
    if (!OK(hv_vmx_vcpu_write_vmcs(vcpu, field, val))) {
        printf("FAIL: vmwrite %#06x = %#llx\n", field, (unsigned long long)val);
        failures++;
    }
}

uint32_t cap2ctrl(uint64_t cap, uint32_t want) {
    return (uint32_t)((want | (cap & 0xffffffffu)) & (cap >> 32));
}

static void seg_write(hv_vcpuid_t vcpu, int i, uint32_t sel, uint32_t lim, uint32_t ar) {
    vmw(vcpu, seg_fields[i].sel, sel);
    vmw(vcpu, seg_fields[i].base, 0);
    vmw(vcpu, seg_fields[i].lim, lim);
    vmw(vcpu, seg_fields[i].ar, ar);
}

/* Everything that does not depend on the guest's mode. */
static void guest_state_common(hv_vcpuid_t vcpu) {
    uint64_t cpin = 0, cproc = 0, cproc2 = 0, centry = 0, cexit = 0;
    hv_vmx_read_capability(HV_VMX_CAP_PINBASED, &cpin);
    hv_vmx_read_capability(HV_VMX_CAP_PROCBASED, &cproc);
    hv_vmx_read_capability(HV_VMX_CAP_PROCBASED2, &cproc2);
    hv_vmx_read_capability(HV_VMX_CAP_ENTRY, &centry);
    hv_vmx_read_capability(HV_VMX_CAP_EXIT, &cexit);

    vmw(vcpu, 0x4000, cap2ctrl(cpin, 0));                        /* pin-based */
    vmw(vcpu, 0x4002, cap2ctrl(cproc, (1u << 7) | (1u << 31)));  /* HLT exiting, secondary ctls */
    vmw(vcpu, 0x401e, cap2ctrl(cproc2, (1u << 1) | (1u << 7)));  /* EPT, unrestricted guest */
    vmw(vcpu, 0x4012, cap2ctrl(centry, 0));                      /* entry */
    vmw(vcpu, 0x400c, cap2ctrl(cexit, 0));                       /* exit */
    vmw(vcpu, 0x4004, 0xffffffff);                               /* exception bitmap: all */
    vmw(vcpu, 0x6000, 0x60000000); vmw(vcpu, 0x6004, 0x60000000);/* CR0 mask, shadow */
    vmw(vcpu, 0x6002, 0);          vmw(vcpu, 0x6006, 0);         /* CR4 mask, shadow */
    vmw(vcpu, 0x6816, 0); vmw(vcpu, 0x4810, 0);     /* GDTR base, limit */
    vmw(vcpu, 0x6818, 0); vmw(vcpu, 0x4812, 0);     /* IDTR base, limit */
    vmw(vcpu, 0x6802, 0);                           /* CR3 */
    vmw(vcpu, 0x6804, 0x2000);                      /* CR4: VMXE */
    vmw(vcpu, 0x681a, 0x400);                       /* DR7 */
    vmw(vcpu, 0x4824, 0); vmw(vcpu, 0x4826, 0);     /* interruptibility, activity state */
    vmw(vcpu, 0x4016, 0);                           /* VM-entry interruption info: nothing to inject */
    vmw(vcpu, 0x6822, 0);                           /* pending debug exceptions */
    vmw(vcpu, 0x6824, 0); vmw(vcpu, 0x6826, 0);     /* guest SYSENTER_ESP, SYSENTER_EIP */
    vmw(vcpu, 0x2802, 0);                           /* guest IA32_DEBUGCTL */
    if (!OK(hv_vcpu_write_register(vcpu, HV_X86_RFLAGS, 0x2))) {
        printf("FAIL: set guest RFLAGS\n"); failures++;
    }
}

void guest_state_real(hv_vcpuid_t vcpu) {
    guest_state_common(vcpu);
    seg_write(vcpu, 0, 0, 0xffff, 0x9b);            /* CS */
    for (int i = 1; i <= 5; i++) seg_write(vcpu, i, 0, 0xffff, 0x93);
    seg_write(vcpu, 6, 0, 0, 0x10000);              /* LDTR: unusable */
    seg_write(vcpu, 7, 0, 0xffff, 0x83);            /* TR: busy 16-bit TSS */
    vmw(vcpu, 0x6800, 0x20);                        /* CR0: NE only (PE=PG=0 needs unrestricted guest) */
}

void guest_state_prot32(hv_vcpuid_t vcpu) {
    guest_state_common(vcpu);
    seg_write(vcpu, 0, 0x08, 0xffffffff, 0xc09b);   /* CS: 32-bit code, 4 GiB */
    for (int i = 1; i <= 5; i++) seg_write(vcpu, i, 0x10, 0xffffffff, 0xc093);
    seg_write(vcpu, 6, 0, 0, 0x10000);              /* LDTR: unusable */
    seg_write(vcpu, 7, 0, 0xffff, 0x8b);            /* TR: busy 32-bit TSS */
    vmw(vcpu, 0x6800, 0x21);                        /* CR0: PE, NE */
}

void guest_state_long(hv_vcpuid_t vcpu, uint64_t cr3) {
    uint64_t centry = 0;
    guest_state_common(vcpu);
    seg_write(vcpu, 0, 0x08, 0xffffffff, 0xa09b);   /* CS: 64-bit code */
    for (int i = 1; i <= 5; i++) seg_write(vcpu, i, 0x10, 0xffffffff, 0xc093);
    seg_write(vcpu, 6, 0, 0, 0x10000);              /* LDTR: unusable */
    seg_write(vcpu, 7, 0, 0xffff, 0x8b);            /* TR: busy 64-bit TSS */
    vmw(vcpu, 0x6800, 0x80000031);                  /* CR0: PE, ET, NE, PG */
    vmw(vcpu, 0x6802, cr3);
    vmw(vcpu, 0x6804, 0x2020);                      /* CR4: PAE, VMXE */
    vmw(vcpu, 0x2806, 0x500);                       /* EFER: LME, LMA */
    hv_vmx_read_capability(HV_VMX_CAP_ENTRY, &centry);
    vmw(vcpu, 0x4012, cap2ctrl(centry, 1u << 9));   /* entry: IA-32e mode guest */
}

void long_tables(void *mem) {
    char *m = mem;
    *(uint64_t *)(m + 0x1000) = 0x2000 | 3;     /* PML4[0] -> PDPT */
    *(uint64_t *)(m + 0x2000) = 0x3000 | 3;     /* PDPT[0] -> PD */
    *(uint64_t *)(m + 0x3000) = 0x83;           /* PD[0]: 2 MiB page at 0 */
}

uint64_t run_to_exit(hv_vcpuid_t vcpu) {
    uint64_t reason = 0;
    for (int n = 0; n < 10000; n++) {
        if (!OK(hv_vcpu_run(vcpu))) return ~0ull;
        hv_vmx_vcpu_read_vmcs(vcpu, 0x4402, &reason);
        if ((reason & 0xffff) != 1 || (reason >> 31 & 1)) break;
    }
    if (reason >> 31 & 1) printf("VM-entry failed, reason 0x%llx\n", (unsigned long long)reason);
    return reason;
}

int testvm_open(struct testvm *t, uint64_t gpa) {
    memset(t, 0, sizeof *t);
    t->gpa = gpa;
    t->ok = OK(hv_vm_create(HV_VM_DEFAULT))
         && OK(hv_vcpu_create(&t->vcpu, HV_VCPU_DEFAULT))
         && posix_memalign(&t->page, 0x1000, 0x1000) == 0;
    if (t->ok) {
        memset(t->page, 0, 0x1000);
        t->ok = OK(hv_vm_map(t->page, gpa, 0x1000, RWX));
    }
    return t->ok;
}

void testvm_close(struct testvm *t) {
    hv_vcpu_destroy(t->vcpu);
    hv_vm_destroy();
    free(t->page);
    t->page = NULL;
}

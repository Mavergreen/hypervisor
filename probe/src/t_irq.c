#include "harness.h"
#include <sys/mman.h>

GUEST(irq);
GUEST(cr8);

#define PROC_CTLS 0x4002
#define INT_WINDOW (1u << 2)
#define TPR_SHADOW (1u << 21)

static uint32_t proc_ctls(hv_vcpuid_t vcpu) {
    uint64_t v = 0;
    hv_vmx_vcpu_read_vmcs(vcpu, PROC_CTLS, &v);
    return (uint32_t)v;
}

/* Wait for the guest to be able to take an interrupt, then inject one. */
static void t_inject(void) {
    struct testvm t;
    uint64_t rbx = 0;
    const uint64_t base = 0x100000;
    CHECK(testvm_open(&t, base), "irq: VM with a page at 1 MiB");
    if (!t.ok) { testvm_close(&t); return; }
    guest_load(t.page, guest_irq_start, guest_irq_end);
    /* GDT at +0x400: null, flat code (0x08), flat data (0x10). IDT at +0x500
       with an interrupt gate for vector 0x30 to the handler at +16. */
    uint64_t *gdt = (uint64_t *)((char *)t.page + 0x400);
    gdt[1] = 0x00cf9b000000ffffull;
    gdt[2] = 0x00cf93000000ffffull;
    uint64_t *idt = (uint64_t *)((char *)t.page + 0x500), h = base + 16;
    idt[0x30] = (h & 0xffff) | (0x08ull << 16) | (0x8e00ull << 32) | ((h >> 16) << 48);
    guest_state_prot32(t.vcpu);
    vmw(t.vcpu, 0x6816, base + 0x400); vmw(t.vcpu, 0x4810, 0x17);
    vmw(t.vcpu, 0x6818, base + 0x500); vmw(t.vcpu, 0x4812, 0x18f);
    hv_vcpu_write_register(t.vcpu, HV_X86_RSP, base + 0xf00);
    hv_vcpu_write_register(t.vcpu, HV_X86_RIP, base);
    vmw(t.vcpu, PROC_CTLS, proc_ctls(t.vcpu) | INT_WINDOW);
    CHECK((run_to_exit(t.vcpu) & 0x8000ffff) == 7, "irq: interrupt-window exit (7) once the guest has done STI");
    vmw(t.vcpu, PROC_CTLS, proc_ctls(t.vcpu) & ~INT_WINDOW);
    vmw(t.vcpu, 0x4016, 0x80000030);
    CHECK((run_to_exit(t.vcpu) & 0x8000ffff) == 12, "irq: the injected interrupt's handler runs to its HLT");
    CHECK(OK(hv_vcpu_read_register(t.vcpu, HV_X86_RBX, &rbx)) && rbx == 0xabcd,
          "irq: it was the handler for vector 0x30");
    testvm_close(&t);
}

/* CR8 is the task priority. With the TPR shadow the guest reads and writes a
   copy; without it every access exits. */
static void t_tpr(void) {
    hv_vcpuid_t vcpu;
    uint64_t v = 0, cap = 0;
    char *mem = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    int up = mem != MAP_FAILED && OK(hv_vm_create(HV_VM_DEFAULT))
          && OK(hv_vcpu_create(&vcpu, HV_VCPU_DEFAULT)) && OK(hv_vm_map(mem, 0, 0x10000, RWX));
    CHECK(up, "tpr: VM with 64 KiB at GPA 0");
    if (!up) { hv_vm_destroy(); return; }
    long_tables(mem);
    guest_load(mem + 0x4000, guest_cr8_start, guest_cr8_end);
    guest_state_long(vcpu, 0x1000);
    hv_vcpu_write_register(vcpu, HV_X86_RSP, 0x8000);

    if (!oracle) {
        hv_vcpu_write_register(vcpu, HV_X86_RIP, 0x4000);
        hv_vcpu_write_register(vcpu, HV_X86_RAX, 5);
        CHECK((run_to_exit(vcpu) & 0x8000ffff) == 28, "tpr: without the shadow, a CR8 write exits (28)");
    }
    CHECK(OK(hv_vmx_read_capability(HV_VMX_CAP_PROCBASED, &cap)) && (cap >> 32 & TPR_SHADOW),
          "tpr: the TPR shadow is offered");
    vmw(vcpu, PROC_CTLS, cap2ctrl(cap, (1u << 7) | (1u << 31) | TPR_SHADOW));
    vmw(vcpu, 0x401c, 0);
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_TPR, 0x90)), "tpr: the client sets the TPR");
    hv_vcpu_write_register(vcpu, HV_X86_RIP, 0x4000);
    hv_vcpu_write_register(vcpu, HV_X86_RAX, 5);
    CHECK((run_to_exit(vcpu) & 0x8000ffff) == 12, "tpr: with the shadow, CR8 accesses do not exit");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_RBX, &v)) && v == 5, "tpr: the guest reads back the CR8 it wrote");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_TPR, &v)) && v == 0x50, "tpr: the client reads it as TPR 0x50");

    hv_vcpu_write_register(vcpu, HV_X86_TPR, 0x90);
    vmw(vcpu, 0x401c, 8);
    hv_vcpu_write_register(vcpu, HV_X86_RIP, 0x4000);
    hv_vcpu_write_register(vcpu, HV_X86_RAX, 2);
    CHECK((run_to_exit(vcpu) & 0x8000ffff) == 43, "tpr: lowering it below the threshold exits (43)");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_TPR, &v)) && v == 0x20, "tpr: with the new value in place");
    if (!oracle) {
        CHECK(OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x2012, 0x1000))
              && OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x2012, &v)) && v == 0,
              "tpr: the virtual-APIC page address is the kext's own");
        CHECK(!OK(hv_vcpu_write_register(vcpu, HV_X86_TPR, 0x100)), "tpr: a TPR above 0xff is refused");
    }
    CHECK(OK(hv_vcpu_destroy(vcpu)) && OK(hv_vm_destroy()), "tpr: teardown");
    munmap(mem, 0x10000);
}

/* For tests/log-flood.sh: n entries that the CPU refuses, because the TPR
   threshold is above the TPR. */
int bad_entries(long n) {
    struct testvm t;
    uint64_t cap = 0;
    long refused = 0;
    if (!testvm_open(&t, 0x1000)) { printf("no VM\n"); return 1; }
    guest_state_real(t.vcpu);
    hv_vcpu_write_register(t.vcpu, HV_X86_RIP, 0x1000);
    hv_vmx_read_capability(HV_VMX_CAP_PROCBASED, &cap);
    vmw(t.vcpu, PROC_CTLS, cap2ctrl(cap, (1u << 7) | (1u << 31) | TPR_SHADOW));
    vmw(t.vcpu, 0x401c, 8);
    hv_vcpu_write_register(t.vcpu, HV_X86_TPR, 0);
    for (long i = 0; i < n; i++) refused += !OK(hv_vcpu_run(t.vcpu));
    testvm_close(&t);
    printf("%ld of %ld entries refused\n", refused, n);
    return refused == n ? 0 : 1;
}

void t_irq(void) {
    t_inject();
    t_tpr();
}

#include "harness.h"

GUEST(prot32);
GUEST(cd);

/* A 32-bit protected-mode guest stores a constant to memory and loads it
   back. Later tests build on this state. */
void t_prot32(void) {
    struct testvm t;
    uint64_t rbx = 0;
    CHECK(testvm_open(&t, 0x100000), "prot32: VM with a page at 1 MiB");
    if (!t.ok) { testvm_close(&t); return; }
    guest_load(t.page, guest_prot32_start, guest_prot32_end);
    guest_state_prot32(t.vcpu);
    hv_vcpu_write_register(t.vcpu, HV_X86_RIP, 0x100000);
    hv_vcpu_write_register(t.vcpu, HV_X86_RSP, 0);
    CHECK((run_to_exit(t.vcpu) & 0x8000ffff) == 12, "prot32: exit is HLT(12)");
    CHECK(OK(hv_vcpu_read_register(t.vcpu, HV_X86_RBX, &rbx)) && rbx == 0x12345678,
          "prot32: value went through guest memory to EBX");
    CHECK(*(uint32_t *)((char *)t.page + 0x800) == 0x12345678,
          "prot32: the host sees the guest's store");
    testvm_close(&t);

    /* CR0.CD and NW go into and out of a guest unchanged, so a guest that
       could set them would leave this CPU's caches off for the host. */
    if (oracle) return;
    uint64_t v = 0;
    CHECK(testvm_open(&t, 0x100000), "cr0: VM with a page at 1 MiB");
    if (!t.ok) { testvm_close(&t); return; }
    guest_load(t.page, guest_cd_start, guest_cd_end);
    guest_state_prot32(t.vcpu);
    vmw(t.vcpu, 0x6000, 0); vmw(t.vcpu, 0x6004, 0);     /* the client owns no CR0 bits */
    hv_vmx_vcpu_read_vmcs(t.vcpu, 0x6000, &v);
    CHECK((v & 0x60000000) == 0x60000000, "cr0: the mask keeps CD and NW");
    vmw(t.vcpu, 0x6800, 0x60000021);
    hv_vmx_vcpu_read_vmcs(t.vcpu, 0x6800, &v);
    CHECK(v == 0x21, "cr0: guest CR0 is held without CD and NW");
    hv_vcpu_write_register(t.vcpu, HV_X86_RIP, 0x100000);
    CHECK((run_to_exit(t.vcpu) & 0x8000ffff) == 28, "cr0: a guest that sets CD exits (28)");
    testvm_close(&t);
}

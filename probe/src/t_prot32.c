#include "harness.h"

GUEST(prot32);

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
}

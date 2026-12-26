#include <Hypervisor/hv.h>
#include <Hypervisor/hv_vmx.h>
#include <stdio.h>
#include <stdlib.h>

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (cond) { printf("PASS: %s\n", msg); } \
    else { printf("FAIL: %s\n", msg); failures++; } \
} while (0)
#define OK(expr) ((expr) == HV_SUCCESS)

int main(void) {
    hv_vcpuid_t vcpu = 0;
    uint64_t v = 0;

    CHECK(OK(hv_vm_create(HV_VM_DEFAULT)), "hv_vm_create");
    CHECK(OK(hv_vcpu_create(&vcpu, HV_VCPU_DEFAULT)), "hv_vcpu_create");

    /* GPR round-trip */
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RAX, 0xdeadbeefcafef00dull)),
          "write RAX");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_RAX, &v)) && v == 0xdeadbeefcafef00dull,
          "read RAX matches");

    /* VMCS round-trip (field 0x681e == GUEST_RIP encoding) */
    CHECK(OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x681e, 0x1000)), "write VMCS GUEST_RIP");
    CHECK(OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x681e, &v)) && v == 0x1000,
          "read VMCS GUEST_RIP matches");

    /* capability read returns something */
    CHECK(OK(hv_vmx_read_capability(HV_VMX_CAP_PINBASED, &v)), "read PINBASED cap");
    /* The mock reports 0x4d4f434b ("MOCK") as allowed-1; hardware never does. */
    CHECK(OK(hv_vmx_read_capability(HV_VMX_CAP_PINBASED, &v))
          && (v >> 32) != 0 && (v >> 32) != 0x4d4f434b,
          "PINBASED cap comes from hardware");
    uint64_t cap2 = 0;
    CHECK(OK(hv_vmx_read_capability(HV_VMX_CAP_PROCBASED2, &cap2))
          && ((cap2 >> 32) & (1u << 1)) && ((cap2 >> 32) & (1u << 7)),
          "EPT and unrestricted guest are available");

    CHECK(OK(hv_vcpu_destroy(vcpu)), "hv_vcpu_destroy");
    CHECK(OK(hv_vm_destroy()), "hv_vm_destroy");

    if (failures) printf("\n%d FAILURE(S)\n", failures); else printf("\nALL PASS\n");
    return failures ? 1 : 0;
}

#define _DARWIN_C_SOURCE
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

    /* VMCS round-trip (field 0x681c == GUEST_RSP encoding) */
    CHECK(OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x681c, 0xdead0000ull)), "VMWRITE GUEST_RSP");
    CHECK(OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x681c, &v)) && v == 0xdead0000ull,
          "VMREAD GUEST_RSP matches");
    /* 0x6c16 == HOST_RIP. The write must be accepted and ignored. */
    CHECK(OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x6c16, 0x4141414141414141ull)),
          "host-field write accepted");
    CHECK(OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x6c16, &v)) && v != 0x4141414141414141ull,
          "host-field write ignored");
    /* 0x201b is the upper half of EPT_POINTER (0x201a): also the kext's. */
    CHECK(OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x201b, 0x41414141ull))
          && OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x201a, &v)) && (v >> 32) != 0x41414141ull,
          "EPT_POINTER high-half write ignored");
    /* RSP is a VMCS field, so the register call must see the VMWRITE above. */
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_RSP, &v)) && v == 0xdead0000ull,
          "RSP register reads the VMCS field");
    CHECK(!OK(hv_vcpu_read_register(vcpu, HV_X86_CR1, &v)),
          "unimplemented register is refused");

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

    void *guest_page = NULL;
    CHECK(posix_memalign(&guest_page, 0x1000, 0x1000) == 0, "alloc guest page");
    for (int i = 0; i < 0x1000; i++) ((unsigned char *)guest_page)[i] = 0xf4; /* HLT filler */
    CHECK(!OK(hv_vm_map((char *)guest_page + 8, 0x1000, 0x1000,
                        HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC)),
          "hv_vm_map refuses an unaligned address");
    CHECK(!OK(hv_vm_map(guest_page, 0x1000, 0x1000, HV_MEMORY_WRITE)),
          "hv_vm_map refuses write without read");
    CHECK(OK(hv_vm_map(guest_page, 0x1000, 0x1000,
                       HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC)),
          "hv_vm_map guest page at GPA 0x1000");

    CHECK(OK(hv_vcpu_destroy(vcpu)), "hv_vcpu_destroy");
    CHECK(OK(hv_vm_destroy()), "hv_vm_destroy");

    if (failures) printf("\n%d FAILURE(S)\n", failures); else printf("\nALL PASS\n");
    return failures ? 1 : 0;
}

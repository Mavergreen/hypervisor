#ifndef HVF_SHIM_HV_VMX_H
#define HVF_SHIM_HV_VMX_H
#include <Hypervisor/hv.h>

typedef enum {
    HV_VMX_CAP_PINBASED   = 0,
    HV_VMX_CAP_PROCBASED  = 1,
    HV_VMX_CAP_PROCBASED2 = 2,
    HV_VMX_CAP_ENTRY      = 3,
    HV_VMX_CAP_EXIT       = 4,
    HV_VMX_CAP_PREEMPTION_TIMER = 32,
} hv_vmx_capability_t;

/* Apple declares these, with many more, in hv_arch_vmx.h. These are the ones
   QEMU 11 uses without defining them itself (found by building it). The
   values are Intel's: SDM Vol 3C, VM-execution controls and exit reasons. */
enum {
    CPU_BASED_TSC_OFFSET      = 1u << 3,
    CPU_BASED2_RDTSCP         = 1u << 3,
    CPU_BASED2_INVPCID        = 1u << 12,
    CPU_BASED2_XSAVES_XRSTORS = 1u << 20,
};
enum { VMX_REASON_VMCALL = 18 };

hv_return_t hv_vmx_vcpu_read_vmcs(hv_vcpuid_t vcpu, uint32_t field, uint64_t *value);
hv_return_t hv_vmx_vcpu_write_vmcs(hv_vcpuid_t vcpu, uint32_t field, uint64_t value);
hv_return_t hv_vmx_read_capability(hv_vmx_capability_t field, uint64_t *value);
hv_return_t hv_vmx_vcpu_set_apic_address(hv_vcpuid_t vcpu, hv_gpaddr_t gpa);

#endif

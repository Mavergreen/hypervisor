#ifndef HVF_IOCTL_H
#define HVF_IOCTL_H

#include <sys/ioccom.h>
#include <stdint.h>

/* Wire structs — identical layout in kernel and user space. */
struct hvf_map_args   { uint64_t uva; uint64_t gpa; uint64_t size; uint32_t flags; uint32_t _pad; };
struct hvf_vcpu_args  { uint32_t vcpu; uint32_t _pad; };
struct hvf_reg_args   { uint32_t vcpu; uint32_t reg;   uint64_t value; };
struct hvf_vmcs_args  { uint32_t vcpu; uint32_t field; uint64_t value; };
struct hvf_cap_args   { uint32_t field; uint32_t _pad; uint64_t value; };
struct hvf_run_args   { uint32_t vcpu; uint32_t exit_reason; uint64_t qualification; };

#define HVF_IOC_VM_CREATE    _IO('h', 1)
#define HVF_IOC_VM_DESTROY   _IO('h', 2)
#define HVF_IOC_VM_MAP       _IOW('h', 3, struct hvf_map_args)
#define HVF_IOC_VCPU_CREATE  _IOR('h', 4, struct hvf_vcpu_args)
#define HVF_IOC_VCPU_DESTROY _IOW('h', 5, struct hvf_vcpu_args)
#define HVF_IOC_REG_READ     _IOWR('h', 6, struct hvf_reg_args)
#define HVF_IOC_REG_WRITE    _IOW('h', 7, struct hvf_reg_args)
#define HVF_IOC_VMCS_READ    _IOWR('h', 8, struct hvf_vmcs_args)
#define HVF_IOC_VMCS_WRITE   _IOW('h', 9, struct hvf_vmcs_args)
#define HVF_IOC_CAP_READ     _IOWR('h', 10, struct hvf_cap_args)
#define HVF_IOC_VCPU_RUN     _IOWR('h', 11, struct hvf_run_args)

#endif /* HVF_IOCTL_H */

#ifndef HVF_IOCTL_H
#define HVF_IOCTL_H

#include <sys/ioccom.h>
#include <stdint.h>

/* Wire structs — identical layout in kernel and user space. */
struct hvf_map_args   { uint64_t uva; uint64_t gpa; uint64_t size; uint32_t flags; uint32_t _pad; };
struct hvf_vcpu_args  { uint32_t vcpu; uint32_t _pad; };
struct hvf_reg_args   { uint32_t vcpu; uint32_t reg;   uint64_t value; };
struct hvf_vmcs_args  { uint32_t vcpu; uint32_t field; uint64_t value; };
struct hvf_msr_args   { uint32_t vcpu; uint32_t msr;   uint64_t value; };
struct hvf_fpstate_args { uint32_t vcpu; uint32_t size; uint64_t uaddr; };
struct hvf_cap_args   { uint32_t field; uint32_t _pad; uint64_t value; };
/* reenter (in): after an exit for a host interrupt, go back into the guest
   up to this many times without returning. 0 returns every exit.
   kicked (out): HVF_RUN_* below, meaningful when the exit reason is 1. */
struct hvf_run_args   { uint32_t vcpu; uint32_t exit_reason; uint32_t kicked; uint32_t reenter;
                        uint64_t qualification; };
#define HVF_RUN_HOSTINTR 0   /* a host interrupt; nothing for the client to do */
#define HVF_RUN_KICKED   1   /* HVF_IOC_VCPU_KICK asked for this return */
#define HVF_RUN_EVENT    2   /* a host interrupt cut short the delivery of a guest
                                event; the client must inject it again */
#ifndef HVF_RAWCAPS_DEFINED
#define HVF_RAWCAPS_DEFINED
/* What the CPU itself reports, before the kext's own limits: msr[i] is MSR
   0x480 + i (0 where the MSR does not exist), then CPUID.1:ECX,
   CPUID.(7,0):EBX and XCR0 (0 if XSAVE is not enabled). */
struct hvf_rawcaps { uint64_t msr[18]; uint32_t cpuid1_ecx, cpuid7_ebx; uint64_t xcr0; };
#endif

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
#define HVF_IOC_VM_UNMAP     _IOW('h', 12, struct hvf_map_args)   /* uva, flags ignored */
#define HVF_IOC_VM_PROTECT   _IOW('h', 13, struct hvf_map_args)   /* uva ignored */
#define HVF_IOC_VCPU_KICK    _IOW('h', 14, struct hvf_vcpu_args)
#define HVF_IOC_MSR_READ     _IOWR('h', 15, struct hvf_msr_args)
#define HVF_IOC_MSR_WRITE    _IOW('h', 16, struct hvf_msr_args)
#define HVF_IOC_MSR_NATIVE   _IOW('h', 17, struct hvf_msr_args)   /* value: enable */
#define HVF_IOC_FPSTATE_READ  _IOW('h', 18, struct hvf_fpstate_args)  /* kext writes to uaddr */
#define HVF_IOC_FPSTATE_WRITE _IOW('h', 19, struct hvf_fpstate_args)
#define HVF_IOC_INVALIDATE_TLB _IOW('h', 20, struct hvf_vcpu_args)
#define HVF_IOC_EXEC_TIME    _IOWR('h', 21, struct hvf_reg_args)   /* value: nanoseconds */
#define HVF_IOC_RAW_CAPS     _IOR('h', 22, struct hvf_rawcaps)

/* IOKit HVFUserClient externalMethod selectors (IOConnectCallStructMethod).
   Each comment notes (in_struct, out_struct); '-' means 0 bytes. */
enum hvf_selector {
    HVF_SEL_VM_CREATE = 0,  /* (-, -) */
    HVF_SEL_VM_DESTROY,     /* (-, -) */
    HVF_SEL_VM_MAP,         /* (hvf_map_args, -) */
    HVF_SEL_VM_UNMAP,       /* (hvf_map_args, -) */
    HVF_SEL_VM_PROTECT,     /* (hvf_map_args, -) */
    HVF_SEL_VCPU_CREATE,    /* (-, hvf_vcpu_args) */
    HVF_SEL_VCPU_DESTROY,   /* (hvf_vcpu_args, -) */
    HVF_SEL_REG_READ,       /* (hvf_reg_args, hvf_reg_args) */
    HVF_SEL_REG_WRITE,      /* (hvf_reg_args, -) */
    HVF_SEL_VMCS_READ,      /* (hvf_vmcs_args, hvf_vmcs_args) */
    HVF_SEL_VMCS_WRITE,     /* (hvf_vmcs_args, -) */
    HVF_SEL_CAP_READ,       /* (hvf_cap_args, hvf_cap_args) */
    HVF_SEL_VCPU_RUN,       /* (hvf_run_args, hvf_run_args) */
    HVF_SEL_VCPU_KICK,      /* (hvf_vcpu_args, -) */
    HVF_SEL_MSR_READ,       /* (hvf_msr_args, hvf_msr_args) */
    HVF_SEL_MSR_WRITE,      /* (hvf_msr_args, -) */
    HVF_SEL_MSR_NATIVE,     /* (hvf_msr_args, -) */
    HVF_SEL_FPSTATE_READ,   /* (hvf_fpstate_args, -) */
    HVF_SEL_FPSTATE_WRITE,  /* (hvf_fpstate_args, -) */
    HVF_SEL_INVALIDATE_TLB, /* (hvf_vcpu_args, -) */
    HVF_SEL_EXEC_TIME,      /* (hvf_reg_args, hvf_reg_args) */
    HVF_SEL_RAW_CAPS,       /* (-, hvf_rawcaps) */
    HVF_SEL_COUNT
};

#endif /* HVF_IOCTL_H */

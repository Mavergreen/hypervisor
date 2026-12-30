#include <Hypervisor/hv.h>
#include <errno.h>
#include <Hypervisor/hv_vmx.h>
#include <Hypervisor/hvf_private.h>
#include "hvf_ioctl.h"

#include <fcntl.h>
#include <spawn.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <string.h>
#include <mach/mach_time.h>

#ifndef HVF_DEV_PATH
#define HVF_DEV_PATH "/dev/hvf"
#endif
#ifndef HVF_KEXT_PATH
#define HVF_KEXT_PATH "/Library/Extensions/hypervisor.kext"
#endif
#ifndef HVF_KEXTLOAD_PATH
#define HVF_KEXTLOAD_PATH "/sbin/kextload"
#endif
#ifndef HVF_CAN_LOAD
#define HVF_CAN_LOAD (geteuid() == 0)
#endif

static int g_fd = -1;

static int try_load_kext(void) {
    if (!HVF_CAN_LOAD) return 0;
    if (access(HVF_KEXT_PATH, F_OK) != 0) return 0;
    pid_t pid;
    char *const argv[] = { (char *)HVF_KEXTLOAD_PATH, (char *)HVF_KEXT_PATH, NULL };
    char *const envp[] = { (char *)"PATH=/usr/bin:/bin:/usr/sbin:/sbin", NULL };
    if (posix_spawn(&pid, HVF_KEXTLOAD_PATH, NULL, NULL, argv, envp) != 0) return 0;
    int status = 0;
    pid_t r;
    do {
        r = waitpid(pid, &status, 0);
    } while (r < 0 && errno == EINTR);
    return r == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static hv_return_t ensure_open(void) {
    if (g_fd >= 0) return HV_SUCCESS;
    /* Not inherited across exec; the kext allows one open at a time. */
    g_fd = open(HVF_DEV_PATH, O_RDWR | O_CLOEXEC);
    if (g_fd >= 0) return HV_SUCCESS;
    if (errno == ENOENT && try_load_kext()) {
        g_fd = open(HVF_DEV_PATH, O_RDWR | O_CLOEXEC);
        if (g_fd >= 0) return HV_SUCCESS;
    }
    return errno == EBUSY ? HV_BUSY : HV_NO_DEVICE;
}

static hv_return_t do_ioctl(unsigned long req, void *arg) {
    if (ioctl(g_fd, req, arg) == 0) return HV_SUCCESS;
    return errno == EBUSY ? HV_BUSY : errno == EINVAL ? HV_BAD_ARGUMENT : HV_ERROR;
}

hv_return_t hv_vm_create(hv_vm_options_t flags) {
    (void)flags;
    hv_return_t r = ensure_open();
    if (r != HV_SUCCESS) return r;
    return do_ioctl(HVF_IOC_VM_CREATE, 0);
}

hv_return_t hv_vm_destroy(void) {
    if (g_fd < 0) return HV_SUCCESS;
    hv_return_t r = do_ioctl(HVF_IOC_VM_DESTROY, 0);
    close(g_fd); g_fd = -1;
    return r;
}

hv_return_t hv_vm_map(hv_uvaddr_t uva, hv_gpaddr_t gpa, size_t size, hv_memory_flags_t flags) {
    struct hvf_map_args a; memset(&a, 0, sizeof a);
    a.uva = (uint64_t)(uintptr_t)uva; a.gpa = gpa; a.size = size; a.flags = (uint32_t)flags;
    return do_ioctl(HVF_IOC_VM_MAP, &a);
}

hv_return_t hv_vm_unmap(hv_gpaddr_t gpa, size_t size) {
    struct hvf_map_args a; memset(&a, 0, sizeof a);
    a.gpa = gpa; a.size = size;
    return do_ioctl(HVF_IOC_VM_UNMAP, &a);
}

hv_return_t hv_vm_protect(hv_gpaddr_t gpa, size_t size, hv_memory_flags_t flags) {
    struct hvf_map_args a; memset(&a, 0, sizeof a);
    a.gpa = gpa; a.size = size; a.flags = (uint32_t)flags;
    return do_ioctl(HVF_IOC_VM_PROTECT, &a);
}

hv_return_t hv_vcpu_create(hv_vcpuid_t *vcpu, hv_vcpu_options_t flags) {
    (void)flags;
    struct hvf_vcpu_args a; memset(&a, 0, sizeof a);
    hv_return_t r = do_ioctl(HVF_IOC_VCPU_CREATE, &a);
    if (r == HV_SUCCESS) *vcpu = a.vcpu;
    return r;
}

hv_return_t hv_vcpu_destroy(hv_vcpuid_t vcpu) {
    struct hvf_vcpu_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu;
    return do_ioctl(HVF_IOC_VCPU_DESTROY, &a);
}

hv_return_t hv_vcpu_read_register(hv_vcpuid_t vcpu, hv_x86_reg_t reg, uint64_t *value) {
    struct hvf_reg_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu; a.reg = reg;
    hv_return_t r = do_ioctl(HVF_IOC_REG_READ, &a);
    if (r == HV_SUCCESS) *value = a.value;
    return r;
}

hv_return_t hv_vcpu_write_register(hv_vcpuid_t vcpu, hv_x86_reg_t reg, uint64_t value) {
    struct hvf_reg_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu; a.reg = reg; a.value = value;
    return do_ioctl(HVF_IOC_REG_WRITE, &a);
}

hv_return_t hv_vmx_vcpu_read_vmcs(hv_vcpuid_t vcpu, uint32_t field, uint64_t *value) {
    struct hvf_vmcs_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu; a.field = field;
    hv_return_t r = do_ioctl(HVF_IOC_VMCS_READ, &a);
    if (r == HV_SUCCESS) *value = a.value;
    return r;
}

hv_return_t hv_vmx_vcpu_write_vmcs(hv_vcpuid_t vcpu, uint32_t field, uint64_t value) {
    struct hvf_vmcs_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu; a.field = field; a.value = value;
    return do_ioctl(HVF_IOC_VMCS_WRITE, &a);
}

hv_return_t hv_vmx_read_capability(hv_vmx_capability_t field, uint64_t *value) {
    hv_return_t r = ensure_open();
    if (r != HV_SUCCESS) return r;
    struct hvf_cap_args a; memset(&a, 0, sizeof a); a.field = field;
    r = do_ioctl(HVF_IOC_CAP_READ, &a);
    if (r == HV_SUCCESS) *value = a.value;
    return r;
}

hv_return_t hvf_raw_caps(struct hvf_rawcaps *caps) {
    hv_return_t r = ensure_open();
    if (r != HV_SUCCESS) return r;
    return do_ioctl(HVF_IOC_RAW_CAPS, caps);
}

hv_return_t hv_vcpu_run(hv_vcpuid_t vcpu) {
    struct hvf_run_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu;
    return do_ioctl(HVF_IOC_VCPU_RUN, &a);
}

/* Like hv_vcpu_run, but an exit for a host interrupt goes straight back into
   the guest. Returns for any other exit, for hv_vcpu_interrupt, for a host
   interrupt that cut short the delivery of a guest event (exit reason 1 with
   IDT-vectoring information valid: the caller injects the event again), and
   once the deadline (mach_absolute_time units) has passed, with exit reason 1.
   Each trip through the loop returns to user space, so signals are delivered. */
hv_return_t hv_vcpu_run_until(hv_vcpuid_t vcpu, uint64_t deadline) {
    struct hvf_run_args a;
    hv_return_t r;
    do {
        memset(&a, 0, sizeof a); a.vcpu = vcpu; a.reenter = 64;
        r = do_ioctl(HVF_IOC_VCPU_RUN, &a);
        if (r != HV_SUCCESS) return r;
    } while (a.exit_reason == 1 && a.kicked == HVF_RUN_HOSTINTR
             && (deadline == HV_DEADLINE_FOREVER || mach_absolute_time() < deadline));
    return HV_SUCCESS;
}

/* The kick is remembered: a vcpu that is not running returns from its next
   run at once. A running one returns at this CPU's next host interrupt. */
hv_return_t hv_vcpu_interrupt(hv_vcpuid_t *vcpus, unsigned int vcpu_count) {
    hv_return_t r = HV_SUCCESS;
    for (unsigned int i = 0; i < vcpu_count; i++) {
        struct hvf_vcpu_args a; memset(&a, 0, sizeof a); a.vcpu = vcpus[i];
        if (g_fd < 0 || do_ioctl(HVF_IOC_VCPU_KICK, &a) != HV_SUCCESS) r = HV_ERROR;
    }
    return r;
}

hv_return_t hv_vcpu_invalidate_tlb(hv_vcpuid_t vcpu) {
    struct hvf_vcpu_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu;
    return do_ioctl(HVF_IOC_INVALIDATE_TLB, &a);
}

/* Nothing is cached on this side: every write goes straight to the kext. */
hv_return_t hv_vcpu_flush(hv_vcpuid_t vcpu) {
    (void)vcpu;
    return g_fd >= 0 ? HV_SUCCESS : HV_ERROR;
}

hv_return_t hv_vcpu_get_exec_time(hv_vcpuid_t vcpu, uint64_t *time) {
    struct hvf_reg_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu;
    hv_return_t r = do_ioctl(HVF_IOC_EXEC_TIME, &a);
    if (r == HV_SUCCESS) *time = a.value;
    return r;
}

hv_return_t hv_vcpu_read_msr(hv_vcpuid_t vcpu, uint32_t msr, uint64_t *value) {
    struct hvf_msr_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu; a.msr = msr;
    hv_return_t r = do_ioctl(HVF_IOC_MSR_READ, &a);
    if (r == HV_SUCCESS) *value = a.value;
    return r;
}

hv_return_t hv_vcpu_write_msr(hv_vcpuid_t vcpu, uint32_t msr, uint64_t value) {
    struct hvf_msr_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu; a.msr = msr; a.value = value;
    return do_ioctl(HVF_IOC_MSR_WRITE, &a);
}

hv_return_t hv_vcpu_enable_native_msr(hv_vcpuid_t vcpu, uint32_t msr, bool enable) {
    struct hvf_msr_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu; a.msr = msr; a.value = enable;
    return do_ioctl(HVF_IOC_MSR_NATIVE, &a);
}

static hv_return_t fpstate(unsigned long req, hv_vcpuid_t vcpu, void *buffer, size_t size) {
    struct hvf_fpstate_args a; memset(&a, 0, sizeof a);
    if (size > 0xffffffffu) return HV_BAD_ARGUMENT;
    a.vcpu = vcpu; a.size = (uint32_t)size; a.uaddr = (uint64_t)(uintptr_t)buffer;
    return do_ioctl(req, &a);
}
hv_return_t hv_vcpu_read_fpstate(hv_vcpuid_t vcpu, void *buffer, size_t size) {
    return fpstate(HVF_IOC_FPSTATE_READ, vcpu, buffer, size);
}
hv_return_t hv_vcpu_write_fpstate(hv_vcpuid_t vcpu, void *buffer, size_t size) {
    return fpstate(HVF_IOC_FPSTATE_WRITE, vcpu, buffer, size);
}

/* Not implemented in this slice. Present so HVF clients link. */
#define UNSUP(decl) hv_return_t decl { return HV_UNSUPPORTED; }
#define U __attribute__((unused))
UNSUP(hv_vm_sync_tsc(U uint64_t tsc))
UNSUP(hv_vmx_vcpu_set_apic_address(U hv_vcpuid_t vcpu, U hv_gpaddr_t gpa))

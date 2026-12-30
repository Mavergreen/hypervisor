#include <Hypervisor/hv.h>
#include <errno.h>
#include <Hypervisor/hv_vmx.h>
#include <Hypervisor/hvf_private.h>
#include "hvf_ioctl.h"

#include <IOKit/IOKitLib.h>
#include <IOKit/IOReturn.h>
#include <pthread.h>
#include <spawn.h>
#include <unistd.h>
#include <sys/wait.h>
#include <string.h>
#include <mach/mach.h>
#include <mach/mach_time.h>

#ifndef HVF_KEXT_PATH
#define HVF_KEXT_PATH "/Library/Extensions/hypervisor.kext"
#endif
#ifndef HVF_KEXTLOAD_PATH
#define HVF_KEXTLOAD_PATH "/sbin/kextload"
#endif
#ifndef HVF_CAN_LOAD
#define HVF_CAN_LOAD (geteuid() == 0)
#endif

#ifndef HVF_OPEN_SERVICE
static kern_return_t hvf_open_service_default(io_connect_t *conn_out) {
    io_service_t svc = IOServiceGetMatchingService(
        kIOMasterPortDefault, IOServiceMatching("HVFService"));
    if (svc == IO_OBJECT_NULL)
        return kIOReturnNotFound;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, conn_out);
    IOObjectRelease(svc);
    return kr;
}
#define HVF_OPEN_SERVICE hvf_open_service_default
#endif

#ifndef HVF_CLOSE_SERVICE
static kern_return_t hvf_close_service_default(io_connect_t conn) {
    return IOServiceClose(conn);
}
#define HVF_CLOSE_SERVICE hvf_close_service_default
#endif

#ifndef HVF_CALL_METHOD
static kern_return_t hvf_call_method_default(io_connect_t conn, uint32_t sel,
                                             const void *in, size_t in_sz,
                                             void *out, size_t *out_cnt) {
    return IOConnectCallStructMethod(conn, sel, in, in_sz, out, out_cnt);
}
#define HVF_CALL_METHOD hvf_call_method_default
#endif

static io_connect_t g_conn = IO_OBJECT_NULL;
static pthread_mutex_t g_open_mu = PTHREAD_MUTEX_INITIALIZER;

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

static hv_return_t ioreturn_to_hv(kern_return_t kr) {
    switch (kr) {
    case kIOReturnSuccess:     return HV_SUCCESS;
    case kIOReturnBusy:        return HV_BUSY;
    case kIOReturnBadArgument: return HV_BAD_ARGUMENT;
    case kIOReturnNoMemory:
    case kIOReturnNoResources: return HV_NO_RESOURCES;
    default:                   return HV_ERROR;
    }
}

static hv_return_t ensure_open(void) {
    pthread_mutex_lock(&g_open_mu);
    if (g_conn != IO_OBJECT_NULL) {
        pthread_mutex_unlock(&g_open_mu);
        return HV_SUCCESS;
    }

    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr = HVF_OPEN_SERVICE(&conn);
    if (kr == kIOReturnNotFound && try_load_kext()) {
        kr = HVF_OPEN_SERVICE(&conn);
    }
    if (kr == kIOReturnSuccess && conn != IO_OBJECT_NULL) {
        __atomic_store_n(&g_conn, conn, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&g_open_mu);
        return HV_SUCCESS;
    }
    pthread_mutex_unlock(&g_open_mu);
    return kr == kIOReturnBusy ? HV_BUSY : HV_NO_DEVICE;
}

static hv_return_t do_call(uint32_t sel,
                           const void *in, size_t in_sz,
                           void *out, size_t out_sz) {
    io_connect_t conn = __atomic_load_n(&g_conn, __ATOMIC_ACQUIRE);
    if (conn == IO_OBJECT_NULL)
        return HV_ERROR;
    size_t out_cnt = out_sz;
    kern_return_t kr = HVF_CALL_METHOD(conn, sel, in, in_sz,
                                       out, out ? &out_cnt : NULL);
    return ioreturn_to_hv(kr);
}

hv_return_t hv_vm_create(hv_vm_options_t flags) {
    (void)flags;
    hv_return_t r = ensure_open();
    if (r != HV_SUCCESS) return r;
    return do_call(HVF_SEL_VM_CREATE, NULL, 0, NULL, 0);
}

hv_return_t hv_vm_destroy(void) {
    pthread_mutex_lock(&g_open_mu);
    io_connect_t conn = g_conn;
    if (conn == IO_OBJECT_NULL) {
        pthread_mutex_unlock(&g_open_mu);
        return HV_SUCCESS;
    }
    kern_return_t kr = HVF_CALL_METHOD(conn, HVF_SEL_VM_DESTROY, NULL, 0, NULL, NULL);
    __atomic_store_n(&g_conn, IO_OBJECT_NULL, __ATOMIC_RELEASE);
    HVF_CLOSE_SERVICE(conn);
    pthread_mutex_unlock(&g_open_mu);
    return ioreturn_to_hv(kr);
}

hv_return_t hv_vm_map(hv_uvaddr_t uva, hv_gpaddr_t gpa, size_t size, hv_memory_flags_t flags) {
    struct hvf_map_args a; memset(&a, 0, sizeof a);
    a.uva = (uint64_t)(uintptr_t)uva; a.gpa = gpa; a.size = size; a.flags = (uint32_t)flags;
    return do_call(HVF_SEL_VM_MAP, &a, sizeof a, NULL, 0);
}

hv_return_t hv_vm_unmap(hv_gpaddr_t gpa, size_t size) {
    struct hvf_map_args a; memset(&a, 0, sizeof a);
    a.gpa = gpa; a.size = size;
    return do_call(HVF_SEL_VM_UNMAP, &a, sizeof a, NULL, 0);
}

hv_return_t hv_vm_protect(hv_gpaddr_t gpa, size_t size, hv_memory_flags_t flags) {
    struct hvf_map_args a; memset(&a, 0, sizeof a);
    a.gpa = gpa; a.size = size; a.flags = (uint32_t)flags;
    return do_call(HVF_SEL_VM_PROTECT, &a, sizeof a, NULL, 0);
}

hv_return_t hv_vcpu_create(hv_vcpuid_t *vcpu, hv_vcpu_options_t flags) {
    (void)flags;
    struct hvf_vcpu_args out; memset(&out, 0, sizeof out);
    hv_return_t r = do_call(HVF_SEL_VCPU_CREATE, NULL, 0, &out, sizeof out);
    if (r == HV_SUCCESS) *vcpu = out.vcpu;
    return r;
}

hv_return_t hv_vcpu_destroy(hv_vcpuid_t vcpu) {
    struct hvf_vcpu_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu;
    return do_call(HVF_SEL_VCPU_DESTROY, &a, sizeof a, NULL, 0);
}

hv_return_t hv_vcpu_read_register(hv_vcpuid_t vcpu, hv_x86_reg_t reg, uint64_t *value) {
    struct hvf_reg_args in, out;
    memset(&in, 0, sizeof in); in.vcpu = vcpu; in.reg = reg;
    memset(&out, 0, sizeof out);
    hv_return_t r = do_call(HVF_SEL_REG_READ, &in, sizeof in, &out, sizeof out);
    if (r == HV_SUCCESS) *value = out.value;
    return r;
}

hv_return_t hv_vcpu_write_register(hv_vcpuid_t vcpu, hv_x86_reg_t reg, uint64_t value) {
    struct hvf_reg_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu; a.reg = reg; a.value = value;
    return do_call(HVF_SEL_REG_WRITE, &a, sizeof a, NULL, 0);
}

hv_return_t hv_vmx_vcpu_read_vmcs(hv_vcpuid_t vcpu, uint32_t field, uint64_t *value) {
    struct hvf_vmcs_args in, out;
    memset(&in, 0, sizeof in); in.vcpu = vcpu; in.field = field;
    memset(&out, 0, sizeof out);
    hv_return_t r = do_call(HVF_SEL_VMCS_READ, &in, sizeof in, &out, sizeof out);
    if (r == HV_SUCCESS) *value = out.value;
    return r;
}

hv_return_t hv_vmx_vcpu_write_vmcs(hv_vcpuid_t vcpu, uint32_t field, uint64_t value) {
    struct hvf_vmcs_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu; a.field = field; a.value = value;
    return do_call(HVF_SEL_VMCS_WRITE, &a, sizeof a, NULL, 0);
}

hv_return_t hv_vmx_read_capability(hv_vmx_capability_t field, uint64_t *value) {
    hv_return_t r = ensure_open();
    if (r != HV_SUCCESS) return r;
    struct hvf_cap_args in, out;
    memset(&in, 0, sizeof in); in.field = field;
    memset(&out, 0, sizeof out);
    r = do_call(HVF_SEL_CAP_READ, &in, sizeof in, &out, sizeof out);
    if (r == HV_SUCCESS) *value = out.value;
    return r;
}

hv_return_t hvf_raw_caps(struct hvf_rawcaps *caps) {
    if (!caps) return HV_BAD_ARGUMENT;
    hv_return_t r = ensure_open();
    if (r != HV_SUCCESS) return r;
    return do_call(HVF_SEL_RAW_CAPS, NULL, 0, caps, sizeof *caps);
}

hv_return_t hv_vcpu_run(hv_vcpuid_t vcpu) {
    struct hvf_run_args in, out;
    memset(&in, 0, sizeof in); in.vcpu = vcpu;
    memset(&out, 0, sizeof out);
    return do_call(HVF_SEL_VCPU_RUN, &in, sizeof in, &out, sizeof out);
}

/* Like hv_vcpu_run, but an exit for a host interrupt goes straight back into
   the guest. Returns for any other exit, for hv_vcpu_interrupt, for a host
   interrupt that cut short the delivery of a guest event (exit reason 1 with
   IDT-vectoring information valid: the caller injects the event again), and
   once the deadline (mach_absolute_time units) has passed, with exit reason 1.
   Each trip through the loop returns to user space, so signals are delivered. */
hv_return_t hv_vcpu_run_until(hv_vcpuid_t vcpu, uint64_t deadline) {
    struct hvf_run_args in, out;
    hv_return_t r;
    do {
        memset(&in, 0, sizeof in); in.vcpu = vcpu; in.reenter = 64;
        memset(&out, 0, sizeof out);
        r = do_call(HVF_SEL_VCPU_RUN, &in, sizeof in, &out, sizeof out);
        if (r != HV_SUCCESS) return r;
    } while (out.exit_reason == 1 && out.kicked == HVF_RUN_HOSTINTR
             && (deadline == HV_DEADLINE_FOREVER || mach_absolute_time() < deadline));
    return HV_SUCCESS;
}

/* The kick is remembered: a vcpu that is not running returns from its next
   run at once. A running one returns at this CPU's next host interrupt. */
hv_return_t hv_vcpu_interrupt(hv_vcpuid_t *vcpus, unsigned int vcpu_count) {
    hv_return_t r = HV_SUCCESS;
    for (unsigned int i = 0; i < vcpu_count; i++) {
        struct hvf_vcpu_args a; memset(&a, 0, sizeof a); a.vcpu = vcpus[i];
        if (do_call(HVF_SEL_VCPU_KICK, &a, sizeof a, NULL, 0) != HV_SUCCESS) r = HV_ERROR;
    }
    return r;
}

hv_return_t hv_vcpu_invalidate_tlb(hv_vcpuid_t vcpu) {
    struct hvf_vcpu_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu;
    return do_call(HVF_SEL_INVALIDATE_TLB, &a, sizeof a, NULL, 0);
}

/* Nothing is cached on this side: every write goes straight to the kext. */
hv_return_t hv_vcpu_flush(hv_vcpuid_t vcpu) {
    (void)vcpu;
    return __atomic_load_n(&g_conn, __ATOMIC_ACQUIRE) != IO_OBJECT_NULL ? HV_SUCCESS : HV_ERROR;
}

hv_return_t hv_vcpu_get_exec_time(hv_vcpuid_t vcpu, uint64_t *time) {
    struct hvf_reg_args in, out;
    memset(&in, 0, sizeof in); in.vcpu = vcpu;
    memset(&out, 0, sizeof out);
    hv_return_t r = do_call(HVF_SEL_EXEC_TIME, &in, sizeof in, &out, sizeof out);
    if (r == HV_SUCCESS) *time = out.value;
    return r;
}

hv_return_t hv_vcpu_read_msr(hv_vcpuid_t vcpu, uint32_t msr, uint64_t *value) {
    struct hvf_msr_args in, out;
    memset(&in, 0, sizeof in); in.vcpu = vcpu; in.msr = msr;
    memset(&out, 0, sizeof out);
    hv_return_t r = do_call(HVF_SEL_MSR_READ, &in, sizeof in, &out, sizeof out);
    if (r == HV_SUCCESS) *value = out.value;
    return r;
}

hv_return_t hv_vcpu_write_msr(hv_vcpuid_t vcpu, uint32_t msr, uint64_t value) {
    struct hvf_msr_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu; a.msr = msr; a.value = value;
    return do_call(HVF_SEL_MSR_WRITE, &a, sizeof a, NULL, 0);
}

hv_return_t hv_vcpu_enable_native_msr(hv_vcpuid_t vcpu, uint32_t msr, bool enable) {
    struct hvf_msr_args a; memset(&a, 0, sizeof a); a.vcpu = vcpu; a.msr = msr; a.value = enable;
    return do_call(HVF_SEL_MSR_NATIVE, &a, sizeof a, NULL, 0);
}

static hv_return_t fpstate(uint32_t sel, hv_vcpuid_t vcpu, void *buffer, size_t size) {
    struct hvf_fpstate_args a; memset(&a, 0, sizeof a);
    if (size > 0xffffffffu) return HV_BAD_ARGUMENT;
    a.vcpu = vcpu; a.size = (uint32_t)size; a.uaddr = (uint64_t)(uintptr_t)buffer;
    return do_call(sel, &a, sizeof a, NULL, 0);
}
hv_return_t hv_vcpu_read_fpstate(hv_vcpuid_t vcpu, void *buffer, size_t size) {
    return fpstate(HVF_SEL_FPSTATE_READ, vcpu, buffer, size);
}
hv_return_t hv_vcpu_write_fpstate(hv_vcpuid_t vcpu, void *buffer, size_t size) {
    return fpstate(HVF_SEL_FPSTATE_WRITE, vcpu, buffer, size);
}

/* Not implemented in this slice. Present so HVF clients link. */
#define UNSUP(decl) hv_return_t decl { return HV_UNSUPPORTED; }
#define U __attribute__((unused))
UNSUP(hv_vm_sync_tsc(U uint64_t tsc))
UNSUP(hv_vmx_vcpu_set_apic_address(U hv_vcpuid_t vcpu, U hv_gpaddr_t gpa))

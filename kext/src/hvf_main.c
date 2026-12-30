#include <mach/mach_types.h>
#include <sys/types.h>
#include <sys/conf.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <miscfs/devfs/devfs.h>
#include <sys/ioccom.h>
#include <sys/proc.h>
#include <libkern/libkern.h>
#include <kern/locks.h>
#include <kern/task.h>

#include "hvf_vmx.h"
#include "hvf_ioctl.h"
#include "hvf_count.h"
#include "hvf_mem.h"

/* Locks, in the order they are taken:
   g_vm_lock      creating and destroying the VM and its vcpus, and mapping.
   g_vcpu_lock[i] held across a run and every other call on vcpu i.
   g_lock         g_open only; never held with another.
   A kick takes none. g_vm changes only with g_vm_lock and every vcpu lock
   held, so holding either kind is enough to use it. */
static lck_grp_t *g_lck_grp = NULL;
static lck_mtx_t *g_lock = NULL;
static lck_mtx_t *g_vm_lock = NULL;
static lck_mtx_t *g_vcpu_lock[HVF_MAX_VCPU];

static int g_major = -1;
static void *g_devfs_node = NULL;
static struct hvf_vm *g_vm = NULL;   /* the one VM, owned by whoever has the device open */
/* Set while vcpu i is being destroyed. A kick is used up by the run it ends;
   this turns away a run that starts after that one, which would otherwise
   keep the destroyer waiting for the vcpu lock. */
static volatile int g_dying[HVF_MAX_VCPU];
static volatile uint32_t g_kick_flag[HVF_MAX_VCPU];
static volatile int g_in_run[HVF_MAX_VCPU];
/* The device opens exclusively: there is one VM, and a second opener could
   drive or destroy it. Close is called once, when the last descriptor from
   that open goes away. */
static int g_open = 0;

/* Caller holds g_vm_lock. Gets every running vcpu out of the guest first. */
static void vm_destroy_locked(void) {
    uint32_t i;
    if (!g_vm) return;
    for (i = 0; i < HVF_MAX_VCPU; i++) { g_dying[i] = 1; hvf_vmx_vcpu_kick(g_vm, i); }
    for (i = 0; i < HVF_MAX_VCPU; i++) lck_mtx_lock(g_vcpu_lock[i]);
    hvf_vmx_vm_destroy(g_vm);
    g_vm = NULL;
    for (i = 0; i < HVF_MAX_VCPU; i++) { g_dying[i] = 0; lck_mtx_unlock(g_vcpu_lock[i]); }
}

/* Clear any persistent VMCS before the host enters S3/standby, and keep
   VMCSes cleared until the host has powered back on. */
static void hvf_on_sleep(int sleeping) {
    uint32_t i;
    lck_mtx_lock(g_vm_lock);
    hvf_vmx_set_sleeping(sleeping);
    if (sleeping && g_vm) {
        for (i = 0; i < HVF_MAX_VCPU; i++) hvf_vmx_vcpu_kick(g_vm, i);
        for (i = 0; i < HVF_MAX_VCPU; i++) lck_mtx_lock(g_vcpu_lock[i]);
        hvf_vmx_vm_clear_all(g_vm);
        for (i = 0; i < HVF_MAX_VCPU; i++) lck_mtx_unlock(g_vcpu_lock[i]);
    }
    lck_mtx_unlock(g_vm_lock);
}

static int hvf_open(dev_t dev, int flags, int devtype, proc_t p) {
    int busy;
    (void)dev; (void)flags; (void)devtype; (void)p;
    lck_mtx_lock(g_lock);
    busy = g_open;
    g_open = 1;
    lck_mtx_unlock(g_lock);
    return busy ? EBUSY : 0;
}
static int hvf_close(dev_t dev, int flags, int devtype, proc_t p) {
    (void)dev; (void)flags; (void)devtype; (void)p;
    lck_mtx_lock(g_vm_lock);
    vm_destroy_locked();
    lck_mtx_unlock(g_vm_lock);
    lck_mtx_lock(g_lock);
    g_open = 0;
    lck_mtx_unlock(g_lock);
    return 0;
}

/* Calls that change which VM and vcpus exist. Caller holds g_vm_lock. */
static int hvf_ioctl_vm(u_long cmd, caddr_t data) {
    switch (cmd) {
    case HVF_IOC_VM_CREATE: {
        struct hvf_vm *vm = NULL;
        uint32_t i;
        if (g_vm) return EBUSY;
        for (i = 0; i < HVF_MAX_VCPU; i++) { g_kick_flag[i] = 0; g_in_run[i] = 0; }
        if (hvf_vmx_vm_create(&vm, g_kick_flag, g_in_run)) return ENOMEM;
        g_vm = vm;
        return 0;
    }
    case HVF_IOC_VM_DESTROY:
        vm_destroy_locked();
        return 0;
    case HVF_IOC_VM_MAP: {
        struct hvf_map_args *a = (struct hvf_map_args *)data;
        if (!g_vm) return EINVAL;
        return hvf_vmx_vm_map(g_vm, a->uva, a->gpa, a->size, a->flags,
                              current_task()) ? EINVAL : 0;
    }
    case HVF_IOC_VM_UNMAP: {
        struct hvf_map_args *a = (struct hvf_map_args *)data;
        if (!g_vm) return EINVAL;
        return hvf_vmx_vm_unmap(g_vm, a->gpa, a->size) ? EINVAL : 0;
    }
    case HVF_IOC_VM_PROTECT: {
        struct hvf_map_args *a = (struct hvf_map_args *)data;
        if (!g_vm) return EINVAL;
        return hvf_vmx_vm_protect(g_vm, a->gpa, a->size, a->flags) ? EINVAL : 0;
    }
    case HVF_IOC_VCPU_CREATE: {
        /* The slot is not in use, so nothing that holds its lock looks
           past the "used" mark, which creation sets last. */
        struct hvf_vcpu_args *a = (struct hvf_vcpu_args *)data;
        if (!g_vm) return EINVAL;
        return hvf_vmx_vcpu_create(g_vm, &a->vcpu) ? ENOMEM : 0;
    }
    case HVF_IOC_VCPU_DESTROY: {
        struct hvf_vcpu_args *a = (struct hvf_vcpu_args *)data;
        if (!g_vm || a->vcpu >= HVF_MAX_VCPU) return EINVAL;
        g_dying[a->vcpu] = 1;
        hvf_vmx_vcpu_kick(g_vm, a->vcpu);
        lck_mtx_lock(g_vcpu_lock[a->vcpu]);
        hvf_vmx_vcpu_destroy(g_vm, a->vcpu);
        g_dying[a->vcpu] = 0;
        lck_mtx_unlock(g_vcpu_lock[a->vcpu]);
        return 0;
    }
    default:
        return ENOTTY;
    }
}

/* Calls on one vcpu. Caller holds that vcpu's lock. */
static int hvf_ioctl_vcpu(u_long cmd, caddr_t data) {
    if (!g_vm) return EINVAL;
    switch (cmd) {
    case HVF_IOC_REG_READ: {
        struct hvf_reg_args *a = (struct hvf_reg_args *)data;
        return hvf_vmx_reg_read(g_vm, a->vcpu, a->reg, &a->value) ? EINVAL : 0;
    }
    case HVF_IOC_REG_WRITE: {
        struct hvf_reg_args *a = (struct hvf_reg_args *)data;
        return hvf_vmx_reg_write(g_vm, a->vcpu, a->reg, a->value) ? EINVAL : 0;
    }
    case HVF_IOC_VMCS_READ: {
        struct hvf_vmcs_args *a = (struct hvf_vmcs_args *)data;
        return hvf_vmx_vmcs_read(g_vm, a->vcpu, a->field, &a->value) ? EINVAL : 0;
    }
    case HVF_IOC_VMCS_WRITE: {
        struct hvf_vmcs_args *a = (struct hvf_vmcs_args *)data;
        return hvf_vmx_vmcs_write(g_vm, a->vcpu, a->field, a->value) ? EINVAL : 0;
    }
    case HVF_IOC_MSR_READ: {
        struct hvf_msr_args *a = (struct hvf_msr_args *)data;
        return hvf_vmx_msr_read(g_vm, a->vcpu, a->msr, &a->value) ? EINVAL : 0;
    }
    case HVF_IOC_MSR_WRITE: {
        struct hvf_msr_args *a = (struct hvf_msr_args *)data;
        return hvf_vmx_msr_write(g_vm, a->vcpu, a->msr, a->value) ? EINVAL : 0;
    }
    case HVF_IOC_MSR_NATIVE: {
        struct hvf_msr_args *a = (struct hvf_msr_args *)data;
        return hvf_vmx_msr_native(g_vm, a->vcpu, a->msr, a->value != 0) ? EINVAL : 0;
    }
    case HVF_IOC_FPSTATE_READ: case HVF_IOC_FPSTATE_WRITE: {
        struct hvf_fpstate_args *a = (struct hvf_fpstate_args *)data;
        void *buf;
        int r;
        if (a->size < 512 || a->size > 4096) return EINVAL;
        buf = _MALLOC(4096, M_TEMP, M_WAITOK | M_ZERO);
        if (!buf) return ENOMEM;
        if (cmd == HVF_IOC_FPSTATE_WRITE) {
            r = copyin((user_addr_t)a->uaddr, buf, a->size);
            if (!r) r = hvf_vmx_fpstate_write(g_vm, a->vcpu, buf, a->size) ? EINVAL : 0;
        } else {
            r = hvf_vmx_fpstate_read(g_vm, a->vcpu, buf, a->size) ? EINVAL : 0;
            if (!r) r = copyout(buf, (user_addr_t)a->uaddr, a->size);
        }
        _FREE(buf, M_TEMP);
        return r;
    }
    case HVF_IOC_INVALIDATE_TLB:
        return hvf_vmx_invalidate_tlb(g_vm, ((struct hvf_vcpu_args *)data)->vcpu) ? EINVAL : 0;
    case HVF_IOC_EXEC_TIME: {
        struct hvf_reg_args *a = (struct hvf_reg_args *)data;
        return hvf_vmx_exec_time(g_vm, a->vcpu, &a->value) ? EINVAL : 0;
    }
    case HVF_IOC_VCPU_RUN: {
        struct hvf_run_args *a = (struct hvf_run_args *)data;
        if (g_dying[a->vcpu]) return EIO;
        return hvf_vmx_vcpu_run(g_vm, a->vcpu, a->reenter, &a->exit_reason,
                                &a->qualification, &a->kicked) ? EIO : 0;
    }
    default:
        return ENOTTY;
    }
}

static int hvf_ioctl(dev_t dev, u_long cmd, caddr_t data, int fflag, proc_t p) {
    int r;
    uint32_t vcpu;
    (void)dev; (void)fflag; (void)p;
    switch (cmd) {
    case HVF_IOC_CAP_READ: {
        struct hvf_cap_args *a = (struct hvf_cap_args *)data;
        return hvf_vmx_cap_read(a->field, &a->value) ? EINVAL : 0;
    }
    case HVF_IOC_RAW_CAPS:
        return hvf_vmx_raw_caps((struct hvf_rawcaps *)data) ? EINVAL : 0;
    case HVF_IOC_VCPU_KICK:
        /* No lock: this must get through while a run holds the vcpu's. */
        hvf_vmx_vcpu_kick_slot(g_kick_flag, g_in_run, ((struct hvf_vcpu_args *)data)->vcpu);
        return 0;
    case HVF_IOC_REG_READ: case HVF_IOC_REG_WRITE:
    case HVF_IOC_VMCS_READ: case HVF_IOC_VMCS_WRITE:
    case HVF_IOC_VCPU_RUN: case HVF_IOC_INVALIDATE_TLB: case HVF_IOC_EXEC_TIME:
    case HVF_IOC_MSR_READ: case HVF_IOC_MSR_WRITE: case HVF_IOC_MSR_NATIVE:
    case HVF_IOC_FPSTATE_READ: case HVF_IOC_FPSTATE_WRITE:
        vcpu = *(uint32_t *)data;       /* every one of these starts with the vcpu */
        if (vcpu >= HVF_MAX_VCPU) return EINVAL;
        lck_mtx_lock(g_vcpu_lock[vcpu]);
        r = hvf_ioctl_vcpu(cmd, data);
        lck_mtx_unlock(g_vcpu_lock[vcpu]);
        return r;
    default:
        lck_mtx_lock(g_vm_lock);
        r = hvf_ioctl_vm(cmd, data);
        lck_mtx_unlock(g_vm_lock);
        return r;
    }
}

#if defined(__clang__) && __clang_major__ >= 19
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wcast-function-type-mismatch"
#endif
static struct cdevsw hvf_cdevsw = {
    hvf_open, hvf_close, eno_rdwrt, eno_rdwrt, hvf_ioctl,
    eno_stop, eno_reset, NULL, eno_select, eno_mmap,
    eno_strat, eno_getc, eno_putc, 0
};
#if defined(__clang__) && __clang_major__ >= 19
#pragma clang diagnostic pop
#endif

static void locks_free(void) {
    uint32_t i;
    for (i = 0; i < HVF_MAX_VCPU; i++)
        if (g_vcpu_lock[i]) { lck_mtx_free(g_vcpu_lock[i], g_lck_grp); g_vcpu_lock[i] = NULL; }
    if (g_vm_lock) { lck_mtx_free(g_vm_lock, g_lck_grp); g_vm_lock = NULL; }
    if (g_lock) { lck_mtx_free(g_lock, g_lck_grp); g_lock = NULL; }
    lck_grp_free(g_lck_grp); g_lck_grp = NULL;
}

kern_return_t hvf_start(kmod_info_t *ki, void *d) {
    uint32_t i;
    (void)ki; (void)d;
    g_lck_grp = lck_grp_alloc_init("hvf", LCK_GRP_ATTR_NULL);
    if (!g_lck_grp) return KERN_FAILURE;
    g_lock = lck_mtx_alloc_init(g_lck_grp, LCK_ATTR_NULL);
    g_vm_lock = lck_mtx_alloc_init(g_lck_grp, LCK_ATTR_NULL);
    for (i = 0; i < HVF_MAX_VCPU; i++)
        g_vcpu_lock[i] = lck_mtx_alloc_init(g_lck_grp, LCK_ATTR_NULL);
    if (!g_lock || !g_vm_lock) goto fail_lock;
    for (i = 0; i < HVF_MAX_VCPU; i++) if (!g_vcpu_lock[i]) goto fail_lock;
    if (hvf_vmx_global_init() != 0) goto fail_lock;
    if (hvf_sleep_watch_start(hvf_on_sleep) != 0) goto fail_sleep;
    hvf_count_init();
    g_major = cdevsw_add(-1, &hvf_cdevsw);
    if (g_major < 0) goto fail_vmx;
    g_devfs_node = devfs_make_node(makedev(g_major, 0), DEVFS_CHAR,
                                   UID_ROOT, GID_WHEEL, 0600, "hvf");
    if (!g_devfs_node) {
        cdevsw_remove(g_major, &hvf_cdevsw);
        g_major = -1;
        goto fail_vmx;
    }
    printf("hvf: loaded, /dev/hvf major=%d\n", g_major);
    return KERN_SUCCESS;
fail_vmx:
    hvf_count_fini();
    hvf_sleep_watch_stop();
fail_sleep:
    hvf_vmx_global_fini();
fail_lock:
    locks_free();
    return KERN_FAILURE;
}

kern_return_t hvf_stop(kmod_info_t *ki, void *d) {
    (void)ki; (void)d;
    /* An open device may be inside an ioctl, using these locks and this code. */
    lck_mtx_lock(g_lock);
    if (g_open) { lck_mtx_unlock(g_lock); return KERN_FAILURE; }
    g_open = 1;                  /* no new opens from here on */
    lck_mtx_unlock(g_lock);
    hvf_sleep_watch_stop();
    hvf_count_fini();
    /* Close destroyed the VM, and nothing is open to have made another. */
    if (g_devfs_node) { devfs_remove(g_devfs_node); g_devfs_node = NULL; }
    if (g_major >= 0) { cdevsw_remove(g_major, &hvf_cdevsw); g_major = -1; }
    hvf_vmx_global_fini();
    locks_free();
    printf("hvf: unloaded\n");
    return KERN_SUCCESS;
}

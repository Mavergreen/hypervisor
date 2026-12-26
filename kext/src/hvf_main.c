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

/* One lock around every ioctl. Enough for one VM with one vcpu; the run path
   must stop holding it when there are several vcpus (later slice). */
static lck_grp_t *g_lck_grp = NULL;
static lck_mtx_t *g_lock = NULL;

static int g_major = -1;
static void *g_devfs_node = NULL;
static struct hvf_vm *g_vm = NULL;   /* the one VM, owned by whoever has the device open */
/* The device opens exclusively: there is one VM, and a second opener could
   drive or destroy it. Close is called once, when the last descriptor from
   that open goes away. */
static int g_open = 0;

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
    lck_mtx_lock(g_lock);
    if (g_vm) { hvf_vmx_vm_destroy(g_vm); g_vm = NULL; }
    g_open = 0;
    lck_mtx_unlock(g_lock);
    return 0;
}

static int hvf_ioctl_locked(u_long cmd, caddr_t data, proc_t p) {
    (void)p;
    switch (cmd) {
    case HVF_IOC_VM_CREATE:
        if (g_vm) return EBUSY;
        return hvf_vmx_vm_create(&g_vm) ? ENOMEM : 0;
    case HVF_IOC_VM_DESTROY:
        if (g_vm) { hvf_vmx_vm_destroy(g_vm); g_vm = NULL; }
        return 0;
    case HVF_IOC_VM_MAP: {
        struct hvf_map_args *a = (struct hvf_map_args *)data;
        if (!g_vm) return EINVAL;
        return hvf_vmx_vm_map(g_vm, a->uva, a->gpa, a->size, a->flags,
                              current_task()) ? EINVAL : 0;
    }
    case HVF_IOC_VCPU_CREATE: {
        struct hvf_vcpu_args *a = (struct hvf_vcpu_args *)data;
        if (!g_vm) return EINVAL;
        return hvf_vmx_vcpu_create(g_vm, &a->vcpu) ? ENOMEM : 0;
    }
    case HVF_IOC_VCPU_DESTROY: {
        struct hvf_vcpu_args *a = (struct hvf_vcpu_args *)data;
        if (!g_vm) return EINVAL;
        hvf_vmx_vcpu_destroy(g_vm, a->vcpu);
        return 0;
    }
    case HVF_IOC_REG_READ: {
        struct hvf_reg_args *a = (struct hvf_reg_args *)data;
        if (!g_vm) return EINVAL;
        return hvf_vmx_reg_read(g_vm, a->vcpu, a->reg, &a->value) ? EINVAL : 0;
    }
    case HVF_IOC_REG_WRITE: {
        struct hvf_reg_args *a = (struct hvf_reg_args *)data;
        if (!g_vm) return EINVAL;
        return hvf_vmx_reg_write(g_vm, a->vcpu, a->reg, a->value) ? EINVAL : 0;
    }
    case HVF_IOC_VMCS_READ: {
        struct hvf_vmcs_args *a = (struct hvf_vmcs_args *)data;
        if (!g_vm) return EINVAL;
        return hvf_vmx_vmcs_read(g_vm, a->vcpu, a->field, &a->value) ? EINVAL : 0;
    }
    case HVF_IOC_VMCS_WRITE: {
        struct hvf_vmcs_args *a = (struct hvf_vmcs_args *)data;
        if (!g_vm) return EINVAL;
        return hvf_vmx_vmcs_write(g_vm, a->vcpu, a->field, a->value) ? EINVAL : 0;
    }
    case HVF_IOC_CAP_READ: {
        struct hvf_cap_args *a = (struct hvf_cap_args *)data;
        return hvf_vmx_cap_read(a->field, &a->value) ? EINVAL : 0;
    }
    case HVF_IOC_RAW_CAPS:
        return hvf_vmx_raw_caps((struct hvf_rawcaps *)data) ? EINVAL : 0;
    case HVF_IOC_VCPU_RUN: {
        struct hvf_run_args *a = (struct hvf_run_args *)data;
        if (!g_vm) return EINVAL;
        return hvf_vmx_vcpu_run(g_vm, a->vcpu, &a->exit_reason, &a->qualification)
               ? EIO : 0;
    }
    default:
        return ENOTTY;
    }
}

static int hvf_ioctl(dev_t dev, u_long cmd, caddr_t data, int fflag, proc_t p) {
    (void)dev; (void)fflag;
    lck_mtx_lock(g_lock);
    int r = hvf_ioctl_locked(cmd, data, p);
    lck_mtx_unlock(g_lock);
    return r;
}

static struct cdevsw hvf_cdevsw = {
    hvf_open, hvf_close, eno_rdwrt, eno_rdwrt, hvf_ioctl,
    eno_stop, eno_reset, NULL, eno_select, eno_mmap,
    eno_strat, eno_getc, eno_putc, 0
};

kern_return_t hvf_start(kmod_info_t *ki, void *d) {
    (void)ki; (void)d;
    g_lck_grp = lck_grp_alloc_init("hvf", LCK_GRP_ATTR_NULL);
    if (!g_lck_grp) return KERN_FAILURE;
    g_lock = lck_mtx_alloc_init(g_lck_grp, LCK_ATTR_NULL);
    if (!g_lock) goto fail_grp;
    if (hvf_vmx_global_init() != 0) goto fail_lock;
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
    hvf_vmx_global_fini();
fail_lock:
    lck_mtx_free(g_lock, g_lck_grp); g_lock = NULL;
fail_grp:
    lck_grp_free(g_lck_grp); g_lck_grp = NULL;
    return KERN_FAILURE;
}

kern_return_t hvf_stop(kmod_info_t *ki, void *d) {
    (void)ki; (void)d;
    /* An open device may be inside an ioctl, using this lock and this code. */
    lck_mtx_lock(g_lock);
    if (g_open) { lck_mtx_unlock(g_lock); return KERN_FAILURE; }
    g_open = 1;                  /* no new opens from here on */
    lck_mtx_unlock(g_lock);
    if (g_vm) { hvf_vmx_vm_destroy(g_vm); g_vm = NULL; }
    if (g_devfs_node) { devfs_remove(g_devfs_node); g_devfs_node = NULL; }
    if (g_major >= 0) { cdevsw_remove(g_major, &hvf_cdevsw); g_major = -1; }
    hvf_vmx_global_fini();
    lck_mtx_free(g_lock, g_lck_grp); lck_grp_free(g_lck_grp);
    printf("hvf: unloaded\n");
    return KERN_SUCCESS;
}

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/vnode.h>
#include <sys/fcntl.h>
#include <libkern/libkern.h>
#include "hvf_lock.h"
#include "hvf_mem.h"

static int virtual_machine(void) {
#ifdef HVF_LOCK_TEST
    return 0;
#else
    uint32_t a = 1, b, c = 0, d;
    __asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    return (c >> 31) & 1;
#endif
}

/* The file must be root's, writable by nobody else, not a link, and hold the
   model's name, with or without a newline, and nothing more. */
static int file_names_this_machine(void) {
    char model[64], text[66];
    size_t len;
    vfs_context_t ctx;
    vnode_t vp = NULLVP;
    struct vnode_attr va;
    int resid = 0, ok = 0;
    /* Not sysctlbyname: for hw.model it returns EPERM in the kernel. */
    len = hvf_model_name(model, sizeof(model));
    if (!len) return 0;
    ctx = vfs_context_create(NULL);
    if (!ctx) return 0;
    if (vnode_lookup(HVF_LOCK_FILE, VNODE_LOOKUP_NOFOLLOW, &vp, ctx)) goto out;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_uid);
    VATTR_WANTED(&va, va_mode);
    VATTR_WANTED(&va, va_data_size);
    if (!vnode_isreg(vp) || vnode_getattr(vp, &va, ctx)
        || !VATTR_IS_SUPPORTED(&va, va_uid) || !VATTR_IS_SUPPORTED(&va, va_mode)
        || !VATTR_IS_SUPPORTED(&va, va_data_size)
        || va.va_uid != 0 || (va.va_mode & 022)
        || (va.va_data_size != len && va.va_data_size != len + 1)) goto out;
    memset(text, 0, sizeof(text));
    if (vn_rdwr(UIO_READ, vp, text, (int)va.va_data_size, 0, UIO_SYSSPACE, 0,
                vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx)) || resid) goto out;
    ok = !memcmp(text, model, len) && (va.va_data_size == len || text[len] == '\n');
out:
    if (vp != NULLVP) vnode_put(vp);
    vfs_context_rele(ctx);
    return ok;
}

int hvf_lock_open(void) {
    if (virtual_machine() || file_names_this_machine()) return 1;
    printf("hvf: this machine is not opened for the real kext (%s)\n", HVF_LOCK_FILE);
    return 0;
}

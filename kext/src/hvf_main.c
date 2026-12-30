#include <mach/mach_types.h>
#include "hvf_vmx.h"

/* Bare-metal safety gate runs in kmod_start before IOKit matching, so
   kextload itself exits non-zero on an unlocked machine. All VMX and
   IOUserClient lifecycle is managed by HVFService in hvf_iokit.cpp. */
kern_return_t hvf_start(kmod_info_t *ki, void *d) {
    (void)ki; (void)d;
    if (hvf_vmx_lock_check() != 0) return KERN_FAILURE;
    return KERN_SUCCESS;
}

kern_return_t hvf_stop(kmod_info_t *ki, void *d) {
    (void)ki; (void)d;
    return KERN_SUCCESS;
}

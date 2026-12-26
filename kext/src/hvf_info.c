#include <mach/mach_types.h>

extern kern_return_t _start(kmod_info_t *ki, void *data);
extern kern_return_t _stop(kmod_info_t *ki, void *data);
kern_return_t hvf_start(kmod_info_t *ki, void *d);
kern_return_t hvf_stop(kmod_info_t *ki, void *d);

__attribute__((visibility("default")))
KMOD_EXPLICIT_DECL(com.schmonz.hvf, "0.1.0", _start, _stop)

__private_extern__ kmod_start_func_t *_realmain = hvf_start;
__private_extern__ kmod_stop_func_t  *_antimain = hvf_stop;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;

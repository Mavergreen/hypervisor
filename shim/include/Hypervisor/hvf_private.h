#ifndef HVF_SHIM_PRIVATE_H
#define HVF_SHIM_PRIVATE_H
/* Calls this framework has and Apple's does not. Declared weak so a client
   built against these headers still loads against Apple's framework, where
   the symbols are NULL. */
#include <Hypervisor/hv.h>
#include <stdint.h>

#ifndef HVF_RAWCAPS_DEFINED
#define HVF_RAWCAPS_DEFINED
/* What the CPU itself reports, before the kext's own limits: msr[i] is MSR
   0x480 + i (0 where the MSR does not exist), then CPUID.1:ECX,
   CPUID.(7,0):EBX and XCR0 (0 if XSAVE is not enabled). */
struct hvf_rawcaps { uint64_t msr[18]; uint32_t cpuid1_ecx, cpuid7_ebx; uint64_t xcr0; };
#endif

hv_return_t hvf_raw_caps(struct hvf_rawcaps *caps) __attribute__((weak_import));

#endif

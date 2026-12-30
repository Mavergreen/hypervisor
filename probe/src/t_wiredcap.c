#include "harness.h"
#include <sys/sysctl.h>

static int sysctl_u64(const char *name, uint64_t *out) {
    size_t n = sizeof *out;
    return sysctlbyname(name, out, &n, NULL, 0) == 0 && n == sizeof *out;
}

void t_wiredcap(void) {
    if (oracle) return;

    uint64_t limit = 0, before = 0, after_over = 0, after_ept = 0, final = ~0ull;
    CHECK(sysctl_u64("kern.hvf.wired_limit_bytes", &limit) && limit > 0,
          "wiredcap: read kern.hvf.wired_limit_bytes");
    CHECK(sysctl_u64("kern.hvf.wired_bytes", &before),
          "wiredcap: read kern.hvf.wired_bytes");
    if (!limit) return;

    void *page = NULL;
    CHECK(posix_memalign(&page, 0x1000, 0x1000) == 0, "wiredcap: alloc 4 KiB page");
    if (!page) return;
    memset(page, 0, 0x1000);

    int vm_ok = OK(hv_vm_create(HV_VM_DEFAULT));
    CHECK(vm_ok, "wiredcap: hv_vm_create");
    if (!vm_ok) { free(page); return; }

    /* 1. Attempting to map more than wired_limit_bytes must return HV_NO_RESOURCES
          and leave kern.hvf.wired_bytes unchanged. */
    uint64_t wired_vm = 0;
    sysctl_u64("kern.hvf.wired_bytes", &wired_vm);
    uint64_t over = (limit & ~0xfffull) + 0x1000ull;
    hv_return_t r = hv_vm_map(page, 0x100000ull, over, RWX);
    CHECK(r == HV_NO_RESOURCES, "wiredcap: mapping over wired_limit_bytes returns HV_NO_RESOURCES");
    if (r != HV_NO_RESOURCES) printf("  got hv_return_t 0x%x\n", (unsigned)r);
    CHECK(sysctl_u64("kern.hvf.wired_bytes", &after_over) && after_over == wired_vm,
          "wiredcap: kern.hvf.wired_bytes unchanged after refused map");
    if (after_over != wired_vm)
        printf("  before=%llu after=%llu\n", (unsigned long long)wired_vm, (unsigned long long)after_over);

    /* 2. Map and unmap 4 KiB at 2,000 distinct 2 MiB-aligned GPAs: EPT page tables
          grow and are tracked in kern.hvf.wired_bytes, then drop back to 0 on destroy. */
    const unsigned n_slots = 2000;
    int map_ok = 1;
    for (unsigned i = 0; i < n_slots; i++) {
        uint64_t gpa = (uint64_t)(i + 1) * (2ull << 20);
        if (!OK(hv_vm_map(page, gpa, 0x1000, RWX))) { map_ok = 0; break; }
        if (!OK(hv_vm_unmap(gpa, 0x1000))) { map_ok = 0; break; }
    }
    CHECK(map_ok, "wiredcap: map and unmap 4 KiB at 2,000 distinct 2 MiB-aligned GPAs");
    CHECK(sysctl_u64("kern.hvf.wired_bytes", &after_ept)
          && after_ept >= wired_vm + (uint64_t)n_slots * 0x1000ull,
          "wiredcap: kern.hvf.wired_bytes tracks EPT page-table growth");
    if (after_ept < wired_vm + (uint64_t)n_slots * 0x1000ull)
        printf("  wired_vm=%llu after_ept=%llu expected_delta>=%llu\n",
               (unsigned long long)wired_vm, (unsigned long long)after_ept,
               (unsigned long long)((uint64_t)n_slots * 0x1000ull));

    CHECK(OK(hv_vm_destroy()), "wiredcap: hv_vm_destroy");
    CHECK(sysctl_u64("kern.hvf.wired_bytes", &final) && final == 0,
          "wiredcap: kern.hvf.wired_bytes drops back to 0 after hv_vm_destroy");
    if (final != 0) printf("  final kern.hvf.wired_bytes = %llu\n", (unsigned long long)final);

    free(page);
}

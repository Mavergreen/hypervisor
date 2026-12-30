/* cc -std=gnu99 -Wall -Wextra -Werror tests/tsc.c -o build/test-tsc */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#define VMCS_TSC_OFFSET 0x2010
static uint64_t offset;
static int writes, fail;
static int vmx_vmread(uint32_t f, uint64_t *p) {
    assert(f == VMCS_TSC_OFFSET);
    *p = offset;
    return 0;
}
static int vmx_vmwrite(uint32_t f, uint64_t x) {
    assert(f == VMCS_TSC_OFFSET);
    if (fail) return 1;
    offset = x;
    writes++;
    return 0;
}

#include "../kext/src/hvf_tsc.h"

int main(void) {
    /* 2.5 GHz. The hardware wraps, as does a negative client offset. */
    const uint64_t scale = 5ull << 31, ms = 2500000, second = ms * 1000;
    struct hvf_tsc c = {0, 0};
    uint64_t raw = 100 * second, ns = 90000000000ull;
    offset = 0 - raw;
    assert(!hvf_tsc_update(&c, scale, ms, raw, ns, raw));
    raw += second; ns += 1000000000;
    assert(!hvf_tsc_update(&c, scale, ms, raw-50, ns, raw+50));
    assert(!writes && offset+raw == second);
    /* A delayed reading must never masquerade as a clock reset. */
    assert(hvf_tsc_update(&c, scale, ms, raw, ns+2000000, raw+2*ms));
    assert(!writes);
    /* Sleep drops raw below the Mach time equivalent. Retry a failed write. */
    ns += 200000000; raw = second;
    fail = 1;
    assert(hvf_tsc_update(&c, scale, ms, raw, ns, raw));
    fail = 0;
    assert(!hvf_tsc_update(&c, scale, ms, raw, ns, raw));
    assert(writes == 1 && offset+raw == second+200*ms);
    offset = (42ull << 32) | (uint32_t)offset;
    assert(!hvf_tsc_update(&c, scale, ms, raw, ns, raw));
    assert(writes == 1 && offset == (42ull << 32)+200*ms);
    /* Second reset after a long idle gap. Raw has passed its old value. */
    ns += 3000000000ull;
    raw = 2*second;
    assert(!hvf_tsc_update(&c, scale, ms, raw, ns, raw));
    assert(writes == 2 && offset == (42ull << 32)+200*ms+2*second);
    offset = 17;
    assert(!hvf_tsc_update(&c, scale, ms, raw, ns, raw));
    assert(writes == 2 && offset == 17);
    /* A forward host jump must not conceal the next backward jump. */
    c = (struct hvf_tsc){0, 0};
    offset = 0;
    assert(!hvf_tsc_update(&c, scale, ms, 10*second, 10000000000ull, 10*second));
    assert(!hvf_tsc_update(&c, scale, ms, 111*second, 11000000000ull, 111*second));
    assert(offset == 0);
    assert(!hvf_tsc_update(&c, scale, ms, 12*second, 12000000000ull, 12*second));
    assert(offset == 100*second);

    /* A forward shift below the correction threshold still raises
       the reference for a subsequent loss of more than one ms. */
    c = (struct hvf_tsc){0, 0};
    offset = 0;
    assert(!hvf_tsc_update(&c, scale, ms, second, 1000000000, second));
    raw = second + 3*ms/4;
    assert(!hvf_tsc_update(&c, scale, ms, raw, 1000000000, raw));
    assert(!offset);
    raw -= 3*ms/2;
    assert(!hvf_tsc_update(&c, scale, ms, raw, 1000000000, raw));
    assert(offset == 3*ms/2);

    /* Reproduce the laptop samples. */
    c = (struct hvf_tsc){0, 0};
    offset = 0;
    uint64_t rate = 2594088978ull, factor = (rate << 32) / 1000000000;
    assert(!hvf_tsc_update(&c, factor, rate/1000, 291227812485ull, 22649497670538ull, 291227812485ull));
    assert(!hvf_tsc_update(&c, factor, rate/1000, 1033936765, 22649697748249ull, 1033936765));
    uint64_t elapsed = offset + 1033936765 - 291227812485ull;
    assert(elapsed > rate/5 && elapsed < rate/5 + rate/1000);

    /* Shared VM TSC baseline: vcpu0 created before a simulated sleep reset
       and vcpu1 created after both compute the same lost correction. */
    {
        struct hvf_tsc base = {0, 0};
        uint64_t t0_raw = 50 * second, t0_ns = 40000000000ull;
        offset = 0;
        assert(!hvf_tsc_update(&base, scale, ms, t0_raw, t0_ns, t0_raw));
        assert(base.valid);

        struct hvf_tsc v0 = base;
        uint64_t v0_off;
        offset = 0;
        assert(!hvf_tsc_update(&v0, scale, ms, t0_raw + second, t0_ns + 1000000000ull, t0_raw + second));
        assert(offset == 0);

        uint64_t wake_ns = t0_ns + 1500000000ull, wake_raw = second;
        assert(!hvf_tsc_update(&v0, scale, ms, wake_raw, wake_ns, wake_raw));
        v0_off = offset;
        assert(v0_off + wake_raw == t0_raw + 1500 * ms);

        struct hvf_tsc v1 = base;
        offset = 0;
        assert(!hvf_tsc_update(&v1, scale, ms, wake_raw, wake_ns, wake_raw));
        assert(offset == v0_off);
        assert(v1.bias == v0.bias);
    }

    puts("TSC TEST PASS");
}

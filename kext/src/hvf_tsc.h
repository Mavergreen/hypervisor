#ifndef HVF_TSC_H
#define HVF_TSC_H
/* VMCS current, interrupts disabled. Only the host clock enters the bias,
   so a deliberate write to the guest's TSC cannot look like a reset. */
struct hvf_tsc {
    uint64_t bias;
    int valid;
};
static inline int hvf_tsc_update(struct hvf_tsc *c, uint64_t scale, uint64_t ms,
                                 uint64_t before, uint64_t ns, uint64_t after) {
    uint64_t span = after - before;
    if (span >= ms) return 1;
    uint64_t ticks = (uint64_t)(((__uint128_t)ns * scale) >> 32);
    uint64_t bias = before + span / 2 - ticks;
    if (c->valid) {
        /* Subtract modulo 2^64 before deciding the direction. Ignore
           sampling jitter. Mach time may have overtaken the raw TSC. */
        uint64_t lost = c->bias - bias, offset;
        /* Only correct discontinuities of at least a millisecond.
           Follow forward jumps so they cannot hide a later reset. */
        if (lost < ms || 0 - lost < ms) return 0;
        if (!(lost >> 63)) {
            if (vmx_vmread(VMCS_TSC_OFFSET, &offset) ||
                vmx_vmwrite(VMCS_TSC_OFFSET, offset + lost)) return 1;
        }
    }
    c->bias = bias;
    c->valid = 1;
    return 0;
}
#endif

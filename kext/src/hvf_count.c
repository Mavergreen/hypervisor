#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <libkern/libkern.h>
#include <libkern/OSAtomic.h>
#include <kern/clock.h>
#include "hvf_count.h"

#define NREASON 72      /* the last also takes any higher reason */
#define NHIST 4

static volatile SInt64 c_entries, c_resumes, c_fallbacks, c_kicks, c_running, c_checks, c_total_abs, c_max_abs;
static volatile SInt64 c_hist[NHIST], c_exits[NREASON];
static uint64_t hist_abs[NHIST - 1];    /* upper bounds, set at load */
static volatile UInt64 g_wired_bytes;
static uint64_t g_wired_limit;

void hvf_wired_set_limit(uint64_t limit) {
    g_wired_limit = limit;
}
uint64_t hvf_wired_bytes(void) {
    return (uint64_t)g_wired_bytes;
}
uint64_t hvf_wired_limit_bytes(void) {
    return g_wired_limit;
}
int hvf_wired_reserve(uint64_t bytes) {
    uint64_t cur, next, limit = g_wired_limit;
    if (bytes == 0) return 0;
    for (;;) {
        cur = (uint64_t)g_wired_bytes;
        next = cur + bytes;
        if (next < cur || next > limit) return 1;
        if (OSCompareAndSwap64(cur, next, &g_wired_bytes)) return 0;
    }
}
void hvf_wired_release(uint64_t bytes) {
    if (bytes == 0) return;
    OSAddAtomic64(-(SInt64)bytes, (volatile SInt64 *)&g_wired_bytes);
}

void hvf_count_entry(uint32_t reason, uint64_t irqoff_abs) {
    unsigned i = reason & 0xffff;
    SInt64 max;
    OSAddAtomic64(1, &c_entries);
    OSAddAtomic64(1, &c_exits[i < NREASON ? i : NREASON - 1]);
    for (i = 0; i < NHIST - 1 && irqoff_abs >= hist_abs[i]; i++) ;
    OSAddAtomic64(1, &c_hist[i]);
    /* Total before max, so that a reader who takes max first never finds it
       above the total. */
    OSAddAtomic64((SInt64)irqoff_abs, &c_total_abs);
    while ((max = c_max_abs) < (SInt64)irqoff_abs
           && !OSCompareAndSwap64((UInt64)max, irqoff_abs, (volatile UInt64 *)&c_max_abs)) ;
}
void hvf_count_selfcheck(void) { OSAddAtomic64(1, &c_checks); }
void hvf_count_kick(int running) {
    OSAddAtomic64(1, &c_kicks);
    if (running) OSAddAtomic64(1, &c_running);
}
void hvf_count_resume(void) { OSAddAtomic64(1, &c_resumes); }
void hvf_count_vmcs_fallback(void) { OSAddAtomic64(1, &c_fallbacks); }

/* arg1: the counter; arg2: non-zero if it holds absolute time. */
static int count_read SYSCTL_HANDLER_ARGS {
    uint64_t v = (uint64_t)*(volatile SInt64 *)arg1;
    (void)oidp;
    if (arg2) absolutetime_to_nanoseconds(v, &v);
    return SYSCTL_OUT(req, &v, sizeof v);
}
static int hist_read SYSCTL_HANDLER_ARGS {
    char s[96];
    (void)oidp; (void)arg1; (void)arg2;
    snprintf(s, sizeof s, "%llu %llu %llu %llu", (uint64_t)c_hist[0], (uint64_t)c_hist[1],
             (uint64_t)c_hist[2], (uint64_t)c_hist[3]);
    return SYSCTL_OUT(req, s, strlen(s) + 1);
}
static int exits_read SYSCTL_HANDLER_ARGS {
    char s[40];
    int err = 0, some = 0;
    (void)oidp; (void)arg1; (void)arg2;
    for (unsigned i = 0; i < NREASON && !err; i++) {
        uint64_t n = (uint64_t)c_exits[i];
        if (!n) continue;
        snprintf(s, sizeof s, "%s%u:%llu", some ? " " : "", i, n);
        some = 1;
        err = SYSCTL_OUT(req, s, strlen(s));
    }
    return err ? err : SYSCTL_OUT(req, "", 1);
}

static int wired_bytes_read SYSCTL_HANDLER_ARGS {
    uint64_t v = hvf_wired_bytes();
    (void)oidp; (void)arg1; (void)arg2;
    return SYSCTL_OUT(req, &v, sizeof v);
}
static int wired_limit_read SYSCTL_HANDLER_ARGS {
    uint64_t v = hvf_wired_limit_bytes();
    (void)oidp; (void)arg1; (void)arg2;
    return SYSCTL_OUT(req, &v, sizeof v);
}

SYSCTL_DECL(_kern_hvf);
SYSCTL_NODE(_kern, OID_AUTO, hvf, CTLFLAG_RD | CTLFLAG_LOCKED, 0, "Hypervisor.framework provider");
#define COUNTER(name, var, is_time, text) \
    SYSCTL_PROC(_kern_hvf, OID_AUTO, name, CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED, \
                (void *)&var, is_time, count_read, "QU", text)
COUNTER(entries, c_entries, 0, "VM entries made");
COUNTER(resumes, c_resumes, 0, "VM entries made with VMRESUME");
COUNTER(vmcs_fallbacks, c_fallbacks, 0, "entries that found another hypervisor's VMCS current");
COUNTER(kicks, c_kicks, 0, "requests to stop a vcpu");
COUNTER(kicks_running, c_running, 0, "of those, how many found it in a run");
COUNTER(selfchecks, c_checks, 0, "comparisons of the host's state after an entry");
COUNTER(irqoff_total_ns, c_total_abs, 1, "time with interrupts off, less the guest's");
COUNTER(irqoff_max_ns, c_max_abs, 1, "the longest such time of one entry");
SYSCTL_PROC(_kern_hvf, OID_AUTO, irqoff_hist, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            0, 0, hist_read, "A", "entries under 100 us, 1 ms, 10 ms, and the rest");
SYSCTL_PROC(_kern_hvf, OID_AUTO, exits, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            0, 0, exits_read, "A", "REASON:COUNT");
SYSCTL_PROC(_kern_hvf, OID_AUTO, wired_bytes, CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED,
            0, 0, wired_bytes_read, "QU", "bytes wired across all VMs");
SYSCTL_PROC(_kern_hvf, OID_AUTO, wired_limit_bytes, CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED,
            0, 0, wired_limit_read, "QU", "host-wide wired-RAM cap in bytes");

static struct sysctl_oid *const oids[] = {
    &sysctl__kern_hvf, &sysctl__kern_hvf_entries, &sysctl__kern_hvf_resumes,
    &sysctl__kern_hvf_vmcs_fallbacks, &sysctl__kern_hvf_kicks,
    &sysctl__kern_hvf_kicks_running, &sysctl__kern_hvf_selfchecks,
    &sysctl__kern_hvf_irqoff_total_ns, &sysctl__kern_hvf_irqoff_max_ns,
    &sysctl__kern_hvf_irqoff_hist, &sysctl__kern_hvf_exits,
    &sysctl__kern_hvf_wired_bytes, &sysctl__kern_hvf_wired_limit_bytes,
};
#define NOID (sizeof oids / sizeof oids[0])

int hvf_count_init(void) {
    nanoseconds_to_absolutetime(100000ull, &hist_abs[0]);
    nanoseconds_to_absolutetime(1000000ull, &hist_abs[1]);
    nanoseconds_to_absolutetime(10000000ull, &hist_abs[2]);
    for (unsigned i = 0; i < NOID; i++) sysctl_register_oid(oids[i]);
    return 0;
}
/* The parent goes last. */
void hvf_count_fini(void) {
    for (unsigned i = NOID; i-- > 0;) sysctl_unregister_oid(oids[i]);
}

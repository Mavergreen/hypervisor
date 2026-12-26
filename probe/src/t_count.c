#include "harness.h"
#include <mach/mach_time.h>
#include <pthread.h>
#include <sys/sysctl.h>
#include <unistd.h>

GUEST(spin);
GUEST(skeleton);

struct counts { uint64_t entries, kicks, running, checks, total, max, hist[4], cpuid; int ok; };

static uint64_t num(const char *name, int *ok) {
    uint64_t v = 0;
    size_t n = sizeof v;
    char full[64];
    snprintf(full, sizeof full, "kern.hvf.%s", name);
    if (sysctlbyname(full, &v, &n, NULL, 0) || n != sizeof v) *ok = 0;
    return v;
}
static struct counts counts_read(void) {
    struct counts c;
    char s[2048];
    size_t n = sizeof s;
    memset(&c, 0, sizeof c);
    c.ok = 1;
    c.entries = num("entries", &c.ok);
    c.kicks = num("kicks", &c.ok);
    c.running = num("kicks_running", &c.ok);
    c.checks = num("selfchecks", &c.ok);
    c.total = num("irqoff_total_ns", &c.ok);
    c.max = num("irqoff_max_ns", &c.ok);
    if (sysctlbyname("kern.hvf.irqoff_hist", s, &n, NULL, 0)
        || sscanf(s, "%llu %llu %llu %llu", &c.hist[0], &c.hist[1], &c.hist[2], &c.hist[3]) != 4) c.ok = 0;
    n = sizeof s;
    if (sysctlbyname("kern.hvf.exits", s, &n, NULL, 0)) { c.ok = 0; return c; }
    for (char *p = strtok(s, " "); p; p = strtok(NULL, " ")) {
        unsigned reason;
        unsigned long long k;
        if (sscanf(p, "%u:%llu", &reason, &k) == 2 && reason == 10) c.cpuid = k;
    }
    return c;
}

/* Kicks once the guest has been entered: on a busy machine the thread that
   runs the vcpu may not have got that far after any fixed time. */
static uint64_t entries_before;
static void *kick_later(void *arg) {
    int ok = 1;
    for (int i = 0; i < 5000 && ok && num("entries", &ok) == entries_before; i++) usleep(1000);
    usleep(quiet ? 20000 : 200000);
    hv_vcpu_interrupt(arg, 1);
    return NULL;
}

/* The kext's counters must add up, or a later run is judged on nonsense. */
void t_count(void) {
    struct testvm t;
    struct counts a, b;
    pthread_t th;
    uint64_t zero = 0;
    if (oracle) return;
    a = counts_read();
    CHECK(a.ok, "count: every kern.hvf counter reads");
    CHECK(testvm_open(&t, 0x1000), "count: VM with a page at 0x1000");
    if (!t.ok || !a.ok) { testvm_close(&t); return; }
    guest_load(t.page, guest_skeleton_start, guest_skeleton_end);
    guest_state_real(t.vcpu);
    for (int i = 0; i < 10; i++) {
        hv_vcpu_write_register(t.vcpu, HV_X86_RIP, 0x1000);
        run_to_exit(t.vcpu);
    }
    b = counts_read();
    CHECK(b.cpuid - a.cpuid == 10, "count: ten CPUID exits count as ten");
    CHECK(b.entries - a.entries >= 10, "count: entries grew by at least as many");
    CHECK(b.checks - a.checks == b.entries - a.entries, "count: every entry was self-checked");
    CHECK(b.hist[0] + b.hist[1] + b.hist[2] + b.hist[3] == b.entries,
          "count: every entry is in the interrupts-off histogram");
    CHECK(b.max > 0 && b.max < 1000000000 && b.total >= b.max, "count: interrupts-off times are sane");

    /* Nothing is running: the kick counts, but not as having found a run. */
    a = b;
    hv_vcpu_interrupt(&t.vcpu, 1);
    b = counts_read();
    CHECK(b.kicks - a.kicks == 1 && b.running == a.running, "count: a kick of an idle vcpu");
    hv_vcpu_run_until(t.vcpu, HV_DEADLINE_FOREVER);     /* uses that kick up */

    /* Every kick counts once and ends the run. It may still land between two
       run calls, which the framework makes one after the other; not each time. */
    guest_load(t.page, guest_spin_start, guest_spin_end);
    for (int i = 0; i < 5; i++) {
        hv_vcpu_write_register(t.vcpu, HV_X86_RIP, 0x1000);
        a = counts_read();
        entries_before = a.entries;
        if (pthread_create(&th, NULL, kick_later, &t.vcpu)) { CHECK(0, "count: thread"); testvm_close(&t); return; }
        hv_vcpu_run_until(t.vcpu, HV_DEADLINE_FOREVER);
        pthread_join(th, NULL);
        b = counts_read();
        if (b.kicks - a.kicks != 1 || b.running != a.running) break;
    }
    CHECK(b.kicks - a.kicks == 1 && b.running - a.running == 1, "count: a kick of a running vcpu");
    if (!quiet) {
        CHECK(b.total - a.total < 100000000, "count: time spent in the guest is not interrupts-off time");
        printf("measured: %llu entries in a 200 ms spin, interrupts off %.3f ms in all; longest so far %.3f ms\n",
               b.entries - a.entries, (b.total - a.total) / 1e6, b.max / 1e6);
    }
    CHECK(sysctlbyname("kern.hvf.entries", NULL, NULL, &zero, sizeof zero) != 0, "count: counters cannot be written");
    testvm_close(&t);
}

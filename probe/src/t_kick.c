#include "harness.h"
#include <mach/mach_time.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>

GUEST(spin);
GUEST(skeleton);


struct kicker {
    hv_vcpuid_t vcpu;
    useconds_t delay;
    int destroy;            /* 1: destroy the vcpu, 2: destroy the VM, instead of interrupting */
    pthread_t signal_to;    /* also signal this thread, if signal_it */
    int signal_it;          /* 1: after the interrupt call, 2: before it, as QEMU does */
    volatile uint64_t at;   /* mach time just before the call */
    volatile hv_return_t ret;
};

static void *kicker_main(void *arg) {
    struct kicker *k = arg;
    usleep(k->delay);
    k->at = mach_absolute_time();
    if (k->signal_it == 2) pthread_kill(k->signal_to, SIGUSR1);
    if (k->destroy == 2) k->ret = hv_vm_destroy();
    else if (k->destroy) k->ret = hv_vcpu_destroy(k->vcpu);
    else k->ret = hv_vcpu_interrupt(&k->vcpu, 1);
    if (k->signal_it == 1) pthread_kill(k->signal_to, SIGUSR1);
    return NULL;
}

static void on_usr1(int sig) { (void)sig; }

static void spin_setup(struct testvm *t) {
    guest_load(t->page, guest_spin_start, guest_spin_end);
    guest_state_real(t->vcpu);
    hv_vcpu_write_register(t->vcpu, HV_X86_RIP, 0x1000);
}

/* One kick of a spinning vcpu from a second thread. Returns the time from
   the kick to the return of hv_vcpu_run_until in ms, or -1. */
static double kick_once(struct testvm *t, useconds_t delay, int signal_it, const char *what) {
    struct kicker k = { .vcpu = t->vcpu, .delay = delay,
                        .signal_to = pthread_self(), .signal_it = signal_it };
    pthread_t th;
    uint64_t reason = 0, t0 = mach_absolute_time();
    hv_return_t r;
    double ran, lat;
    char msg[160];
    if (pthread_create(&th, NULL, kicker_main, &k)) { CHECK(0, "kick: thread"); return -1; }
    r = hv_vcpu_run_until(t->vcpu, HV_DEADLINE_FOREVER);
    ran = ms_since(t0);
    lat = k.at ? ms_since(k.at) : -1;
    pthread_join(th, NULL);
    snprintf(msg, sizeof msg, "kick (%s): run-until returns HV_SUCCESS", what);
    CHECK(OK(r) && OK(k.ret), msg);
    hv_vmx_vcpu_read_vmcs(t->vcpu, 0x4402, &reason);
    snprintf(msg, sizeof msg, "kick (%s): exit reason is 1", what);
    CHECK((reason & 0x8000ffff) == 1, msg);
    snprintf(msg, sizeof msg, "kick (%s): the vcpu ran until it was kicked", what);
    CHECK(k.at && ran >= delay / 1000.0 * 0.8, msg);
    snprintf(msg, sizeof msg, "kick (%s): back within 100 ms (2 s in a soak)", what);
    double limit = PROMPT(100);
    CHECK(lat >= 0 && lat < limit, msg);
    if (!(lat >= 0 && lat < limit) || !(k.at && ran >= delay / 1000.0 * 0.8))
        printf("  kick sent %s, run lasted %.3f ms, returned %.3f ms after the kick\n",
               k.at ? "yes" : "no", ran, lat);
    return lat;
}

void t_kick(void) {
    struct testvm t;
    uint64_t reason = 0, t0;
    useconds_t delay = quiet ? 2000 : 50000;
    int rounds = quiet ? 1 : 10;
    static const char *const how[] = { "no signal", "with a signal", "a signal first" };
    double worst[3] = { 0, 0, 0 };
    pid_t load = -1;

    signal(SIGUSR1, on_usr1);
    CHECK(testvm_open(&t, 0x1000), "kick: VM with a page at 0x1000");
    if (!t.ok) { testvm_close(&t); return; }
    spin_setup(&t);

    /* Sticky: a kick before the run makes that run return at once. */
    CHECK(OK(hv_vcpu_interrupt(&t.vcpu, 1)), "kick: interrupt a vcpu that is not running");
    t0 = mach_absolute_time();
    CHECK(OK(hv_vcpu_run_until(t.vcpu, HV_DEADLINE_FOREVER)), "kick: run-until after an early kick");
    double early = ms_since(t0);
    CHECK(early < PROMPT(20), "kick: an early kick returns the next run at once");
    if (early >= PROMPT(20)) printf("  it took %.3f ms\n", early);
    hv_vmx_vcpu_read_vmcs(t.vcpu, 0x4402, &reason);
    CHECK((reason & 0x8000ffff) == 1, "kick: an early kick reads as exit reason 1");

    /* The early kick was used up: the next run spins until kicked again. */
    for (int s = 0; s < 3; s++)
        for (int i = 0; i < rounds; i++) {
            double lat = kick_once(&t, delay, s, how[s]);
            if (lat > worst[s]) worst[s] = lat;
        }
    if (!quiet)
        printf("kick latency, worst of %d: %.3f ms without a signal, %.3f ms with pthread_kill, "
               "%.3f ms with pthread_kill first, as QEMU does\n",
               rounds, worst[0], worst[1], worst[2]);

    /* Run-until hides host interrupts: the skeleton's first exit is always
       CPUID, even with another process competing for the CPU. */
    guest_load(t.page, guest_skeleton_start, guest_skeleton_end);
    if (!quiet) {
        load = fork();
        if (load == 0) for (;;) ;
    }
    int n = quiet ? 10 : 1000, bad = 0;
    for (int i = 0; i < n; i++) {
        hv_vcpu_write_register(t.vcpu, HV_X86_RIP, 0x1000);
        if (!OK(hv_vcpu_run_until(t.vcpu, HV_DEADLINE_FOREVER))) bad++;
        hv_vmx_vcpu_read_vmcs(t.vcpu, 0x4402, &reason);
        if ((reason & 0x8000ffff) != 10) bad++;
    }
    /* The child holds the device open too; it must be gone before the VM
       is destroyed, or the device stays busy. */
    if (load > 0) { kill(load, SIGKILL); waitpid(load, NULL, 0); }
    if (bad) printf("  %d of %d calls were wrong, last reason %#llx\n", bad, n, (unsigned long long)reason);
    CHECK(bad == 0, "run-until: every return is the guest's CPUID exit, never a host interrupt");

    /* Destroying the vcpu from another thread gets a spinning run out. */
    spin_setup(&t);
    struct kicker k = { .vcpu = t.vcpu, .delay = delay, .destroy = 1 };
    pthread_t th;
    if (pthread_create(&th, NULL, kicker_main, &k)) { CHECK(0, "destroy: thread"); return; }
    (void)hv_vcpu_run_until(t.vcpu, HV_DEADLINE_FOREVER);
    double lat = k.at ? ms_since(k.at) : -1;
    pthread_join(th, NULL);
    CHECK(lat >= 0 && lat < PROMPT(200), "destroy during run: the run returns within 200 ms (2 s in a soak)");
    if (!(lat >= 0 && lat < PROMPT(200))) printf("  it took %.3f ms\n", lat);
    CHECK(OK(hv_vm_destroy()), "destroy during run: the VM is then destroyed");
    free(t.page);

    /* So does destroying the whole VM, which also closes the device. */
    CHECK(testvm_open(&t, 0x1000), "VM destroy during run: a new VM");
    if (!t.ok) { testvm_close(&t); return; }
    spin_setup(&t);
    struct kicker k2 = { .vcpu = t.vcpu, .delay = delay, .destroy = 2 };
    if (pthread_create(&th, NULL, kicker_main, &k2)) { CHECK(0, "VM destroy: thread"); return; }
    (void)hv_vcpu_run_until(t.vcpu, HV_DEADLINE_FOREVER);
    lat = k2.at ? ms_since(k2.at) : -1;
    pthread_join(th, NULL);
    CHECK(lat >= 0 && lat < PROMPT(200), "VM destroy during run: the run returns within 200 ms (2 s in a soak)");
    CHECK(OK(k2.ret), "VM destroy during run: the destroy succeeds");
    free(t.page);
}

/* --spin: a vcpu that stays in the guest until the process is killed. Maps
   1 MiB so the wiring shows in vm_stat. */
int spin_forever(void) {
    hv_vcpuid_t vcpu;
    void *mem;
    if (!OK(hv_vm_create(HV_VM_DEFAULT)) || !OK(hv_vcpu_create(&vcpu, HV_VCPU_DEFAULT))) return 1;
    if (posix_memalign(&mem, 0x1000, 0x100000)) return 1;
    memset(mem, 0, 0x100000);
    if (!OK(hv_vm_map(mem, 0, 0x100000, RWX))) return 1;
    guest_load((char *)mem + 0x1000, guest_spin_start, guest_spin_end);
    guest_state_real(vcpu);
    hv_vcpu_write_register(vcpu, HV_X86_RIP, 0x1000);
    printf("spinning\n"); fflush(stdout);
    for (;;)
        if (!OK(hv_vcpu_run_until(vcpu, HV_DEADLINE_FOREVER))) return 1;
}

static int by_size(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}
/* --kick-latency N: N kicks of a spinning vcpu for each way of kicking, and
   how long until hv_vcpu_run_until returned. */
int kick_latency(int n) {
    static const char *const how[] = { "no signal", "signal after", "signal before" };
    struct testvm t;
    double *ms = calloc(n, sizeof *ms);
    signal(SIGUSR1, on_usr1);
    if (!ms || !testvm_open(&t, 0x1000)) { printf("no VM\n"); return 1; }
    spin_setup(&t);
    for (int s = 0; s < 3; s++) {
        int late = 0;
        for (int i = 0; i < n; i++) {
            struct kicker k = { .vcpu = t.vcpu, .delay = 2000 + i % 7 * 300,
                                .signal_to = pthread_self(), .signal_it = s };
            pthread_t th;
            if (pthread_create(&th, NULL, kicker_main, &k)) return 1;
            hv_vcpu_run_until(t.vcpu, HV_DEADLINE_FOREVER);
            ms[i] = ms_since(k.at);
            pthread_join(th, NULL);
            late += ms[i] > 1.0;
        }
        qsort(ms, n, sizeof *ms, by_size);
        printf("%-13s: median %.3f ms, 90%% %.3f, 99%% %.3f, worst %.3f; over 1 ms: %d of %d\n",
               how[s], ms[n / 2], ms[n * 9 / 10], ms[n * 99 / 100], ms[n - 1], late, n);
    }
    testvm_close(&t);
    free(ms);
    return 0;
}

#include "harness.h"
#include <unistd.h>

/* --rawcaps: what the CPU under the kext offers, for planning. Prints every
   capability MSR and one have/MISSING line per feature later work needs. */
static int rawcaps(void) {
    struct hvf_rawcaps c;
    if (!hvf_raw_caps) { printf("this framework has no raw capability call\n"); return 1; }
    if (!OK(hvf_raw_caps(&c))) { printf("hvf_raw_caps failed\n"); return 1; }
    for (int i = 0; i < 18; i++)
        printf("raw 0x%x = 0x%016llx\n", 0x480 + i, (unsigned long long)c.msr[i]);
    printf("raw cpuid1.ecx = 0x%08x\nraw cpuid7.ebx = 0x%08x\nraw xcr0 = 0x%llx\n",
           c.cpuid1_ecx, c.cpuid7_ebx, (unsigned long long)c.xcr0);
    int t = (c.msr[0] >> 55) & 1;       /* TRUE control MSRs exist */
    uint64_t pin = c.msr[t ? 0x0d : 1], proc = c.msr[t ? 0x0e : 2];
    uint64_t ex = c.msr[t ? 0x0f : 3], en = c.msr[t ? 0x10 : 4];
    uint64_t proc2 = c.msr[0x0b], ept = c.msr[0x0c];
    #define HAVE(name, cond) printf("%s %s\n", (cond) ? "have" : "MISSING", name)
    HAVE("msr-bitmaps", proc >> 60 & 1);
    HAVE("tpr-shadow", proc >> 53 & 1);
    HAVE("tsc-offsetting", proc >> 35 & 1);
    HAVE("preemption-timer", pin >> 38 & 1);
    HAVE("virtual-nmis", pin >> 37 & 1);
    HAVE("rdtscp", proc2 >> 35 & 1);
    HAVE("unrestricted-guest", proc2 >> 39 & 1);
    HAVE("invept", ept >> 20 & 1);
    HAVE("ept-exec-only", ept & 1);
    HAVE("efer-controls", (en >> 47 & 1) && (ex >> 52 & 1) && (ex >> 53 & 1));
    HAVE("xsave", c.cpuid1_ecx >> 26 & 1);
    HAVE("avx", c.cpuid1_ecx >> 28 & 1);
    return 0;
}

static void skeleton(void) { t_skeleton(0); }
static const struct { const char *name; void (*run)(void); } tests[] = {
    { "skeleton", skeleton }, { "prot32", t_prot32 }, { "regs", t_regs }, { "long", t_long },
    { "fpu", t_fpu }, { "irq", t_irq }, { "kick", t_kick }, { "mem", t_mem }, { "count", t_count },
    { "smp", t_smp }, { "multivm", t_multivm }, { "wiredcap", t_wiredcap },
    { "largemap", t_largemap },
};
#define NTESTS (sizeof tests / sizeof tests[0])

static int usage(void) {
    fprintf(stderr, "usage: hvf_probe [--dump] [--oracle] [--only TEST] [N]\n"
                    "       hvf_probe --fresh-dump | --rawcaps | --risky STEP\ntests:");
    for (unsigned i = 0; i < NTESTS; i++) fprintf(stderr, " %s", tests[i].name);
    fprintf(stderr, "\nrisky steps: star-guest dr-guest star-kext dr-kext\n");
    return 2;
}

/* Runs the whole create, run, destroy sequence N times (default 1), or one
   test of it, stopping at the first failure. */
int main(int argc, char **argv) {
    int dump = 0, spin = 0, only = -1;
    long n = 1, done = 0;
    char *end;
    probe_path = argv[0];
    for (int i = 1; i < argc; i++) {
        const char *arg = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(argv[i], "--rawcaps")) return rawcaps();
        /* For t_multivm: child process running an independent 2-vCPU VM. */
        else if (!strcmp(argv[i], "--multivm-worker") && arg) return multivm_worker(arg);
        else if (!strcmp(argv[i], "--bad-entries") && arg) return bad_entries(strtol(arg, NULL, 10));
        else if (!strcmp(argv[i], "--kick-latency") && arg) return kick_latency(atoi(arg));
        else if (!strcmp(argv[i], "--fresh-dump")) return fresh_dump();
        else if (!strcmp(argv[i], "--risky") && arg) { int rc = risky(arg); return rc == 2 ? usage() : rc; }
        else if (!strcmp(argv[i], "--only") && arg) {
            for (unsigned t = 0; t < NTESTS; t++) if (!strcmp(arg, tests[t].name)) only = (int)t;
            if (only < 0) return usage();
            i++;
        }
        else if (!strcmp(argv[i], "--dump")) dump = 1;
        else if (!strcmp(argv[i], "--spin")) spin = 1;
        else if (!strcmp(argv[i], "--oracle")) oracle = 1;
        else { n = strtol(argv[i], &end, 10); if (*end || n < 1) return usage(); }
    }
    /* The mock reports 0x4d4f434b ("MOCK") as allowed-1; hardware never does. */
    uint64_t cap = 0;
    mock = OK(hv_vmx_read_capability(HV_VMX_CAP_PINBASED, &cap)) && (cap >> 32) == 0x4d4f434b;
    if (mock) printf("mock kext: checking the call protocol only\n");
    if (mock && only > 0) { fprintf(stderr, "the mock cannot run a guest\n"); return 1; }
    if (spin) return spin_forever();
    soak = n > 1;
    for (done = 0; done < n && !failures; done++) {
        quiet = done > 0;
        alarm(60);                  /* a test that hangs fails by signal */
        if (only > 0) { tests[only].run(); continue; }
        t_skeleton(dump && done == 0);
        if (mock || only == 0) continue;    /* the mock cannot run a guest */
        t_prot32();
        t_kick();
        if (n <= 100 || done % 10 == 0) t_mem();    /* wires 256 MiB: slow */
        t_regs();
        t_long();
        t_fpu();
        t_irq();
        t_count();
        if (n <= 100 || done % 10 == 0) {
            t_smp();
            t_multivm();
            t_wiredcap();
        }
    }
    if (failures) printf("\n%d FAILURE(S) in iteration %ld of %ld\n", failures, done, n);
    else if (n > 1) printf("\nALL PASS (%ld iterations%s)\n", n, n > 100 && only < 0 ? ", memory test on every tenth" : "");
    else printf("\nALL PASS\n");
    return failures ? 1 : 0;
}

#include "harness.h"
#include <mach/mach_time.h>
#include <pthread.h>
#include <unistd.h>

GUEST(smp_xadd);
GUEST(smp_rdtsc);
GUEST(smp_spin);
GUEST(touchloop);

#define SMP_NVCPU      4
#define SMP_CODE_BASE  0x100000ull
#define SMP_CODE_XADD  (SMP_CODE_BASE + 0x0000ull)
#define SMP_CODE_RDTSC (SMP_CODE_BASE + 0x1000ull)
#define SMP_CODE_SPIN  (SMP_CODE_BASE + 0x2000ull)
#define SMP_CODE_TOUCH (SMP_CODE_BASE + 0x3000ull)
#define SMP_DATA_GPA   0x200000ull
#define SMP_DATA2_GPA  0x201000ull

#define SMP_XADD_ITERS 50000u
#define SMP_TSC_ROUNDS 8

struct xadd_ctx {
    hv_vcpuid_t vcpu;
    uint32_t iters;
    int ok;
};

static void *xadd_worker(void *arg) {
    struct xadd_ctx *c = arg;
    hv_vcpu_write_register(c->vcpu, HV_X86_RIP, SMP_CODE_XADD);
    hv_vcpu_write_register(c->vcpu, HV_X86_RSI, SMP_DATA_GPA);
    hv_vcpu_write_register(c->vcpu, HV_X86_RCX, c->iters);
    uint64_t reason = run_to_exit(c->vcpu);
    c->ok = ((reason & 0x8000ffff) == 12);
    return NULL;
}

struct tsc_shared {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int turn;
    int round;
    int abort;
    uint64_t samples[SMP_TSC_ROUNDS * SMP_NVCPU];
    char *data;
};

struct tsc_ctx {
    hv_vcpuid_t vcpu;
    int id;
    struct tsc_shared *sh;
    int ok;
};

static void *tsc_worker(void *arg) {
    struct tsc_ctx *c = arg;
    struct tsc_shared *sh = c->sh;
    uint64_t slot_gpa = SMP_DATA_GPA + 0x100ull + (uint64_t)c->id * 8ull;
    volatile uint64_t *slot = (volatile uint64_t *)(sh->data + 0x100 + c->id * 8);
    c->ok = 1;
    for (int r = 0; r < SMP_TSC_ROUNDS; r++) {
        pthread_mutex_lock(&sh->mu);
        while (!sh->abort && (sh->round != r || sh->turn != c->id))
            pthread_cond_wait(&sh->cv, &sh->mu);
        int aborted = sh->abort;
        pthread_mutex_unlock(&sh->mu);
        if (aborted) { c->ok = 0; return NULL; }

        hv_vcpu_write_register(c->vcpu, HV_X86_RIP, SMP_CODE_RDTSC);
        hv_vcpu_write_register(c->vcpu, HV_X86_RSI, slot_gpa);
        uint64_t reason = run_to_exit(c->vcpu);
        if ((reason & 0x8000ffff) != 12) c->ok = 0;
        sh->samples[r * SMP_NVCPU + c->id] = *slot;

        pthread_mutex_lock(&sh->mu);
        sh->turn++;
        if (sh->turn == SMP_NVCPU) {
            sh->turn = 0;
            sh->round++;
        }
        pthread_cond_broadcast(&sh->cv);
        pthread_mutex_unlock(&sh->mu);
    }
    return NULL;
}

struct run_ctx {
    hv_vcpuid_t vcpu;
    uint64_t rip;
    uint64_t rsi;
    volatile int *ready;
    hv_return_t ret;
    uint64_t reason;
};

static void *run_worker(void *arg) {
    struct run_ctx *c = arg;
    hv_vcpu_write_register(c->vcpu, HV_X86_RIP, c->rip);
    if (c->rsi) hv_vcpu_write_register(c->vcpu, HV_X86_RSI, c->rsi);
    __sync_fetch_and_add(c->ready, 1);
    c->ret = hv_vcpu_run_until(c->vcpu, HV_DEADLINE_FOREVER);
    c->reason = 0;
    hv_vmx_vcpu_read_vmcs(c->vcpu, 0x4402, &c->reason);
    return NULL;
}

void t_smp(void) {
    hv_vcpuid_t vcpus[SMP_NVCPU];
    int created[SMP_NVCPU] = { 0 };
    void *code = NULL, *data = NULL;
    int vm_ok = 0;

    vm_ok = OK(hv_vm_create(HV_VM_DEFAULT));
    CHECK(vm_ok, "smp: hv_vm_create");
    if (!vm_ok) return;

    CHECK(posix_memalign(&code, 0x1000, 0x4000) == 0
          && posix_memalign(&data, 0x1000, 0x2000) == 0, "smp: alloc guest memory");
    if (!code || !data) goto cleanup;
    memset(code, 0, 0x4000);
    memset(data, 0, 0x2000);
    guest_load((char *)code + 0x0000, guest_smp_xadd_start, guest_smp_xadd_end);
    guest_load((char *)code + 0x1000, guest_smp_rdtsc_start, guest_smp_rdtsc_end);
    guest_load((char *)code + 0x2000, guest_smp_spin_start, guest_smp_spin_end);
    guest_load((char *)code + 0x3000, guest_touchloop_start, guest_touchloop_end);

    int mapped = OK(hv_vm_map(code, SMP_CODE_BASE, 0x4000, RWX))
                 && OK(hv_vm_map(data, SMP_DATA_GPA, 0x2000, RWX));
    CHECK(mapped, "smp: map guest code and data");
    if (!mapped) goto cleanup;

    /* Stagger vCPU creation by 20 ms so a per-vCPU TSC baseline bug would
       produce a ~20 ms (~40M+ cycle) jump between vCPU 0 and vCPUs 1..3. */
    int all_created = 1;
    if (OK(hv_vcpu_create(&vcpus[0], HV_VCPU_DEFAULT))) {
        created[0] = 1;
        guest_state_prot32(vcpus[0]);
        hv_vcpu_write_register(vcpus[0], HV_X86_RSP, 0);
    } else {
        all_created = 0;
    }
    usleep(quiet ? 5000 : 20000);
    for (int i = 1; i < SMP_NVCPU; i++) {
        if (OK(hv_vcpu_create(&vcpus[i], HV_VCPU_DEFAULT))) {
            created[i] = 1;
            guest_state_prot32(vcpus[i]);
            hv_vcpu_write_register(vcpus[i], HV_X86_RSP, 0);
        } else {
            all_created = 0;
        }
    }
    CHECK(all_created, "smp: create 4 vCPUs");
    if (!all_created) goto cleanup;

    /* 1. Concurrent atomic lock xadd across all 4 vCPUs. */
    {
        pthread_t th[SMP_NVCPU];
        int spawned[SMP_NVCPU] = { 0 };
        struct xadd_ctx ctx[SMP_NVCPU];
        uint32_t iters = quiet ? 10000u : SMP_XADD_ITERS;
        *(volatile uint32_t *)data = 0;
        int exits_ok = 1;
        for (int i = 0; i < SMP_NVCPU; i++) {
            ctx[i].vcpu = vcpus[i];
            ctx[i].iters = iters;
            ctx[i].ok = 0;
            if (pthread_create(&th[i], NULL, xadd_worker, &ctx[i]) == 0)
                spawned[i] = 1;
            else
                exits_ok = 0;
        }
        for (int i = 0; i < SMP_NVCPU; i++) {
            if (spawned[i]) {
                pthread_join(th[i], NULL);
                if (!ctx[i].ok) exits_ok = 0;
            }
        }
        uint32_t got = *(volatile uint32_t *)data;
        uint32_t want = iters * SMP_NVCPU;
        CHECK(exits_ok && got == want, "smp: 4 vCPUs concurrent lock xadd exact total");
        if (got != want) printf("  got %u, want %u\n", got, want);
    }

    /* 2. Coherent guest TSC across all 4 vCPUs. */
    {
        struct tsc_shared sh;
        memset(&sh, 0, sizeof sh);
        pthread_mutex_init(&sh.mu, NULL);
        pthread_cond_init(&sh.cv, NULL);
        sh.data = (char *)data;
        pthread_t th[SMP_NVCPU];
        int spawned[SMP_NVCPU] = { 0 };
        struct tsc_ctx ctx[SMP_NVCPU];
        int exits_ok = 1;
        for (int i = 0; i < SMP_NVCPU; i++) {
            ctx[i].vcpu = vcpus[i];
            ctx[i].id = i;
            ctx[i].sh = &sh;
            ctx[i].ok = 0;
            if (pthread_create(&th[i], NULL, tsc_worker, &ctx[i]) == 0) {
                spawned[i] = 1;
            } else {
                exits_ok = 0;
                pthread_mutex_lock(&sh.mu);
                sh.abort = 1;
                pthread_cond_broadcast(&sh.cv);
                pthread_mutex_unlock(&sh.mu);
                break;
            }
        }
        for (int i = 0; i < SMP_NVCPU; i++) {
            if (spawned[i]) {
                pthread_join(th[i], NULL);
                if (!ctx[i].ok) exits_ok = 0;
            }
        }
        pthread_mutex_destroy(&sh.mu);
        pthread_cond_destroy(&sh.cv);

        int coherent = 1;
        int64_t worst_back = 0;
        int total = SMP_TSC_ROUNDS * SMP_NVCPU;
        for (int k = 0; k + 1 < total; k++) {
            int64_t diff = (int64_t)(sh.samples[k + 1] - sh.samples[k]);
            if (diff < worst_back) worst_back = diff;
            if (diff < -100000) coherent = 0;
        }
        CHECK(exits_ok && coherent && sh.samples[total - 1] > sh.samples[0],
              "smp: guest TSC coherent across 4 vCPUs");
        if (!coherent || sh.samples[total - 1] <= sh.samples[0])
            printf("  first=%llu last=%llu worst_back=%lld\n",
                   (unsigned long long)sh.samples[0],
                   (unsigned long long)sh.samples[total - 1],
                   (long long)worst_back);
    }

    /* 3. Kick all 4 running vCPUs from another thread via hv_vcpu_interrupt. */
    {
        pthread_t th[SMP_NVCPU];
        int spawned[SMP_NVCPU] = { 0 };
        int nspawned = 0;
        struct run_ctx ctx[SMP_NVCPU];
        volatile int ready = 0;
        for (int i = 0; i < SMP_NVCPU; i++) {
            ctx[i].vcpu = vcpus[i];
            ctx[i].rip = SMP_CODE_SPIN;
            ctx[i].rsi = 0;
            ctx[i].ready = &ready;
            if (pthread_create(&th[i], NULL, run_worker, &ctx[i]) == 0) {
                spawned[i] = 1;
                nspawned++;
            }
        }
        while (__sync_fetch_and_add(&ready, 0) < nspawned) usleep(1000);
        usleep(quiet ? 2000 : 20000);
        uint64_t t0 = mach_absolute_time();
        hv_return_t kr = hv_vcpu_interrupt(vcpus, SMP_NVCPU);
        int ok = (nspawned == SMP_NVCPU) && OK(kr);
        for (int i = 0; i < SMP_NVCPU; i++) {
            if (spawned[i]) {
                pthread_join(th[i], NULL);
                if (!OK(ctx[i].ret) || (ctx[i].reason & 0x8000ffff) != 1) ok = 0;
            }
        }
        double ms = ms_since(t0);
        CHECK(ok, "smp: hv_vcpu_interrupt kicks all 4 running vCPUs");
        CHECK(ms < PROMPT(200), "smp: all 4 vCPUs exit promptly after kick");
        if (ms >= PROMPT(200)) printf("  kick took %.3f ms\n", ms);
    }

    /* 4. Concurrent hv_vm_protect and hv_vm_unmap while 4 vCPUs are running. */
    for (int protect = 1; protect >= 0; protect--) {
        const char *what = protect ? "hv_vm_protect" : "hv_vm_unmap";
        uint64_t target = protect ? (SMP_DATA_GPA + 0x200ull) : SMP_DATA2_GPA;
        uint64_t page_gpa = protect ? SMP_DATA_GPA : SMP_DATA2_GPA;
        pthread_t th[SMP_NVCPU];
        int spawned[SMP_NVCPU] = { 0 };
        int nspawned = 0;
        struct run_ctx ctx[SMP_NVCPU];
        volatile int ready = 0;
        for (int i = 0; i < SMP_NVCPU; i++) {
            ctx[i].vcpu = vcpus[i];
            ctx[i].rip = SMP_CODE_TOUCH;
            ctx[i].rsi = target;
            ctx[i].ready = &ready;
            if (pthread_create(&th[i], NULL, run_worker, &ctx[i]) == 0) {
                spawned[i] = 1;
                nspawned++;
            }
        }
        while (__sync_fetch_and_add(&ready, 0) < nspawned) usleep(1000);
        usleep(quiet ? 2000 : 20000);
        uint64_t t0 = mach_absolute_time();
        hv_return_t mr = protect
            ? hv_vm_protect(page_gpa, 0x1000, HV_MEMORY_READ | HV_MEMORY_EXEC)
            : hv_vm_unmap(page_gpa, 0x1000);
        int ok = (nspawned == SMP_NVCPU) && OK(mr);
        for (int i = 0; i < SMP_NVCPU; i++) {
            if (spawned[i]) {
                pthread_join(th[i], NULL);
                if (!OK(ctx[i].ret) || (ctx[i].reason & 0x8000ffff) != 48) ok = 0;
            }
        }
        double ms = ms_since(t0);
        char msg[128];
        snprintf(msg, sizeof msg, "smp: %s while 4 vCPUs run ends all with EPT violation (48)", what);
        CHECK(ok, msg);
        snprintf(msg, sizeof msg, "smp: %s completes promptly across 4 vCPUs", what);
        CHECK(ms < PROMPT(200), msg);
        if (ms >= PROMPT(200)) printf("  %s took %.3f ms\n", what, ms);
    }

cleanup:
    for (int i = 0; i < SMP_NVCPU; i++)
        if (created[i]) hv_vcpu_destroy(vcpus[i]);
    if (vm_ok) CHECK(OK(hv_vm_destroy()), "smp: hv_vm_destroy");
    free(code);
    free(data);
}

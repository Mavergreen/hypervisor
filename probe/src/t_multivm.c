#include "harness.h"
#include <pthread.h>
#include <signal.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

GUEST(smp_xadd);
GUEST(smp_spin);

#define MVM_MEM_SIZE  0x200000ull   /* 2 MiB per child VM */
#define MVM_CODE_GPA  0x100000ull
#define MVM_DATA_GPA  0x101000ull
#define MVM_NVCPU     2
#define MVM_ROUNDS    80
#define MVM_ITERS     50000u

static int read_wired_bytes(uint64_t *out) {
    size_t n = sizeof *out;
    return sysctlbyname("kern.hvf.wired_bytes", out, &n, NULL, 0) == 0 && n == sizeof *out;
}

struct mvm_thread {
    hv_vcpuid_t vcpu;
    int spin;
    volatile int *ready;
    int ok;
};

static void *mvm_thread_main(void *arg) {
    struct mvm_thread *t = arg;
    __sync_fetch_and_add(t->ready, 1);
    if (t->spin) {
        hv_vcpu_write_register(t->vcpu, HV_X86_RIP, MVM_CODE_GPA);
        for (;;)
            if (!OK(hv_vcpu_run_until(t->vcpu, HV_DEADLINE_FOREVER))) break;
        return NULL;
    }
    t->ok = 1;
    for (int r = 0; r < MVM_ROUNDS; r++) {
        hv_vcpu_write_register(t->vcpu, HV_X86_RIP, MVM_CODE_GPA);
        hv_vcpu_write_register(t->vcpu, HV_X86_RSI, MVM_DATA_GPA);
        hv_vcpu_write_register(t->vcpu, HV_X86_RCX, MVM_ITERS);
        uint64_t reason = run_to_exit(t->vcpu);
        if ((reason & 0x8000ffff) != 12) { t->ok = 0; break; }
    }
    return NULL;
}

/* Child entry point (--multivm-worker spin|work). Runs in a fresh exec'd
   process so it opens its own IOKit HVFUserClient connection. */
int multivm_worker(const char *mode) {
    int spin = !strcmp(mode, "spin");
    if (!spin && strcmp(mode, "work")) return 2;

    hv_vcpuid_t vcpus[MVM_NVCPU];
    void *mem = NULL;
    if (!OK(hv_vm_create(HV_VM_DEFAULT))) return 10;
    if (posix_memalign(&mem, 0x1000, MVM_MEM_SIZE) != 0) { hv_vm_destroy(); return 11; }
    memset(mem, 0, MVM_MEM_SIZE);
    if (spin) guest_load(mem, guest_smp_spin_start, guest_smp_spin_end);
    else      guest_load(mem, guest_smp_xadd_start, guest_smp_xadd_end);
    if (!OK(hv_vm_map(mem, MVM_CODE_GPA, MVM_MEM_SIZE, RWX))) {
        hv_vm_destroy(); free(mem); return 12;
    }
    for (int i = 0; i < MVM_NVCPU; i++) {
        if (!OK(hv_vcpu_create(&vcpus[i], HV_VCPU_DEFAULT))) {
            for (int j = 0; j < i; j++) hv_vcpu_destroy(vcpus[j]);
            hv_vm_destroy(); free(mem); return 13;
        }
        guest_state_prot32(vcpus[i]);
        hv_vcpu_write_register(vcpus[i], HV_X86_RSP, 0);
    }

    pthread_t th[MVM_NVCPU];
    struct mvm_thread ctx[MVM_NVCPU];
    volatile int ready = 0;
    for (int i = 0; i < MVM_NVCPU; i++) {
        ctx[i].vcpu = vcpus[i];
        ctx[i].spin = spin;
        ctx[i].ready = &ready;
        ctx[i].ok = 0;
        if (pthread_create(&th[i], NULL, mvm_thread_main, &ctx[i])) return 14;
    }
    while (__sync_fetch_and_add(&ready, 0) < MVM_NVCPU) usleep(1000);
    if (write(STDOUT_FILENO, "R", 1) != 1) return 15;

    int ok = 1;
    for (int i = 0; i < MVM_NVCPU; i++) {
        pthread_join(th[i], NULL);
        if (!ctx[i].ok) ok = 0;
    }
    uint32_t got = *(volatile uint32_t *)((char *)mem + (MVM_DATA_GPA - MVM_CODE_GPA));
    uint32_t want = (uint32_t)MVM_NVCPU * MVM_ROUNDS * MVM_ITERS;
    if (got != want) ok = 0;

    for (int i = 0; i < MVM_NVCPU; i++)
        if (!OK(hv_vcpu_destroy(vcpus[i]))) ok = 0;
    if (!OK(hv_vm_destroy())) ok = 0;
    free(mem);
    return ok ? 0 : 16;
}

static pid_t spawn_worker(const char *mode, int pipefd[2]) {
    if (pipe(pipefd) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        execl(probe_path, probe_path, "--multivm-worker", mode, (char *)NULL);
        _exit(99);
    }
    close(pipefd[1]);
    return pid;
}

void t_multivm(void) {
    /* 1. Same-process duplicate hv_vm_create returns HV_BUSY. */
    CHECK(OK(hv_vm_create(HV_VM_DEFAULT)), "multivm: first hv_vm_create in process");
    if (!oracle)
        CHECK(hv_vm_create(HV_VM_DEFAULT) == HV_BUSY, "multivm: second hv_vm_create in same process returns HV_BUSY");
    CHECK(OK(hv_vm_destroy()), "multivm: hv_vm_destroy");

    /* 2. Two processes, each with a 2-vCPU VM; kill -9 child 1 mid-run;
          child 2 finishes cleanly and wired_bytes returns to 0. */
    int p1[2] = { -1, -1 }, p2[2] = { -1, -1 };
    pid_t pid1 = spawn_worker("spin", p1);
    pid_t pid2 = spawn_worker("work", p2);
    CHECK(pid1 > 0 && pid2 > 0, "multivm: spawn two child VMs");
    if (pid1 <= 0 || pid2 <= 0) {
        if (pid1 > 0) { kill(pid1, SIGKILL); waitpid(pid1, NULL, 0); }
        if (pid2 > 0) { kill(pid2, SIGKILL); waitpid(pid2, NULL, 0); }
        if (p1[0] >= 0) close(p1[0]);
        if (p2[0] >= 0) close(p2[0]);
        return;
    }

    char b1 = 0, b2 = 0;
    ssize_t r1 = read(p1[0], &b1, 1);
    ssize_t r2 = read(p2[0], &b2, 1);
    close(p1[0]);
    close(p2[0]);
    CHECK(r1 == 1 && b1 == 'R' && r2 == 1 && b2 == 'R',
          "multivm: both child VMs started 2 vCPUs concurrently");

    if (!oracle) {
        uint64_t wired_live = 0;
        CHECK(read_wired_bytes(&wired_live) && wired_live >= 2 * MVM_MEM_SIZE,
              "multivm: wired_bytes reflects both running VMs");
    }

    usleep(quiet ? 10000 : 50000);

    kill(pid1, SIGKILL);
    int st1 = 0, st2 = 0;
    pid_t w1 = waitpid(pid1, &st1, 0);
    CHECK(w1 == pid1 && WIFSIGNALED(st1) && WTERMSIG(st1) == SIGKILL,
          "multivm: killed child 1 terminated promptly on SIGKILL");

    pid_t w2 = waitpid(pid2, &st2, 0);
    CHECK(w2 == pid2 && WIFEXITED(st2) && WEXITSTATUS(st2) == 0,
          "multivm: surviving child 2 finished compute loop with 0 errors");
    if (!(w2 == pid2 && WIFEXITED(st2) && WEXITSTATUS(st2) == 0))
        printf("  child 2 wait=%d status=0x%x\n", (int)w2, st2);

    if (!oracle) {
        uint64_t wired = ~0ull;
        for (int i = 0; i < 100; i++) {
            if (read_wired_bytes(&wired) && wired == 0) break;
            usleep(10000);
        }
        CHECK(wired == 0, "multivm: kern.hvf.wired_bytes returned to 0 after both VMs exited");
        if (wired != 0) printf("  kern.hvf.wired_bytes = %llu\n", (unsigned long long)wired);
    }
}

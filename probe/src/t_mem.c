#include "harness.h"
#include <mach/mach_time.h>
#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <unistd.h>

GUEST(touch);
GUEST(touchloop);

#define CODE 0x100000ull        /* the test VM's one code page */
#define BASE 0x10000000ull      /* where the big buffer goes */
#define SIZE (256ull << 20)

/* Runs the guest's read (write = 0) or read-then-write of the dword at gpa.
   Returns the exit reason; *seen is what the guest read. */
static uint64_t touch(struct testvm *t, uint64_t gpa, int write, uint32_t val, uint32_t *seen) {
    uint64_t reason, rbx = 0;
    hv_vcpu_write_register(t->vcpu, HV_X86_RIP, CODE + (write ? 3 : 0));
    hv_vcpu_write_register(t->vcpu, HV_X86_RSI, gpa);
    hv_vcpu_write_register(t->vcpu, HV_X86_RDI, val);
    hv_vcpu_write_register(t->vcpu, HV_X86_RBX, 0);
    reason = run_to_exit(t->vcpu) & 0x8000ffff;
    hv_vcpu_read_register(t->vcpu, HV_X86_RBX, &rbx);
    if (seen) *seen = (uint32_t)rbx;
    return reason;
}

struct unmapper { useconds_t delay; uint64_t gpa; int protect; volatile uint64_t at; volatile hv_return_t ret; };
static void *unmapper_main(void *arg) {
    struct unmapper *u = arg;
    usleep(u->delay);
    u->at = mach_absolute_time();
    u->ret = u->protect ? hv_vm_protect(u->gpa, 0x1000, HV_MEMORY_READ | HV_MEMORY_EXEC)
                        : hv_vm_unmap(u->gpa, 0x1000);
    return NULL;
}

void t_mem(void) {
    struct testvm t;
    uint32_t seen = 0;
    uint64_t qual = 0, off[3] = { 0, SIZE / 2, SIZE - 0x1000 };
    const char *where[3] = { "first", "middle", "last" };
    char msg[120];

    CHECK(testvm_open(&t, CODE), "mem: VM with a code page at 1 MiB");
    if (!t.ok) { testvm_close(&t); return; }
    guest_load(t.page, guest_touch_start, guest_touch_end);
    guest_state_prot32(t.vcpu);
    hv_vcpu_write_register(t.vcpu, HV_X86_RSP, 0);

    uint32_t *buf = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    uint32_t *other = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    CHECK(buf != MAP_FAILED && other != MAP_FAILED, "mem: alloc 256 MiB");
    #define AT(o) (*(uint32_t *)((char *)buf + (o)))
    CHECK(OK(hv_vm_map(buf, BASE, SIZE, RWX)), "mem: map 256 MiB at GPA 0x10000000");
    for (int i = 0; i < 3; i++) {
        AT(off[i]) = 0x1000 + i;
        snprintf(msg, sizeof msg, "mem: guest reads and writes the %s page", where[i]);
        CHECK(touch(&t, BASE + off[i], 1, 0x2000 + i, &seen) == 12
              && seen == 0x1000u + i && AT(off[i]) == 0x2000u + i, msg);
    }

    /* Read-only. */
    CHECK(OK(hv_vm_protect(BASE + off[1], 0x1000, HV_MEMORY_READ | HV_MEMORY_EXEC)),
          "mem: protect the middle page read-only");
    CHECK(touch(&t, BASE + off[1], 1, 0x3000, &seen) == 48, "mem: a write to it is an EPT violation (48)");
    hv_vmx_vcpu_read_vmcs(t.vcpu, 0x6400, &qual);
    CHECK(qual & 2, "mem: the violation is reported as a write");
    CHECK(AT(off[1]) == 0x2001, "mem: the refused write changed nothing");
    CHECK(touch(&t, BASE + off[1], 0, 0, &seen) == 12 && seen == 0x2001, "mem: a read of it still works");
    CHECK(touch(&t, BASE + off[1] + 0x1000, 1, 0x3001, &seen) == 12, "mem: the page after it is still writable");
    CHECK(OK(hv_vm_protect(BASE + off[1], 0x1000, RWX))
          && touch(&t, BASE + off[1], 1, 0x3002, &seen) == 12 && AT(off[1]) == 0x3002,
          "mem: protect back to writable");
    if (!oracle)
        CHECK(!OK(hv_vm_protect(BASE, 0x1000, HV_MEMORY_WRITE)), "mem: protect refuses write without read");

    /* Unmap part of the range. */
    CHECK(OK(hv_vm_unmap(BASE + SIZE - (1 << 20), 1 << 20)), "mem: unmap the last 1 MiB");
    CHECK(touch(&t, BASE + off[2], 0, 0, &seen) == 48, "mem: a touch there is an EPT violation (48)");
    AT(SIZE - (1 << 20) - 0x1000) = 0x4000;
    CHECK(touch(&t, BASE + SIZE - (1 << 20) - 0x1000, 1, 0x4001, &seen) == 12 && seen == 0x4000,
          "mem: the page just below still works");

    /* Map something else over part of the range. */
    other[0] = 0x5000;
    CHECK(OK(hv_vm_map(other, BASE, 0x1000, RWX)), "mem: map another buffer over the first page");
    CHECK(touch(&t, BASE, 1, 0x5001, &seen) == 12 && seen == 0x5000 && other[0] == 0x5001
          && AT(0) == 0x2000, "mem: the guest now uses the new buffer there");
    AT(0x1000) = 0x5002;
    CHECK(touch(&t, BASE + 0x1000, 0, 0, &seen) == 12 && seen == 0x5002,
          "mem: the page after the replaced one is still the old buffer");

    CHECK(OK(hv_vm_unmap(0x40000000, 0x200000)), "mem: unmapping what was never mapped succeeds");
    if (!oracle) {
        CHECK(!OK(hv_vm_unmap(BASE + 8, 0x1000)) && !OK(hv_vm_unmap(BASE, 0x800)),
              "mem: unmap refuses unaligned arguments");
        CHECK(!OK(hv_vm_protect(BASE + 8, 0x1000, RWX)) && !OK(hv_vm_protect(BASE, 0x800, RWX)),
              "mem: protect refuses unaligned arguments");
        /* The time a protect takes must follow what is mapped, not the size
           asked for: it cannot be interrupted. */
        uint64_t p0 = mach_absolute_time();
        CHECK(OK(hv_vm_protect(0, 1ull << 40, RWX)), "mem: protect a mostly empty 1 TiB");
        double pms = ms_since(p0);
        CHECK(pms < PROMPT(100), "mem: that takes under 100 ms (2 s in a soak)");
        if (pms >= PROMPT(100)) printf("  it took %.3f ms\n", pms);
        CHECK(!OK(hv_vm_protect(1ull << 48, 0x1000, RWX)) && !OK(hv_vm_unmap(1ull << 48, 0x1000)),
              "mem: protect and unmap refuse addresses past 48 bits");
    }

    /* After a fork, the guest and this process must still see the same
       memory, whichever of them writes, for all the child's life. */
    AT(0x3000) = 0x6000; AT(SIZE / 2 + 0x3000) = 0x6100;
    pid_t child = fork();
    if (child == 0) for (;;) pause();
    CHECK(child > 0, "mem: fork with guest memory mapped");
    AT(0x3000) = 0x6001; AT(SIZE / 2 + 0x3000) = 0x6101;
    CHECK(touch(&t, BASE + 0x3000, 1, 0x6002, &seen) == 12 && seen == 0x6001,
          "mem: after a fork the guest sees what this process writes");
    CHECK(AT(0x3000) == 0x6002, "mem: and this process sees what the guest writes");
    CHECK(touch(&t, BASE + SIZE / 2 + 0x3000, 1, 0x6102, &seen) == 12 && seen == 0x6101
          && AT(SIZE / 2 + 0x3000) == 0x6102, "mem: the same in the middle of the range");
    if (child > 0) { kill(child, SIGKILL); waitpid(child, NULL, 0); }

    /* Unmap under a running vcpu: it must be out of the guest before the
       page is let go, and its next access must fault. */
    guest_load(t.page, guest_touchloop_start, guest_touchloop_end);
    for (int protect = 1; protect >= 0; protect--) {
    const char *what = protect ? "protect" : "unmap";
    uint64_t gpa = BASE + (protect ? 0x4000 : 0x2000);
    hv_vcpu_write_register(t.vcpu, HV_X86_RIP, CODE);
    hv_vcpu_write_register(t.vcpu, HV_X86_RSI, gpa);
    struct unmapper u = { .delay = quiet ? 2000 : 50000, .gpa = gpa, .protect = protect };
    pthread_t th;
    if (pthread_create(&th, NULL, unmapper_main, &u)) { CHECK(0, "mem: thread"); return; }
    uint64_t reason = 0;
    hv_return_t r = hv_vcpu_run_until(t.vcpu, HV_DEADLINE_FOREVER);
    double ms = u.at ? ms_since(u.at) : -1;
    pthread_join(th, NULL);
    hv_vmx_vcpu_read_vmcs(t.vcpu, 0x4402, &reason);
    snprintf(msg, sizeof msg, "mem: %s under a running vcpu ends its run with an EPT violation", what);
    CHECK(OK(r) && OK(u.ret) && (reason & 0x8000ffff) == 48, msg);
    double limit = PROMPT(200);
    CHECK(ms >= 0 && ms < limit, "mem: within 200 ms (2 s in a soak)");
    if (!(ms >= 0 && ms < limit)) printf("  it took %.3f ms\n", ms);
    if (!quiet) printf("%s under a running vcpu: the run returned %.3f ms after the call started\n", what, ms);
    }

    testvm_close(&t);
    munmap(buf, SIZE);
    munmap(other, 0x1000);
}

static uint64_t wired_bytes(void) {
    uint64_t value = 0;
    size_t len = sizeof value;
    CHECK(sysctlbyname("kern.hvf.wired_bytes", &value, &len, NULL, 0) == 0
          && len == sizeof value, "largemap: read wired bytes");
    return value;
}

/* Opt in with --only largemap on a quiet host with over 4 GiB to spare. */
void t_largemap(void) {
    const uint64_t boundary = 2ull << 30, tail = 2 * boundary, size = tail + 0x2000;
    const uint64_t page = 2ull << 20;
    struct testvm t;
    uint64_t initial = oracle ? 0 : wired_bytes();
    CHECK(testvm_open(&t, CODE), "largemap: VM with code page");
    if (!t.ok) { testvm_close(&t); return; }
    char *tables = mmap(NULL, LONG_MEM, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    char *buf = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    CHECK(tables != MAP_FAILED && buf != MAP_FAILED, "largemap: allocate tables and 4 GiB plus two pages");
    if (tables == MAP_FAILED || buf == MAP_FAILED) goto out;

    /* Map the first page, both sides of 2 GiB, and the tail at 4 GiB
       into low guest virtual addresses. The touch instructions use RSI
       in long mode and have the same encoding as in protected mode. */
    long_tables(tables);
    uint64_t *pd = (uint64_t *)(tables + 0x3000);
    pd[1] = BASE | 0x83;
    pd[2] = (BASE + boundary - page) | 0x83;
    pd[3] = (BASE + boundary) | 0x83;
    pd[4] = (BASE + tail) | 0x83;
    CHECK(OK(hv_vm_map(tables, 0, LONG_MEM, RWX)), "largemap: map page tables");
    guest_load(t.page, guest_touch_start, guest_touch_end);
    guest_state_long(t.vcpu, 0x1000);

    if (!oracle) {
        uint64_t before = wired_bytes();
        CHECK(!mprotect(buf + tail + 0x1000, 0x1000, PROT_NONE), "largemap: deny access to final page");
        CHECK(!OK(hv_vm_map(buf, BASE, size, RWX)), "largemap: invalid final pin fails");
        uint64_t after = wired_bytes();
        CHECK(after == before, "largemap: failed pin returns full reservation");
        if (after != before) printf("  before=%llu after=%llu\n", before, after);
        CHECK(!mprotect(buf + tail + 0x1000, 0x1000, PROT_READ | PROT_WRITE), "largemap: restore access");
    }
    hv_return_t ret = hv_vm_map(buf, BASE, size, RWX);
    CHECK(OK(ret), "largemap: one map across 4 GiB");
    if (!OK(ret)) {
        printf("  hv_vm_map returned 0x%x\n", (unsigned)ret);
        goto out;
    }
    uint32_t seen;
    *(uint32_t *)buf = 0x1111;
    *(uint32_t *)(buf + tail) = 0x2222;
    CHECK(touch(&t, 4 * page, 1, 0x3333, &seen) == 12 && seen == 0x2222
          && *(uint32_t *)(buf + tail) == 0x3333 && *(uint32_t *)buf == 0x1111,
          "largemap: page at 4 GiB does not alias the first");
    CHECK(touch(&t, 3 * page - 0x1000, 1, 0x4444, NULL) == 12
          && *(uint32_t *)(buf + boundary - 0x1000) == 0x4444
          && touch(&t, 3 * page, 1, 0x5555, NULL) == 12
          && *(uint32_t *)(buf + boundary) == 0x5555,
          "largemap: guest writes both sides of 2 GiB");
    uint64_t mapped = oracle ? 0 : wired_bytes();
    CHECK(OK(hv_vm_unmap(BASE + boundary - 0x1000, 0x2000)),
          "largemap: carve across the pin boundary");
    if (!oracle) CHECK(wired_bytes() + 0x2000 == mapped, "largemap: return exactly two pages");
    CHECK(touch(&t, 3 * page - 0x1000, 0, 0, NULL) == 48
          && touch(&t, 3 * page, 0, 0, NULL) == 48, "largemap: both removed pages fault");
    CHECK(touch(&t, page, 0, 0, &seen) == 12 && seen == 0x1111
          && touch(&t, 4 * page, 0, 0, &seen) == 12 && seen == 0x3333,
          "largemap: both survivors retain their pages");
    CHECK(OK(hv_vm_unmap(BASE, size)), "largemap: unmap both survivors");
out:
    testvm_close(&t);
    if (buf != MAP_FAILED) munmap(buf, size);
    if (tables != MAP_FAILED) munmap(tables, LONG_MEM);
    if (!oracle) CHECK(wired_bytes() == initial, "largemap: restore initial wired charge");
}

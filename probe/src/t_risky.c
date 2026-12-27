#include "harness.h"
#include <sys/mman.h>
#include <unistd.h>

GUEST(long);

/* Values the CPU under Fusion took, and a real one may refuse: STAR with bits
   in its reserved low half, and a non-canonical DR0. If the CPU lets a guest
   store one, the kext has to load it again before the next entry, in the
   kernel, where a refusal is a panic. So: first *-guest, where only the guest
   touches the value; *-kext only if that says "accepted". */
#define STAR_LOW ((0x0008ull << 32) | 0x12345678)
#define NONCANON 0x8000000000000000ull
#define MSR_STAR 0xc0000081u

/* Enters at rip until the guest halts, faults, or has stored the value (rip
   moved): an interrupt after the store must not make the kext load it. */
static uint64_t store_once(hv_vcpuid_t vcpu, uint64_t rip) {
    uint64_t reason = ~0ull, at = rip;
    hv_vcpu_write_register(vcpu, HV_X86_RIP, rip);
    for (int i = 0; i < 10000 && at == rip; i++) {
        if (!OK(hv_vcpu_run(vcpu))) return ~0ull;
        hv_vmx_vcpu_read_vmcs(vcpu, 0x4402, &reason);
        if (reason != 1) break;
        hv_vcpu_read_register(vcpu, HV_X86_RIP, &at);
    }
    return reason == 1 && at != rip ? 12 : reason;
}

int risky(const char *step) {
    int star = !strncmp(step, "star-", 5), kext;
    uint64_t want = star ? STAR_LOW : NONCANON, rip = LONG_CODE + (star ? 0x70 : 0x60), v = 0, reason, info = 0;
    hv_vcpuid_t vcpu;
    if (!star && strncmp(step, "dr-", 3)) return 2;
    kext = !strcmp(step + (star ? 5 : 3), "kext");
    if (!kext && strcmp(step + (star ? 5 : 3), "guest")) return 2;

    alarm(60);
    char *mem = mmap(NULL, LONG_MEM, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    int up = mem != MAP_FAILED && OK(hv_vm_create(HV_VM_DEFAULT))
          && OK(hv_vcpu_create(&vcpu, HV_VCPU_DEFAULT)) && OK(hv_vm_map(mem, 0, LONG_MEM, RWX));
    CHECK(up, "risky: VM with 64 KiB at GPA 0");
    if (!up) { hv_vm_destroy(); return 1; }
    long_tables(mem);
    guest_load(mem + LONG_CODE, guest_long_start, guest_long_end);
    guest_state_long(vcpu, 0x1000);
    hv_vcpu_write_register(vcpu, HV_X86_RSP, 0x8000);
    if (star) {
        CHECK(OK(hv_vcpu_enable_native_msr(vcpu, MSR_STAR, 1)), "risky: hand STAR to the guest");
        hv_vcpu_write_register(vcpu, HV_X86_RCX, MSR_STAR);
        hv_vcpu_write_register(vcpu, HV_X86_RAX, want & 0xffffffff);
        hv_vcpu_write_register(vcpu, HV_X86_RDX, want >> 32);
    } else hv_vcpu_write_register(vcpu, HV_X86_RAX, want);

    if (!failures) {
        reason = store_once(vcpu, rip);
        hv_vmx_vcpu_read_vmcs(vcpu, 0x4404, &info);
        /* 0 is an exception: the bitmap catches them all. Anything else is no answer. */
        CHECK(reason == 12 || (reason == 0 && (info & 0x800000ff) == 0x8000000d),
              "risky: the guest's store ended at its HLT or with #GP");
        printf("%s: exit reason %llu, interruption info 0x%llx: %s\n", step, (unsigned long long)reason,
               (unsigned long long)info, failures ? "unclear" : reason == 12 ? "accepted" : "faulted");
        if (reason == 12) {
            #define READ() (OK(star ? hv_vcpu_read_msr(vcpu, MSR_STAR, &v) : hv_vcpu_read_register(vcpu, HV_X86_DR0, &v)))
            #define WRITE(x) (star ? hv_vcpu_write_msr(vcpu, MSR_STAR, x) : hv_vcpu_write_register(vcpu, HV_X86_DR0, x))
            CHECK(READ() && v == want, "risky: the client reads what the guest stored");
            CHECK(OK(WRITE(want)), "risky: and may write the same back, as a VMM does");
            CHECK(WRITE(want + 1) == HV_BAD_ARGUMENT && READ() && v == want, "risky: but not another such value");
            if (kext && !failures) {
                hv_vcpu_write_register(vcpu, HV_X86_RIP, LONG_CODE);
                CHECK((run_to_exit(vcpu) & 0x8000ffff) == 12, "risky: the vcpu enters again with it loaded");
                CHECK(READ() && v == want, "risky: and still has it");
            }
        }
    }
    CHECK(OK(hv_vcpu_destroy(vcpu)) && OK(hv_vm_destroy()), "risky: teardown");
    munmap(mem, LONG_MEM);
    return failures ? 1 : 0;
}

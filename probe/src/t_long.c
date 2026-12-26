#include "harness.h"
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

GUEST(long);

#define MSR_EFER 0xc0000080u
#define MSR_STAR 0xc0000081u
#define MSR_LSTAR 0xc0000082u
#define MSR_CSTAR 0xc0000083u
#define MSR_FMASK 0xc0000084u
#define MSR_FSBASE 0xc0000100u
#define MSR_GSBASE 0xc0000101u
#define MSR_KGSBASE 0xc0000102u
#define MSR_TSC_AUX 0xc0000103u
#define NONCANON 0x8000000000000000ull

static __thread uint64_t tls_marker;

/* Guest memory at GPA 0: page tables at 0x1000 (PML4), 0x2000 (PDPT),
   0x3000 (PD, one 2 MiB page mapping the first 2 MiB onto itself), code at
   0x4000, data at 0x5000. */
#define MEMSZ 0x10000
#define CODE 0x4000ull
#define DATA 0x5000ull

static uint64_t run_at(hv_vcpuid_t vcpu, uint64_t rip) {
    hv_vcpu_write_register(vcpu, HV_X86_RIP, rip);
    return run_to_exit(vcpu) & 0x8000ffff;
}

void t_long(void) {
    hv_vcpuid_t vcpu;
    uint64_t v = 0, rax = 0, rcx = 0, rip = 0, tsc = 0;
    char msg[120];
    char *mem = mmap(NULL, MEMSZ, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);

    int up = mem != MAP_FAILED && OK(hv_vm_create(HV_VM_DEFAULT))
          && OK(hv_vcpu_create(&vcpu, HV_VCPU_DEFAULT)) && OK(hv_vm_map(mem, 0, MEMSZ, RWX));
    CHECK(up, "long: VM with 64 KiB at GPA 0");
    if (!up) { hv_vm_destroy(); return; }
    long_tables(mem);
    guest_load(mem + CODE, guest_long_start, guest_long_end);
    guest_state_long(vcpu, 0x1000);
    hv_vcpu_write_register(vcpu, HV_X86_RSP, 0x8000);

    CHECK(run_at(vcpu, CODE) == 12, "long: a 64-bit guest runs to its HLT");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_R15, &v)) && v == 0x1122334455667788ull,
          "long: a 64-bit constant reached R15");

    /* Every MSR the framework keeps for the guest reads back. */
    static const struct { uint32_t msr; const char *name; uint64_t val; } msrs[] = {
        { MSR_STAR, "STAR", 0x0023001000000000ull }, { MSR_LSTAR, "LSTAR", 0xffffffff81000000ull },
        { MSR_CSTAR, "CSTAR", 0xffffffff82000000ull }, { MSR_FMASK, "FMASK", 0x47700 },
        { MSR_KGSBASE, "KERNEL_GS_BASE", 0xffff880000001000ull }, { MSR_TSC_AUX, "TSC_AUX", 3 },
        { MSR_FSBASE, "FS_BASE", 0x7f0000001000ull }, { MSR_GSBASE, "GS_BASE", 0x7f0000002000ull },
        { 0x174, "SYSENTER_CS", 0x10 }, { 0x175, "SYSENTER_ESP", 0xffffffff83000000ull },
        { 0x176, "SYSENTER_EIP", 0xffffffff84000000ull }, { MSR_EFER, "EFER", 0xd01 },
    };
    for (unsigned i = 0; i < sizeof msrs / sizeof msrs[0]; i++) {
        v = ~0ull;
        snprintf(msg, sizeof msg, "long: MSR %s reads back what was written", msrs[i].name);
        CHECK(OK(hv_vcpu_write_msr(vcpu, msrs[i].msr, msrs[i].val))
              && OK(hv_vcpu_read_msr(vcpu, msrs[i].msr, &v)) && v == msrs[i].val, msg);
    }
    CHECK(OK(hv_vcpu_write_msr(vcpu, MSR_EFER, 0x100)) && OK(hv_vcpu_read_msr(vcpu, MSR_EFER, &v))
          && v == 0x100, "long: EFER.LME can be set before long mode is active");
    CHECK(OK(hv_vcpu_write_msr(vcpu, 0x10, 1ull << 40)) && OK(hv_vcpu_read_msr(vcpu, 0x10, &tsc))
          && tsc >= (1ull << 40) && tsc < (1ull << 40) + (1ull << 36),
          "long: the guest's TSC counts on from what was written");
    hv_vcpu_write_msr(vcpu, 0x10, 0);
    if (!oracle) {
        static const struct { uint32_t msr; uint64_t bad; const char *what; } refuse[] = {
            { MSR_LSTAR, NONCANON, "a non-canonical LSTAR" }, { MSR_CSTAR, NONCANON, "a non-canonical CSTAR" },
            { MSR_KGSBASE, NONCANON, "a non-canonical KERNEL_GS_BASE" },
            { MSR_FSBASE, NONCANON, "a non-canonical FS base" }, { MSR_GSBASE, NONCANON, "a non-canonical GS base" },
            { 0x175, NONCANON, "a non-canonical SYSENTER_ESP" }, { 0x176, NONCANON, "a non-canonical SYSENTER_EIP" },
            { MSR_FMASK, 1ull << 32, "FMASK above 32 bits" }, { MSR_TSC_AUX, 1ull << 32, "TSC_AUX above 32 bits" },
            { MSR_EFER, 0x501 | (1 << 12), "EFER with an unknown bit" },
            { MSR_EFER, 0x400, "EFER with LMA but not LME" },
            { 0x1b, 0, "an MSR that is not kept (APIC base)" },
        };
        for (unsigned i = 0; i < sizeof refuse / sizeof refuse[0]; i++) {
            uint64_t before = 0, after = 1;
            hv_vcpu_read_msr(vcpu, refuse[i].msr, &before);
            snprintf(msg, sizeof msg, "long: %s is refused and changes nothing", refuse[i].what);
            CHECK(hv_vcpu_write_msr(vcpu, refuse[i].msr, refuse[i].bad) == HV_BAD_ARGUMENT
                  && (refuse[i].msr == 0x1b
                      || (OK(hv_vcpu_read_msr(vcpu, refuse[i].msr, &after)) && after == before)), msg);
        }
        CHECK(hv_vcpu_enable_native_msr(vcpu, MSR_EFER, 1) == HV_BAD_ARGUMENT
              && hv_vcpu_enable_native_msr(vcpu, 0x1b, 1) == HV_BAD_ARGUMENT,
              "long: only the listed MSRs can be handed to the guest");
    }

    /* SWAPGS and SYSCALL in the guest use the guest's MSRs, and the caller's
       own come back. */
    *(uint64_t *)(mem + DATA) = 0xfeedfacecafef00dull;
    tls_marker = 0x7715;
    CHECK(OK(hv_vcpu_write_msr(vcpu, MSR_EFER, 0xd01))          /* SCE, LME, LMA, NXE */
          && OK(hv_vcpu_write_msr(vcpu, MSR_STAR, 0x0008ull << 32))
          && OK(hv_vcpu_write_msr(vcpu, MSR_LSTAR, CODE + 0x40))
          && OK(hv_vcpu_write_msr(vcpu, MSR_FMASK, 0))
          && OK(hv_vcpu_write_msr(vcpu, MSR_KGSBASE, DATA))
          && OK(hv_vcpu_write_msr(vcpu, MSR_GSBASE, 0)), "long: set up the guest's syscall MSRs");
    CHECK(run_at(vcpu, CODE + 0x20) == 12, "long: SWAPGS and SYSCALL in the guest end at a HLT");
    hv_vcpu_read_register(vcpu, HV_X86_RAX, &rax);
    hv_vcpu_read_register(vcpu, HV_X86_RCX, &rcx);
    hv_vcpu_read_register(vcpu, HV_X86_RIP, &rip);
    CHECK(rax == 0xfeedfacecafef00dull, "long: the guest read through its own KERNEL_GS_BASE");
    CHECK(rip == CODE + 0x40, "long: SYSCALL went to the guest's LSTAR");
    CHECK(rcx == CODE + 0x20 + 3 + 9 + 3 + 2, "long: with the return address in RCX");
    CHECK(OK(hv_vcpu_read_msr(vcpu, MSR_KGSBASE, &v)) && v == DATA,
          "long: the guest's KERNEL_GS_BASE is kept across the exit");
    CHECK(tls_marker == 0x7715, "long: the caller's thread-local storage survived the guest's SWAPGS");
    CHECK(syscall(SYS_getpid) == getpid(), "long: the caller's own system calls still work");

    /* RDMSR of a guest MSR: an exit unless it was handed to the guest. */
    hv_vcpu_write_register(vcpu, HV_X86_RCX, MSR_LSTAR);
    CHECK(run_at(vcpu, CODE + 0x50) == 31, "long: RDMSR of LSTAR exits (31) by default");
    CHECK(OK(hv_vcpu_enable_native_msr(vcpu, MSR_LSTAR, 1)), "long: hand LSTAR to the guest");
    hv_vcpu_write_register(vcpu, HV_X86_RCX, MSR_LSTAR);
    CHECK(run_at(vcpu, CODE + 0x50) == 12
          && OK(hv_vcpu_read_register(vcpu, HV_X86_RAX, &rax)) && rax == CODE + 0x40,
          "long: then RDMSR reads the guest's LSTAR without an exit");
    CHECK(OK(hv_vcpu_enable_native_msr(vcpu, MSR_LSTAR, 0)), "long: take LSTAR back");
    hv_vcpu_write_register(vcpu, HV_X86_RCX, MSR_LSTAR);
    CHECK(run_at(vcpu, CODE + 0x50) == 31, "long: and RDMSR exits again");

    /* STAR's low half is reserved on Intel CPUs, but a CPU that takes it from
       the guest has to be given it back, and the client may set it too. */
    if (!oracle) {
        uint64_t reason, star = (0x0008ull << 32) | 0x12345678;
        CHECK(OK(hv_vcpu_enable_native_msr(vcpu, MSR_STAR, 1)), "long: hand STAR to the guest");
        hv_vcpu_write_register(vcpu, HV_X86_RCX, MSR_STAR);
        hv_vcpu_write_register(vcpu, HV_X86_RAX, star & 0xffffffff);
        hv_vcpu_write_register(vcpu, HV_X86_RDX, star >> 32);
        reason = run_at(vcpu, CODE + 0x70);
        if (!quiet) printf("measured: guest WRMSR of STAR with low bits set: exit reason %llu (%s)\n",
                           (unsigned long long)reason, reason == 12 ? "accepted" : "faulted");
        if (reason == 12) {
            CHECK(OK(hv_vcpu_read_msr(vcpu, MSR_STAR, &v)) && v == star,
                  "long: the client reads the STAR the guest wrote, low half included");
            CHECK(OK(hv_vcpu_write_msr(vcpu, MSR_STAR, star + 1)) && OK(hv_vcpu_read_msr(vcpu, MSR_STAR, &v))
                  && v == star + 1, "long: a STAR the guest could set, the client can set too");
            CHECK(run_at(vcpu, CODE) == 12, "long: and the vcpu enters again with it loaded");
        }
    }

    /* Measurement, not a requirement: does the CPU take a non-canonical DR0? */
    if (!quiet) {
        uint64_t reason, info = 0;
        hv_vcpu_write_register(vcpu, HV_X86_RAX, NONCANON);
        reason = run_at(vcpu, CODE + 0x60);
        hv_vmx_vcpu_read_vmcs(vcpu, 0x4404, &info);
        printf("measured: guest MOV of a non-canonical value to DR0: exit reason %llu, interruption info 0x%llx (%s)\n",
               (unsigned long long)reason, (unsigned long long)info,
               reason == 12 ? "accepted" : "faulted");
        /* The CPU took it, so the kext holds it and must load it again. */
        if (reason == 12) {
            CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_DR0, &v)) && v == NONCANON
                  && OK(hv_vcpu_write_register(vcpu, HV_X86_DR0, NONCANON)),
                  "long: a DR0 value the guest could set, the client can read and set too");
            hv_vcpu_write_register(vcpu, HV_X86_RAX, 0x1000);
            CHECK(run_at(vcpu, CODE + 0x60) == 12, "long: and the vcpu enters again with it loaded");
        }
    }

    CHECK(OK(hv_vcpu_destroy(vcpu)) && OK(hv_vm_destroy()), "long: teardown");
    munmap(mem, MEMSZ);
}

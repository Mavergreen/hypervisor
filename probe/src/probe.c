#define _DARWIN_C_SOURCE
#include <Hypervisor/hv.h>
#include <Hypervisor/hv_vmx.h>
#include <Hypervisor/hvf_private.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

static int failures = 0;
static int oracle = 0;      /* --oracle: running on Apple's framework; skip checks of our kext's own limits */
static int mock = 0;        /* the kext is the Phase 1 mock: only the call protocol is real */
static int quiet = 0;       /* repeat runs print failures only */
#define CHECK(cond, msg) do { \
    if (cond) { if (!quiet) printf("PASS: %s\n", msg); } \
    else { printf("FAIL: %s\n", msg); failures++; } \
} while (0)
#define OK(expr) ((expr) == HV_SUCCESS)

/* Real-mode segments: selector, base, limit, access rights. */
static const struct { uint32_t sel, base, lim, ar; uint32_t arval; } seg[] = {
    {0x802, 0x6808, 0x4802, 0x4816, 0x9b},   /* CS */
    {0x800, 0x6806, 0x4800, 0x4814, 0x93},   /* ES */
    {0x804, 0x680a, 0x4804, 0x4818, 0x93},   /* SS */
    {0x806, 0x680c, 0x4806, 0x481a, 0x93},   /* DS */
    {0x808, 0x680e, 0x4808, 0x481c, 0x93},   /* FS */
    {0x80a, 0x6810, 0x480a, 0x481e, 0x93},   /* GS */
    {0x80c, 0x6812, 0x480c, 0x4820, 0x10000},/* LDTR: unusable */
    {0x80e, 0x6814, 0x480e, 0x4822, 0x83},   /* TR: busy 16-bit TSS */
};

/* Every other VMCS field the probe writes, for --dump. */
static const uint32_t dump_fields[] = {
    0x4000, 0x4002, 0x401e, 0x4012, 0x400c, 0x4004, 0x6000, 0x6004, 0x6002, 0x6006,
    0x6816, 0x4810, 0x6818, 0x4812, 0x6800, 0x6802, 0x6804, 0x681a, 0x4824, 0x4826,
    0x4016, 0x6822, 0x6824, 0x6826, 0x2802, 0x681c, 0x681e, 0x6820,
};

static void dump_field(hv_vcpuid_t vcpu, uint32_t field) {
    uint64_t v = 0;
    if (OK(hv_vmx_vcpu_read_vmcs(vcpu, field, &v)))
        printf("vmcs %#06x = %#llx\n", field, (unsigned long long)v);
    else
        printf("vmcs %#06x unreadable\n", field);
}

/* The state a fresh vcpu starts with, before the probe writes anything. */
static void dump_initial(hv_vcpuid_t vcpu) {
    static const char *capname[] = {"PINBASED", "PROCBASED", "PROCBASED2", "ENTRY", "EXIT"};
    for (int c = 0; c < 5; c++) {
        uint64_t v = 0;
        if (OK(hv_vmx_read_capability((hv_vmx_capability_t)c, &v)))
            printf("cap %s = %#018llx\n", capname[c], (unsigned long long)v);
        else
            printf("cap %s unreadable\n", capname[c]);
    }
    for (unsigned i = 0; i < sizeof dump_fields / sizeof dump_fields[0]; i++)
        dump_field(vcpu, dump_fields[i]);
    for (unsigned i = 0; i < sizeof seg / sizeof seg[0]; i++) {
        dump_field(vcpu, seg[i].sel); dump_field(vcpu, seg[i].base);
        dump_field(vcpu, seg[i].lim); dump_field(vcpu, seg[i].ar);
    }
}

static void run_once(int dump) {
    hv_vcpuid_t vcpu = 0;
    uint64_t v = 0;

    /* The mock reports 0x4d4f434b ("MOCK") as allowed-1; hardware never does. */
    mock = OK(hv_vmx_read_capability(HV_VMX_CAP_PINBASED, &v)) && (v >> 32) == 0x4d4f434b;
    if (mock && !quiet) printf("mock kext: checking the call protocol only\n");

    CHECK(OK(hv_vm_create(HV_VM_DEFAULT)), "hv_vm_create");
    CHECK(OK(hv_vcpu_create(&vcpu, HV_VCPU_DEFAULT)), "hv_vcpu_create");
    if (dump) dump_initial(vcpu);

    if (!oracle)
        CHECK(hv_vm_create(HV_VM_DEFAULT) == HV_BUSY, "second hv_vm_create is HV_BUSY");
    if (!oracle && !mock) {
        /* SYSCALL in a guest would jump to the host's LSTAR address. */
        CHECK(OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x2806, 1))
              && OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x2806, &v)) && !(v & 1),
              "guest EFER.SCE is withheld");
        hv_vmx_vcpu_write_vmcs(vcpu, 0x2806, 0);
        /* Limits our kext sets to protect its host. Apple's may differ. */
        int fd2 = open("/dev/hvf", O_RDWR);
        CHECK(fd2 < 0, "second open of /dev/hvf is refused");
        if (fd2 >= 0) close(fd2);
        /* In activity state 3 (wait-for-SIPI) nothing can interrupt the guest. */
        CHECK(!OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x4826, 3)), "activity state 3 is refused");
        /* Unintercepted #DB (1) or #AC (17) can loop in the CPU forever. */
        CHECK(OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x4004, 0))
              && OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x4004, &v)) && (v & 0x20002) == 0x20002,
              "exception bitmap keeps #DB and #AC");
        /* No KERNEL_GS_BASE switch yet, so no 64-bit guests. */
        CHECK(OK(hv_vmx_read_capability(HV_VMX_CAP_ENTRY, &v)) && !((v >> 32) & (1u << 9)),
              "IA-32e guest entry is not offered");
    }

    /* GPR round-trip */
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RAX, 0xdeadbeefcafef00dull)),
          "write RAX");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_RAX, &v)) && v == 0xdeadbeefcafef00dull,
          "read RAX matches");

    /* VMCS round-trip (field 0x681c == GUEST_RSP encoding) */
    CHECK(OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x681c, 0xdead0000ull)), "VMWRITE GUEST_RSP");
    CHECK(OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x681c, &v)) && v == 0xdead0000ull,
          "VMREAD GUEST_RSP matches");
    /* 0x6c16 == HOST_RIP. The write must be accepted and ignored. */
    CHECK(OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x6c16, 0x4141414141414141ull)),
          "host-field write accepted");
    if (!mock) CHECK(OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x6c16, &v)) && v != 0x4141414141414141ull,
          "host-field write ignored");
    /* 0x201b is the upper half of EPT_POINTER (0x201a): also the kext's. */
    CHECK(OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x201b, 0x41414141ull))
          && OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x201a, &v)) && (v >> 32) != 0x41414141ull,
          "EPT_POINTER high-half write ignored");
    /* RSP is a VMCS field, so the register call must see the VMWRITE above. */
    if (!mock) CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_RSP, &v)) && v == 0xdead0000ull,
          "RSP register reads the VMCS field");
    if (!mock) CHECK(!OK(hv_vcpu_read_register(vcpu, HV_X86_CR1, &v)),
          "unimplemented register is refused");

    /* capability read returns something */
    CHECK(OK(hv_vmx_read_capability(HV_VMX_CAP_PINBASED, &v)), "read PINBASED cap");
    if (!mock) CHECK(OK(hv_vmx_read_capability(HV_VMX_CAP_PINBASED, &v))
          && (v >> 32) != 0 && (v >> 32) != 0x4d4f434b,
          "PINBASED cap comes from hardware");
    uint64_t cap2 = 0;
    if (!mock) CHECK(OK(hv_vmx_read_capability(HV_VMX_CAP_PROCBASED2, &cap2))
          && ((cap2 >> 32) & (1u << 1)) && ((cap2 >> 32) & (1u << 7)),
          "EPT and unrestricted guest are available");

    void *guest_page = NULL;
    CHECK(posix_memalign(&guest_page, 0x1000, 0x1000) == 0, "alloc guest page");
    if (!mock) CHECK(!OK(hv_vm_map((char *)guest_page + 8, 0x1000, 0x1000,
                        HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC)),
          "hv_vm_map refuses an unaligned address");
    if (!mock) CHECK(!OK(hv_vm_map(guest_page, 0x1000, 0x1000, HV_MEMORY_WRITE)),
          "hv_vm_map refuses write without read");
    CHECK(OK(hv_vm_map(guest_page, 0x1000, 0x1000,
                       HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC)),
          "hv_vm_map guest page at GPA 0x1000");
    if (!oracle && !mock)
        CHECK(!OK(hv_vm_map(guest_page, 0x1000, 0x1000,
                            HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC)),
              "mapping over a mapped GPA is refused");

    if (mock) goto teardown;    /* the mock cannot run a guest */

    unsigned char *g = (unsigned char *)guest_page;
    g[0] = 0x0f; g[1] = 0xa2;   /* cpuid */
    g[2] = 0xf4;                /* hlt   */
    g[3] = 0x43;                /* inc %bx */
    g[4] = 0xf4;                /* hlt   */
    g[5] = 0x0f; g[6] = 0x22; g[7] = 0xd0;   /* mov %eax, %cr2 */
    g[8] = 0xf4;                /* hlt   */

    #define CAP2CTRL(cap, want) ((uint32_t)(((want) | ((cap) & 0xffffffffu)) & ((cap) >> 32)))
    #define W(field, val) CHECK(OK(hv_vmx_vcpu_write_vmcs(vcpu, (field), (val))), "vmwrite " #field)
    uint64_t cpin = 0, cproc = 0, cproc2 = 0, centry = 0, cexit = 0;
    hv_vmx_read_capability(HV_VMX_CAP_PINBASED, &cpin);
    hv_vmx_read_capability(HV_VMX_CAP_PROCBASED, &cproc);
    hv_vmx_read_capability(HV_VMX_CAP_PROCBASED2, &cproc2);
    hv_vmx_read_capability(HV_VMX_CAP_ENTRY, &centry);
    hv_vmx_read_capability(HV_VMX_CAP_EXIT, &cexit);

    W(0x4000, CAP2CTRL(cpin, 0));                          /* pin-based */
    W(0x4002, CAP2CTRL(cproc, (1u << 7) | (1u << 31)));    /* HLT exiting, secondary ctls */
    W(0x401e, CAP2CTRL(cproc2, (1u << 1) | (1u << 7)));    /* EPT, unrestricted guest */
    W(0x4012, CAP2CTRL(centry, 0));                        /* entry */
    W(0x400c, CAP2CTRL(cexit, 0));                         /* exit */
    W(0x4004, 0xffffffff);                                 /* exception bitmap: all */
    W(0x6000, 0x60000000); W(0x6004, 0x60000000);          /* CR0 mask, shadow */
    W(0x6002, 0);          W(0x6006, 0);                   /* CR4 mask, shadow */

    for (unsigned i = 0; i < sizeof seg / sizeof seg[0]; i++) {
        W(seg[i].sel, 0); W(seg[i].base, 0);
        W(seg[i].lim, seg[i].arval == 0x10000 ? 0 : 0xffff);
        W(seg[i].ar, seg[i].arval);
    }
    W(0x6816, 0); W(0x4810, 0);     /* GDTR base, limit */
    W(0x6818, 0); W(0x4812, 0);     /* IDTR base, limit */
    W(0x6800, 0x20);                /* CR0: NE only (PE=PG=0 needs unrestricted guest) */
    W(0x6802, 0);                   /* CR3 */
    W(0x6804, 0x2000);              /* CR4: VMXE */
    W(0x681a, 0x400);               /* DR7 */
    W(0x4824, 0); W(0x4826, 0);     /* interruptibility, activity state */
    W(0x4016, 0);                   /* VM-entry interruption info: nothing to inject */
    W(0x6822, 0);                   /* pending debug exceptions */
    W(0x6824, 0); W(0x6826, 0);     /* guest SYSENTER_ESP, SYSENTER_EIP */
    W(0x2802, 0);                   /* guest IA32_DEBUGCTL */

    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RIP, 0x1000)), "set guest RIP");
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RFLAGS, 0x2)), "set guest RFLAGS");
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RSP, 0x0)), "set guest RSP");
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RBX, 0x1122334455667788ull)), "set guest RBX");
    /* Every other general register gets its own value (RSP is a VMCS field). */
    int gpr_set = 1;
    for (int r = HV_X86_RAX; r <= HV_X86_R15; r++)
        if (r != HV_X86_RBX && r != HV_X86_RSP)
            gpr_set &= OK(hv_vcpu_write_register(vcpu, (hv_x86_reg_t)r,
                                                 0xa5a5000000000000ull | (unsigned)r));
    CHECK(gpr_set, "set the other guest registers");

    /* hv_vcpu_run returns on every exit, including ones caused by host
       interrupts (reason 1). Loop past those. */
    uint64_t reason = 0, rip = 0, len = 0, rbx = 0;
    #define RUN_TO_GUEST_EXIT() do { int n = 0; do { \
            if (!OK(hv_vcpu_run(vcpu))) { reason = ~0ull; break; } \
            hv_vmx_vcpu_read_vmcs(vcpu, 0x4402, &reason); \
        } while ((reason & 0xffff) == 1 && !(reason >> 31 & 1) && ++n < 10000); } while (0)

    RUN_TO_GUEST_EXIT();
    if (reason >> 31 & 1) printf("VM-entry failed, reason 0x%llx\n", (unsigned long long)reason);
    CHECK((reason & 0x8000ffff) == 10, "first exit is CPUID(10)");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_RIP, &rip)) && rip == 0x1000,
          "RIP still at the CPUID instruction");
    CHECK(OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x440c, &len)) && len == 2,
          "exit instruction length is 2");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_RBX, &rbx)) && rbx == 0x1122334455667788ull,
          "RBX survived entry and exit");
    int gpr_ok = 1;
    for (int r = HV_X86_RAX; r <= HV_X86_R15; r++) {
        uint64_t got = 0;
        if (r == HV_X86_RBX || r == HV_X86_RSP) continue;
        gpr_ok &= OK(hv_vcpu_read_register(vcpu, (hv_x86_reg_t)r, &got))
                  && got == (0xa5a5000000000000ull | (unsigned)r);
    }
    CHECK(gpr_ok, "every other register survived entry and exit");

    /* Let the thread move to another CPU between entries. */
    sched_yield();
    /* Do what a VMM does: skip the instruction and re-enter. */
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RIP, rip + len)), "advance RIP");
    RUN_TO_GUEST_EXIT();
    CHECK((reason & 0x8000ffff) == 12, "second exit is HLT(12)");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_RIP, &rip)) && rip == 0x1002,
          "RIP at the HLT instruction");

    /* The guest changes a register itself, so the value must have reached the
       CPU on entry and come back on exit. */
    CHECK(OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x440c, &len)) && len == 1, "HLT length is 1");
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RIP, rip + len)), "advance RIP past HLT");
    RUN_TO_GUEST_EXIT();
    CHECK((reason & 0x8000ffff) == 12, "third exit is HLT(12)");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_RIP, &rip)) && rip == 0x1004,
          "RIP at the second HLT");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_RBX, &rbx)) && rbx == 0x1122334455667789ull,
          "guest INC reached RBX");

    /* CR2 is not in the VMCS: the hypervisor has to carry it by hand, and
       give the host its own back. */
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RAX, 0xcafe1000ull)), "set RAX for CR2");
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RIP, 0x1005)), "advance RIP past second HLT");
    RUN_TO_GUEST_EXIT();
    CHECK((reason & 0x8000ffff) == 12, "fourth exit is HLT(12)");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_CR2, &v)) && v == 0xcafe1000ull,
          "guest CR2 holds what the guest wrote");
    if (!oracle)
        CHECK(OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x6c16, &v)) && v == 0
              && OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x6c02, &v)) && v == 0
              && OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x201a, &v)) && v == 0,
              "host addresses are not readable through the VMCS");

    if (!oracle && !quiet) {
        /* Too big for the kext's fixed EPT table pool: the map must fail, and
           must leave nothing mapped. If it left entries behind, the guest
           would reach the HLT below through pages the kext no longer holds. */
        size_t big_size = 128u << 20;
        unsigned char *big = mmap(NULL, big_size, PROT_READ | PROT_WRITE,
                                  MAP_ANON | MAP_PRIVATE, -1, 0);
        CHECK(big != MAP_FAILED, "alloc oversized region");
        big[0] = 0xf4;
        CHECK(!OK(hv_vm_map(big, 0x2000, big_size,
                            HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC)),
              "oversized hv_vm_map is refused");
        CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RIP, 0x2000)), "point RIP into the refused range");
        RUN_TO_GUEST_EXIT();
        CHECK((reason & 0x8000ffff) == 48, "refused map left nothing mapped (EPT violation 48)");
        munmap(big, big_size);
    }

teardown:
    CHECK(OK(hv_vcpu_destroy(vcpu)), "hv_vcpu_destroy");
    CHECK(OK(hv_vm_destroy()), "hv_vm_destroy");
    free(guest_page);
}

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

/* hvf_probe [--dump] [--oracle] [N]: run the whole create, run, destroy sequence N times
   (default 1), stopping at the first failure. */
int main(int argc, char **argv) {
    int dump = 0;
    long n = 1, done = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--rawcaps")) return rawcaps();
        else if (!strcmp(argv[i], "--dump")) dump = 1;
        else if (!strcmp(argv[i], "--oracle")) oracle = 1;
        else n = strtol(argv[i], NULL, 10);
    }
    if (n < 1) { fprintf(stderr, "usage: hvf_probe [--dump] [--oracle] [N]\n"); return 2; }
    for (done = 0; done < n && !failures; done++) {
        quiet = done > 0;
        run_once(dump && done == 0);
    }
    if (failures) printf("\n%d FAILURE(S) in iteration %ld of %ld\n", failures, done, n);
    else if (n > 1) printf("\nALL PASS (%ld iterations)\n", n);
    else printf("\nALL PASS\n");
    return failures ? 1 : 0;
}

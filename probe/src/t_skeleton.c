#include "harness.h"
#include <sched.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

GUEST(skeleton);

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
    for (unsigned i = 0; i < 8; i++) {
        dump_field(vcpu, seg_fields[i].sel); dump_field(vcpu, seg_fields[i].base);
        dump_field(vcpu, seg_fields[i].lim); dump_field(vcpu, seg_fields[i].ar);
    }
}

/* The first thing to do on new hardware: a VMCS, looked at, thrown away. */
int fresh_dump(void) {
    hv_vcpuid_t vcpu = 0;
    if (!OK(hv_vm_create(HV_VM_DEFAULT))) { printf("FAIL: hv_vm_create\n"); return 1; }
    int up = OK(hv_vcpu_create(&vcpu, HV_VCPU_DEFAULT));
    if (up) dump_initial(vcpu);
    else printf("FAIL: hv_vcpu_create\n");
    int down = (!up || OK(hv_vcpu_destroy(vcpu))) & OK(hv_vm_destroy());
    if (!down) printf("FAIL: teardown\n");
    return up && down ? 0 : 1;
}

void t_skeleton(int dump) {
    hv_vcpuid_t vcpu = 0;
    uint64_t v = 0;

    CHECK(OK(hv_vm_create(HV_VM_DEFAULT)), "hv_vm_create");
    CHECK(OK(hv_vcpu_create(&vcpu, HV_VCPU_DEFAULT)), "hv_vcpu_create");
    if (dump) dump_initial(vcpu);

    if (!oracle)
        CHECK(hv_vm_create(HV_VM_DEFAULT) == HV_BUSY, "second hv_vm_create is HV_BUSY");
    if (!oracle && !mock) {
        /* SYSCALL in a guest would jump to the host's LSTAR address. */
        CHECK(OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x2806, 1))
              && OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x2806, &v)) && (v & 1),
              "guest EFER.SCE can be set");
        hv_vmx_vcpu_write_vmcs(vcpu, 0x2806, 0);
        /* Limits our kext sets to protect its host. Apple's may differ. */
        int fd2 = open("/dev/hvf", O_RDWR);
        CHECK(fd2 < 0, "second open of /dev/hvf is refused");
        if (fd2 >= 0) close(fd2);
        int st = 0;
        pid_t pid = fork();
        if (pid == 0) { execl(probe_path, probe_path, "--expect-busy", (char *)NULL); _exit(9); }
        CHECK(pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "a second process gets HV_BUSY");
        /* In activity state 3 (wait-for-SIPI) nothing can interrupt the guest. */
        CHECK(!OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x4826, 3)), "activity state 3 is refused");
        /* Unintercepted #DB (1) or #AC (17) can loop in the CPU forever;
           a machine check (18) is the host's to handle. */
        CHECK(OK(hv_vmx_vcpu_write_vmcs(vcpu, 0x4004, 0))
              && OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x4004, &v)) && (v & 0x60002) == 0x60002,
              "exception bitmap keeps #DB, #AC and #MC");
        /* No KERNEL_GS_BASE switch yet, so no 64-bit guests. */
        CHECK(OK(hv_vmx_read_capability(HV_VMX_CAP_ENTRY, &v)) && ((v >> 32) & (1u << 9)),
              "IA-32e guest entry is offered");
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
    if (!oracle && !mock)
        CHECK((cap2 & (1u << 7)) != 0,
              "unrestricted guest is on without being asked for (QEMU starts in real mode and does not ask)");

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
    if (!mock)
        CHECK(OK(hv_vm_map(guest_page, 0x1000, 0x1000,
                           HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC)),
              "mapping over a mapped GPA replaces the mapping");

    if (mock) goto teardown;    /* the mock cannot run a guest */

    guest_load(guest_page, guest_skeleton_start, guest_skeleton_end);
    guest_state_real(vcpu);

    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RIP, 0x1000)), "set guest RIP");
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RSP, 0x0)), "set guest RSP");
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RBX, 0x1122334455667788ull)), "set guest RBX");
    /* Every other general register gets its own value (RSP is a VMCS field). */
    int gpr_set = 1;
    for (int r = HV_X86_RAX; r <= HV_X86_R15; r++)
        if (r != HV_X86_RBX && r != HV_X86_RSP)
            gpr_set &= OK(hv_vcpu_write_register(vcpu, (hv_x86_reg_t)r,
                                                 0xa5a5000000000000ull | (unsigned)r));
    CHECK(gpr_set, "set the other guest registers");

    uint64_t reason = 0, rip = 0, len = 0, rbx = 0;

    reason = run_to_exit(vcpu);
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
    reason = run_to_exit(vcpu);
    CHECK((reason & 0x8000ffff) == 12, "second exit is HLT(12)");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_RIP, &rip)) && rip == 0x1002,
          "RIP at the HLT instruction");

    /* The guest changes a register itself, so the value must have reached the
       CPU on entry and come back on exit. */
    CHECK(OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x440c, &len)) && len == 1, "HLT length is 1");
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RIP, rip + len)), "advance RIP past HLT");
    reason = run_to_exit(vcpu);
    CHECK((reason & 0x8000ffff) == 12, "third exit is HLT(12)");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_RIP, &rip)) && rip == 0x1004,
          "RIP at the second HLT");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_RBX, &rbx)) && rbx == 0x1122334455667789ull,
          "guest INC reached RBX");

    /* CR2 is not in the VMCS: the hypervisor has to carry it by hand, and
       give the host its own back. */
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RAX, 0xcafe1000ull)), "set RAX for CR2");
    CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RIP, 0x1005)), "advance RIP past second HLT");
    reason = run_to_exit(vcpu);
    CHECK((reason & 0x8000ffff) == 12, "fourth exit is HLT(12)");
    CHECK(OK(hv_vcpu_read_register(vcpu, HV_X86_CR2, &v)) && v == 0xcafe1000ull,
          "guest CR2 holds what the guest wrote");
    if (!oracle)
        CHECK(OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x6c16, &v)) && v == 0
              && OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x6c02, &v)) && v == 0
              && OK(hv_vmx_vcpu_read_vmcs(vcpu, 0x201a, &v)) && v == 0,
              "host addresses are not readable through the VMCS");

    if (!oracle) {
        /* Memory that cannot be wired: the map must fail, and must leave
           nothing mapped. If it left entries behind, the guest would reach
           memory the kext does not hold. */
        size_t gone_size = 0x4000;
        void *gone = mmap(NULL, gone_size, PROT_READ | PROT_WRITE,
                          MAP_ANON | MAP_PRIVATE, -1, 0);
        CHECK(gone != MAP_FAILED, "alloc a region to give back");
        munmap(gone, gone_size);
        CHECK(!OK(hv_vm_map(gone, 0x2000, gone_size,
                            HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC)),
              "hv_vm_map of memory that is not there is refused");
        CHECK(OK(hv_vcpu_write_register(vcpu, HV_X86_RIP, 0x2000)), "point RIP into the refused range");
        reason = run_to_exit(vcpu);
        CHECK((reason & 0x8000ffff) == 48, "refused map left nothing mapped (EPT violation 48)");
    }

teardown:
    CHECK(OK(hv_vcpu_destroy(vcpu)), "hv_vcpu_destroy");
    CHECK(OK(hv_vm_destroy()), "hv_vm_destroy");
    free(guest_page);
}

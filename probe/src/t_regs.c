#include "harness.h"

GUEST(dr);

/* Every register the kext keeps or forwards, with a value that is legal to
   store there (nothing runs with these). */
static const struct { hv_x86_reg_t reg; const char *name; uint64_t val; } regs[] = {
    { HV_X86_RIP, "RIP", 0x1234 }, { HV_X86_RFLAGS, "RFLAGS", 0x202 },
    { HV_X86_RAX, "RAX", 0xa0 }, { HV_X86_RCX, "RCX", 0xa1 }, { HV_X86_RDX, "RDX", 0xa2 },
    { HV_X86_RBX, "RBX", 0xa3 }, { HV_X86_RSI, "RSI", 0xa4 }, { HV_X86_RDI, "RDI", 0xa5 },
    { HV_X86_RSP, "RSP", 0xa6 }, { HV_X86_RBP, "RBP", 0xa7 }, { HV_X86_R8, "R8", 0xa8 },
    { HV_X86_R9, "R9", 0xa9 }, { HV_X86_R10, "R10", 0xaa }, { HV_X86_R11, "R11", 0xab },
    { HV_X86_R12, "R12", 0xac }, { HV_X86_R13, "R13", 0xad }, { HV_X86_R14, "R14", 0xae },
    { HV_X86_R15, "R15", 0xaf },
    { HV_X86_CS, "CS", 0x18 }, { HV_X86_SS, "SS", 0x20 }, { HV_X86_DS, "DS", 0x28 },
    { HV_X86_ES, "ES", 0x30 }, { HV_X86_FS, "FS", 0x38 }, { HV_X86_GS, "GS", 0x40 },
    { HV_X86_IDT_BASE, "IDT_BASE", 0x11000 }, { HV_X86_IDT_LIMIT, "IDT_LIMIT", 0x3ff },
    { HV_X86_GDT_BASE, "GDT_BASE", 0x12000 }, { HV_X86_GDT_LIMIT, "GDT_LIMIT", 0x7f },
    { HV_X86_LDTR, "LDTR", 0x48 }, { HV_X86_LDT_BASE, "LDT_BASE", 0x13000 },
    { HV_X86_LDT_LIMIT, "LDT_LIMIT", 0x1f }, { HV_X86_LDT_AR, "LDT_AR", 0x82 },
    { HV_X86_TR, "TR", 0x50 }, { HV_X86_TSS_BASE, "TSS_BASE", 0x14000 },
    { HV_X86_TSS_LIMIT, "TSS_LIMIT", 0x67 }, { HV_X86_TSS_AR, "TSS_AR", 0x8b },
    { HV_X86_CR0, "CR0", 0x31 }, { HV_X86_CR2, "CR2", 0x15000 },
    { HV_X86_CR3, "CR3", 0x16000 }, { HV_X86_CR4, "CR4", 0x2020 },
    { HV_X86_DR0, "DR0", 0x17000 }, { HV_X86_DR1, "DR1", 0x18000 },
    { HV_X86_DR2, "DR2", 0x19000 }, { HV_X86_DR3, "DR3", 0x1a000 },
    { HV_X86_DR4, "DR4", 0x1b000 }, { HV_X86_DR5, "DR5", 0x1c000 },   /* QEMU writes them */
    { HV_X86_DR6, "DR6", 0xffff0ff1 }, { HV_X86_DR7, "DR7", 0x401 },
    { HV_X86_TPR, "TPR", 0x50 },
};

void t_regs(void) {
    struct testvm t;
    uint64_t v = 0, rbx = 0, t1 = 0, t2 = 0;
    char msg[80];

    CHECK(testvm_open(&t, 0x100000), "regs: VM with a page at 1 MiB");
    if (!t.ok) { testvm_close(&t); return; }

    /* Write them all first, so that one landing on another shows. */
    for (unsigned i = 0; i < sizeof regs / sizeof regs[0]; i++)
        if (!OK(hv_vcpu_write_register(t.vcpu, regs[i].reg, regs[i].val))) {
            printf("FAIL: regs: write %s\n", regs[i].name); failures++;
        }
    for (unsigned i = 0; i < sizeof regs / sizeof regs[0]; i++) {
        v = ~0ull;
        if (!OK(hv_vcpu_read_register(t.vcpu, regs[i].reg, &v)) || v != regs[i].val) {
            printf("FAIL: regs: %s reads back 0x%llx, wrote 0x%llx\n", regs[i].name,
                   (unsigned long long)v, (unsigned long long)regs[i].val);
            failures++;
        }
    }
    snprintf(msg, sizeof msg, "regs: %u registers read back what was written",
             (unsigned)(sizeof regs / sizeof regs[0]));
    CHECK(1, msg);
    if (!oracle) {
        CHECK(!OK(hv_vcpu_write_register(t.vcpu, HV_X86_CR1, 0))
              && !OK(hv_vcpu_read_register(t.vcpu, HV_X86_CR1, &v)),
              "regs: CR1 is refused");
        CHECK(OK(hv_vcpu_write_register(t.vcpu, HV_X86_DR6, 0))
              && OK(hv_vcpu_read_register(t.vcpu, HV_X86_DR6, &v)) && v == 0xffff0ff0,
              "regs: DR6 keeps its fixed bits");
        CHECK(!OK(hv_vcpu_write_register(t.vcpu, HV_X86_DR6, 1ull << 32)),
              "regs: a DR6 value the CPU would fault on is refused");
    }
    for (int i = 0; !oracle && i < 4; i++) {
        hv_x86_reg_t r = (hv_x86_reg_t)(HV_X86_DR0 + i);
        snprintf(msg, sizeof msg, "regs: a non-canonical DR%d is refused and changes nothing", i);
        CHECK(hv_vcpu_write_register(t.vcpu, r, 1ull << 63) == HV_BAD_ARGUMENT
              && OK(hv_vcpu_read_register(t.vcpu, r, &v)) && v == 0x17000u + 0x1000u * i, msg);
    }
    testvm_close(&t);

    /* Debug registers are the guest's own: no exit, and the host's are
       untouched (the kext's self-check stops all entries if not). */
    CHECK(testvm_open(&t, 0x100000), "regs: a second VM");
    if (!t.ok) { testvm_close(&t); return; }
    guest_load(t.page, guest_dr_start, guest_dr_end);
    guest_state_prot32(t.vcpu);
    hv_vcpu_write_register(t.vcpu, HV_X86_RSP, 0);
    hv_vcpu_write_register(t.vcpu, HV_X86_RIP, 0x100000);
    hv_vcpu_write_register(t.vcpu, HV_X86_RAX, 0x11112222);
    hv_vcpu_write_register(t.vcpu, HV_X86_RCX, 0xffff0ff1);
    CHECK((run_to_exit(t.vcpu) & 0x8000ffff) == 12, "regs: a guest using DR0 runs to its HLT, no MOV-DR exit");
    CHECK(OK(hv_vcpu_read_register(t.vcpu, HV_X86_RBX, &rbx)) && rbx == 0x11112222,
          "regs: the guest read back the DR0 it wrote");
    CHECK(OK(hv_vcpu_read_register(t.vcpu, HV_X86_DR0, &v)) && v == 0x11112222,
          "regs: the host reads the guest's DR0");
    CHECK(OK(hv_vcpu_read_register(t.vcpu, HV_X86_DR6, &v)) && v == 0xffff0ff1,
          "regs: the host reads the guest's DR6");
    CHECK(OK(hv_vcpu_get_exec_time(t.vcpu, &t1)) && t1 > 0, "regs: time in the guest is counted");

    CHECK(OK(hv_vcpu_write_register(t.vcpu, HV_X86_DR1, 0x33334444)), "regs: host writes DR1");
    hv_vcpu_write_register(t.vcpu, HV_X86_RIP, 0x100000 + 10);
    CHECK((run_to_exit(t.vcpu) & 0x8000ffff) == 12, "regs: second run halts");
    CHECK(OK(hv_vcpu_read_register(t.vcpu, HV_X86_RBX, &rbx)) && rbx == 0x33334444,
          "regs: the guest sees the DR1 the host wrote");
    CHECK(OK(hv_vcpu_get_exec_time(t.vcpu, &t2)) && t2 > t1, "regs: and the count grows with each run");
    CHECK(OK(hv_vcpu_invalidate_tlb(t.vcpu)) && OK(hv_vcpu_flush(t.vcpu)),
          "regs: invalidate-TLB and flush succeed");
    testvm_close(&t);
}

#include "harness.h"

GUEST(sse);

#define CODE 0x100000ull
#define XMM(n) (160 + 16 * (n))     /* offset of XMMn in the legacy area */

static void set_xmm3(const unsigned char *p) { __asm__ __volatile__("movdqu (%0), %%xmm3" : : "r"(p) : "xmm3"); }
static void get_xmm3(unsigned char *p) { __asm__ __volatile__("movdqu %%xmm3, (%0)" : : "r"(p) : "memory"); }

void t_fpu(void) {
    struct testvm t;
    static unsigned char area[4096] __attribute__((aligned(64)));
    unsigned char mine[16], seen[16], guests[16], five[16];
    uint64_t v = 0, hostx = 3;
    struct hvf_rawcaps caps;

    for (int i = 0; i < 16; i++) { mine[i] = 0xa0 + i; guests[i] = 0x10 + i; five[i] = 0x50 + i; }
    CHECK(testvm_open(&t, CODE), "fpu: VM with a page at 1 MiB");
    if (!t.ok) { testvm_close(&t); return; }

    memset(area, 0xee, sizeof area);
    CHECK(OK(hv_vcpu_read_fpstate(t.vcpu, area, sizeof area))
          && *(uint16_t *)area == 0x37f && *(uint32_t *)(area + 24) == 0x1f80
          && *(uint64_t *)(area + 512) == 0,
          "fpu: a new vcpu's extended state is the reset state");
    CHECK(OK(hv_vcpu_read_register(t.vcpu, HV_X86_XCR0, &v)) && v == 1, "fpu: a new vcpu's XCR0 is 1");

    guest_load(t.page, guest_sse_start, guest_sse_end);
    guest_state_prot32(t.vcpu);
    vmw(t.vcpu, 0x6804, 0x2200);                    /* CR4: OSFXSR, VMXE */
    hv_vcpu_write_register(t.vcpu, HV_X86_RSP, 0);
    memcpy((char *)t.page + 0x800, guests, 16);
    hv_vcpu_write_register(t.vcpu, HV_X86_RSI, CODE + 0x800);
    hv_vcpu_write_register(t.vcpu, HV_X86_RIP, CODE);

    /* The guest's XMM3 and the caller's are different registers. Nothing
       between the two helper calls may use XMM3 itself, so the run is one
       bare call. */
    set_xmm3(mine);
    hv_return_t r = hv_vcpu_run_until(t.vcpu, HV_DEADLINE_FOREVER);
    get_xmm3(seen);
    CHECK(OK(r) && OK(hv_vmx_vcpu_read_vmcs(t.vcpu, 0x4402, &v)) && (v & 0x8000ffff) == 12,
          "fpu: a guest using SSE runs to its HLT");
    CHECK(memcmp(seen, guests, 16) != 0, "fpu: the guest's XMM3 did not land in the caller's");
    CHECK(memcmp(seen, mine, 16) == 0, "fpu: the caller's XMM3 is as it was");
    memset(area, 0, sizeof area);
    CHECK(OK(hv_vcpu_read_fpstate(t.vcpu, area, sizeof area)) && !memcmp(area + XMM(3), guests, 16),
          "fpu: the guest's XMM3 reads back through the framework");
    CHECK(*(uint64_t *)(area + 512) & 2, "fpu: and its state is marked as holding SSE");

    /* The other way: state written by the client is what the guest sees. */
    memcpy(area + XMM(5), five, 16);
    *(uint64_t *)(area + 512) |= 2;
    CHECK(OK(hv_vcpu_write_fpstate(t.vcpu, area, sizeof area)), "fpu: write extended state with a new XMM5");
    hv_vcpu_write_register(t.vcpu, HV_X86_RIP, CODE + 8);
    hv_vcpu_write_register(t.vcpu, HV_X86_RSI, CODE + 0x900);
    CHECK((run_to_exit(t.vcpu) & 0x8000ffff) == 12 && !memcmp((char *)t.page + 0x900, five, 16),
          "fpu: the guest stored the XMM5 the client wrote");

    if (!oracle) {
        unsigned char bad[4096] __attribute__((aligned(64)));
        #define REFUSED(what) do { \
            CHECK(hv_vcpu_write_fpstate(t.vcpu, bad, sizeof bad) == HV_BAD_ARGUMENT, "fpu: " what " is refused"); \
            memcpy(bad, area, sizeof bad); } while (0)
        memcpy(bad, area, sizeof bad);
        *(uint64_t *)(bad + 512) |= 1ull << 62;  REFUSED("state for a feature the host lacks");
        *(uint64_t *)(bad + 520) = 1ull << 63;   REFUSED("the compacted format");
        bad[540] = 1;                            REFUSED("a non-zero reserved header byte");
        *(uint32_t *)(bad + 24) = 0xffffffff;    REFUSED("an MXCSR with reserved bits");
        CHECK(hv_vcpu_write_fpstate(t.vcpu, bad, 256) == HV_BAD_ARGUMENT
              && hv_vcpu_write_fpstate(t.vcpu, bad, 8192) == HV_BAD_ARGUMENT
              && hv_vcpu_read_fpstate(t.vcpu, bad, 256) == HV_BAD_ARGUMENT,
              "fpu: a buffer that is too small or too large is refused");
        memset(bad, 0, sizeof bad);
        CHECK(OK(hv_vcpu_read_fpstate(t.vcpu, bad, sizeof bad)) && !memcmp(bad + XMM(5), five, 16),
              "fpu: refused writes changed nothing");
        if (hvf_raw_caps && OK(hvf_raw_caps(&caps))) hostx = caps.xcr0;
        CHECK(OK(hv_vcpu_write_register(t.vcpu, HV_X86_XCR0, 3))
              && OK(hv_vcpu_read_register(t.vcpu, HV_X86_XCR0, &v)) && v == 3, "fpu: XCR0 = 3 reads back");
        if (hostx & 4)
            CHECK(OK(hv_vcpu_write_register(t.vcpu, HV_X86_XCR0, 7))
                  && OK(hv_vcpu_read_register(t.vcpu, HV_X86_XCR0, &v)) && v == 7, "fpu: XCR0 = 7 reads back");
        CHECK(!OK(hv_vcpu_write_register(t.vcpu, HV_X86_XCR0, 0))
              && !OK(hv_vcpu_write_register(t.vcpu, HV_X86_XCR0, 6))
              && !OK(hv_vcpu_write_register(t.vcpu, HV_X86_XCR0, 5))
              && !OK(hv_vcpu_write_register(t.vcpu, HV_X86_XCR0, 1ull << 62)),
              "fpu: an XCR0 the CPU would fault on is refused");
        /* The guest still runs with the widest XCR0 the host has. */
        hv_vcpu_write_register(t.vcpu, HV_X86_RIP, CODE + 8);
        CHECK((run_to_exit(t.vcpu) & 0x8000ffff) == 12, "fpu: the guest runs with that XCR0");
    }
    testvm_close(&t);
}

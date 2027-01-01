# HYPERVISOR.md

Backporting a Hypervisor.framework-compatible `-accel hvf` provider to OS X 10.9
Mavericks, so that stock QEMU (and other HVF consumers) get near-native x86
virtualization on an unpatchable 2013 OS.

## Goal

Give a Mavericks host a working `hvf` accelerator that **stock QEMU 11 already
knows how to link against**, without patching QEMU and without Apple's
Hypervisor.framework (which does not exist below 10.10). The novelty lives
*underneath* the interface QEMU expects, not in QEMU itself. This is
general-purpose: it accelerates any x86 guest (Linux, the BSDs, Windows), not
just macOS guests.

## Why the obvious routes don't work

- **Backport Apple's Hypervisor.framework binaries.** Dead on arrival. HVF is
  not a self-contained kext: the framework dylib forwards to XNU via *machdep
  syscalls* (`%RAX = 0x3000000` for `hv_vm_*`, `0x3000001` for `hv_vcpu_*`), and
  the syscall dispatch + trap-table scaffolding (`hv_set_traps`, the
  `hv_vmx_vcpu_t::get_traps` machinery) lives in the **kernel binary** that Apple
  shipped starting in 10.10. Mavericks' XNU has none of that routing. Copying the
  dylib/kext hits missing kernel entry points.

- **Backport the XNU kernel side.** Would mean building and booting a custom XNU
  on 10.9 with a major subsystem merged across a kernel-version boundary. Research
  project, not a component.

- **Reuse Intel HAXM as the VT-x engine under an HVF-shaped shim.** Blocked twice
  over:
  - QEMU **removed** the `hax` accelerator before v8.2 (deprecated 8.0, code
    deleted June 2023). QEMU 11 has no `hax` backend. What QEMU 11 *knows* is
    `hvf`, `kvm`, `whpx`, `tcg`.
  - HAXM exposes a **cooked, KVM-like `vcpu_state`** and hides the VMCS. QEMU's
    HVF backend does **raw** `hv_vmx_vcpu_read/write_vmcs`. A shim translating raw
    VMCS ops onto HAXM's hidden-VMCS interface has nowhere to route the fields
    HAXM doesn't surface. The hard 20% is impossible, not just hard.
  - HAXM is archived (read-only since Jan 2023) and flagged by Intel with "known
    security escapes." Useful as *reference reading*, not as a dependency.

## The route that actually fits

Reimplement, for 10.9, only the slice of HVF that QEMU exercises — but expose it
through an interface **we** define, bypassing Apple's XNU syscall convention
entirely.

1. **A VT-x/EPT kext for the 10.9 kernel.** Does the real ring-0 work: `VMXON`,
   VMCS alloc/load, EPT nested paging, the VM-entry/exit loop, MSR handling.
   Exposes itself to userspace via its own ioctl interface (not Apple's machdep
   syscall numbers). This is the bulk of the effort and the real risk.

2. **A shim `Hypervisor.framework` dylib** exporting exactly the `hv_*` /
   `hv_vmx_*` symbols QEMU 11's HVF backend imports, forwarding to the kext. This
   is tractable *because we control both sides*: the kext interface is designed to
   expose raw VMCS access, which is precisely what HVF's contract wants. The
   impedance mismatch that killed the HAXM route doesn't exist here.

   **Measured symbol surface** (2026-12-25: fetched QEMU master, `VERSION`
   11.2.50, `accel/hvf/` + `target/i386/hvf/`, and ran
   `grep -rhoE '\bhv_[a-z_0-9]+\(' accel target include | sort | uniq -c`).
   Twenty entry points, not a dozen:
   - `hv_vm_create`, `hv_vm_map`, `hv_vm_unmap`, `hv_vm_protect` (dirty logging)
   - `hv_vcpu_create` / `hv_vcpu_destroy`
   - `hv_vcpu_read_register` / `hv_vcpu_write_register` — the 16 GPRs, RIP,
     RFLAGS, plus `HV_X86_CR2`, `DR0`–`DR7`, `TPR`, `XCR0`
   - `hv_vmx_vcpu_read_vmcs` / `hv_vmx_vcpu_write_vmcs` (raw VMCS; 37 distinct
     fields, including one host field, `VMCS_HOST_FS_BASE`)
   - `hv_vcpu_run_until(fd, HV_DEADLINE_FOREVER)` — **called unconditionally**
     (`target/i386/hvf/hvf.c:1031`). Plain `hv_vcpu_run` is not called at all, and
     there is no `__MAC_10_16` gate left. The shim must export `hv_vcpu_run_until`.
   - `hv_vcpu_interrupt` — the vCPU kick (`hvf.c:223`)
   - `hv_vcpu_read_msr` / `hv_vcpu_write_msr`, `hv_vcpu_enable_native_msr`
   - `hv_vcpu_read_fpstate` / `hv_vcpu_write_fpstate`
   - `hv_vcpu_invalidate_tlb`, `hv_vcpu_get_exec_time`
   - `hv_vmx_read_capability` (`PINBASED`, `PROCBASED`, `PROCBASED2`, `ENTRY`).
     It must report what the kext supports, not the raw MSRs: QEMU turns on
     whatever the capability allows.

   The set is still closed and enumerable, but about a third of it (MSRs, FPU
   state, kick, protect) needs real kernel-side mechanism, not a forwarder.

   **The build finds HVF by framework, not by symbol.** `meson.build:914` uses
   `dependency('appleframeworks', modules: 'Hypervisor')`. The pkgsrc QEMU 11.1.3
   on this host reports only `tcg` under `-accel help`. So the shim ships as a
   real `Hypervisor.framework` bundle with headers. Whether meson will find one
   outside `/System/Library/Frameworks` is UNVERIFIED.

3. **QEMU sees stock `hvf`** and needs zero patches. That's the payoff and the
   correctness argument in one.

### Why this is "hard but bounded" rather than "from scratch"

The VMX/EPT core is not novel code — it's what every hypervisor implements, and
there are clean-licensed reference implementations. Confirmed this session:

- **Veertu `vdhh`** (Veertu Desktop Hosted Hypervisor,
  `github.com/veertuinc/vdhh`): **QEMU's own `target/i386/hvf/` backend is adapted
  from vdhh** (per QEMU's `target/i386/hvf/README.md`). This is the most valuable
  reference: vdhh was a *full desktop hypervisor*, so its lineage contains the
  VMX-handling logic itself — the very code that became QEMU's HVF consumer. The
  emulation helpers QEMU carries (`x86_emu`, `x86_decode`, `x86_mmu`, `x86_task`)
  descend from it. Reading vdhh shows both sides of the boundary we're splitting.
- **xhyve / HyperKit** (BSD-2-Clause): a second HVF *consumer*, not a donor for
  the kext. Measured 2026-12-25 on the local `xhyve` checkout (`dfbe09b`):
  `src/vmm/intel/` holds only `vmcs.c`, `vmx.c`, `vmx_msr.c`; there is no
  `ept.c`, and grep finds no `vmxon`, `vmx_enable` or `vmx_setup_host_state`.
  The port to HVF deleted the ring-0 half. Its `hv_*` usage (13 symbols) is a
  useful second check on the shim surface.
- **NetBSD NVMM** (BSD-2-Clause, `sys/dev/nvmm/x86/nvmm_x86_vmx.c`, 3961 lines,
  fetched 2026-12-25): **the donor for ring-0 mechanism.** Already kernel-mode,
  one file, and it has what xhyve lacks: `vmx_vmcs_enter`/`vmx_vmcs_leave`
  (VMCS ownership under preemption), `vmx_change_cpu`, `vmx_init_ctls` (true
  control MSRs), `vmx_suspend`/`vmx_resume`, host-state and FPU handling in
  `vmx_vcpu_run`. Two things it does not give us: EPT tables (it uses NetBSD's
  pmap, `pmap_ept_*`) and page allocation (`uvm_*`).
- **XNU's own VMX KPI.** `host_vmxon(boolean_t exclusive)` / `host_vmxoff()` are
  declared in `Kernel.framework/Headers/i386/vmx.h` and listed in the Mach KPI
  on 10.9.5 (measured with `nm`). The kernel does VMXON on every CPU and redoes
  it after sleep (`vmx_suspend`/`vmx_resume` are in `/mach_kernel`). Use it with
  `exclusive = FALSE`; Fusion's `com.vmware.kext.vmx86` is loaded on this host
  and would conflict with a hand-rolled VMXON.
- **HAXM's** and **VirtualBox's** Darwin kexts: reading only, for the parts that
  are Darwin-specific (pinning user memory, per-CPU calls). UNVERIFIED which
  versions built for 10.9.
- **pagetable.com `hvdos`**: minimal VMCS-field setup template showing what an
  HVF consumer expects.

Note the QEMU HVF backend does its *own* VMCS setup and a fair amount of x86
emulation in-tree (instruction decode, MMU, task-switch), calling HVF only for
GPRs, VMCS field access, MSR enable, capability reads, and run. That means the
kext's job is precisely the VMX/EPT *mechanism* (VMXON, VMCS load, EPT, entry/
exit) — QEMU supplies the *policy* on top. Clean division of labor, and it's why
the shim surface is as small as it is.

Mavericks predating strict kext-signing enforcement genuinely helps: loading an
unsigned kext is far easier on 10.9 than on 10.10+.

### The precedent gap (the honest risk)

VT-x from a third-party kext on pre-10.10 OS X is well precedented: Fusion does
it on this host today, and the kernel exports `host_vmxon` for exactly that. What
has no precedent is the *interface*: a kext that hands raw VMCS access to user
space under Apple's HVF contract, with QEMU's backend as the client. The risks
that follow from that:

- **Fidelity.** QEMU depends on HVF behavior Apple never documented: which VMCS
  fields are preset after `hv_vcpu_create`, which controls are forced or masked,
  what `hv_vmx_read_capability` hides. The fix is an oracle: run the same probe
  against Apple's real framework on an Ivy Bridge Mac booted into 10.10–10.15
  (the i7-3720QM qualifies) and diff.
- **Host state.** Bad guest state fails VM entry cleanly. Bad host state resets
  the machine with no panic log, or corrupts it quietly. Everything VM exit
  clobbers must be put back: GDTR/IDTR limits, LDTR, DR7, FPU/XSAVE and CR0.TS,
  and the syscall MSRs once native MSRs are enabled.
- **Safety of the interface.** Raw VMWRITE from user space is arbitrary ring-0
  code execution unless the kext whitelists fields and owns host state, EPTP and
  the bitmaps. That matters before any CI runner executes untrusted code.
- **Can QEMU 11 with `--enable-hvf` build on 10.9 at all?** Unmeasured, cheap to
  measure, and independent of the kext.

## Payoff: what a working `hvf` unlocks

The single primitive is: **fast hardware virtualization of x86 guests on the
10.9 host, from a kext we wrote and can audit.** Everything below is a consumer of that one artifact.

### Tier 1 — direct HVF consumers (each still needs its own 10.9 build)

- **QEMU `-accel hvf`** — near-native x86 guests: Linux, NetBSD and the other
  BSDs, Windows, illumos, Haiku. (NetBSD/amd64 here is the substrate for the
  smolBSD + quaude capability detailed below.)
- **HyperKit / xhyve** — lightweight headless Linux-VM substrate.
- **Lima / Podman machine / colima** — "Linux VM + dev/container env" tools;
  QEMU/vfkit consumers. Lima is the cleanest Unix-composable fit.

### Tier 2 — the largest indirect win: containers

A fast Linux VM means **every modern tool that ships as a Linux container runs on
the Mavericks host** (through the VM, at usable speed): current databases,
language runtimes newer than anything 10.9's clang will build, data/devops
tooling, LLM-serving stacks. This is the escape hatch from the "modern toolchain
won't build natively on 10.9" wall (the pkgsrc assembler / gcc10 struggles):
what won't build natively, run in a container instead.

### Tier 3 — CI runners (directly on-interest)

A self-hosted GitHub Actions runner on the Mavericks box could spin up Linux —
or via QEMU-hvf, NetBSD and other BSD — VMs per job at real speed. Turns the
oracle host into a viable substrate for the `vmactions` / `cross-platform-actions`
style of exotic-OS CI, instead of TCG's crawl.

## Concrete first proof-of-value: replace VMware Fusion in `mavericks-docker`

`schmonz/mavericks-docker` today = `docker` CLI on 10.9 → boot2docker (TinyCore)
Linux guest → **VMware Fusion 8**. The guest is architecturally mandatory
(containers need a Linux kernel; boot2docker *is* it) and HVF does **not** remove
it. What HVF removes is **Fusion** — the one un-auditable proprietary blob in an
otherwise from-source, pinned, gated stack.

- Fusion 8 (proprietary suite, `vmmon`/`vmnet` kexts, license, GUI puppeteering)
  → a hypervisor we control.
- Two swap options:
  - **QEMU `-accel hvf`** boots the existing boot2docker ISO directly. No
    HyperKit port needed; reuses the very accelerator the shim exists to provide.
    Collapses the chain to "shim + a QEMU invocation." Preferred if the shim is
    being built anyway.
  - **HyperKit** — leaner for the pure-container case, but a second 10.9 port.
- Either fits the repo's existing `components/` + CMake-gate structure as a new
  pinned, from-source component.

This is the bounded, testable win that justifies the kext work in a way "faster
VMs someday" does not.

## Second payoff: quaude in a fast NetBSD microVM (smolBSD) on the oracle host

The most *on-stack* capability. Chain:

**HVF → fast NetBSD/amd64 guest under `qemu -accel hvf` → smolBSD microVM →
runs `quaude` natively → a daily-drive Claude Code on the Mavericks oracle box.**

Why each link holds:

- **smolBSD rides qemu-hvf: confirmed-supported.** smolBSD (NetBSDfr / iMil's
  microVM toolkit atop the `netbsd-MICROVM` kernel) **explicitly lists macOS as a
  host** for creating/running its microVMs, requiring a machine with Intel VT-x or
  AMD-V running NetBSD, Linux, or macOS. On macOS the only VT-x route for QEMU is
  HVF (no KVM; HAXM dead) — so "smolBSD on macOS" *is* "smolBSD on qemu-hvf." The
  HVF backport extends that already-supported path down to 10.9.
- **Guest run speed: HVF's core deliverable.** Near-native VT-x execution of the
  NetBSD/amd64 guest. This is the daily-drive requirement, and it's exactly what
  the accelerator provides.
- **quaude runtime: already solved, and by a mechanism we understand.**
  `schmonz/clode` re-bases Claude Code off Bun/Node onto **txiki.js/QuickJS**,
  fusing the Claude Code bundle (compiled to QuickJS bytecode) + a node-compat
  runtime into one native executable, `quaude`, needing no Node/npm on disk. It
  explicitly targets NetBSD/amd64 (asset floor `netbsd9.4-amd64`). **This
  dissolves the Bun-on-NetBSD wall entirely** — that wall is the whole problem
  clode exists to solve. quaude is QuickJS, not Bun; it runs in the guest with no
  portability layer.

Machine-type nuance (affects boot snappiness, not daily usability):

- **Guaranteed path:** `q35`/`pc` machine + `-accel hvf` + a normal NetBSD/amd64
  kernel. Near-native *run* speed; ordinary boot time. Sufficient for a
  daily-driver you boot occasionally and work in.
- **Unverified upside:** the `netbsd-MICROVM` kernel + QEMU `microvm` machine type
  + PVH direct-kernel boot (the ~10ms-boot, no-PCI/no-ACPI party trick). This is a
  *machine model* independent of the accelerator, so it *should* compose with HVF
  — but every smolBSD demo exercises it under KVM/NVMM, and I have **not** verified
  `microvm`/PVH works under the `hvf` accelerator specifically. Treat as bonus,
  not requirement. (MICROVM is upstreamed into NetBSD 11.)

Honest feature floor: quaude runs *core* Claude Code minus the Bun-native extras
its README lists as stubbed/missing — image/sharp, audio capture, computer-use,
SQLite-backed bits, MSAL, runtime TypeScript. For a coding agent in a NetBSD
microVM that residual set is the part you want and the omissions are irrelevant in
that context. State the capability as "core quaude," not "all of Claude Code."

Why this entry matters more than the container one for *this* stack: it's NetBSD
(pkgsrc + BSD expertise apply inside the guest), it reuses the clode/QuickJS-NG
work already in flight, it ties to the NetBSDfr/iMil community connection, and the
guest doubles as a native-speed NetBSD dev environment on the oracle host
independent of quaude (Consommé compat testing, pkgsrc builds that won't run on
Mavericks natively). It is the most "you"-shaped demonstration of the HVF payoff.

## What HVF does NOT unlock (boundary, to avoid overclaiming)

- **Native macOS tooling wanting a newer OS** (modern Xcode/Homebrew, 10.13+
  APIs). Domain of the Wowfunhappy Mach-O wrapper + avxemu, not virtualization.
- **New macOS *guest* versions.** HVF makes 10.6–10.8 Intel guests *faster*; it
  doesn't make later macOS bootable under the VMM.
  (Questioned 2026-12-26: QEMU boots modern macOS on other hosts, so the
  limit here is likely the CPU, not the VMM. Ivy Bridge lacks AVX2. See the
  Sequoia spike in `.superpowers/QUEUE.md` and roadmap item 10.)
- **ARM / Apple Silicon guests.** x86 host, x86 HVF. ARM guests only under slow
  TCG; arm64 macOS guests categorically off the table.
- **AVX-dependent *native* Mavericks binaries.** avxemu's job; a VM doesn't help
  native code.
- **Modern VM-manager GUIs (UTM, etc.).** UTM is not a hypervisor — it's a
  SwiftUI / Mac Catalyst frontend over QEMU (and, on Apple Silicon,
  Virtualization.framework). Two independent blockers on 10.9: (a) its UI stack
  (SwiftUI/Catalyst) hard-requires macOS 11+ and can't be backported — the same
  native-GUI-modernity wall as the Xcode/Homebrew row; (b) its acceleration value
  is *upstream* of it — the QEMU+HVF engine is exactly what this project already
  provides directly, so "porting UTM" adds a non-portable GUI on top of an engine
  you already have. Note also that UTM's HVF-accelerated fast path is the
  aarch64 / Virtualization.framework route on Apple Silicon, not raw Intel
  Hypervisor.framework — not the interface being shimmed here. **The 10.9-viable
  analogue is a thin AppKit (not SwiftUI) wrapper over the QEMU-hvf invocations**,
  in the ClassicMac / Retro68 `LaunchAPPL` mold (pluggable backend + uniform
  Mac-native front-end). That wrapper is buildable on Mavericks; UTM itself is
  not.

## Dependency chain (effort shape)

1. **Backport HVF to 10.9** (kext + shim) — the wall. Weeks–months, ring-0,
   panic-debugged. Everything else is downstream.
2. Consumers (QEMU-hvf / HyperKit / Lima) — each a build-on-10.9 port, but all
   *consumers* of the one shim. A faithful shim makes them "just another HVF
   client."
3. Guest images / boot2docker ISO — already from-source in `mavericks-docker`.
4. CLIs / higher tooling — unchanged; they talk to the daemon in the guest.

Gating question for the whole edifice: **does step 1 work?**

**Answer so far (2026-12-27): yes, under nested VT-x and on one real Mac.**
Unpatched QEMU 11.1.4 with `-accel hvf` runs Alpine's workloads on a
MacBookPro10,1. See "Metal check 1" under "Open items".

## Roadmap after the walking skeleton (maintainer's order, 2026-12-26)

Each numbered item is its own design and plan, brainstormed when its turn
comes. Later items are queued in `.superpowers/QUEUE.md`.

1. **Slice 2:** QEMU boots Linux to a serial shell, one vCPU, in the dev guest
   (spec and plan dated 2026-12-26).
2. **Useful guest** (slice 3; spec and plan dated 2026-12-26): disk and
   network. Results under "Open items". Networking is QEMU's user-mode stack at
   first; see "Networking" below.
3. **Metal check 1**: on a MacBookPro10,1 first, with the Apple-HVF oracle
   there. The MacPro6,1 waits until just before the first Mavergreen release
   (maintainer, 2026-12-27).
4. **NetBSD accelerated guest**, the early payoff; quaude running in it is the
   demonstration. One vCPU and modest speed are enough.
5. **Speed** (keeping the VMCS loaded, VMRESUME), then **metal check 2**.
6. **Several vCPUs**, then **metal check 3**.
7. **Docker on our HVF**, replacing Fusion under `mavericks-docker`: the
   general-purpose, proven milestone.
8. **Packer and Vagrant products** for Mavericks hosts.
9. **Mavericks-hosted Mavericks VMs**, alongside the Linux-hosted infra.
10. **Modern x86 macOS guests** beyond what Fusion 8 can run.

Items 9 and 10 extend `packer-plugin-macosx`; they do not start over. That
plugin already builds Mavericks, Snow Leopard and Mojave boxes for QEMU, with
its boot gate, host profiles, decisions and open questions written down
(`mavergreen-packer-plugin-macosx`: `README.md`, `docs/host-profile.md`,
`docs/decisions/`, `docs/open-questions.md`, `docs/prior-art.md`). The work
here is a Mavericks host platform for it, with `-accel hvf` where it uses KVM.

Unplaced: shipping the kext and framework as a Mavergreen `.pkg`; a vmnet for
Mavericks.

### Networking on a 10.9 host

- `vmnet.framework` is 10.10 and later (Apple's documentation lists macOS
  10.10+), so QEMU's `vmnet-*` backends are unavailable on 10.9.
- No reimplementation or backport of vmnet for 10.9 was found (two web
  searches, 2026-12-26; not exhaustive).
- Available now: QEMU user-mode networking with port forwards.
- Available with a dependency: a tap device. AquaTransport already installs
  tuntaposx's `tap.pkg` (`packaging/tap.pkg`; its AirDrop helper uses
  `/dev/tap0`), so a product here can require AquaTransport's tap rather than
  ship its own. It installs tap only, not tun. UNVERIFIED: QEMU's `-netdev
  tap` against tuntaposx on 10.9, and sharing the tap devices with
  AquaTransport's helper.

## Relation to NVMM, and the alternatives set aside

Decided 2026-12-25; see the measurements under "reference implementations".

- **HVF cannot sit on top of NVMM.** NVMM's interface is cooked: state goes in
  and out as `NVMM_X64_STATE_*` groups, and exits arrive as `NVMM_VCPU_EXIT_*`
  (MEMORY, IO, RDMSR, WRMSR, HALTED, CPUID, …) after the kernel has handled CR
  access, XSETBV and exception exits itself and chosen the VMCS controls. QEMU's
  HVF backend reads raw exit reason, qualification, instruction length and
  IDT-vectoring fields and writes the controls. Guest-state fields would map;
  controls and raw exit data would have to be faked. Same mismatch that ruled
  out HAXM.
- **NVMM can sit on top of HVF.** Raw is a superset of cooked; a `libnvmm`-shaped
  layer over `hv_*` is what xhyve and QEMU's HVF backend each already do in
  user space. So the raw-VMCS kext is the right bottom layer, and it leaves room
  for an NVMM front-end later.
- **So: neither stacked on the other. One kext core, mechanism taken from
  NVMM's VMX backend, HVF-shaped raw interface on top.** NVMM's in-kernel exit
  handlers (`vmx_exit_*`, `vmx_inkernel_*`) are policy and get dropped; in HVF
  the client owns that.
- **Port NVMM whole and use QEMU's `-accel nvmm`** (it is upstream:
  `target/i386/nvmm/`, enabled only for `host_os == 'netbsd'` at
  `meson.build:927`). Less kernel design and no fidelity problem, but it needs a
  QEMU patch, serves no other HVF consumer, and still needs the same Darwin
  porting of memory and CPU glue. Kept as the fallback if HVF fidelity proves
  intractable. Effort UNVERIFIED.
- **VirtualBox 5.1.x for the `mavericks-docker` Fusion swap.** Open source, own
  VT-x kext, and boot2docker's original substrate. If it runs on 10.9
  (UNVERIFIED, from memory) it delivers that one payoff with no kernel work. It
  does nothing for modern QEMU or other HVF consumers.

## Open items to verify before committing code

- **RESOLVED (corrected 2026-12-25) — Exact `hv_*` surface.** Measured from QEMU
  master: 20 entry points, closed set, listed above. `hv_vcpu_run_until` is
  required, not skippable.
- **RESOLVED (corrected 2026-12-25) — reference implementations.** NVMM for
  ring-0 mechanism, `host_vmxon` for VMXON, xhyve and QEMU as consumers, `vdhh`
  as QEMU's lineage. xhyve is not a donor.
- **RESOLVED 2026-12-26 — QEMU 11 `--enable-hvf` builds and links on 10.9
  against the stub framework, with no QEMU source patch for HVF.** Measured on
  the MacPro6,1 (10.9.5) with pkgsrc `emulators/qemu` 11.1.4 and its gcc 10.5,
  the stub `Hypervisor.framework` copied to `/Library/Frameworks`:
  - `env CONFIGURE_ARGS=--enable-hvf bmake WRKOBJDIR=/private/var/tmp/hvf-qemu-obj configure`
    printed `Run-time dependency appleframeworks found: YES (Hypervisor)` and
    `HVF support : YES`. No `-F` flag was needed, for meson, clang or gcc.
  - First compile failed on six names QEMU takes from Apple's headers and does
    not define itself: `HV_DENIED`, `VMX_REASON_VMCALL`, `CPU_BASED_TSC_OFFSET`,
    `CPU_BASED2_RDTSCP`, `CPU_BASED2_INVPCID`, `CPU_BASED2_XSAVES_XRSTORS`.
    Added to the shim's `hv.h` and `hv_vmx.h`; nothing else was missing.
  - `ninja qemu-system-x86_64` then exited 0. `nm -u qemu-system-x86_64 | grep _hv_`
    lists 20 symbols; `comm -23` against the shim's exports prints nothing.
    `qemu-system-x86_64 -accel help` prints `tcg` and `hvf`.
    `-accel hvf` with no kext stops at
    `Error: ret = HV_NO_DEVICE (0xfae94006, at ../accel/hvf/hvf-all.c:221)`.
  - Not HVF: the same tree fails on this host without `-Wa,-q`, because gcc
    hands AVX, `pclmulqdq` and `xgetbv` to the old system assembler
    (`no such instruction`). `as -q` (clang's assembler) accepts them. The
    build above appended `-Wa,-q` in its private compiler-wrapper config. The
    installed 11.1.3nb4 was built some other way; that is a pkgsrc matter.
  - The stub was removed from `/Library/Frameworks` afterwards, so an ordinary
    QEMU rebuild does not pick up HVF by accident (meson enables it on sight).
- **Apple HVF on the same i7-3720QM, 2026-12-27.** On Catalina
  (`sw_vers` reported 10.15.8, 19H2036), the unsigned Mavericks probe ran
  as a regular user. `DYLD_PRINT_LIBRARIES=1 ./probe --oracle --fresh-dump`
  showed the framework under `/System/Library/Frameworks`. The first dump
  and 100 more were byte-identical. Compare
  `diff -u probe/dumps/ivy-bridge-{hvf-10.9.5,apple-19H2036}.txt`.
  The Mavericks file is the cap and vmcs lines from laptop rung 1.
  - Four of five capability values differ. Only ENTRY matches. Seven of
    60 VMCS fields differ. Our fresh reads were all zero. Apple's five
    controls, CR0 mask and guest IA32_DEBUGCTL were nonzero. Secondary
    controls read 0xa2, including unrestricted guest (bit 7).
  - **The full comparison did not pass.** Both `./probe --oracle` and
    `./probe --oracle 100` hit the 60 s alarm in the first iteration.
    The latter reported failed checks for the host-field readback and CR1,
    then accepted the unaligned mapping. Both subsequent mappings at the
    same guest address failed. The first exit check failed and the last
    completed step was advancing RIP. Those checks share state, so the
    failures need not be independent. `--oracle --only prot32` failed
    three checks and `--oracle --only regs` failed six.
  - A separate diagnostic used `testvm_open`, `guest_state_real` and the
    skeleton guest at 0x1000 with a single aligned mapping. In 100 fresh
    processes per case, `./check 0` (one `hv_vcpu_run`) returned success
    with exit 48 at GPA 0x1000 in all 100. `./check 0 until` (one
    `hv_vcpu_run_until` with the forever deadline) reached CPUID, exit 10,
    in all 100. This does not establish why the full probe stopped.
  - `./check 3` ran a two-byte spin loop with an absolute deadline
    10,000,000 Mach ticks ahead. All 100 calls returned success with
    exit 52 after 10.001–10.018 ms. `./check 2` with deadline zero also
    returned success with exit 52. The diagnostic initialized its own
    timebase. The shim's finite-deadline behavior differs (see below).
- **RESOLVED 2026-12-26 — Fusion 8.5.10 exposes VMX, EPT and unrestricted
  guest to a 10.9 guest with `vhv.enable = "TRUE"`.** Measured in the `hvfdev`
  guest (10.9.5 13F34, built by `tools/devvm.sh`):
  `sysctl machdep.cpu.features | tr ' ' '\n' | grep -x -E 'VMX|VMM'` prints
  `VMX` and `VMM`. With the kext loaded there, `host_vmxon(FALSE)` returns
  `VMX_OK`, and the probe's assertions "PINBASED cap comes from hardware" and
  "EPT and unrestricted guest are available" (secondary-control allowed-1 bits
  1 and 7, MSR `0x48b`) pass. VMCLEAR, VMPTRLD, VMPTRST, VMREAD and VMWRITE on
  a kext-allocated VMCS work there too.
- **PARTLY RESOLVED 2026-12-26 — step 1 works under nested VT-x.**
  See the separate laptop and Apple results. Measured in the `hvfdev` guest (10.9.5
  13F34, 2 vCPUs, Fusion 8.5.10 on the MacPro6,1), first at commit `bfee79a`
  plus the probe's repeat loop:
  - `tools/guesttest.sh test HVF_VMX_IMPL=real` prints `ALL PASS`. The guest
    page holds `cpuid; hlt; inc %bx; hlt` at GPA 0x1000, entered in real mode
    through EPT with unrestricted guest. Observed: exit reason 10 with RIP
    0x1000 and instruction length 2; reason 12 at RIP 0x1002; reason 12 at RIP
    0x1004 with RBX one higher than the probe set it.
  - With one `yes > /dev/null` per guest vCPU running,
    `sudo ./probe/hvf_probe 10000` twice in a row: `ALL PASS (10000
    iterations)` both times (47 s and 41 s). Each iteration creates the VM,
    maps a page, enters three times with a `sched_yield()` between, and
    destroys it. `sudo dmesg | grep -c hvf:` was 51 before and after (load and
    unload lines only). `zprint` sizes for `vm.pages`, `kalloc.64`,
    `kalloc.128`, `kalloc.4096`, `kalloc.8192` and `kalloc.large` were
    identical before and after; `kalloc.256` went from 860K to 864K after the
    first pass and stayed there.
  - `hvf_probe --dump` from that guest is saved as
    `probe/dumps/fusion-8.5.10-guest-10.9.5.txt`: the five capability values
    as the kext reports them and every VMCS field the probe writes, read from
    a fresh vcpu. It is one side of the oracle diff.
  - After a fresh-context review the kext compares 26 items of host state
    (descriptor tables, selectors, CR0/CR3/CR4, DR7, EFER, FS/GS/KERNEL_GS
    base, SYSENTER, STAR, LSTAR, DEBUGCTL) before entry and after its
    restores, and stops entering if any differ. Rerun with that check:
    `ALL PASS`, then `ALL PASS (10000 iterations)` under load, with no
    `hvf:` line in `dmesg` other than load and unload.
  - Measured: deleting the `lidt` restore makes the check fire (the probe's
    run assertions fail), and the guest then stopped answering SSH within a
    minute and had to be reverted to a snapshot. So a missed restore is
    fatal even nested, and the check sees it first.
  - Measured: the host TSS descriptor limit in the guest is 0x67 (the kext
    refuses entry otherwise, and did not). A VM exit sets the TR limit to
    0x67 and the kext does not reload TR. UNVERIFIED on the MacPro.
  - UNVERIFIED on real hardware. Nested VT-x is emulated by Fusion, which may
    accept host state a real CPU rejects, and the guest has 2 CPUs where the
    MacPro has 12. No `HVF_VMX_IMPL=real` kext has been loaded on the host.
  - UNVERIFIED: behaviour of a caller whose FS or GS selector carries RPL or
    TI bits (the kext refuses such a caller; the 64-bit probe was never
    refused), a host NMI arriving while the guest runs, and `vmx86` holding a
    current VMCS on the same CPU at the time of entry.
- **RESOLVED 2026-12-26 — what Fusion 8.5.10's virtual VT-x offers a 10.9
  guest, beyond the skeleton's needs.** `sudo ./probe/hvf_probe --rawcaps` in
  the `hvfdev` guest (raw capability MSRs 0x480–0x491 via a read-only ioctl;
  full output in `probe/dumps/fusion-8.5.10-guest-10.9.5-rawcaps.txt`):
  present are MSR bitmaps, TPR shadow, TSC offsetting, virtual NMIs, RDTSCP,
  unrestricted guest, INVEPT, execute-only EPT, the three EFER controls,
  XSAVE and AVX, with XCR0 = 7. **Missing: the VMX preemption timer.** So in
  the dev guest a running vcpu cannot be stopped by a timer the kext arms; it
  needs an interrupt from outside. UNVERIFIED on the MacPro (Ivy Bridge has
  the preemption timer according to Intel's documentation; not measured).
- **Stopping a running vcpu (`hv_vcpu_interrupt`). MEASURED in the dev guest
  (2 vCPUs, Fusion 8.5.10), 2026-12-26.** Mechanism: a per-vcpu flag the kext
  checks with interrupts off before every entry; no timer, no IPI of the
  kext's own, no signal sent by the framework. A vcpu already in the guest
  comes out at that CPU's next host interrupt, sees the flag, and returns.
  `sudo ./probe/hvf_probe`, a guest spinning in `jmp .`, kick from a second
  thread after 50 ms: worst of 10 from the kick to the return of
  `hv_vcpu_run_until` was 0.127 ms; with `pthread_kill(SIGUSR1)` on the vcpu's
  thread as well, 0.115 ms. So the signal bought nothing measurable here.
  UNVERIFIED: why the unsignalled case is that fast (a scheduler interrupt on
  the kicker's wake-up is the guess), and the worst case on a machine with
  more idle cores, which the reasoning bounds only by the host's timer period.
  QEMU signals the vcpu thread itself before calling `hv_vcpu_interrupt`.
  A kick that arrives before the run is reported as exit reason 1 without
  entering the guest; an event that was due for injection is then reported as
  cut short (IDT-vectoring information) and withdrawn, as the CPU itself
  would have done had the interrupt landed on the entry.
- **QEMU 11.1.4 `-accel hvf` runs SeaBIOS under our kext and framework.
  MEASURED in the dev guest, 2026-12-26.** `tests/qemu-banner.sh hvf`, which
  runs `qemu-system-x86_64 -L . -accel hvf -machine pc -m 64 -smp 1 -display
  none -serial none -monitor none -chardev stdio,id=dbg -device
  isa-debugcon,iobase=0x402,chardev=dbg -bios bios-256k.bin`, printed
  `SeaBIOS (version rel-1.17.0-0-gb52ca86e094d-prebuilt.qemu.org)` five times
  out of five. SeaBIOS writes to debug port 0x402, not the serial port. QEMU
  is unpatched. What it needed that the design had not listed:
  - `HV_X86_DR4` and `HV_X86_DR5` must be writable. QEMU stores both and
    aborts, with no message, if any register write fails.
  - "Unrestricted guest" must be on without being asked for. QEMU starts its
    vcpu in real mode and never requests that control; without it every entry
    fails with exit reason 0x80000021. Apple's fresh VMCS on the laptop
    also has this bit set (see the Catalina dump above).
  - All of extended state and XCR0 before the first entry
    (`hv_vcpu_write_fpstate` with a 4096-byte area).
- **Linux boots to a serial shell under QEMU `-accel hvf` on our kext.
  MEASURED in the dev guest, 2026-12-26.** `tests/qemu-linux.sh 20`: 20 of 20
  boots reached the shell and answered two commands, 21 to 29 s each; kernel
  zones the same before and after, wired pages 77048 and 76903, no kext
  warnings. Unpatched QEMU 11.1.4; one vCPU, 256 MiB:
  `qemu-system-x86_64 -L . -accel hvf -machine pc -cpu host -m 256 -smp 1
  -display none -monitor none -serial stdio -no-reboot -kernel vmlinuz-virt
  -initrd initramfs-virt -append "console=ttyS0 rdinit=/bin/sh"`.
  Kernel 7.3.9-0-virt from Alpine 3.25.1 netboot; SHA-256 of `vmlinuz-virt`
  e0d2b6564c86a6979191387635e362b980ae948046dc0e4c85112064245adea2, of
  `initramfs-virt` 229a8c43670fb2bebcfa8d8970cd91db64475b96ac00e7b949f6b681ff61c878
  (`tools/fetch-linux.sh`). The boot needed nothing beyond what the firmware
  banner and the probe tests had already required.
  - **It is slower than QEMU without the kext**: the same boot with `-accel
    tcg` (`-cpu max`) took 12 to 13 s. A 3-second `dtrace` sample of one boot
    counted 7634 vcpu runs and, beside them, 192997 VMCS reads, 120126
    register reads, 104721 register writes and 15719 VMCS writes: about 57
    system calls per run. Each VMCS access loads and clears the VMCS. That is
    the speed slice's first target.
  - **The guest cannot calibrate its TSC**: `tsc: Unable to calibrate against
    PIT`, `Marking TSC unstable due to could not calculate TSC khz`; Linux
    then uses another clock. Likely the slow port I/O (UNVERIFIED). To
    settle before any endurance test of the guest's clock.
- **Guest memory. MEASURED in the dev guest, 2026-12-26.** Mapping wires the
  client's pages for as long as they are mapped; a probe iteration that maps,
  uses, partly unmaps and releases 256 MiB takes about 0.3 s (300 iterations
  in 96 to 110 s under load). An unmap of one page out of a 256 MiB range
  under a running vcpu returned the run 29 to 40 ms after the call began,
  nearly all of it re-wiring the rest of the range. Leaving out the INVEPT
  before entry changed no test result under Fusion (`ALL PASS` with it
  removed), so no test here proves the INVEPT is needed; UNVERIFIED on metal.
  Under load (`yes` on both guest CPUs) the kick latency above rises to as
  much as 36 ms without a signal and 44 ms with one, worst of 10.
- **`hv_vcpu_run_until` goes back into the guest after host-interrupt exits**:
  up to 64 times in the kernel with interrupts on in between, then through
  user space, so signals arrive. It returns for a kick, for any other exit,
  and for a host interrupt that cut short the delivery of a guest event (the
  client re-injects, as with `hv_vcpu_run`). `SIGKILL` of a process whose vcpu
  was spinning (`tests/kill-running.sh`): gone within 2 s, wired pages back
  (65617 before, 65913 spinning, 65612 after), kext unloads. The shim
  checks finite deadlines after a host interrupt and exposes exit reason 1
  on expiry. Catalina returned 52 on the spinning guest above.
- **Slice 2 under stress. MEASURED in the dev guest, 2026-12-26.**
  - `tests/qemu-kill.sh`: QEMU killed with `SIGKILL` 3, 8 and 15 s into a
    boot; each time the kext unloaded and reloaded and the next boot reached
    the shell. `tests/unload-busy.sh` and `tests/kill-running.sh` pass, and
    the mock kext prints `ALL PASS`.
  - With one `yes` per guest CPU, `tests/fpu-soak.sh 10000`: `ALL PASS (10000
    iterations, memory test on every tenth)` in 35 min 39 s, at commit
    `6524df0`. Another process repeated a floating-point computation
    throughout: 4599 times, 0 wrong. No kext warnings; 66041 pages wired
    afterwards.
  - Time limits in the probe are strict on a single run and 2 s when it
    iterates. With no VM running, a plain spinning thread in this guest lost
    the CPU for up to 330.7 ms under that load, and 230.1 ms without it.
  - Restores seen to matter, by leaving each out: DR0, KERNEL_GS base, LSTAR,
    extended state and CR0.TS each made the kext's own check fire.
  - After a `fork()` with guest memory mapped, client and guest still see each
    other's writes while the child lives (probe, `mem: after a fork ...`).
  - A client whose entries all fail logs at most one line a second: 500 failed
    entries logged 364 lines before, 1 now (`tests/log-flood.sh`).
  - Neither VM entry nor VM exit changes CR0.CD and NW, so a guest could turn
    the host's caches off: with the client's CR0 mask at 0, `host CR0 was
    0x80010033 before VM entry and 0xc0010033 after`. The kext now owns both
    bits. QEMU's own mask covers them (`target/i386/hvf/vmx.h`).
- **Slice 3, a useful guest. MEASURED in the dev guest, 2026-12-26.** Alpine
  3.25.1 (512 MB, one vCPU, virtio disk and network, user-mode networking,
  `ssh` through a forwarded port) boots from its own disk under unpatched QEMU
  11.1.4 `-accel hvf` and gives the same results as under `-accel tcg`.
  - Commands: `tools/alpine-image.sh` builds the image from `alpine/pins`
    (SHA-256 of the ISO, the Lua source, the generated data);
    `tools/alpine.sh push`; `tests/alpine-work.sh hvf` compares each workload
    with `alpine/reference`, which was recorded under tcg. Five full passes in
    a row: `WORK PASS`. The image is pinned by `alpine/image` (`root.qcow2`
    SHA-256 f805ed7b340902a25dc26d0899e6d977703d5a6226d8d2e79961fc6553eb85e1)
    and `alpine/packages`; the runner refuses any other. Over the five passes 1,612,768 VM entries.
  - Seconds per workload, one pass each. tcg ran on the Mac Pro itself, hvf
    nested in the dev guest, so the ratio is not the accelerator's alone:

    | workload | tcg | hvf |
    |---|---|---|
    | login prompt | 120 | 23 |
    | disk-read (384 MiB) | 35 | 10 |
    | disk-write (128 MiB, read back) | 118 | 8 |
    | disk-reread (after a reboot) | 34 | 4 |
    | net-in (8 MiB) | 11 | 2 |
    | net-out (128 MiB) | 20 | 10 |
    | net-real (`apk add`) | 5 | 2 |
    | compile (Lua 5.4.9) | 622 | 43 |

    The compile took 43 to 73 s under hvf over six passes.
  - `tests/alpine-install.sh hvf`: Alpine's own unattended installer finished
    in 459 s (tcg 366 s) and installed the same 59 packages.
  - **The guest's clock** needs `tsc_early_khz=3500055`: Linux cannot measure
    the TSC here (above). With it the clocksource is `tsc` and drift against
    the dev guest over 6 minutes was 0.008 s. The number is the dev guest's
    `machdep.tsc.frequency`; the Mac Pro's own is 3500000000.
  - **`no_timer_check` is in the image.** Without it about 1 boot in 8 failed
    (`IO-APIC + timer doesn't work!`, or no ATA interrupts). `info lapic`
    showed the timer's vector 48 pending and nothing stuck in service, so no
    interrupt was lost. The check wants 4 ticks in 10 ms, and ticks come late
    on a busy host: 4 of 7 boots failed beside two busy processes, 0 of 7 with
    the argument. The dev guest's login screen saver had been taking 60 to 75%
    of a CPU; it is off now.
  - **Counters**: `sysctl kern.hvf` has entries, exits by reason, kicks, host
    checks, and how long interrupts were off around an entry (total, worst,
    and a histogram: under 0.1 ms, 0.1 to 1, 1 to 10, longer). Over the five
    passes 597 windows were longer than 1 ms (0.37 in 1000), 20 of them
    10 ms or more, the worst 20.9 ms. Another 20-minute run had 0.17 in 1000.
    The kext does the same bounded work every time, so Fusion taking the CPU
    away is the guess (UNVERIFIED; only metal can tell).
  - **No kernel memory is allocated while a guest runs**: `dtrace` over 100 s
    of compile, network and disk load saw 7,162,080 device ioctls from QEMU,
    147,167 vcpu runs, and no `kalloc` or `zalloc` inside them.
  - QEMU killed with `SIGKILL` while the guest wrote to its disk
    (`tests/alpine-kill.sh`): wired pages 77856 before, 214124 running, 77867
    after; the kext unloaded and loaded again; the next full pass matched.
    Five more kills ended between 77732 and 77786 pages.
  - `tests/fpu-soak.sh 10000` with one `yes` per guest CPU: `ALL PASS (10000
    iterations, memory test on every tenth)` in 63 min; beside it 9649
    floating-point computations, 0 wrong; 65909 pages wired afterwards.
  - One reading of wired pages can miss by itself (110 pages over a probe run,
    259 over a kill; ten probe runs and five kills afterwards showed no
    growth). `tools/wired.sh` measures again after a miss under 1000 pages,
    and fails on a third miss or a larger one.
  - `tests/endurance.sh start MINUTES` runs compile, network and disk loads
    and samples clocks, zones, counters and `ssh` answers; `report` judges
    them. **The four-hour run is OPEN.** 20 minutes: 79
    results right, 9 compiles, no two `ssh` probes failed. The condition that
    no kernel zone grows in every sample fails on some short runs
    (`kalloc.128` 8926 to 9023 elements in 6 minutes). Idle without QEMU the
    zones stay flat; under load the `dtrace` count above puts the growth
    outside our kext, and Sandbox's `smalloc` was one source of it.
  - Not shown: 10.9's stock `ssh` (6.2p2) logging in, since it offers only
    keys a current `sshd` refuses (the tests use the Mac Pro's 10.5p1); the
    installer without a package repository.
- **Metal check 1 on the laptop. MEASURED 2026-12-26 and 27** on a MacBookPro10,1
  (i7-3720QM, 4 cores, 8 threads, OS X 10.9.5) with `tools/metal.sh
  magical-mattress climb RUNG`, source `0d4ca680ad45`. The MacPro6,1 has not
  loaded the real kext yet.
  - No panic, no reset, no `hvf:` warning, no damage to the canary file, and no
    failure of the kext's own check of the host's state after each entry. Two
    rungs failed at first, both on faults in the test scripts.
  - 10,000 iterations of the probe idle and 10,000 beside 8 busy processes.
    Another process's floating point, checked all along: 0 results wrong.
  - Every VMCS field and capability in `--dump` is the same as in the Fusion
    guest. The CPU itself has more: the preemption timer, loading
    PERF_GLOBAL_CTRL, virtualized APIC accesses. The kext offers none of them.
  - **A non-canonical DR0 and a STAR with bits 31:0 set** do not fault on this
    CPU, neither in the guest (`--risky dr-guest`, `star-guest`) nor when the
    kext loads them (`dr-kext`, `star-kext`). The kext still refuses them from a
    client, unless the guest stored them there itself. A newer CPU may differ.
  - **Kick latency** was remeasured on December 29 (below). The earlier laptop figures
    used the helper introduced in `6524df0`. Clang's static analyzer
    reported “Branch condition evaluates to a garbage value” at the
    uninitialized timebase denominator in `probe/src/harness.c`. The
    Fusion measurements above predate that change. The kext measures
    interrupt-off windows separately.
  - **Interrupts off** around an entry: 0.056 ms at the longest.
  - **The host's XSAVE area** is 832 bytes of the 4096 the kext allows.
  - **Alpine** boots to a shell in 5 s (dev guest: 22 to 30), compiles in 17 s
    (38 to 68), installs in 65 s (327).
  - **TSC:** the guest cannot measure it here either. Without `tsc_early_khz` it
    gives up on the PIT, the HPET and the PM timer, and runs on `hpet`. With
    `machdep.tsc.frequency` / 1000 (2594089) it runs on `tsc-early`. The value
    belongs to the machine, not to the image: it goes in `~/metal/kargs` there.
  - **`no_timer_check` was not needed:** 10 of 10 boots without it idle, and 10
    of 10 beside 8 busy processes.
  - **Beside Fusion:** the probe 100 times and Alpine's workloads pass with
    Fusion's kexts loaded, with an idle Fusion VM, and with one whose two CPUs
    hashed without pause. That VM's own results: 1501 right, 0 wrong.
    On 2026-12-28, `tools/metal.sh magical-mattress climb 7a` and
    `climb 7b` passed again. The busy Fusion VM reported 1366 right,
    0 wrong via `python fser.py check` before an extra serial read timed out.
  - **Sleep and wake on 2026-12-27:** the kext went on without a reload, with no VM, with an
    idle Alpine and with a vcpu that spins through it (60 s each). The first
    `tools/metal.sh magical-mattress climb 7c` failed on wired pages
    (433567 to 444496). A repeat with an initial sleep before loading
    the kext passed (445393 to 444791). The cause of the first increase
    and how VMX resumes are UNVERIFIED.
  - **Idle guest wake failed twice on 2026-12-28.** With runner eea9ca9,
    `tools/metal.sh magical-mattress climb 7c` passed 100 probes and a
    full Alpine workload after waking with no VM. A new idle Alpine guest
    then failed to answer the first SSH command after sleep in both trials.
    On the second attempt `sysctl kern.hvf.entries` advanced from 105826
    to 301940 while waiting. A second connection with `ssh -vv` reached
    “Server accepts key” before cleanup closed it. No post-wake disk digest
    or spinning vCPU result on these attempts.
  - **The host TSC went backwards across sleep.** On 2026-12-28,
    `bash ~/metal/observe.sh` sampled RDTSC and `mach_absolute_time()`
    every 200 ms around `pmset relative wake 60` and `pmset sleepnow`.
    Alpine printed `/proc/uptime` and its clocksource to ttyS0 every 3 s.
    In `wake.Jamzr2`, RDTSC fell from 291227812485 to 1033936765 while
    Mach time advanced 200 ms. At 2594088978 Hz (`sysctl machdep.tsc.frequency`)
    that lost 111.87 s. The Mac woke at 14:43:32. Alpine on `tsc-early`
    still showed 29.72 s at 14:45:26 and reached 37.75 s by 14:45:30.
    SSH returned the reference disk hashes and the tail of a kernel trace.
    The delay fits waiting for the counter to catch up. The cause of the
    Linux trace remains UNVERIFIED.
  - With `bash ~/metal/observe.sh clocksource=hpet` (`wake.i0QapP`),
    RDTSC went backwards 119.35 s. Alpine used HPET and returned the
    reference disk hashes promptly, but dmesg timestamps reached
    18446743997 s. The extra serial logger changes the idle workload.
    Neither diagnostic counts as a passing sleep test.
  - **Guest RDTSC also went backwards.** `bash ~/metal/counter.sh`
    (counter.IBgmOi) kept one SSH connection open. A byte from the host
    triggered guest RDTSC, CLOCK_MONOTONIC and /proc/interrupts readings
    on ttyS0. Guest RDTSC fell from 40113554520351 before sleep to
    14810455642 after wake. On `tsc-early`, all 30 post-wake readings over
    148 s gave 30.750789646 s while local timer interrupts rose from 27733
    to 149701. A new SSH session returned no disk result. The vCPU and
    existing connection still made progress while guest time stood still.
  - `bash ~/metal/counter.sh clocksource=hpet` (counter.kEly1U) saw guest
    RDTSC fall from 491391269284 to 18713138441. CLOCK_MONOTONIC advanced
    from 60.188 to 65.395 s between the first two post-wake readings.
    The new SSH session returned both reference hashes, but dmesg again
    had timestamps over 18 billion seconds. Both trials used the LAPIC
    clock event device. The fix and repeat measurements follow below.
  - Two connections made at once through QEMU's user networking: one is
    sometimes dropped. Not seen in 8 rounds under `tcg` with no kext loaded, so
    timing is the guess (UNVERIFIED). `tools/alpine.sh` connects again.
  - **The four-hour run failed two memory checks.** On 2026-12-27,
    `tools/metal.sh magical-mattress climb 6c` reported 3761 correct results
    including 359 compiles, 240 successful probes, no guest or kext warnings
    and no interrupt-off window over 1 ms in 46,321,898 entries. After
    shutdown, wired pages were up from 420511 to 421984 (+1473, limit 200).
    Five zones grew at every sample (`kalloc.16`, `.64`, `.128`, `.256`
    and `.8192`).
  - Repeated `tools/metal.sh magical-mattress climb 6c` on 2026-12-28
    after the probe clock fix. The same five zones grew at every sample.
    Wired pages rose from 377759 to 380369 (+2610, limit 200). All 3777
    results were correct, including 359 compiles. All 240 connectivity
    probes passed. No guest or kext warnings and no interrupt-off window
    over 1 ms in 46,345,784 entries. With QEMU gone, `vm_stat` showed
    380446 wired pages before unloading the kext, 380434 just after,
    and 380079 five minutes later. A separate `sudo purge` left the
    reading at 380080. After the suite and Fusion checks, the first
    7c run began at 373672 pages. These host-wide counts leave ownership unresolved.
  - On the laptop, `ALPINE_KARGS="$(cat ~/metal/kargs)" sh tests/ioctl-alloc.sh`
    counted 2,739,247 QEMU ioctls including 46,720 vCPU runs in a separate
    minute of load. DTrace saw no `kalloc_canblock` or `zalloc_canblock`
    calls inside them. This leaves page wiring, work outside those calls
    and the rest of the four hours unaccounted for.
  - With the kext unloaded, a temporary copy of the endurance runner used
    `-accel tcg -cpu max` for 20 minutes, plus time to finish the last
    compile. `sh tests/endurance.sh report control.bUuAml` showed 22 correct
    results (2 compiles), 20 successful probes, no zone growing in every
    sample, and 486718 wired pages before vs. 479122 after. The control
    completed far less work. It leaves the four-hour increase unexplained.
  - Two separate runs of `sh tests/alpine-work.sh hvf boot disk-write net-out
    compile` passed. DTrace from before boot through shutdown counted 276
    page allocations and 276 frees in the kext on each run, and 25 pins and
    25 unpins totaling 2,717,659,136 bytes each way. On the second run,
    inside the kext's page and pin routines, DTrace counted 577 successful
    returns each from `IOGeneralMemoryDescriptor::prepare` and `complete`,
    with no failures. This covers those two short runs only.
  - **Four hours with DTrace, 2026-12-28.** `tools/metal.sh magical-mattress
    climb 6c` failed only on wired pages (485982 to 489132, +3150). All
    3633 results matched, including 351 compiles. All 240 probes passed.
    None of 12 zones grew at every sample. Both tracers were running
    before sample 0 and through the final wired reading. After tracing
    and kext unload, `vm_stat` showed 415199 pages. The latter reading
    includes the effects of removing both tracers.
  - During the idle baseline, `sudo dtrace -q -x dynvarsize=16m -s pins.d
    44713` in `~/metal/trace-full` targeted the endurance runner's exit.
    It counted 276 page allocations and 276 frees, 25 pins and 25 unpins
    totaling 2717659136 bytes each way, and 577 successful prepares and
    577 successful completes in the kext's memory routines. These calls
    balanced over the VM lifetime. The host-wide increase remains open.
  - `sudo dtrace -q -x dynvarsize=16m -s heap.d 44713 0xffffff7f80db1000
    0xb000` counted 16111355 requests for TSC offsetting. Its kextstat
    address filter missed known heap calls, so the four-hour heap count
    is unavailable. In a separate short `sh tests/alpine-work.sh hvf boot
    disk-write net-out compile` run, `sudo dtrace -q -s calls.d` in
    `~/metal/heap.CWYrh0` identified direct callers by stack instead.
    303 allocations and 303 frees had an HVF caller (270 EPT nodes,
    25 ranges, 7 ioctl buffers, 1 VM).
- **Wake fix, 2026-12-28 and 29** (source `3cf477842df0`, commit `fc2b17f`).
  [KVM's resume path](https://linux.googlesource.com/linux/kernel/git/torvalds/linux/%2B/6c790212c588fddeb0d852f2790840753bb604b1/arch/x86/kvm/x86.c#13053)
  adjusts offsets for a host counter that goes backwards. Here we compare
  host TSC with Mach time before entry and clock access. A loss of at
  least 1 ms goes into the VMCS offset once. The client still controls
  whether hardware offsetting is on. This does not attempt to synchronize
  multiple vCPUs or compensate for sub-millisecond jitter.
  - [Mavericks XNU's TSC conversion](https://raw.githubusercontent.com/apple-oss-distributions/xnu/xnu-2422.115.4/osfmk/i386/tsc.c)
    supplies the fixed-point factor. `nm` on the Unsupported KPI showed
    `_tsc_get_info`. On builds 13F34 and 13F1911,
    `otool -tvV -p _tsc_get_info /mach_kernel` showed stores of
    `tscFreq` at 0x10 and `tscFCvtn2t` at 0x20, last store at 0x48.
    Other kernel layouts are UNVERIFIED.
  - `cc -std=gnu99 -Wall -Wextra -Werror tests/tsc.c -o build/test-tsc &&
    build/test-tsc` printed TSC TEST PASS. In Fusion, the long-mode
    probe also passed a backwards client clock write and a high-half
    offset write. `tools/metal.sh dev climb RUNG` passed through 6b.
    With DTrace, the inner 20-minute workload passed but the outer
    check failed (62908 to 72745 wired pages). Repeating without the
    extra tracer passed 6c via the zone follow-up (3687334 ioctls,
    75589 vCPU runs, no kalloc or zalloc in the calls).
  - On the laptop `tools/metal.sh magical-mattress climb RUNG` passed
    1 through 6b and 7a, 7b and 7c. Both sets of 10000 iterations passed.
    The busy Fusion guest's serial check reported 1533 right, 0 wrong.
    `sudo ./probe/hvf_probe --kick-latency 1000` with the signal first
    gave median, p99 and maximum latencies of 0.025, 0.038 and 0.043 ms
    idle and 0.013, 4.434 and 6.330 ms beside eight busy processes.
  - `bash ~/metal/counter.sh` with the original `tsc-early` clock
    (counter.LqQRIm) measured host TSC 48219939101169 then 17030798935
    across a 60 s sleep. Guest TSC advanced from 48220462991544 to
    48294149657251. Guest monotonic time advanced 28.406 s against
    28.405 s of awake Mach time. A fresh SSH session returned both disk
    hashes. The separate 7c run resumed both idle Alpine and a spinning
    vCPU, with wired pages down from 417024 to 415912.
- **Wired memory, December 28 and 29.** The limit is still 200 pages.
  - Four hours without HVF or QEMU, with `tools/metal-rung.sh since`
    polling over SSH and `~/metal/control-no-hvf/sample.sh` collecting
    `vm_stat` and `sudo zprint`, went from 414985 to 415273 wired pages
    (+288). The page_tables count rose from 12053 to 12325 (+272).
    The ZFS ARC and SPL counters and network buffer size were unchanged.
  - Laptop 6c with `sudo dtrace -q -x dynvarsize=16m -s full.d 7018` in
    `~/metal/trace-clock` failed on wired memory alone (452303 to
    454779, +2476). All 3710 results matched, including 354 compiles.
    All 240 probes passed, with no interrupt-off window over 1 ms in
    47772380 entries. Over the VM lifetime DTrace counted 276 page
    allocations and frees, 25 pins and unpins totaling 2717659136 bytes
    each way, 577 successful prepares and completes, and 303 direct
    heap allocations and frees with HVF as the first caller on the
    QEMU thread stacks. Counts alone cannot exclude indirect leaks.
  - Summing current sizes in `before.zprint` and `after.zprint` gave
    +9954 KiB against +9904 KiB wired. Filesystem zones (HFS, vnodes,
    UBC, cluster I/O, decmpfs and vnode pagers) grew 5522 KiB and page
    tables grew 1712 KiB. These are separate host-wide samples. A short
    `bash ~/metal/check-files.sh` repeat saw HFS.node in use go from
    107118 at boot to 107122 after shutdown.
  - A diagnostic 4-hour run with minute `zprint` sampling and a 4-minute
    DTrace `vnode_create`/`hfs_getnewvnode` window found `mds_stores`
    (Spotlight) creating 166 HFS vnodes and removing 153 files in that
    window while QEMU had none. Moving live endurance and metal-rung logs
    into `~/endurance.noindex` and `~/metal/live.noindex` (`2fed4a9`,
    source `f723bf7a7c92`, which also includes the forward-TSC shift fix
    in `3e3fbe2`) eliminated the excess wired growth.
- **Final laptop ladder, 2026-12-29** (commit `2fed4a9`, source
  `f723bf7a7c92`). Every rung `1`, `2`, `3a`, `3b`, `4`, `5`, `6a`, `6b`,
  `6c`, `7a`, `7b`, and `7c` passed on `MacBookPro10,1` (Mavericks 10.9.5).
  - `4`: both 10,000-iteration FPU soaks passed (3,561 busy-CPU
    computations, 0 wrong); 879 beside-it FP checks right, 0 wrong;
    wired pages 407,470 to 407,066.
  - `6c`: 3,467 results, 0 wrong (333 compiles); 0 kext warnings; 0 bad
    guest lines; clock drift changed by 0.427 s over 5 samples (error up
    to 0.001 s); 240/240 probes succeeded (max 61 s apart); 44,832,893
    entries with 0 interrupt-off windows over 1 ms; wired pages 429,245
    to 429,409 (+164, PASS); page tables 12,282 to 12,335 (+53); outer
    wired pages 429,780 to 429,693 (-87). Three `kalloc` zones
    (`kalloc.16`, `kalloc.64`, `kalloc.256`) grew across all samples, so
    the automatic DTrace follow-up ran and passed: 2,955,637 ioctls in
    60 s (50,989 vCPU runs), no `kalloc` or `zalloc` inside.
  - `7c`: sleep/wake passed with no kext, no VM, idle Alpine (both
    disk-read SHA-256 hashes matched), and a spinning vCPU (122,382 to
    124,277 entries in 2 s); wired pages 430,487 to 429,623.
  - `7a` and `7b`: passed alongside Fusion's kexts and a busy Fusion VM
    (`R 1322 W 0 up 161 oops 0`); wired pages 430,687 to 429,989 (`7a`)
    and 496,766 to 496,940 (`7b`).
  - Restored with `tools/metal-prep.sh magical-mattress off`.
- **Speed improvements and metal check 2, 2026-12-30** (branch `hvf-speed`,
  `0e26959`..`cbce57a`). Three changes: skip redundant `INVEPT` when
  `(last_eptp, last_ept_gen, last_apic, tlb_flush)` are unchanged (`0e26959`);
  skip constant VMCS writes after first init (`f1f0137`); keep the VMCS
  current and launched across ioctls using `VMRESUME` with cross-CPU
  `mp_rendezvous_no_intrs` `VMCLEAR`, `registerSleepWakeInterest` sleep
  clearing (`hvf_vmx_set_sleeping`), and Fusion fallback (`28e761a`,
  `a928983`, `cbce57a`).
  - `probe --only count` (200 ms spin, `MacBookPro10,1`, 10.9.5):
    baseline `20261230.2` 7.55 µs/entry (22 entries, 0.166 ms, max 0.386 ms);
    `0e26959` 7.36 µs/entry (22 entries, 0.162 ms, max 0.027 ms);
    `f1f0137` 4.70 µs/entry (23 entries, 0.108 ms, max 0.015 ms);
    `a928983` 4.61 µs/entry (23 entries, 0.106 ms, max 0.018 ms).
  - `probe --kick-latency 1000` (`a928983`): no signal median 0.022 / p99
    0.031 / worst 0.037 ms; signal after 0.014 / 0.027 / 0.055 ms; signal
    before 0.027 / 0.044 / 0.089 ms (0/1000 over 1 ms). `kern.hvf.entries`
    5,003, `resumes` 4,947 (98.9%), `vmcs_fallbacks` 0, `irqoff_total_ns`
    26,549,955 (5.31 µs/entry), `irqoff_max_ns` 26,847, `irqoff_hist`
    `5003 0 0 0`.
  - Rungs `1`, `2`, `3a`, `3b`, `4`, `5`, `6a`, `6b` passed on `a928983`
    (wired deltas: +3, +8, 0, -2, -285, +14, -32, -221; `6b` compile
    17–18 s, installer 89 s).
  - Initial `7c` on `a928983` caught `VMLAUNCH failed, VM-instruction error 4`
    during idle Alpine sleep entry. Fixed in `cbce57a` by disabling
    `vmcs_keep` between `kIOMessageSystemWillSleep` and
    `kIOMessageSystemHasPoweredOn` and re-clearing/reloading if a current
    VMCS has `launched == 0`.
  - Direct `7c`, `7a`, and `7b` passed on `cbce57a` with zero `hvf:`
    warnings or `vmclear` errors in syslog: `7c` resumed idle Alpine (disk
    hashes matched) and spinning vCPU (118,656 to 120,876 entries in 2 s;
    wired 441,208 to 441,394); `7a` wired 441,835 to 441,280; `7b` beside
    a busy Fusion VM (`R 922 W 0 up 114 oops 0`), wired 506,379 to 505,954;
    subsequent `probe 20` beside Fusion showed 2,717/3,026 resumes and 0
    fallbacks. Fusion VM and services stopped afterward.
  - Still open: 4-hour `6c` endurance on `cbce57a`, and `MacPro6,1` metal
    check (deferred until that machine is free).
- **Multi-vCPU, multi-VM (`IOUserClient`), and metal check 3, 2026-12-30**
  (branch `hvf-multi-vcpu-vm`, `f85fa42`..`bb5d519`, source `447cb7f33666`).
  Replaced the single-open `/dev/hvf` `cdevsw` with an IOKit `HVFService`
  (matching `IOResources`, boot-loaded) and per-connection `HVFUserClient`
  instances bound 1:1 to `owningTask`, enabling non-root callers, up to 16
  concurrent vCPUs per VM, up to 64 simultaneous VMs (one per process),
  per-CPU VMCS ownership (`g_cpu_vmcs[64]`) for multi-vCPU/multi-VM
  `VMRESUME`, a shared VM-wide TSC baseline, and a host-wide wired-RAM cap
  across guest RAM, EPT tables, and vCPU pages.
  - **`IOConnectCallStructMethod` vs `ioctl` overhead** (`MacBookPro10,1`,
    10.9.5, non-root `uid=501`):
    - `./probe/hvf_probe --only count` (200 ms spin): 4.64 µs/entry (22
      entries, 0.102 ms interrupts-off total, max 0.010 ms;
      `kern.hvf.entries` 32, `resumes` 31, `vmcs_fallbacks` 0,
      `irqoff_total_ns` 155,975, `irqoff_max_ns` 9,733, `irqoff_hist`
      `32 0 0 0`, `wired_bytes` 0) vs `hvf-speed` `ioctl` baseline
      4.61 µs/entry (23 entries, 0.106 ms, max 0.018 ms).
    - `./probe/hvf_probe --kick-latency 1000` (non-root): no signal median
      0.028 / p99 0.040 / worst 0.063 ms; signal after 0.023 / 0.044 /
      0.056 ms; signal before 0.034 / 0.055 / 0.090 ms (0/1000 over 1 ms).
      `kern.hvf.entries` 5,797, `resumes` 5,753 (99.2%), `vmcs_fallbacks` 0,
      `irqoff_total_ns` 30,407,380 (5.25 µs/entry), `irqoff_max_ns` 27,654,
      `irqoff_hist` `5797 0 0 0`, `wired_bytes` 0 (comparable to `ioctl`
      baseline 5.31 µs/entry).
    - Alpine Lua 5.4.9 `/work/compile` (non-root, single-threaded `make`):
      `-smp 1` 19 s (`wired_bytes` 554,975,232 running, 0 after; vs 17–18 s
      `ioctl` baseline), `-smp 2` 39 s (`wired_bytes` 554,999,808),
      `-smp 4` 47 s; parallel `make -j4` on `-smp 4` completed in 14 s with
      matching SHA-256 (`8878aa25...`, `entries` 1,399,228, `resumes`
      546,421, `vmcs_fallbacks` 0, `irqoff_max_ns` 37,791, `irqoff_hist`
      `1399228 0 0 0`, `wired_bytes` 555,048,960 running, 0 after).
  - **SMP and simultaneous-VM guest workloads** (`MacBookPro10,1`, non-root
    `uid=501`):
    - Alpine Linux (`qemu -accel hvf -smp 2` and `-smp 4`): reported `nproc`
      2 and 4, clocksource `tsc-early`, zero TSC instability warnings in
      `dmesg`.
    - NetBSD 11.0 (`qemu -accel hvf -m 2048 -smp 2`, live image): reached
      `login:` in 40.0 s, reported `hw.ncpu = 2` and `hw.ncpuonline = 2`,
      `wired_bytes` 2,168,696,832 running and 0 after `poweroff`.
    - Two simultaneous Alpine VMs (`-smp 2` each, non-root): both reached
      SSH in 33 s (`nproc=2`, `tsc-early`, combined `wired_bytes`
      1,109,999,616), completed concurrent `disk-read` and `compile`
      workloads in 56 s with matching digests on both VMs, and returned
      `kern.hvf.wired_bytes` to 0 after exit.
  - **Metal check 3 ladder** (`tools/metal.sh magical-mattress climb RUNG`,
    `bb5d519`, source `447cb7f33666`): every rung `1`, `2` (including `smp`,
    `multivm`, `wiredcap`, and `wired_bytes == 0`), `3a`, `3b`, `4` (10,000
    FPU-soak iterations idle + busy, 1,242 FP checks right, 0 wrong), `5`,
    `6a`, `6b` (compile 20 s, installer 158 s), `7c` (sleep/wake with no VM,
    idle Alpine disk-read hashes matched, spinning vCPU 117,078 to 118,943
    entries in 2 s), `7a` (beside Fusion kexts), and `7b` (beside busy
    Fusion VM, `R 1728 W 0 up 218 oops 0`) passed with zero `hvf:` warnings
    in syslog. Wired page deltas: `1` -85 (418,023→417,938), `2` +3
    (417,942→417,945), `3a` +79 (418,017→418,096), `3b` +2
    (418,022→418,024), `4` -401 (418,020→417,619), `5` +45
    (418,063→418,108), `6a` -23 (418,144→418,121), `6b` -419
    (418,168→417,749), `7c` +1,367 (443,341→444,708), `7a` -1,436
    (445,727→444,291), `7b` -123 (511,956→511,833). Restored with
    `tools/metal-prep.sh magical-mattress off`.
- **Large guest RAM mappings, 2027-01-01** (MacPro6,1, 10.9.5 13F1911).
  On 2612.31.2 a direct probe calling `hv_vm_map` once at GPA 4 GiB
  with anonymous read/write memory returned success for 4 GiB minus one
  page and `0xfae94003` for 4 GiB, 4 GiB plus one page and 13 GiB.
  All four sizes succeeded with the local 2701.1.1 kext. The kernel
  now pins each range in pieces of at most 2 GiB, keeping a single
  mapping and wired reservation. The precise failing IOKit operation
  in the old path remains UNVERIFIED.
  - On a quiet host with more than 4 GiB of wiring headroom, run
    `hvf_probe --only largemap 3` separately from the default probe.
    It printed `ALL PASS (3 iterations)`. This covers cleanup after a
    denied final page, guest access above 4 GiB and unmapping across
    a descriptor boundary. `sysctl kern.hvf.wired_bytes` returned 0.
  - `echo quit | qemu-system-x86_64 -accel hvf -cpu host -smp 6 -m 16384 -nodefaults -display none -monitor stdio -S`
    reached the QEMU 11.1.4 monitor and exited successfully. Both
    `kern.hvf.wired_bytes` and `kern.hvf.vmcs_fallbacks` were 0 afterward.
- **OPEN after metal check 1 on the laptop.**
  - The full MacPro6,1 metal ladder. The large mapping tests above cover
    only part of the work on that host.
  - Whether the INVEPT before entry is needed. Not tried on purpose: without it
    a guest may write to memory the host has taken back.
  - A host NMI or machine check that arrives while the guest runs.
  - Standby and hibernation (the laptop enters standby after 70 min asleep).
  - The Catalina probe failures and differences in exit handling described above.
- **How tightly `mavericks-docker` wires in Fusion's device/network model** vs.
  treating the runner as swappable — decides whether a QEMU-hvf swap is a small
  `components/` change or a deeper run-path rework. **STILL OPEN — attempted, not
  resolved.** Could not fetch `components/boot2docker` or the CMake presets
  (GitHub tree/blob URLs weren't fetchable; search didn't surface file bodies).
  Need the raw source (paste, or raw.githubusercontent URLs) to assess. What the
  *general* boot2docker-on-Fusion lineage (docker-machine `vmwarefusion` driver)
  couples to, as a checklist for reading the repo:
  - **VM lifecycle** via `vmrun start/stop ... nogui` → maps cleanly to managing a
    `qemu -accel hvf` process.
  - **Guest file/command injection** via `vmrun CopyFileFromHostToGuest` +
    `runScriptInGuest` (how certs/userdata reach the guest) → **no QEMU
    equivalent**; re-architect to SSH-into-guest, virtio-9p, or cloud-init. Likely
    coupling point #1.
  - **IP discovery** by scraping Fusion DHCP leases
    (`/var/db/vmware/vmnet-dhcpd-vmnet8.leases`) → *simpler* under QEMU user-net
    with fixed `hostfwd=tcp::2376`.
  - **Shared folders** via Fusion HGFS (historically fragile) → virtio-9p or drop.
    Likely coupling point #2.
  The swap is small iff the repo provisions the guest in a way that doesn't lean
  on `vmrun`'s in-guest injection / HGFS; deeper iff it does. Unknown until the
  source is read.
- **Lima's backend requirements** — whether its QEMU driver rides on a
  hypothetical QEMU-hvf without wanting newer-macOS APIs of its own.
- **Mavericks kext-load / entitlement specifics** — expected permissive on 10.9
  (the DTS entitlement enforcement that bites on Big Sur+ shouldn't apply), but
  confirm nothing gates kext loading or `task_for_pid` in a way that interferes.
- **Whether anyone has relocated xhyve/bhyve VMX into a standalone kext** —
  moot. xhyve has no ring-0 code to relocate; NVMM is the donor.

## Status of claims in this document

Measured 2026-12-25 on the MacPro6,1 (10.9.5, 13F1911, Xeon E5-1650 v2), with the
commands quoted inline where each claim appears: the QEMU `hv_*` surface and
framework build gate; xhyve's missing ring-0 half; the `host_vmxon` KPI and the
loaded `vmx86` kext; NVMM's file, license and function inventory; QEMU's NVMM
backend being NetBSD-only; Apple's `hv_x86_reg_t` order (from the 10.10 SDK
`hv_arch_x86.h`, identical in size through 10.15). Other facts from that pass:
`kvtophys` is in no KPI; `vm_map_wire` and `mp_rendezvous_no_intrs` are in the
Unsupported KPI; only Command Line Tools are installed (clang-600), not Xcode;
`boot-args` is `kext-dev-mode=1`.

Grounded in the original session's searches (some since corrected above): the 10.10 HVF boundary; the machdep-syscall
/ XNU trap-table mechanism; QEMU's removal of `hax` before 8.2 and HAXM's
QEMU≤7.2 / archived / security-flagged status; HAXM's cooked KVM-like interface;
xhyve/HyperKit's BSD-licensed VMX core and 10.10.3+ floor; the contents of
`schmonz/mavericks-docker` (Fusion 8 run-dep, boot2docker guest, CMake/Go glue);
**the exact `hv_*` symbol surface QEMU's x86 HVF backend calls** (read from
`target/i386/hvf/` `hvf.c`, `vmx.h`, `x86_cpuid.c`, and the vcpu-struct/CPU-kick
patch series); and **that QEMU's HVF backend is adapted from Veertu `vdhh`** (per
QEMU's `target/i386/hvf/README.md`).

Not independently verified: whether any HAXM build loads on the 10.9 kernel (moot
— HAXM is reference-only now); Fusion's precise guest-version matrix; whether
anyone has relocated a userspace VMX core into a pre-10.10 kext (none found); and
the internal wiring of `mavericks-docker`'s run path (Fusion coupling) — fetch
*attempted this session and failed*; the coupling checklist above is
ecosystem-general (docker-machine `vmwarefusion` lineage), not read from the
actual repo. Flagged inline above.

UTM assessment (boundary section) grounded in: UTM being a QEMU +
Virtualization.framework frontend with a SwiftUI/Catalyst UI requiring macOS 11+,
and its Intel HVF path reducing to QEMU+HVF. Consistent with UTM's documented
architecture; not re-verified against a just-pulled UTM source tree this session.

smolBSD + quaude entry grounded in: smolBSD's project page listing macOS as a
supported host requiring VT-x/AMD-V; the `netbsd-MICROVM` kernel / QEMU `microvm`
machine type being upstreamed into NetBSD 11; smolBSD demos running under
KVM/NVMM (hence the `microvm`-under-HVF caveat); and `schmonz/clode`'s README
(fetched this session) — quaude = Claude Code re-based onto txiki.js/QuickJS,
fused to one native executable, NetBSD/amd64 target with a documented
stubbed-feature floor. Not verified: that QEMU's `microvm` machine + PVH boot
works specifically under `-accel hvf` (flagged inline as unverified upside).

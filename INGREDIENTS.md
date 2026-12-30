# Build ingredients

Everything baked into what Hypervisor for Mavericks ships, and how a change to it reaches a release.

Hypervisor for Mavericks is **its own upstream**: it is versioned `YYYYMMDD.N` and nothing external releases it.

| Ingredient | Pinned in | Renovate | On a bump |
|---|---|---|---|
| Hypervisor's own source (own upstream) | `UPSTREAM_VERSION`: the date of the newest source a release carries, bumped by hand | untrackable: nothing external releases it | a push to `main` that changes what ships publishes |
| clang22: compiles the kext, framework shim, and updater | `components/clang22/version`, verified against its release's `SHA256SUMS` | github-releases manager tracks `Mavergreen/clang-22` | builds and tests; publishes nothing by itself (see Declared state) |
| Mavergreen cctools: ld64 whose `-kext` links `hypervisor.kext` | `components/cctools/version`, verified against its release's `SHA256SUMS` | github-releases manager tracks `Mavergreen/cctools` | builds and tests; publishes nothing by itself (see Declared state) |
| MacOSX10.9 SDK, packaging, signing and updater scripts, Sparkle | `Mavergreen/shipyard@v1` | github-actions manager tracks the tag | `@v1` moves without the pin changing, so nothing repackages by itself |

## Versioning

- self-upstream-date

## Declared state

- upstream: UPSTREAM_VERSION

clang22 and cctools are left out on purpose so a toolchain bump ships with the next change to the product source.

## Trust

- trust: none: hypervisor kext and framework shim; no TLS

## Conformance deviations

- scheme: Hypervisor for Mavericks is its own upstream, so it versions itself by date as YYYYMMDD.N with no -mavericks.N axis
- install-path:Library/Extensions/*: hypervisor.kext; 10.9 loads third-party kexts only from here
- install-path:Library/Frameworks/*: Hypervisor.framework; linkers and dyld search here by default for `-framework Hypervisor`
- no-standalone: Hypervisor for Mavericks installs a kext and framework shim where 10.9 looks for them, so there is no tree that runs from where it is unpacked
- on-target: bare-metal check 1 (all rungs 1-6c, 7a-7c) passed on MacBookPro10,1 (10.9.5) manually; exit: add a Mavergreen/mavericks-vm@v1 install-and-probe job in release.yml after v0.1
- self-upstream-exclude:comment-reasons: the conventions gate's comment config; not in the pkg
- self-upstream-exclude:release-notes/**: release-note sources; not in the pkg
- self-upstream-exclude:HYPERVISOR.md: design notes and measurements; not in the pkg
- self-upstream-exclude:README.md: repo README; not in the pkg
- self-upstream-exclude:tests/**: repo tests; not in the pkg
- self-upstream-exclude:tools/**: dev and bare-metal harness scripts; not in the pkg

## Upstream release notes

No upstream release notes: Hypervisor for Mavericks is its own upstream.

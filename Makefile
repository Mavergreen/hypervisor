.PHONY: all shim kext probe load unload test clean

# HVF_VMX_IMPL selects the kext's VMX core: mock or real.
HVF_VMX_IMPL ?= mock

all: shim kext probe

shim:
	$(MAKE) -C shim

kext:
	$(MAKE) -C kext HVF_VMX_IMPL=$(HVF_VMX_IMPL)

probe: shim
	$(MAKE) -C probe

load: kext
	sudo chown -R root:wheel kext/hvf.kext
	sudo kextutil -v kext/hvf.kext

unload:
	-sudo kextunload -b com.schmonz.hvf

# Full cycle: rebuild everything, reload kext, run the probe harness.
test: all unload load
	sudo ./probe/hvf_probe

clean:
	$(MAKE) -C shim clean
	$(MAKE) -C kext clean
	$(MAKE) -C probe clean

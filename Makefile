.PHONY: may-load all shim kext probe load unload test clean install-framework

# HVF_VMX_IMPL selects the kext's VMX core: mock or real.
HVF_VMX_IMPL ?= mock

all: shim kext probe

shim:
	$(MAKE) -C shim

kext:
	$(MAKE) -C kext HVF_VMX_IMPL=$(HVF_VMX_IMPL)

probe: shim
	$(MAKE) -C probe

# kextutil wants a root-owned bundle. Load a copy, so the build tree stays ours.
LOADDIR = /tmp/hvf-load
may-load:
	@[ $(HVF_VMX_IMPL) != real ] || sh tools/unlocked.sh

load: may-load kext
	sudo rm -rf $(LOADDIR)
	sudo mkdir -p $(LOADDIR)
	sudo cp -R kext/hvf.kext $(LOADDIR)/
	sudo chown -R root:wheel $(LOADDIR)
	sudo kextutil -v $(LOADDIR)/hvf.kext

unload:
	-sudo kextunload -b dev.mavergreen.hypervisor

# For clients built against /Library/Frameworks/Hypervisor.framework (QEMU).
install-framework: shim
	sudo rm -rf /Library/Frameworks/Hypervisor.framework
	sudo cp -R shim/Hypervisor.framework /Library/Frameworks/

# Full cycle: rebuild everything, reload kext, run the probe harness.
test: all unload load
	sudo ./probe/hvf_probe

clean:
	$(MAKE) -C shim clean
	$(MAKE) -C kext clean
	$(MAKE) -C probe clean

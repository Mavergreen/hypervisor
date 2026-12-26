CC = cc
# FWDIR is empty on a 10.10+ Mac to link Apple's framework (the oracle run).
FWDIR ?= ../shim
comma := ,
CFLAGS = -Wall -Wextra -std=c99 -O0 -g $(if $(FWDIR),-F$(FWDIR))
LDFLAGS = $(if $(FWDIR),-F$(FWDIR) -Wl$(comma)-rpath$(comma)@loader_path/$(FWDIR)) -framework Hypervisor
hvf_probe: src/probe.c
	$(CC) $(CFLAGS) -o hvf_probe src/probe.c $(LDFLAGS)
clean:
	rm -f hvf_probe

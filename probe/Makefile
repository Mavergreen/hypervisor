CC = cc
# FWDIR is empty on a 10.10+ Mac to link Apple's framework (the oracle run).
FWDIR ?= ../shim
comma := ,
# hvf_private.h is ours even when the framework is Apple's.
CFLAGS = -Wall -Wextra -std=c99 -O0 -g $(if $(FWDIR),-F$(FWDIR)) -I../shim/include/Hypervisor -Isrc
LDFLAGS = $(if $(FWDIR),-F$(FWDIR) -Wl$(comma)-rpath$(comma)@loader_path/$(FWDIR)) -framework Hypervisor
SRC = $(wildcard src/*.c)
GUESTS = $(wildcard guest/*.s)
hvf_probe: $(SRC) $(GUESTS) src/harness.h
	$(CC) $(CFLAGS) -o hvf_probe $(SRC) $(GUESTS) $(LDFLAGS)
clean:
	rm -f hvf_probe

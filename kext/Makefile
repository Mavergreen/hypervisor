# HVF_VMX_IMPL selects the VMX core: "mock" (Phase 1) or "real" (Phase 2).
HVF_VMX_IMPL ?= mock

KROOT = /System/Library/Frameworks/Kernel.framework
CC = cc
ARCH = -arch x86_64
KFLAGS = -Wall -Wextra -std=gnu99 -O0 -g $(ARCH) \
	-fno-builtin -fno-common -mkernel -nostdinc \
	-DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
	-I$(KROOT)/Headers -I$(KROOT)/PrivateHeaders -Isrc -I../common

# For tests/lock-test.sh: a virtual machine counts as a real one.
ifdef HVF_LOCK_TEST
KFLAGS += -DHVF_LOCK_TEST
endif

BUNDLE = hvf.kext
EXEC = $(BUNDLE)/Contents/MacOS/hvf

ifeq ($(HVF_VMX_IMPL),real)
VMX_SRC = src/hvf_vmx.c src/hvf_ctl.c src/hvf_run.c src/hvf_msr.c src/hvf_fpu.c src/hvf_ept.c src/hvf_lock.c
VMX_OBJ = hvf_mem.o
else
VMX_SRC = src/hvf_vmx_mock.c
VMX_OBJ =
endif

SRC = src/hvf_info.c src/hvf_main.c src/hvf_count.c $(VMX_SRC)
CXX_OBJ = hvf_iokit.o $(VMX_OBJ)
CXXKFLAGS = $(filter-out -std=gnu99,$(KFLAGS)) -std=gnu++11 -Wno-deprecated-register -fno-rtti -fno-exceptions -fno-use-cxa-atexit -fno-threadsafe-statics -fapple-kext

# Rebuilt every time: mock and real share one output path.
.PHONY: $(EXEC)
$(EXEC): $(SRC) $(CXX_OBJ)
	mkdir -p $(BUNDLE)/Contents/MacOS
	cp Info.plist $(BUNDLE)/Contents/Info.plist
	$(CC) $(KFLAGS) -Xlinker -kext -nostdlib \
		-lkmod -lkmodc++ -lcc_kext \
		-o $(EXEC) $(SRC) $(CXX_OBJ)

hvf_iokit.o: src/hvf_iokit.cpp src/hvf_vmx.h src/hvf_count.h ../common/hvf_ioctl.h
	c++ $(CXXKFLAGS) -c -o $@ src/hvf_iokit.cpp

hvf_mem.o: src/hvf_mem.cpp src/hvf_mem.h
	c++ $(CXXKFLAGS) -c -o $@ src/hvf_mem.cpp

clean:
	rm -rf $(BUNDLE) *.o

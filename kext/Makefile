# HVF_VMX_IMPL selects the VMX core: "mock" (Phase 1) or "real" (Phase 2).
HVF_VMX_IMPL ?= mock

KROOT = /System/Library/Frameworks/Kernel.framework
CC = cc
ARCH = -arch x86_64
KFLAGS = -Wall -Wextra -std=gnu99 -O0 -g $(ARCH) \
	-fno-builtin -fno-common -mkernel -nostdinc \
	-DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
	-I$(KROOT)/Headers -I$(KROOT)/PrivateHeaders -Isrc -I../common

BUNDLE = hvf.kext
EXEC = $(BUNDLE)/Contents/MacOS/hvf

ifeq ($(HVF_VMX_IMPL),real)
VMX_SRC = src/hvf_vmx.c src/hvf_ept.c
else
VMX_SRC = src/hvf_vmx_mock.c
endif

# Phase 2 adds src/hvf_mem.cpp; compile it separately with c++ and the same
# kernel flags plus -fno-rtti -fno-exceptions, then link the object here.
SRC = src/hvf_info.c src/hvf_main.c $(VMX_SRC)

$(EXEC): $(SRC) src/hvf_vmx.h
	mkdir -p $(BUNDLE)/Contents/MacOS
	cp Info.plist $(BUNDLE)/Contents/Info.plist
	$(CC) $(KFLAGS) -Xlinker -kext -nostdlib \
		-lkmod -lkmodc++ -lcc_kext \
		-o $(EXEC) $(SRC)

clean:
	rm -rf $(BUNDLE)

CC = cc
CFLAGS = -Wall -Wextra -std=c99 -O0 -g -Iinclude -I../common
FW = Hypervisor.framework
BIN = $(FW)/Versions/A/Hypervisor
# Task 0 installs a copy in /Library/Frameworks: build that one with
# INSTALL_NAME=/Library/Frameworks/Hypervisor.framework/Versions/A/Hypervisor
INSTALL_NAME ?= @rpath/Hypervisor.framework/Versions/A/Hypervisor

$(BIN): src/hv.c include/Hypervisor/hv.h include/Hypervisor/hv_vmx.h include/Hypervisor/hvf_private.h
	mkdir -p $(FW)/Versions/A/Headers
	cp include/Hypervisor/*.h $(FW)/Versions/A/Headers/
	$(CC) $(CFLAGS) -dynamiclib \
		-install_name $(INSTALL_NAME) \
		-compatibility_version 1 -current_version 1 \
		-framework IOKit -o $(BIN) src/hv.c
	ln -sfn A $(FW)/Versions/Current
	ln -sfn Versions/Current/Headers $(FW)/Headers
	ln -sfn Versions/Current/Hypervisor $(FW)/Hypervisor

clean:
	rm -rf $(FW)

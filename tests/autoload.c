/* Test shim/src/hv.c kext auto-loading on ENOENT without touching /Library or /dev. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <Hypervisor/hv.h>
#include "hvf_ioctl.h"

/* Intercept ioctl so we can verify hv_vm_create succeeds after open() without a real kext. */
#define ioctl test_ioctl
static int test_ioctl(int fd, unsigned long req, ...) {
    (void)fd;
    (void)req;
    return 0;
}

#define HVF_DEV_PATH test_dev_path
#define HVF_KEXT_PATH test_kext_path
#define HVF_KEXTLOAD_PATH test_kextload_path
#define HVF_CAN_LOAD test_can_load

static char test_dev_path[256];
static char test_kext_path[256];
static char test_kextload_path[256];
static int test_can_load = 1;

#include "../shim/src/hv.c"

static void write_script(const char *path, const char *body) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0700);
    assert(fd >= 0);
    ssize_t n = write(fd, body, strlen(body));
    assert(n == (ssize_t)strlen(body));
    assert(close(fd) == 0);
}

static int read_count(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int c = 0, ch;
    while ((ch = fgetc(f)) != EOF) {
        if (ch == '\n') c++;
    }
    fclose(f);
    return c;
}

static void reset_fd(void) {
    if (g_fd >= 0) {
        close(g_fd);
        g_fd = -1;
    }
}

int main(void) {
    char dir[] = "/tmp/hvf-autoload-XXXXXX";
    assert(mkdtemp(dir) != NULL);

    char count_path[256];
    char script[1024];
    snprintf(test_dev_path, sizeof test_dev_path, "%s/dev", dir);
    snprintf(test_kext_path, sizeof test_kext_path, "%s/hypervisor.kext", dir);
    snprintf(test_kextload_path, sizeof test_kextload_path, "%s/kextload", dir);
    snprintf(count_path, sizeof count_path, "%s/calls", dir);

    /* Case 1: missing device and missing kext -> HV_NO_DEVICE, kextload not called. */
    snprintf(script, sizeof script, "#!/bin/sh\necho x >> '%s'\nexit 0\n", count_path);
    write_script(test_kextload_path, script);
    test_can_load = 1;
    reset_fd();
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_NO_DEVICE);
    assert(read_count(count_path) == 0);

    /* Case 2: missing device, kext present, not root -> HV_NO_DEVICE, kextload not called. */
    assert(mkdir(test_kext_path, 0755) == 0);
    test_can_load = 0;
    reset_fd();
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_NO_DEVICE);
    assert(read_count(count_path) == 0);

    /* Case 3: missing device, kext present, kextload fails -> HV_NO_DEVICE. */
    snprintf(script, sizeof script, "#!/bin/sh\necho x >> '%s'\nexit 1\n", count_path);
    write_script(test_kextload_path, script);
    test_can_load = 1;
    reset_fd();
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_NO_DEVICE);
    assert(read_count(count_path) == 1);

    /* Case 4: missing device, kext present, kextload creates device -> HV_SUCCESS. */
    unlink(count_path);
    snprintf(script, sizeof script,
             "#!/bin/sh\necho x >> '%s'\n[ \"$1\" = '%s' ] || exit 2\n: > '%s'\nexit 0\n",
             count_path, test_kext_path, test_dev_path);
    write_script(test_kextload_path, script);
    reset_fd();
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_SUCCESS);
    assert(read_count(count_path) == 1);

    /* Case 5: already open -> does not call kextload again. */
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_SUCCESS);
    assert(read_count(count_path) == 1);

    /* Case 6: device exists before open -> does not call kextload. */
    reset_fd();
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_SUCCESS);
    assert(read_count(count_path) == 1);

    /* Clean up. */
    reset_fd();
    unlink(test_dev_path);
    unlink(test_kextload_path);
    unlink(count_path);
    rmdir(test_kext_path);
    rmdir(dir);

    puts("AUTOLOAD TEST PASS");
    return 0;
}

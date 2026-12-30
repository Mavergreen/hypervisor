/* Test shim/src/hv.c IOKit kext auto-loading, error mapping, and concurrent open
   without touching /Library or IORegistry. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <IOKit/IOKitLib.h>
#include <IOKit/IOReturn.h>
#include <Hypervisor/hv.h>
#include "hvf_ioctl.h"

static char test_service_marker[256];
static char test_kext_path[256];
static char test_kextload_path[256];
static int test_can_load = 1;
static int test_open_calls = 0;
static int test_close_calls = 0;
static kern_return_t test_call_ret = kIOReturnSuccess;
static io_connect_t test_next_conn = 1;

static kern_return_t test_open_service(io_connect_t *conn_out) {
    __sync_fetch_and_add(&test_open_calls, 1);
    if (access(test_service_marker, F_OK) != 0)
        return kIOReturnNotFound;
    *conn_out = __sync_fetch_and_add(&test_next_conn, 1);
    return kIOReturnSuccess;
}

static kern_return_t test_close_service(io_connect_t conn) {
    (void)conn;
    __sync_fetch_and_add(&test_close_calls, 1);
    return kIOReturnSuccess;
}

static kern_return_t test_call_method(io_connect_t conn, uint32_t sel,
                                      const void *in, size_t in_sz,
                                      void *out, size_t *out_cnt) {
    (void)conn; (void)sel; (void)in; (void)in_sz; (void)out; (void)out_cnt;
    return test_call_ret;
}

#define HVF_OPEN_SERVICE  test_open_service
#define HVF_CLOSE_SERVICE test_close_service
#define HVF_CALL_METHOD   test_call_method
#define HVF_KEXT_PATH     test_kext_path
#define HVF_KEXTLOAD_PATH test_kextload_path
#define HVF_CAN_LOAD      test_can_load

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

static void reset_conn(void) {
    pthread_mutex_lock(&g_open_mu);
    g_conn = IO_OBJECT_NULL;
    pthread_mutex_unlock(&g_open_mu);
}

static void *concurrent_open_worker(void *arg) {
    (void)arg;
    uint64_t val = 0;
    hv_return_t r = hv_vmx_read_capability(HV_VMX_CAP_PINBASED, &val);
    assert(r == HV_SUCCESS);
    return NULL;
}

int main(void) {
    char dir[] = "/tmp/hvf-autoload-XXXXXX";
    assert(mkdtemp(dir) != NULL);

    char count_path[256];
    char script[1024];
    snprintf(test_service_marker, sizeof test_service_marker, "%s/service", dir);
    snprintf(test_kext_path, sizeof test_kext_path, "%s/hypervisor.kext", dir);
    snprintf(test_kextload_path, sizeof test_kextload_path, "%s/kextload", dir);
    snprintf(count_path, sizeof count_path, "%s/calls", dir);

    /* Case 1: missing service and missing kext -> HV_NO_DEVICE, kextload not called. */
    snprintf(script, sizeof script, "#!/bin/sh\necho x >> '%s'\nexit 0\n", count_path);
    write_script(test_kextload_path, script);
    test_can_load = 1;
    reset_conn();
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_NO_DEVICE);
    assert(read_count(count_path) == 0);

    /* Case 2: missing service, kext present, not root -> HV_NO_DEVICE, kextload not called. */
    assert(mkdir(test_kext_path, 0755) == 0);
    test_can_load = 0;
    reset_conn();
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_NO_DEVICE);
    assert(read_count(count_path) == 0);

    /* Case 3: missing service, kext present, kextload fails -> HV_NO_DEVICE. */
    snprintf(script, sizeof script, "#!/bin/sh\necho x >> '%s'\nexit 1\n", count_path);
    write_script(test_kextload_path, script);
    test_can_load = 1;
    reset_conn();
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_NO_DEVICE);
    assert(read_count(count_path) == 1);

    /* Case 4: missing service, kext present, kextload registers service -> HV_SUCCESS. */
    unlink(count_path);
    snprintf(script, sizeof script,
             "#!/bin/sh\necho x >> '%s'\n[ \"$1\" = '%s' ] || exit 2\n: > '%s'\nexit 0\n",
             count_path, test_kext_path, test_service_marker);
    write_script(test_kextload_path, script);
    reset_conn();
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_SUCCESS);
    assert(read_count(count_path) == 1);

    /* Case 5: already open -> does not call kextload again. */
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_SUCCESS);
    assert(read_count(count_path) == 1);

    /* Case 6: service exists before open -> does not call kextload. */
    reset_conn();
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_SUCCESS);
    assert(read_count(count_path) == 1);

    /* Case 7: hv_vm_destroy closes connection and resets g_conn. */
    int closes_before = test_close_calls;
    assert(hv_vm_destroy() == HV_SUCCESS);
    assert(test_close_calls == closes_before + 1);
    assert(g_conn == IO_OBJECT_NULL);
    assert(hv_vm_destroy() == HV_SUCCESS);
    assert(test_close_calls == closes_before + 1);

    /* Case 8: IOReturn -> hv_return_t mapping. */
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_SUCCESS);
    test_call_ret = kIOReturnBusy;
    assert(hv_vm_create(HV_VM_DEFAULT) == HV_BUSY);
    test_call_ret = kIOReturnBadArgument;
    assert(hv_vcpu_destroy(99) == HV_BAD_ARGUMENT);
    test_call_ret = kIOReturnNoMemory;
    assert(hv_vm_map(NULL, 0, 4096, HV_MEMORY_READ) == HV_NO_RESOURCES);
    test_call_ret = kIOReturnNoResources;
    assert(hv_vm_map(NULL, 0, 4096, HV_MEMORY_READ) == HV_NO_RESOURCES);
    test_call_ret = kIOReturnError;
    assert(hv_vcpu_run(0) == HV_ERROR);
    test_call_ret = kIOReturnSuccess;
    assert(hv_vm_destroy() == HV_SUCCESS);

    /* Case 9: concurrent ensure_open() opens service exactly once. */
    reset_conn();
    test_open_calls = 0;
    pthread_t th[8];
    for (int i = 0; i < 8; i++)
        assert(pthread_create(&th[i], NULL, concurrent_open_worker, NULL) == 0);
    for (int i = 0; i < 8; i++)
        assert(pthread_join(th[i], NULL) == 0);
    assert(test_open_calls == 1);
    assert(g_conn != IO_OBJECT_NULL);

    /* Clean up. */
    reset_conn();
    unlink(test_service_marker);
    unlink(test_kextload_path);
    unlink(count_path);
    rmdir(test_kext_path);
    rmdir(dir);

    puts("AUTOLOAD TEST PASS");
    return 0;
}

#if defined(__clang__) && __clang_major__ >= 19
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-register"
#endif
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#if defined(__clang__) && __clang_major__ >= 19
#pragma clang diagnostic pop
#endif
#include "hvf_mem.h"

int hvf_page_alloc(struct hvf_page *pg) {
    IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous,
        PAGE_SIZE, 0xFFFFFFFFFFFFF000ULL);
    if (!md) return 1;
    if (md->prepare() != kIOReturnSuccess) { md->release(); return 1; }
    IOByteCount len = 0;
    addr64_t pa = md->getPhysicalSegment(0, &len, kIOMemoryMapperNone);
    void *va = md->getBytesNoCopy();
    if (!pa || !va || len < PAGE_SIZE || (pa & PAGE_MASK)) {
        md->complete(); md->release(); return 1;
    }
    bzero(va, PAGE_SIZE);
    pg->md = md; pg->va = va; pg->pa = pa;
    return 0;
}

void hvf_page_free(struct hvf_page *pg) {
    IOBufferMemoryDescriptor *md = (IOBufferMemoryDescriptor *)pg->md;
    if (!md) return;
    md->complete();
    md->release();
    pg->md = 0; pg->va = 0; pg->pa = 0;
}

int hvf_user_pin(struct hvf_pin *pin, void *task, uint64_t uva, uint64_t size) {
    IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(
        uva, size, kIODirectionOutIn, (task_t)task);
    if (!md) return 1;
    if (md->prepare() != kIOReturnSuccess) { md->release(); return 1; }
    pin->md = md;
    return 0;
}

uint64_t hvf_user_pin_phys(struct hvf_pin *pin, uint64_t off, uint64_t *out_len) {
    IOMemoryDescriptor *md = (IOMemoryDescriptor *)pin->md;
    IOByteCount len = 0;
    addr64_t pa;
    if (!md) return 0;
    pa = md->getPhysicalSegment(off, &len, kIOMemoryMapperNone);
    *out_len = len;
    return len ? pa : 0;
}

void hvf_user_unpin(struct hvf_pin *pin) {
    IOMemoryDescriptor *md = (IOMemoryDescriptor *)pin->md;
    if (!md) return;
    md->complete();
    md->release();
    pin->md = 0;
}

extern "C" size_t hvf_model_name(char *name, size_t size) {
    size_t n = 0;
    IORegistryEntry *root = IORegistryEntry::fromPath("/", gIODTPlane);
    if (!root) return 0;
    OSObject *o = root->copyProperty("model");
    OSData *d = OSDynamicCast(OSData, o);
    if (d && d->getLength() > 0 && d->getLength() <= size) {
        const char *s = (const char *)d->getBytesNoCopy();
        n = strnlen(s, d->getLength());
        if (n < size) { memcpy(name, s, n); name[n] = 0; } else n = 0;
    }
    if (o) o->release();
    root->release();
    return n;
}

static IONotifier *g_sleep_notifier = NULL;
static void (*g_on_power)(int sleeping) = NULL;

static IOReturn hvf_sleep_cb(void *target, void *refCon, UInt32 messageType,
                             IOService *provider, void *messageArgument,
                             vm_size_t argSize) {
    (void)target; (void)refCon; (void)provider; (void)messageArgument; (void)argSize;
    if (!g_on_power) return kIOReturnSuccess;
    if (messageType == kIOMessageSystemWillSleep)
        g_on_power(1);
    else if (messageType == kIOMessageSystemHasPoweredOn)
        g_on_power(0);
    return kIOReturnSuccess;
}

extern "C" int hvf_sleep_watch_start(void (*cb)(int sleeping)) {
    if (g_sleep_notifier) return 0;
    g_on_power = cb;
    g_sleep_notifier = registerSleepWakeInterest(hvf_sleep_cb, NULL, NULL);
    if (!g_sleep_notifier) {
        g_on_power = NULL;
        return 1;
    }
    return 0;
}

extern "C" void hvf_sleep_watch_stop(void) {
    if (g_sleep_notifier) {
        g_sleep_notifier->remove();
        g_sleep_notifier = NULL;
    }
    g_on_power = NULL;
}

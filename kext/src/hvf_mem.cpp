#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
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

/* Keep each descriptor below 4 GiB. The VM still owns one range and
   reserves its full wired charge before any of these pins are taken. */
static const uint64_t part_size = 2ull << 30;

static size_t part_count(uint64_t size) {
    return 1 + (size - 1) / part_size;
}

static void **descriptors(struct hvf_pin *pin) {
    return pin->size <= part_size ? &pin->single : pin->parts;
}

static void release_parts(struct hvf_pin *pin, size_t prepared) {
    while (prepared) {
        IOMemoryDescriptor *md = (IOMemoryDescriptor *)descriptors(pin)[--prepared];
        md->complete();
        md->release();
    }
    if (pin->size > part_size)
        IOFree(pin->parts, part_count(pin->size) * sizeof(*pin->parts));
    pin->parts = NULL;
    pin->size = 0;
}

int hvf_user_pin(struct hvf_pin *pin, void *task, uint64_t uva, uint64_t size) {
    if (!size || uva + size < uva) return 1;
    size_t count = part_count(size);
    if (count > 1) {
        pin->parts = (void **)IOMalloc(count * sizeof(*pin->parts));
        if (!pin->parts) return 1;
    }
    pin->size = size;
    for (size_t i = 0; i < count; ++i) {
        uint64_t off = i * part_size;
        uint64_t len = size - off < part_size ? size - off : part_size;
        IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(
            uva + off, len, kIODirectionOutIn, (task_t)task);
        if (!md || md->prepare() != kIOReturnSuccess) {
            if (md) md->release();
            release_parts(pin, i);
            return 1;
        }
        descriptors(pin)[i] = md;
    }
    return 0;
}

uint64_t hvf_user_pin_phys(struct hvf_pin *pin, uint64_t off, uint64_t *out_len) {
    *out_len = 0;
    if (off >= pin->size) return 0;
    IOMemoryDescriptor *md = (IOMemoryDescriptor *)descriptors(pin)[off / part_size];
    uint64_t local = off % part_size;
    IOByteCount len = 0;
    addr64_t pa = md->getPhysicalSegment(local, &len, kIOMemoryMapperNone);
    if (len > part_size - local) len = part_size - local;
    if (len > pin->size - off) len = pin->size - off;
    *out_len = len;
    return len ? pa : 0;
}

void hvf_user_unpin(struct hvf_pin *pin) {
    if (pin->size) release_parts(pin, part_count(pin->size));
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

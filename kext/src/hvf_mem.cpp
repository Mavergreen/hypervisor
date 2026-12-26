#include <IOKit/IOLib.h>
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

#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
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

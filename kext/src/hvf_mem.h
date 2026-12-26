#ifndef HVF_MEM_H
#define HVF_MEM_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One zeroed, wired, page-aligned kernel page and its physical address. */
struct hvf_page {
    void     *md;    /* IOBufferMemoryDescriptor, opaque to C */
    void     *va;
    uint64_t  pa;
};

int  hvf_page_alloc(struct hvf_page *pg);
void hvf_page_free(struct hvf_page *pg);

#ifdef __cplusplus
}
#endif
#endif

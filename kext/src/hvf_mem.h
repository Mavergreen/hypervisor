#ifndef HVF_MEM_H
#define HVF_MEM_H
#include <stdint.h>
#include <sys/types.h>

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

/* A wired range of a task's memory. The pages cannot move or be paged out
   until hvf_user_unpin. */
struct hvf_pin {
    void *md;        /* IOMemoryDescriptor, opaque to C */
};

int      hvf_user_pin(struct hvf_pin *pin, void *task, uint64_t uva, uint64_t size);
/* Physical address of the byte at offset off, and in *len how many bytes
   from there are contiguous; 0 on failure. */
uint64_t hvf_user_pin_phys(struct hvf_pin *pin, uint64_t off, uint64_t *len);
void     hvf_user_unpin(struct hvf_pin *pin);

/* This machine's model (sysctl hw.model) as a string; its length, or 0. */
size_t hvf_model_name(char *name, size_t size);

/* Register a sleep/wake notifier: cb(1) on WillSleep, cb(0) on HasPoweredOn. */
int  hvf_sleep_watch_start(void (*cb)(int sleeping));
void hvf_sleep_watch_stop(void);
#ifdef __cplusplus
}
#endif
#endif

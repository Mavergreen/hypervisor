#ifndef HVF_EPT_H
#define HVF_EPT_H
#include <stdint.h>
#include "hvf_mem.h"

#define HVF_EPT_R 1u
#define HVF_EPT_W 2u
#define HVF_EPT_X 4u

struct hvf_ept_node;
/* Tables are allocated as mappings need them and freed only by
   hvf_ept_destroy. The caller serializes every call. */
struct hvf_ept {
    struct hvf_ept_node *root;      /* the PML4 */
    unsigned long        ntables;
    uint64_t             gen;
};

int      hvf_ept_init(struct hvf_ept *ept);
void     hvf_ept_destroy(struct hvf_ept *ept);
/* Make sure every table needed to map [gpa, gpa + size) exists, so that
   hvf_ept_map_page on that range cannot fail for want of memory. Tables made
   before a failure are kept; they map nothing. */
int      hvf_ept_reserve(struct hvf_ept *ept, uint64_t gpa, uint64_t size);
/* Map one 4 KiB page. gpa and hpa are page-aligned; perms is HVF_EPT_*. */
int      hvf_ept_map_page(struct hvf_ept *ept, uint64_t gpa, uint64_t hpa, uint32_t perms);
/* Remove the mapping for one page, if there is one. */
void     hvf_ept_unmap_page(struct hvf_ept *ept, uint64_t gpa);
/* Change the access allowed to one mapped page; nothing if it is not mapped. */
void     hvf_ept_protect_page(struct hvf_ept *ept, uint64_t gpa, uint32_t perms);
/* The host physical address a page maps to, or 0 if it is not mapped. */
uint64_t hvf_ept_lookup(const struct hvf_ept *ept, uint64_t gpa);
/* The EPTP value for the VMCS: 4-level walk, write-back paging structures. */
uint64_t hvf_ept_pointer(const struct hvf_ept *ept);

#endif

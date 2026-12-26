#ifndef HVF_EPT_H
#define HVF_EPT_H
#include <stdint.h>
#include "hvf_mem.h"

/* Enough paging-structure pages for a few scattered mappings. A real guest
   needs this to grow; the walking skeleton maps one page. */
#define HVF_EPT_MAX_TABLES 64

#define HVF_EPT_R 1u
#define HVF_EPT_W 2u
#define HVF_EPT_X 4u

struct hvf_ept {
    struct hvf_page table[HVF_EPT_MAX_TABLES];   /* table[0] is the PML4 */
    int             ntables;
};

int      hvf_ept_init(struct hvf_ept *ept);
void     hvf_ept_destroy(struct hvf_ept *ept);
/* Map one 4 KiB page. gpa and hpa are page-aligned; perms is HVF_EPT_*. */
int      hvf_ept_map_page(struct hvf_ept *ept, uint64_t gpa, uint64_t hpa, uint32_t perms);
/* Remove the mapping for one page, if there is one. Tables are kept. */
void     hvf_ept_unmap_page(struct hvf_ept *ept, uint64_t gpa);
/* The EPTP value for the VMCS: 4-level walk, write-back paging structures. */
uint64_t hvf_ept_pointer(const struct hvf_ept *ept);

#endif

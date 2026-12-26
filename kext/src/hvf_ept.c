/* Extended page tables, written from Intel SDM Vol 3C, "The Extended Page
   Table Mechanism (EPT)". Four levels, 4 KiB leaves only. */
#include "hvf_ept.h"
#include <string.h>

#define EPT_ADDR_MASK  0x000ffffffffff000ull
#define EPT_RWX        7ull
#define EPT_MEMTYPE_WB (6ull << 3)
#define EPT_WALK_4     (3ull << 3)     /* EPTP bits 5:3 = walk length - 1 */

static struct hvf_page *ept_new_table(struct hvf_ept *ept) {
    struct hvf_page *pg;
    if (ept->ntables >= HVF_EPT_MAX_TABLES) return 0;
    pg = &ept->table[ept->ntables];
    if (hvf_page_alloc(pg)) return 0;
    ept->ntables++;
    return pg;
}

static uint64_t *ept_table_va(struct hvf_ept *ept, uint64_t pa) {
    for (int i = 0; i < ept->ntables; i++)
        if (ept->table[i].pa == pa) return (uint64_t *)ept->table[i].va;
    return 0;
}

int hvf_ept_init(struct hvf_ept *ept) {
    memset(ept, 0, sizeof(*ept));
    return ept_new_table(ept) ? 0 : 1;
}

void hvf_ept_destroy(struct hvf_ept *ept) {
    for (int i = 0; i < ept->ntables; i++) hvf_page_free(&ept->table[i]);
    ept->ntables = 0;
}

int hvf_ept_map_page(struct hvf_ept *ept, uint64_t gpa, uint64_t hpa, uint32_t perms) {
    uint64_t *t;
    if (!ept->ntables) return 1;
    if ((gpa & ~EPT_ADDR_MASK) || (hpa & ~EPT_ADDR_MASK)) return 1;
    /* A 4-level walk translates 48 bits; higher bits would alias. */
    if (gpa >> 48) return 1;
    /* Writable but not readable is an EPT misconfiguration. */
    if (!(perms & HVF_EPT_R) || (perms & ~7u)) return 1;
    t = (uint64_t *)ept->table[0].va;
    for (int shift = 39; shift > 12; shift -= 9) {
        uint64_t *e = &t[(gpa >> shift) & 0x1ff];
        if (!(*e & EPT_RWX)) {
            struct hvf_page *pg = ept_new_table(ept);
            if (!pg) return 1;
            /* Non-leaf: all access allowed here, the leaf decides. */
            *e = pg->pa | EPT_RWX;
        }
        t = ept_table_va(ept, *e & EPT_ADDR_MASK);
        if (!t) return 1;
    }
    t[(gpa >> 12) & 0x1ff] = hpa | perms | EPT_MEMTYPE_WB;
    return 0;
}

void hvf_ept_unmap_page(struct hvf_ept *ept, uint64_t gpa) {
    uint64_t *t;
    if (!ept->ntables || (gpa >> 48)) return;
    t = (uint64_t *)ept->table[0].va;
    for (int shift = 39; shift > 12; shift -= 9) {
        uint64_t e = t[(gpa >> shift) & 0x1ff];
        if (!(e & EPT_RWX)) return;
        t = ept_table_va(ept, e & EPT_ADDR_MASK);
        if (!t) return;
    }
    t[(gpa >> 12) & 0x1ff] = 0;
}

uint64_t hvf_ept_pointer(const struct hvf_ept *ept) {
    return ept->table[0].pa | EPT_WALK_4 | 6ull;
}

/* Extended page tables, written from Intel SDM Vol 3C, "The Extended Page
   Table Mechanism (EPT)". Four levels, 4 KiB leaves only. */
#include "hvf_ept.h"
#include "hvf_count.h"
#include <mach/vm_param.h>
#include <string.h>
#include <sys/malloc.h>

#define EPT_ADDR_MASK  0x000ffffffffff000ull
#define EPT_RWX        7ull
#define EPT_MEMTYPE_WB (6ull << 3)
#define EPT_WALK_4     (3ull << 3)     /* EPTP bits 5:3 = walk length - 1 */

/* One paging-structure page. The CPU follows physical addresses; the kext
   cannot turn those back into pointers, so each table that points at other
   tables keeps the pointers beside it. Tables of leaves have no such array. */
struct hvf_ept_node {
    struct hvf_page      pg;
    struct hvf_ept_node *child[];
};

/* level 4 is the PML4, level 1 a table of leaves. */
static struct hvf_ept_node *node_new(struct hvf_ept *ept, int level) {
    size_t sz = sizeof(struct hvf_ept_node)
              + (level > 1 ? 512 * sizeof(struct hvf_ept_node *) : 0);
    if (hvf_wired_reserve(PAGE_SIZE)) return 0;
    struct hvf_ept_node *n = (struct hvf_ept_node *)_MALLOC(sz, M_TEMP, M_WAITOK | M_ZERO);
    if (!n) { hvf_wired_release(PAGE_SIZE); return 0; }
    if (hvf_page_alloc(&n->pg)) { _FREE(n, M_TEMP); hvf_wired_release(PAGE_SIZE); return 0; }
    ept->ntables++;
    return n;
}

static void node_free(struct hvf_ept_node *n, int level) {
    if (!n) return;
    if (level > 1)
        for (int i = 0; i < 512; i++) node_free(n->child[i], level - 1);
    hvf_page_free(&n->pg);
    hvf_wired_release(PAGE_SIZE);
    _FREE(n, M_TEMP);
}

int hvf_ept_init(struct hvf_ept *ept) {
    memset(ept, 0, sizeof(*ept));
    ept->root = node_new(ept, 4);
    ept->gen = 1;
    return ept->root ? 0 : 1;
}

void hvf_ept_destroy(struct hvf_ept *ept) {
    node_free(ept->root, 4);
    ept->root = 0;
    ept->ntables = 0;
}

/* The entry for gpa in its table of leaves; with make, tables on the way are
   created. 0 if there is no such table. */
static uint64_t *leaf_entry(struct hvf_ept *ept, uint64_t gpa, int make) {
    struct hvf_ept_node *n = ept->root;
    /* A 4-level walk translates 48 bits; higher bits would alias. */
    if (!n || (gpa >> 48)) return 0;
    for (int level = 4; level > 1; level--) {
        unsigned i = (gpa >> (12 + 9 * (level - 1))) & 0x1ff;
        if (!n->child[i]) {
            struct hvf_ept_node *c;
            if (!make) return 0;
            c = node_new(ept, level - 1);
            if (!c) return 0;
            n->child[i] = c;
            /* Non-leaf: all access allowed here, the leaf decides. */
            ((uint64_t *)n->pg.va)[i] = c->pg.pa | EPT_RWX;
        }
        n = n->child[i];
    }
    return &((uint64_t *)n->pg.va)[(gpa >> 12) & 0x1ff];
}

int hvf_ept_reserve(struct hvf_ept *ept, uint64_t gpa, uint64_t size) {
    uint64_t end = gpa + size;
    if (end < gpa || end > (1ull << 48)) return 1;
    /* One table of leaves per 2 MiB. */
    for (uint64_t a = gpa & ~0x1fffffull; a < end; a += 0x200000)
        if (!leaf_entry(ept, a, 1)) return 1;
    return 0;
}

int hvf_ept_map_page(struct hvf_ept *ept, uint64_t gpa, uint64_t hpa, uint32_t perms) {
    uint64_t *e;
    if ((gpa & ~EPT_ADDR_MASK) || (hpa & ~EPT_ADDR_MASK) || !hpa) return 1;
    /* Writable but not readable is an EPT misconfiguration. */
    if (!(perms & HVF_EPT_R) || (perms & ~7u)) return 1;
    e = leaf_entry(ept, gpa, 1);
    if (!e) return 1;
    *e = hpa | perms | EPT_MEMTYPE_WB;
    ept->gen++;
    return 0;
}

void hvf_ept_unmap_page(struct hvf_ept *ept, uint64_t gpa) {
    uint64_t *e = leaf_entry(ept, gpa, 0);
    if (e && *e) { *e = 0; ept->gen++; }
}

void hvf_ept_protect_page(struct hvf_ept *ept, uint64_t gpa, uint32_t perms) {
    uint64_t *e = leaf_entry(ept, gpa, 0);
    if (!e || !(*e & EPT_RWX) || !(perms & HVF_EPT_R) || (perms & ~7u)) return;
    *e = (*e & ~EPT_RWX) | perms;
    ept->gen++;
}

uint64_t hvf_ept_lookup(const struct hvf_ept *ept, uint64_t gpa) {
    uint64_t *e = leaf_entry((struct hvf_ept *)ept, gpa, 0);
    return (e && (*e & EPT_RWX)) ? (*e & EPT_ADDR_MASK) : 0;
}

uint64_t hvf_ept_pointer(const struct hvf_ept *ept) {
    return ept->root->pg.pa | EPT_WALK_4 | 6ull;
}

/*
 * Extra recording modes (full sensor, All-Intra, ProRes): kernel/kern_modes.c
 *
 * Works like Lightbulb Studio and tools/mode_lab.py: every mode is a set of memory cells plus entries
 * for the camera's recording menu. The stock menu tables are copied to unused memory, the new entries
 * are added at the end, and the camera's pointers are moved to the copies.
 */

#include <string.h>
#include "lantern_internal.h"
#include "lantern_patch.h"
#include "lantern_modes.h"
#include "kern_modes_data.h"

#define N_CELLS  (sizeof(k_mode_cells) / sizeof(k_mode_cells[0]))
#define N_MODES  (sizeof(k_modes) / sizeof(k_modes[0]))
#define HI       0x100000000UL

_Static_assert(N_MODES <= 32U, "the mask has 32 bits");

#define MARKER_VA  0x1028D0F00UL  /* tells Lightbulb Studio which modes are on */
#define MARK_MAGIC 0x314D424CU    /* "LBM1" */

typedef struct {
    uint32_t stock, ring, limit, bytes;
    uint32_t ptr[2];  /* 0 = unused */
    bool     list;    /* 16-byte list rows; otherwise 2-byte whitelist entries */
    bool     always;  /* moved whenever any mode is on */
} menu_table_t;

static const menu_table_t k_tables[KMODES_TABLES] = {
    { 0x0FA00338U, 0x028CF000U, 0x028CFA00U, 0x4C0U, { 0x1CB4AA68U, 0U }, true,  true },
    { 0x1E7570E0U, 0x028CFA00U, 0x028D0000U, 332U,   { 0x1D001B00U, 0x1D001D50U }, false, true },
    { 0x0FA00808U, 0x028D0000U, 0x028D0A00U, 0x2A0U, { 0x1CB4AA30U, 0U }, true,  true },
    { 0x1E757230U, 0x028D0A00U, 0x028D0F00U, 212U,   { 0x1D001AF0U, 0x1D001D40U }, false, true },
    { 0x0FA000C8U, 0x028D1000U, 0x028D1A00U, 0x260U, { 0x1CB4A9F8U, 0U }, true,  false },
    { 0x1E757060U, 0x028D1A00U, 0x028D2000U, 124U,   { 0x1D001AF8U, 0x1D001D48U }, false, false },
};

static uint32_t g_mask;
static bool     g_foreign;        /* another tool set modes before we started */
static uint16_t g_want[N_CELLS];  /* op index + 1 that decides each cell, 0 = stock */

static uint8_t lp_kind(uint8_t k)
{
    return k == 0U ? LPATCH_OP_DRAM16 : k == 1U ? LPATCH_OP_DRAM32 : LPATCH_OP_CODE32;
}

static uint32_t rd32(uint32_t lo)            { return kern_cell_read(LPATCH_OP_DRAM32, HI + lo); }
static void     wr32(uint32_t lo, uint32_t v) { kern_cell_write(LPATCH_OP_DRAM32, HI + lo, v); }

uint32_t       kern_modes_count(void)     { return (uint32_t)N_MODES; }
const kmode_t *kern_modes_get(uint32_t i) { return i < N_MODES ? &k_modes[i] : NULL; }
uint32_t       kern_modes_mask(void)      { return g_mask; }
uint32_t       kern_modes_excl(uint32_t i) { return i < N_MODES ? k_mode_excl[i] : 0U; }

uint32_t kern_modes_clashing(uintptr_t addr, uint32_t width, uint32_t bits, uint32_t val)
{
    uint32_t out = 0U;
    for (uint32_t m = 0; m < N_MODES; m++)
        for (uint32_t k = 0; k < k_modes[m].op_count && !(out & (1U << m)); k++) {
            const kmode_op_t *op = &k_mode_ops[k_modes[m].op_start + k];
            uintptr_t ca = HI + k_mode_cells[op->cell].addr_lo;
            uint32_t cw = k_mode_cells[op->cell].kind == 0U ? 2U : 4U;
            if (addr + width <= ca || ca + cw <= addr) continue;
            for (uint32_t i = 0; i < width; i++) {
                uintptr_t x = addr + i;
                if (x < ca || x >= ca + cw) continue;
                uint32_t s = 8U * i, sc = 8U * (uint32_t)(x - ca);
                if ((((val >> s) ^ (op->val >> sc)) & (bits >> s) & 0xFFU) != 0U) { out |= 1U << m; break; }
            }
        }
    return out;
}

void kern_modes_init(void)
{
    g_mask = 0U;
    memset(g_want, 0, sizeof(g_want));
    g_foreign = rd32(k_tables[0].ptr[0]) == k_tables[0].ring;
}

static int find_cell(uint8_t lpatch_kind, uintptr_t addr)
{
    if (addr < HI || addr >= HI + 0x100000000UL) return -1;
    uint32_t lo = (uint32_t)(addr - HI);
    for (uint32_t i = 0; i < N_CELLS; i++)
        if (k_mode_cells[i].addr_lo == lo && lp_kind(k_mode_cells[i].kind) == lpatch_kind) return (int)i;
    return -1;
}

bool kern_modes_owns(uint8_t lpatch_kind, uintptr_t addr)
{
    if (g_mask == 0U) return false;
    int i = find_cell(lpatch_kind, addr);
    return i >= 0 && g_want[i] != 0U;
}

bool kern_modes_stock(uint8_t lpatch_kind, uintptr_t addr, uint32_t *out)
{
    int i = find_cell(lpatch_kind, addr);
    if (i < 0) return false;
    *out = k_mode_cells[i].stock;
    return true;
}

/* May this code cell hold `cur` right now? Stock, any mode's value, or a patch that is on. */
static bool code_known(uint32_t cell, uint32_t cur)
{
    const kmode_cell_t *c = &k_mode_cells[cell];
    if (cur == c->stock) return true;
    for (uint32_t k = 0; k < sizeof(k_mode_ops) / sizeof(k_mode_ops[0]); k++)
        if (k_mode_ops[k].cell == cell && k_mode_ops[k].val == cur) return true;
    return kern_patches_cell_value(LPATCH_OP_CODE32, HI + c->addr_lo, c->stock) == cur;
}

static uint32_t table_rows(uint32_t t, uint32_t mask, uint16_t *out, uint32_t max)
{
    uint32_t n = 0;
    for (uint32_t m = 0; m < N_MODES; m++) {
        if (!(mask & (1U << m))) continue;
        uint32_t q = k_modes[m].qid_start;
        for (uint32_t i = 0; i < t; i++) q += k_modes[m].rows[i];
        for (uint32_t i = 0; i < k_modes[m].rows[t]; i++, q++) {
            bool dup = false;
            for (uint32_t k = 0; k < n; k++) dup |= out[k] == k_mode_qids[q];
            if (dup) continue;
            if (n >= max) return max + 1U;
            out[n++] = k_mode_qids[q];
        }
    }
    return n;
}

int kern_modes_apply(uint32_t mask)
{
    static uint16_t next[N_CELLS];
    static uint16_t rows[KMODES_TABLES][96];
    static uint32_t n_rows[KMODES_TABLES];

    if (!kern_patches_preconditions_ok()) return -2;
    for (uint32_t m = 0; m < N_MODES; m++)
        if ((mask & (1U << m)) && (mask & k_mode_excl[m])) {
            lantern_log_printf("MODES: %s can't be on together with mask 0x%08x; nothing changed\n",
                               k_modes[m].id, (unsigned)(mask & k_mode_excl[m]));
            return -7;
        }

    /* Which op decides each cell. */
    memset(next, 0, sizeof(next));
    for (uint32_t m = 0; m < N_MODES; m++) {
        if (!(mask & (1U << m))) continue;
        for (uint32_t k = 0; k < k_modes[m].op_count; k++) {
            uint32_t op = (uint32_t)k_modes[m].op_start + k;
            if (next[k_mode_ops[op].cell] == 0U) next[k_mode_ops[op].cell] = (uint16_t)(op + 1U);
        }
    }

    /* Check everything before the first write. */
    for (uint32_t t = 0; t < KMODES_TABLES; t++) {
        const menu_table_t *mt = &k_tables[t];
        n_rows[t] = table_rows(t, mask, rows[t], 96U);
        uint32_t unit = mt->list ? 16U : 4U;
        if (n_rows[t] > 96U || mt->ring + mt->bytes + (n_rows[t] + 1U) * unit > mt->limit) return -3;
        for (uint32_t k = 0; k < 2U && mt->ptr[k]; k++) {
            uint32_t lo = rd32(mt->ptr[k]);
            if (rd32(mt->ptr[k] + 4U) != 1U || (lo != mt->stock && lo != mt->ring)) {
                lantern_log_printf("MODES: menu pointer 0x1%08x holds 0x%08x; nothing changed\n", (unsigned)mt->ptr[k], (unsigned)lo);
                return -4;
            }
        }
    }
    for (uint32_t i = 0; i < N_CELLS; i++) {
        if (!next[i] && !g_want[i] && !g_foreign) continue;
        const kmode_cell_t *c = &k_mode_cells[i];
        uint8_t kind = lp_kind(c->kind);
        if (!kern_patches_addr_allowed(kind, HI + c->addr_lo, c->kind == 0U ? 2U : 4U)) return -5;
        if (kind == LPATCH_OP_CODE32) {
            uint32_t cur = kern_cell_read(kind, HI + c->addr_lo);
            if (!code_known(i, cur)) {
                lantern_log_printf("MODES: unexpected code at 0x1%08x (0x%08x); nothing changed\n", (unsigned)c->addr_lo, (unsigned)cur);
                return -6;
            }
        }
    }

    /* Cells: the mode's value, or give the cell back to a patch that is on, or stock. */
    for (uint32_t i = 0; i < N_CELLS; i++) {
        if (!next[i] && !g_want[i] && !g_foreign) continue;
        const kmode_cell_t *c = &k_mode_cells[i];
        uint8_t kind = lp_kind(c->kind);
        uint32_t v = next[i] ? k_mode_ops[next[i] - 1U].val : kern_patches_cell_value(kind, HI + c->addr_lo, c->stock);
        if (kern_cell_read(kind, HI + c->addr_lo) != v) kern_cell_write(kind, HI + c->addr_lo, v);
    }

    /* Menu tables. The copy is complete before the pointer moves to it. */
    for (uint32_t t = 0; t < KMODES_TABLES; t++) {
        const menu_table_t *mt = &k_tables[t];
        bool moved = mask != 0U && (mt->always || n_rows[t] != 0U);
        if (moved) {
            for (uint32_t off = 0; off < mt->bytes; off += 4U) wr32(mt->ring + off, rd32(mt->stock + off));
            uint32_t a = mt->ring + mt->bytes;
            for (uint32_t k = 0; k < n_rows[t]; k++) {
                uint32_t q = rows[t][k];
                if (mt->list) {
                    wr32(a, 0x01010000U | q); wr32(a + 4U, 0U); wr32(a + 8U, 0U); wr32(a + 12U, 0U);
                    a += 16U;
                } else {
                    wr32(a, q | ((0x8000U | q) << 16));
                    a += 4U;
                }
            }
            if (mt->list) { wr32(a, 0xFFFFU); wr32(a + 4U, 0U); wr32(a + 8U, 0U); wr32(a + 12U, 0U); }
            else          { wr32(a, 0xFFFFFFFFU); }
            /* 4:2:2 twins of an added entry show its text but keep their stock size: point their rows at
             * the added entry, so the list can't offer a picture that records green. */
            for (uint32_t m = 0; m < N_MODES; m++) {
                if (!(mask & (1U << m))) continue;
                for (uint32_t k = 0; k < k_modes[m].swap_count; k++) {
                    const kmode_swap_t *sw = &k_mode_swaps[k_modes[m].swap_start + k];
                    if (sw->table == t && sw->off < mt->bytes) wr32(mt->ring + sw->off, sw->word);
                }
            }
        }
        for (uint32_t k = 0; k < 2U && mt->ptr[k]; k++) wr32(mt->ptr[k], moved ? mt->ring : mt->stock);
    }
    wr32((uint32_t)(MARKER_VA - HI),       mask ? MARK_MAGIC : 0U);
    wr32((uint32_t)(MARKER_VA - HI) + 4U,  mask);
    wr32((uint32_t)(MARKER_VA - HI) + 8U,  ~mask);
    wr32((uint32_t)(MARKER_VA - HI) + 12U, KMODES_CATALOG_ID);

    memcpy(g_want, next, sizeof(g_want));
    g_mask = mask;
    g_foreign = false;
    lantern_log_printf("MODES: mask 0x%08x, %u list entries\n", (unsigned)mask, (unsigned)n_rows[0]);
    return 0;
}

#ifdef LANTERN_HOST_TEST
void kern_modes_host_seed(void (*code)(uintptr_t, uint32_t), void (*dram)(uintptr_t, uint32_t))
{
    for (uint32_t i = 0; i < N_CELLS; i++) {
        const kmode_cell_t *c = &k_mode_cells[i];
        if (c->kind == 2U)      code(HI + c->addr_lo, c->stock);
        else                    dram(HI + c->addr_lo, c->stock);
    }
    for (uint32_t t = 0; t < KMODES_TABLES; t++)
        for (uint32_t k = 0; k < 2U && k_tables[t].ptr[k]; k++) {
            dram(HI + k_tables[t].ptr[k], k_tables[t].stock);
            dram(HI + k_tables[t].ptr[k] + 4U, 1U);
        }
}
#endif

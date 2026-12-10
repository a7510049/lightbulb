#ifndef LANTERN_MODES_H
#define LANTERN_MODES_H

#include <stdint.h>
#include <stdbool.h>

/* Extra recording modes: full-sensor modes, All-Intra and ProRes.
 * The data (kernel/kern_modes_data.h) is made from tools/mode_lab.py, the same source Studio uses.
 * Modes add up. Two that need the same settings with different values can't be on together:
 * switching one on switches the other off (6K XPan 60p with 3K Open Gate 60p kept recording). */

#define KMODES_TABLES 6U /* menu list + whitelist for 59.94, 50 and 24 Hz */

typedef struct { uint32_t addr_lo; uint32_t stock; uint8_t kind; } kmode_cell_t;
typedef struct { uint32_t val; uint16_t cell; } kmode_op_t;
typedef struct { uint32_t word; uint16_t off; uint8_t table; } kmode_swap_t;  /* MOV list row -> word */
typedef struct {
    char     id[24];
    char     name[32];
    char     desc[64];
    uint16_t op_start, op_count;
    uint16_t qid_start;
    uint8_t  rows[KMODES_TABLES];
    uint8_t  tested;
    uint16_t swap_start;
    uint8_t  swap_count;  /* k_mode_swaps rows written after the list is copied */
} kmode_t;

uint32_t       kern_modes_count(void);
const kmode_t *kern_modes_get(uint32_t i);
uint32_t       kern_modes_mask(void);              /* modes that are on now */
int            kern_modes_apply(uint32_t mask);    /* 0 = done, <0 = nothing was changed, -7 = modes can't be on together */
uint32_t       kern_modes_excl(uint32_t i);        /* modes that can't be on together with mode i */
/* Modes that set the same memory as a write deciding `bits` of [addr, addr + width) to `val`, to
 * other values. Such a patch can't be on together with them, like two modes. */
uint32_t       kern_modes_clashing(uintptr_t addr, uint32_t width, uint32_t bits, uint32_t val);
bool           kern_modes_owns(uint8_t lpatch_kind, uintptr_t addr);   /* an active mode uses this cell */
bool           kern_modes_stock(uint8_t lpatch_kind, uintptr_t addr, uint32_t *out);
void           kern_modes_init(void);
#ifdef LANTERN_HOST_TEST
void           kern_modes_host_seed(void (*code)(uintptr_t, uint32_t), void (*dram)(uintptr_t, uint32_t));
#endif

#endif

/*
 * Lightbulb OS: camera patch registry (kernel/kern_patches.c)
 *
 * Every patch is built in. All changes are volatile as of now (battery pull = 100% stock).
 *   - Noise reduction and sharpening: code and table changes only, no direct register writes
 *   - Sizes, bitrates and the sensor lab also update the camera's own menu labels
 *   - Recording modes, All-Intra and ProRes come from kern_modes.c (same data as Studio)
 * Patches without a camera test are in the EXPERIMENTAL tab.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "lantern_internal.h"
#include "lantern_patch.h"
#include "lantern_modes.h"

#define MAX_SAVED_CELLS 512U

typedef struct {
    uint8_t   kind;
    uint8_t   used;
    uint16_t  _pad;
    uintptr_t addr;
    uint32_t  orig_val;
} saved_cell_t;

static lantern_patch_t g_patches[LANTERN_MAX_PATCHES];
static uint32_t        g_patch_count   = 0;
static saved_cell_t    g_saved[MAX_SAVED_CELLS];
static bool            g_tdnr_all_floor = true;

#ifdef LANTERN_HOST_TEST
#define HOST_SIM_CELLS 4096U
#define HOST_CODE_CELLS 256U
static uint16_t  g_host_tdnr_tbl[21];
static uint16_t  g_host_bldof_tbl[8];
static bool      g_host_tdnr_ready = false;
static uint32_t  g_host_dram32[HOST_SIM_CELLS];
static uintptr_t g_host_dram32_addr[HOST_SIM_CELLS];
static uint32_t  g_host_dram32_n = 0;

static uint32_t  g_host_code32[HOST_CODE_CELLS];
static uintptr_t g_host_code32_addr[HOST_CODE_CELLS];
static uint32_t  g_host_code32_n = 0;
static bool      g_host_code_ready = false;

static void host_code_seed(uintptr_t addr, uint32_t stock_insn)
{
    for (uint32_t i = 0; i < g_host_code32_n; i++)
        if (g_host_code32_addr[i] == addr) return;
    if (g_host_code32_n < HOST_CODE_CELLS) {
        g_host_code32_addr[g_host_code32_n] = addr;
        g_host_code32[g_host_code32_n]      = stock_insn;
        g_host_code32_n++;
    }
}

static void host_dram_seed(uintptr_t addr, uint32_t stock_val)
{
    for (uint32_t i = 0; i < g_host_dram32_n; i++) {
        if (g_host_dram32_addr[i] == addr) { g_host_dram32[i] = stock_val; return; }
    }
    if (g_host_dram32_n < HOST_SIM_CELLS) {
        g_host_dram32_addr[g_host_dram32_n] = addr;
        g_host_dram32[g_host_dram32_n]      = stock_val;
        g_host_dram32_n++;
    }
}

static void host_tdnr_ensure_init(void)
{
    if (!g_host_tdnr_ready) {
        for (int i = 0; i < 15; i++) g_host_tdnr_tbl[i] = 0x8080U;
        g_host_tdnr_tbl[15] = 0x8680U;
        g_host_tdnr_tbl[16] = 0x8C80U;
        g_host_tdnr_tbl[17] = 0x9380U;
        g_host_tdnr_tbl[18] = 0x9980U;
        g_host_tdnr_tbl[19] = 0xA080U;
        g_host_tdnr_tbl[20] = 0xA680U;
        static const uint16_t k_bldof_stk[8] = {
            0x0000U, 0x0000U, 0x0000U, 0x0000U, 0x0030U, 0x0080U, 0x00C0U, 0x00F0U
        };
        memcpy(g_host_bldof_tbl, k_bldof_stk, sizeof(k_bldof_stk));
        g_host_tdnr_ready = true;
    }
    if (!g_host_code_ready) {
        g_host_code32_n = 0;
        /* True 0% 3DNR IM_3DNR_Set_Alpha */
        host_code_seed(S5II_SW_TDNR_ALPHA_SEL_VA, S5II_SW_TDNR_ALPHA_SEL_STOCK);
        host_code_seed(S5II_SW_TDNR_ALPHA_LO_VA,  S5II_SW_TDNR_ALPHA_LO_STOCK);
        host_code_seed(S5II_SW_TDNR_ALPHA_HI_VA,  S5II_SW_TDNR_ALPHA_HI_STOCK);
        /* R2Y & CNR software bypasses */
        host_code_seed(S5II_SW_R2Y_YNR_VA,        S5II_SW_R2Y_YNR_STOCK);
        host_code_seed(S5II_SW_R2Y_EDGENR_VA,     S5II_SW_R2Y_EDGENR_STOCK);
        host_code_seed(S5II_SW_R2Y_HIGHEDGE_VA,   S5II_SW_R2Y_HIGHEDGE_STOCK);
        host_code_seed(S5II_SW_R2Y_MEDEDGE_VA,    S5II_SW_R2Y_MEDEDGE_STOCK);
        host_code_seed(S5II_SW_R2Y_LOWEDGE_VA,    S5II_SW_R2Y_LOWEDGE_STOCK);
        host_code_seed(S5II_SW_CNR_OTFC_0_VA,     S5II_SW_CNR_OTFC_0_STOCK);
        host_code_seed(S5II_SW_CNR_OTFC_1_VA,     S5II_SW_CNR_OTFC_1_STOCK);
        host_code_seed(S5II_SW_CNR_OTFC_2_VA,     S5II_SW_CNR_OTFC_2_STOCK);
        host_code_seed(S5II_SW_CNR_OTFC_P0_VA,    S5II_SW_CNR_OTFC_P0_STOCK);
        host_code_seed(S5II_SW_CNR_OTFC_P1_VA,    S5II_SW_CNR_OTFC_P1_STOCK);
        host_code_seed(S5II_SW_CNR_OTFC_P2_VA,    S5II_SW_CNR_OTFC_P2_STOCK);
        host_code_seed(0x11DA61254UL, 0x39400022U);
        host_code_seed(0x11DA6126CUL, 0x39400422U);
        host_code_seed(0x11DAC1698UL, 0x33000062U);
        host_code_seed(0x11DAC4F44UL, 0xB9330002U);
        host_code_seed(0x11DAC11D4UL, 0xB9340002U);
        host_code_seed(0x11DAC09B8UL, 0xB9310003U);
        host_code_seed(0x11DAC0ECCUL, 0xB9321402U);
        /* B25: setup-path enable bits and the 3DNR weight read */
        host_code_seed(S5II_SW_R2Y_HIGHEDGE_CFG_VA, S5II_SW_R2Y_HIGHEDGE_CFG_STOCK);
        host_code_seed(S5II_SW_R2Y_MEDEDGE_CFG_VA,  S5II_SW_R2Y_MEDEDGE_CFG_STOCK);
        host_code_seed(S5II_SW_R2Y_LOWEDGE_CFG_VA,  S5II_SW_R2Y_LOWEDGE_CFG_STOCK);
        host_code_seed(S5II_SW_R2Y_CSY_CFG_VA,      S5II_SW_R2Y_CSY_CFG_STOCK);
        host_code_seed(S5II_SW_TDNR_WGHT_VA,        S5II_SW_TDNR_WGHT_STOCK);
        host_code_seed(0x11CF7F9B4UL, 0x1A801294U);
        /* MOVZ dimension sites for 5.9K/CS6K and 6K Open Gate */
        host_code_seed(0x11CE5A05CUL, 0x5282E000U); /* 5888 */
        host_code_seed(0x11CE5A064UL, 0x52819E00U); /* 3312 */
        host_code_seed(0x11D153C98UL, 0x5282E000U);
        host_code_seed(0x11D153CA0UL, 0x52819E00U);
        host_code_seed(0x11D2AEA2CUL, 0x5282E000U);
        host_code_seed(0x11D2AEA34UL, 0x52819E00U);
        host_code_seed(0x11CE5A084UL, 0x5282E800U); /* 5952 */
        host_code_seed(0x11CE5A08CUL, 0x5281F000U); /* 3968 */
        host_code_seed(0x11D153CD4UL, 0x5282E800U);
        host_code_seed(0x11D153CDCUL, 0x5281F000U);

        /* Seed proven stock DRAM32 cells for host verification */
        host_dram_seed(S5II_R2Y_HIGHEDGE_SHDW_VA, 0x05110005U);
        host_dram_seed(S5II_R2Y_LOWEDGE_SHDW_VA,  0x00110005U);
        host_dram_seed(S5II_R2Y_MEDEDGE_SHDW_VA,  0x08110005U);
        host_dram_seed(0x11DD087A8UL, S5II_HEVC_BR_200M_LO32);
        host_dram_seed(0x11DD087C0UL, S5II_HEVC_BR_200M_LO32);
        host_dram_seed(0x11DD09918UL, S5II_HEVC_BR_200M_LO32);
        host_dram_seed(0x11DD09930UL, S5II_HEVC_BR_200M_LO32);
        host_dram_seed(0x11DC3F834UL, 192000000U);
        host_dram_seed(0x11DC3F838UL, 200000U);
        host_dram_seed(0x11DD0A0C8UL, S5II_HEVC_BR_50M_LO32);
        host_dram_seed(0x11DC37794UL, 48000000U);
        host_dram_seed(0x11DC37798UL, 50000U);
        host_dram_seed(S5II_HEVC_BR_300M_VAL0_VA, 300000000U);
        host_dram_seed(S5II_HEVC_BR_300M_VAL1_VA, 300000000U);
        host_dram_seed(0x11DD08858UL, 0x1DC3ED88U);
        host_dram_seed(0x11DD0CCF8UL, 0x1DD15BC0U);
        host_dram_seed(0x11EADA6C8UL, 0x1EAD9570U);
        host_dram_seed(0x11EADA788UL, 0x1EADA530U);
        /* Recording modes: stock cells and menu pointers */
        kern_modes_host_seed(host_code_seed, host_dram_seed);
        g_host_code_ready = true;
    }
}

uint16_t kern_patches_host_read_tdnr0(void)
{
    host_tdnr_ensure_init();
    return g_host_tdnr_tbl[0];
}

uint32_t kern_patches_host_read_code32(uintptr_t addr)
{
    host_tdnr_ensure_init();
    for (uint32_t i = 0; i < g_host_code32_n; i++) {
        if (g_host_code32_addr[i] == addr) return g_host_code32[i];
    }
    return 0U;
}

uint32_t kern_patches_host_read_dram32(uintptr_t addr)
{
    host_tdnr_ensure_init();
    for (uint32_t i = 0; i < g_host_dram32_n; i++) {
        if (g_host_dram32_addr[i] == addr) return g_host_dram32[i];
    }
    return 0U;
}

/* Stands in for the firmware changing a cell behind the patch engine's back. */
void kern_patches_host_write_dram32(uintptr_t addr, uint32_t val)
{
    host_tdnr_ensure_init();
    host_dram_seed(addr, val);
}
#endif

/* ---------- Safety Guardrails & Preconditions ---------- */

void kern_patches_get_precond_diag(uint16_t *model_out, uint16_t *fw16_out, uint16_t *nr10_out)
{
#ifndef LANTERN_HOST_TEST
    uint16_t model = *(volatile uint16_t *)S5II_MODEL_VA;
    uint16_t fw16  = (uint16_t)(*(volatile uint32_t *)S5II_FW_VA & 0xFFFFU);
    uint16_t nr10  = *(volatile uint16_t *)S5II_TDNR_MOVIE_NR10_VA;
#else
    host_tdnr_ensure_init();
    uint16_t model = S5II_MODEL_EXPECTED;
    uint16_t fw16  = S5II_FW_LOW16_EXPECTED;
    uint16_t nr10  = g_host_tdnr_tbl[20];
#endif
    if (model_out) *model_out = model;
    if (fw16_out)  *fw16_out  = fw16;
    if (nr10_out)  *nr10_out  = nr10;
}

bool kern_patches_preconditions_ok(void)
{
    uint16_t model = 0, fw16 = 0, nr10 = 0;
    kern_patches_get_precond_diag(&model, &fw16, &nr10);
    return (model == S5II_MODEL_EXPECTED &&
            fw16  == S5II_FW_LOW16_EXPECTED &&
            nr10  == S5II_TDNR_MOVIE_NR10_STOCK);
}

bool kern_patches_addr_allowed(uint8_t kind, uintptr_t addr, uint32_t span_bytes)
{
    if (span_bytes == 0U || span_bytes > 256U)
        return false;
    uintptr_t end = addr + (uintptr_t)span_bytes;
    if (end < addr)
        return false;

    if (kind == LPATCH_OP_MMIO32) {
        if ((addr & 3UL) != 0UL) return false;
        return (addr >= 0x16200000UL && end <= 0x164A0000UL);
    }

    if (kind == LPATCH_OP_CODE32) {
        if ((addr & 3UL) != 0UL || span_bytes != 4U) return false;
        /* Surgical whitelist: ONLY proven MC8223 FW 3.7 ISP driver & MOVZ dim sites.
         * Cave (0x11FCFxxxx), TSK4302, flash, and all other code remain BLOCKED. */
        if (addr >= 0x11DA61530UL && end <= 0x11DA61590UL) return true; /* IM_3DNR_Set_Alpha */
        if (addr >= 0x11DA698C0UL && end <= 0x11DA69D00UL) return true; /* IM_CNR OTF_C */
        if (addr >= 0x11DABEEB0UL && end <= 0x11DAC0700UL) return true; /* IM_R2Y */
        static const uint32_t k_code[][2] = { /* 0x1_0000_0000 + [lo, hi) */
            { 0x1DA61254U, 0x1DA61270U }, /* Spatial NR */
            { 0x1DAC09B8U, 0x1DAC09BCU }, { 0x1DAC0ECCU, 0x1DAC0ED0U }, /* Edge dot-noise, CRef edge adjust */
            { 0x1DAC11D4U, 0x1DAC11D8U }, { 0x1DAC4F44U, 0x1DAC4F48U }, /* R2Y color NR, skin smoothing */
            { 0x1DAC1698U, 0x1DAC169CU }, { 0x1DAC148CU, 0x1DAC1490U }, /* Color suppression (tuning, setup) */
            { 0x1D217654U, 0x1D217658U }, /* pq_3dnr.c weight read */
            { 0x1CF7F9B4U, 0x1CF7F9B8U }, /* 5.9K/6K time limit */
            { 0x1D064EC8U, 0x1D064ECCU }, { 0x1D064F08U, 0x1D064F0CU }, /* ProRes size, All-Intra rate gates */
            /* Recording modes: image size, live view, menu badge */
            { 0x1CB4A2A0U, 0x1CB4A2E0U }, { 0x1CE59DD0U, 0x1CE5A0D0U }, { 0x1D14E300U, 0x1D14E340U },
            { 0x1D14F800U, 0x1D14F840U }, { 0x1D153B70U, 0x1D153E00U }, { 0x1D157B20U, 0x1D157B50U },
            { 0x1D158420U, 0x1D158450U }, { 0x1D15AF40U, 0x1D15AF60U }, { 0x1D15BC20U, 0x1D15BC50U },
            { 0x1D253010U, 0x1D253050U }, { 0x1D2AC41CU, 0x1D2AC428U }, { 0x1D2ACA20U, 0x1D2ACE00U },
            { 0x1D2AEA10U, 0x1D2AEA50U },
            { 0x1D2AEE70U, 0x1D2AEE90U }, { 0x1D2F5750U, 0x1D2F5780U }, { 0x1D325440U, 0x1D325480U },
            { 0x1D3287E0U, 0x1D328820U }, { 0x1D363B50U, 0x1D363BC4U },
            { 0x1F5372A0U, 0x1F5374D0U }, { 0x1F560AA0U, 0x1F560AB0U }, { 0x1F7A3388U, 0x1F7A3398U },
            { 0x1F8DCD58U, 0x1F8DCD68U },
        };
        for (uint32_t i = 0; i < sizeof(k_code) / sizeof(k_code[0]); i++)
            if (addr >= 0x100000000UL + k_code[i][0] && end <= 0x100000000UL + k_code[i][1]) return true;
        return false;
    }

    if (kind == LPATCH_OP_DRAM16 || kind == LPATCH_OP_DRAM32) {
        uintptr_t align = (kind == LPATCH_OP_DRAM16) ? 1UL : 3UL;
        if ((addr & align) != 0UL) return false;
        /* Strictly block cave/handler/TSK4302/flash AND live EEPROM mirrors (0x10F810000..0x10F88FFFF);
         * permit ONLY proven volatile data tables. */
        if (addr >= 0x10FA00300UL && end <= 0x10FA00B00UL) return true; /* NTSC/PAL MOV UI tables */
        if (addr >= 0x10FA4EC00UL && end <= 0x10FA53600UL) return true; /* 459-mode GUI descriptor table */
        if (addr >= 0x110C83000UL && end <= 0x110CA0000UL) return true; /* Live pq_drv context */
        if (addr >= 0x1172B0000UL && end <= 0x117880000UL) return true; /* Live sensor/pipe .bss */
        if (addr >= 0x117D1A510UL && end <= 0x117D1A538UL) return true; /* IM_R2Y Edge .bss shadow */
        if (addr >= 0x1028CF000UL && end <= 0x1028D2000UL) return true; /* Copies of the recording menu tables */
        if (addr >= 0x10F9FEF40UL && end <= 0x10F9FEF80UL) return true; /* Rec File Format list */
        if (addr >= 0x11CB4A9F0UL && end <= 0x11CB4AA80UL) return true; /* Recording menu pointers */
        if (addr >= 0x11D001AE0UL && end <= 0x11D001D60UL) return true; /* Whitelist pointers */
        if (addr >= 0x11DC22600UL && end <= 0x11DC40800UL) return true; /* Bitrate and encoder settings */
        if (addr >= 0x11DCA7200UL && end <= 0x11DCAA540UL) return true; /* Gaia HEVC RC pipe tables (FHD HFR) */
        if (addr >= 0x11DD08000UL && end <= 0x11DD17800UL) return true; /* HEVC Master Mode + TILE tables */
        if (addr >= 0x11EAB4C00UL && end <= 0x11EAB4F00UL) return true; /* Sensor mode per slot */
        if (addr >= 0x11EABEF00UL && end <= 0x11EABF1B0UL) return true; /* Sensor crop table */
        if (addr >= 0x11EAC99E0UL && end <= 0x11EAC9A40UL) return true; /* Live view aspect */
        if (addr >= 0x11EADAC00UL && end <= 0x11EADB0F0UL) return true; /* Sensor timing table */
        if (addr >= 0x11E757000UL && end <= 0x11E757400UL) return true; /* Rec Quality whitelists */
        if (addr >= 0x11EADA6B0UL && end <= 0x11EADA840UL) return true; /* IMX410 24-mode table */
        if (addr >= 0x11F200000UL && end <= 0x11F2C0000UL) return true; /* UTF-16LE GUI label strings */
        if (addr >= LANTERN_RING_START && end <= LANTERN_RING_END) return true; /* Idle ring */
        return false;
    }

    return false;
}

/* ---------- Low-Level Volatile Cell Read / Write / Save / Restore ---------- */

static uint32_t cell_read(uint8_t kind, uintptr_t addr)
{
    if (kind == LPATCH_OP_MMIO32) {
        return lantern_mmio_read32(addr);
    }
#ifndef LANTERN_HOST_TEST
    if (kind == LPATCH_OP_DRAM16) {
        return (uint32_t)(*(volatile uint16_t *)addr);
    }
    if (kind == LPATCH_OP_DRAM32 || kind == LPATCH_OP_CODE32) {
        return *(volatile uint32_t *)addr;
    }
#else
    host_tdnr_ensure_init();
    if (kind == LPATCH_OP_DRAM16) {
        if (addr >= S5II_TDNR_MOVIE_TBL_VA &&
            addr < S5II_TDNR_MOVIE_TBL_VA + 42UL) {
            return (uint32_t)g_host_tdnr_tbl[(addr - S5II_TDNR_MOVIE_TBL_VA) / 2UL];
        }
        if (addr >= S5II_TDNR_BLDOF_TBL_VA &&
            addr < S5II_TDNR_BLDOF_TBL_VA + 16UL) {
            return (uint32_t)g_host_bldof_tbl[(addr - S5II_TDNR_BLDOF_TBL_VA) / 2UL];
        }
    }
    if (kind == LPATCH_OP_CODE32) {
        for (uint32_t i = 0; i < g_host_code32_n; i++) {
            if (g_host_code32_addr[i] == addr) return g_host_code32[i];
        }
        return 0U;
    }
    for (uint32_t i = 0; i < g_host_dram32_n; i++) {
        if (g_host_dram32_addr[i] == addr) return g_host_dram32[i];
    }
#endif
    return 0U;
}

static void cell_write(uint8_t kind, uintptr_t addr, uint32_t val)
{
    if (kind == LPATCH_OP_MMIO32) {
#ifndef LANTERN_HOST_TEST
        *(volatile uint32_t *)addr = val;
        __asm__ volatile("dsb sy" ::: "memory");
#else
        host_hal_set_mmio((uint64_t)addr, val);
#endif
        return;
    }
#ifndef LANTERN_HOST_TEST
    if (kind == LPATCH_OP_DRAM16) {
        *(volatile uint16_t *)addr = (uint16_t)(val & 0xFFFFU);
        lantern_dc_cvac_range(addr, 2U);
        __asm__ volatile("dsb sy" ::: "memory");
        return;
    }
    if (kind == LPATCH_OP_DRAM32) {
        *(volatile uint32_t *)addr = val;
        lantern_dc_cvac_range(addr, 4U);
        __asm__ volatile("dsb sy" ::: "memory");
        return;
    }
    if (kind == LPATCH_OP_CODE32) {
        *(volatile uint32_t *)addr = val;
        lantern_flush_code_smp(addr, 4U);
        return;
    }
#else
    host_tdnr_ensure_init();
    if (kind == LPATCH_OP_DRAM16) {
        if (addr >= S5II_TDNR_MOVIE_TBL_VA &&
            addr < S5II_TDNR_MOVIE_TBL_VA + 42UL) {
            g_host_tdnr_tbl[(addr - S5II_TDNR_MOVIE_TBL_VA) / 2UL] = (uint16_t)(val & 0xFFFFU);
            return;
        }
        if (addr >= S5II_TDNR_BLDOF_TBL_VA &&
            addr < S5II_TDNR_BLDOF_TBL_VA + 16UL) {
            g_host_bldof_tbl[(addr - S5II_TDNR_BLDOF_TBL_VA) / 2UL] = (uint16_t)(val & 0xFFFFU);
            return;
        }
    }
    if (kind == LPATCH_OP_CODE32) {
        for (uint32_t i = 0; i < g_host_code32_n; i++) {
            if (g_host_code32_addr[i] == addr) {
                g_host_code32[i] = val;
                return;
            }
        }
        return;
    }
    for (uint32_t i = 0; i < g_host_dram32_n; i++) {
        if (g_host_dram32_addr[i] == addr) {
            g_host_dram32[i] = val;
            return;
        }
    }
    if (g_host_dram32_n < HOST_SIM_CELLS) {
        g_host_dram32_addr[g_host_dram32_n] = addr;
        g_host_dram32[g_host_dram32_n] = val;
        g_host_dram32_n++;
    }
#endif
}

uint32_t kern_cell_read(uint8_t kind, uintptr_t addr)                { return cell_read(kind, addr); }
void     kern_cell_write(uint8_t kind, uintptr_t addr, uint32_t val) { cell_write(kind, addr, val); }

uint32_t kern_patches_cell_value(uint8_t kind, uintptr_t addr, uint32_t stock)
{
    uint32_t v = stock;
    for (uint32_t i = 0; i < g_patch_count; i++) {
        const lantern_patch_t *p = &g_patches[i];
        if (p->cur_choice == 0U) continue;
        const lantern_patch_choice_t *ch = &p->choices[p->cur_choice];
        for (uint8_t k = 0; k < ch->op_count; k++) {
            const lantern_patch_op_t *op = &ch->ops[k];
            if (op->kind != kind) continue;
            uint16_t stride = op->stride ? op->stride : ((kind == LPATCH_OP_DRAM16) ? 2U : 4U);
            for (uint8_t n = 0; n < (op->count ? op->count : 1U); n++)
                if (op->addr + (uintptr_t)n * stride == addr)
                    v = (kind == LPATCH_OP_CODE32) ? op->set_val : ((v & ~op->clear_mask) | op->set_val);
        }
    }
    return v;
}

static saved_cell_t *find_saved_cell(uint8_t kind, uintptr_t addr)
{
    for (uint32_t i = 0; i < MAX_SAVED_CELLS; i++) {
        if (g_saved[i].used && g_saved[i].kind == kind && g_saved[i].addr == addr)
            return &g_saved[i];
    }
    return NULL;
}

static void save_cell_once(uint8_t kind, uintptr_t addr)
{
    if (find_saved_cell(kind, addr) != NULL)
        return;
    for (uint32_t i = 0; i < MAX_SAVED_CELLS; i++) {
        if (!g_saved[i].used) {
            g_saved[i].kind     = kind;
            g_saved[i].used     = 1U;
            g_saved[i].addr     = addr;
            /* A recording mode may be using this cell right now: its stock value is known. */
            if (!kern_modes_stock(kind, addr, &g_saved[i].orig_val))
                g_saved[i].orig_val = cell_read(kind, addr);
            return;
        }
    }
}

/* Puts back the bits in `mask` from the saved value. The firmware keeps changing the other bits of a
 * read-modify-write cell (the R2Y edge shadow words hold flags and a strength besides the enable
 * bit), so writing the whole saved word would put old values back. */
static void restore_cell(uint8_t kind, uintptr_t addr, uint32_t mask)
{
    saved_cell_t *sc = find_saved_cell(kind, addr);
    if (!sc || kern_modes_owns(kind, addr)) return; /* recording modes win */
    uint32_t v = sc->orig_val;
    if (mask != 0xFFFFFFFFU) v = (cell_read(kind, addr) & ~mask) | (v & mask);
    cell_write(kind, addr, v);
}

/* The bits an op owns in its cell. Code words keep the stock instruction in clear_mask, and a
 * 16-bit op owns its whole cell. */
static uint32_t op_owned_bits(const lantern_patch_op_t *op)
{
    if (op->kind == LPATCH_OP_CODE32 || op->kind == LPATCH_OP_DRAM16) return 0xFFFFFFFFU;
    return op->clear_mask | op->set_val;
}

/* What one apply did, so the menu and the log can say exactly what happened. */
typedef struct {
    uint16_t written;    /* cells changed */
    uint16_t already;    /* cells that already held the patched value */
    uint16_t blocked;    /* ops refused by the address guardrail */
    uint16_t mismatch;   /* code words that were neither stock nor patched */
    uint16_t mode_owned; /* cells a recording mode is using right now */
    uintptr_t first_bad; /* first blocked or mismatched address */
    uint32_t  bad_cur, bad_exp;
} apply_result_t;

static char     g_last_note[96];
static uint32_t g_problem_count = 0; /* patch changes that were refused or only partly applied */

const char *kern_patches_last_note(void)     { return g_last_note; }
uint32_t    kern_patches_problem_count(void) { return g_problem_count; }

static void note_bad(apply_result_t *r, uintptr_t addr, uint32_t cur, uint32_t exp)
{
    if (r->first_bad != 0U) return;
    r->first_bad = addr;
    r->bad_cur   = cur;
    r->bad_exp   = exp;
}

static apply_result_t apply_choice_ops(const lantern_patch_t *p, const lantern_patch_choice_t *ch, bool only_if_diff)
{
    apply_result_t r;
    memset(&r, 0, sizeof(r));
    for (uint8_t i = 0; i < ch->op_count; i++) {
        const lantern_patch_op_t *op = &ch->ops[i];
        uint8_t cnt = op->count ? op->count : 1U;
        if (strcmp(p->id, "tdnr_wght") == 0 && !g_tdnr_all_floor) {
            cnt = 1U; /* NR 0 (-5) slot only */
        }
        uint16_t stride = op->stride ? op->stride : ((op->kind == LPATCH_OP_DRAM16) ? 2U : 4U);
        uint32_t elem_sz = (op->kind == LPATCH_OP_DRAM16) ? 2U : 4U;
        uint32_t span = (uint32_t)(cnt - 1U) * (uint32_t)stride + elem_sz;
        if (!kern_patches_addr_allowed(op->kind, op->addr, span)) {
            if (!only_if_diff)
                lantern_log_printf("PATCH: %s op %u kind=%u @0x%lx span=%u refused by address guard\n",
                                   p->id, (unsigned)i, (unsigned)op->kind, (unsigned long)op->addr, (unsigned)span);
            r.blocked++;
            note_bad(&r, op->addr, 0U, 0U);
            continue;
        }

        if (only_if_diff && op->kind == LPATCH_OP_MMIO32)
            continue;

        if (op->kind == LPATCH_OP_CODE32) {
            if (kern_modes_owns(op->kind, op->addr)) { r.mode_owned++; continue; } /* recording modes win */
            uint32_t cur = cell_read(LPATCH_OP_CODE32, op->addr);
            if (cur != op->clear_mask && cur != op->set_val) {
                if (!only_if_diff) /* the background re-assert would repeat this every tick */
                    lantern_log_printf("PATCH: %s CODE32 mismatch @0x%lx cur=0x%08x exp=0x%08x (or 0x%08x); skipped\n",
                                       p->id, (unsigned long)op->addr, (unsigned)cur, (unsigned)op->clear_mask,
                                       (unsigned)op->set_val);
                r.mismatch++;
                note_bad(&r, op->addr, cur, op->clear_mask);
                continue;
            }
            if (!only_if_diff) save_cell_once(LPATCH_OP_CODE32, op->addr);
            if (cur != op->set_val) {
                cell_write(LPATCH_OP_CODE32, op->addr, op->set_val);
                r.written++;
            } else {
                r.already++;
            }
            continue;
        }

        for (uint8_t k = 0; k < cnt; k++) {
            uintptr_t a = op->addr + (uintptr_t)k * (uintptr_t)stride;
            if (!only_if_diff) save_cell_once(op->kind, a);
            if (kern_modes_owns(op->kind, a)) { r.mode_owned++; continue; }
            uint32_t cur = cell_read(op->kind, a);
            uint32_t tgt = (cur & ~op->clear_mask) | op->set_val;
            if (!only_if_diff || cur != tgt) {
                cell_write(op->kind, a, tgt);
                r.written++;
            } else {
                r.already++;
            }
        }
    }
    return r;
}

static void restore_choice_ops(const lantern_patch_t *p, const lantern_patch_choice_t *ch)
{
    for (int i = (int)ch->op_count - 1; i >= 0; i--) {
        const lantern_patch_op_t *op = &ch->ops[i];
        uint8_t cnt = op->count ? op->count : 1U;
        uint16_t stride = op->stride ? op->stride : ((op->kind == LPATCH_OP_DRAM16) ? 2U : 4U);
        for (int k = (int)cnt - 1; k >= 0; k--) {
            uintptr_t a = op->addr + (uintptr_t)k * (uintptr_t)stride;
            restore_cell(op->kind, a, op_owned_bits(op));
        }
    }
    (void)p;
}

/* ---------- Precompiled Declarative Patch Registration Helpers ---------- */

static lantern_patch_t *reg_patch(const char *id, const char *name, const char *desc,
                                  uint8_t group, uint8_t flags, const char *stock_label)
{
    if (g_patch_count >= LANTERN_MAX_PATCHES) return NULL;
    lantern_patch_t *p = &g_patches[g_patch_count++];
    memset(p, 0, sizeof(*p));
    snprintf(p->id,   sizeof(p->id),   "%s", id);
    snprintf(p->name, sizeof(p->name), "%s", name);
    snprintf(p->desc, sizeof(p->desc), "%s", desc);
    p->group        = group;
    p->flags        = flags;
    p->choice_count = 1U;
    p->cur_choice   = 0U;
    snprintf(p->choices[0].label, sizeof(p->choices[0].label), "%s", stock_label ? stock_label : "STOCK");
    return p;
}

static lantern_patch_choice_t *add_choice(lantern_patch_t *p, const char *label)
{
    if (!p || p->choice_count >= LANTERN_MAX_PATCH_CHOICES) return NULL;
    lantern_patch_choice_t *c = &p->choices[p->choice_count++];
    memset(c, 0, sizeof(*c));
    snprintf(c->label, sizeof(c->label), "%s", label);
    return c;
}

static void add_op(lantern_patch_choice_t *c, uint8_t kind, uintptr_t addr,
                   uint32_t clear_mask, uint32_t set_val, uint8_t count, uint16_t stride)
{
    if (!c || c->op_count >= LANTERN_MAX_PATCH_OPS) return;
    lantern_patch_op_t *op = &c->ops[c->op_count++];
    op->kind       = kind;
    op->count      = count;
    op->stride     = stride;
    op->addr       = addr;
    op->clear_mask = clear_mask;
    op->set_val    = set_val;
}

static void add_code32(lantern_patch_choice_t *c, uintptr_t addr, uint32_t stock_insn, uint32_t patch_insn)
{
    add_op(c, LPATCH_OP_CODE32, addr, stock_insn, patch_insn, 1U, 4U);
}

static void add_dram32(lantern_patch_choice_t *c, uintptr_t addr, uint32_t val)
{
    add_op(c, LPATCH_OP_DRAM32, addr, 0xFFFFFFFFU, val, 1U, 4U);
}

static void add_dram16(lantern_patch_choice_t *c, uintptr_t addr, uint16_t val)
{
    add_op(c, LPATCH_OP_DRAM16, addr, 0xFFFFU, (uint32_t)val, 1U, 2U);
}

/* Emit minimal UTF-16LE character diffs so camera Rec Quality GUI updates cleanly */
static void add_utf16_diff(lantern_patch_choice_t *c, uintptr_t va,
                           const char *stock_str, const char *new_str)
{
    size_t slen = strlen(stock_str);
    size_t nlen = strlen(new_str);
    if (nlen > slen) return;
    for (size_t i = 0; i <= nlen; i++) {
        uint16_t sv = (i < slen) ? (uint16_t)(unsigned char)stock_str[i] : 0U;
        uint16_t nv = (i < nlen) ? (uint16_t)(unsigned char)new_str[i]   : 0U;
        if (sv != nv) {
            add_dram16(c, va + i * 2UL, nv);
        }
    }
}

/* Encode ARM64 `movz w0, #imm16` */
static uint32_t enc_movz_w0(uint16_t imm16)
{
    return 0x52800000U | ((uint32_t)imm16 << 5);
}

/* Helper: repoint Master Table HEVC entry BR ptr + DESC avg_bps/tgt_kbps (+ GUI mbps VA!) */
static void add_hevc_br(lantern_patch_choice_t *c, uintptr_t mt_br_va, uintptr_t desc_va,
                        uintptr_t gui_mbps_va, uint32_t br_lo32, uint32_t max_mbps,
                        uint32_t avg_bps, uint32_t tgt_kbps, uint32_t gui_mbps)
{
    add_dram32(c, mt_br_va, br_lo32);
    if (max_mbps != 0U)
        add_dram32(c, desc_va + 0x00UL, max_mbps);
    add_dram32(c, desc_va + 0x2CUL, avg_bps);
    add_dram32(c, desc_va + 0x30UL, tgt_kbps);
    if (gui_mbps_va != 0UL && gui_mbps != 0U)
        add_dram32(c, gui_mbps_va, gui_mbps);
}

/* Helper: patch 2-tile HEVC TILE struct (W, H, w0, w1) */
static void add_tile2_dims(lantern_patch_choice_t *c, uintptr_t tile_va,
                           uint32_t w, uint32_t h, uint32_t w0, uint32_t w1)
{
    add_dram32(c, tile_va + 0x18UL, w0);
    add_dram32(c, tile_va + 0x1CUL, h);
    add_dram32(c, tile_va + 0x20UL, w);
    add_dram32(c, tile_va + 0x24UL, h);
    add_dram32(c, tile_va + 0x38UL, w0);
    add_dram32(c, tile_va + 0x40UL, w1);
    add_dram32(c, tile_va + 0x44UL, h);
    add_dram32(c, tile_va + 0x48UL, w);
    add_dram32(c, tile_va + 0x4CUL, h);
}

/* Helper: patch 6K Open Gate DESC dims across all 4 fps entries + TILE + MOVZ + GUI */
static void add_og_size_choice(lantern_patch_t *p, const char *label,
                               uint32_t w, uint32_t h, uint32_t w0, uint32_t w1,
                               const char *lbl2398, const char *lbl2400)
{
    lantern_patch_choice_t *c = add_choice(p, label);
    uint32_t h32 = h >> 5;
    uint32_t mbs = ((w >> 4) * (h >> 4)) >> 1;
    static const uintptr_t k_og_descs[4] = {
        0x11DC3F808UL, 0x11DC3F868UL, 0x11DC3F8C8UL, 0x11DC3F928UL
    };
    for (int i = 0; i < 4; i++) {
        add_dram32(c, k_og_descs[i] + 0x04UL, w);
        add_dram32(c, k_og_descs[i] + 0x08UL, h);
        add_dram32(c, k_og_descs[i] + 0x40UL, h32);
        add_dram32(c, k_og_descs[i] + 0x48UL, h32);
        add_dram32(c, k_og_descs[i] + 0x4CUL, mbs);
    }
    add_tile2_dims(c, 0x11DD15F80UL, w, h, w0, w1);
    add_code32(c, 0x11CE5A084UL, 0x5282E800U, enc_movz_w0((uint16_t)w));
    add_code32(c, 0x11CE5A08CUL, 0x5281F000U, enc_movz_w0((uint16_t)h));
    add_code32(c, 0x11D153CD4UL, 0x5282E800U, enc_movz_w0((uint16_t)w));
    add_code32(c, 0x11D153CDCUL, 0x5281F000U, enc_movz_w0((uint16_t)h));
    add_utf16_diff(c, 0x11F2005F0UL, "5952x3968(3:2),23.98p", lbl2398);
    add_utf16_diff(c, 0x11F200A10UL, "5952x3968(3:2),24.00p", lbl2400);
}

/* Helper: replace 1 pair (normal + 0x8000 VFR) in NTSC_MOV_UI + P001_WL in-place! */
static void add_ntsc_menu_swap(lantern_patch_choice_t *c,
                               uintptr_t ui_va0, uintptr_t ui_va1,
                               uintptr_t wl_va0, uintptr_t wl_va1,
                               uint16_t new_mid)
{
    add_dram32(c, ui_va0, 0x01010000U | (uint32_t)new_mid);
    add_dram32(c, ui_va1, 0x01018000U | (uint32_t)new_mid);
    add_dram16(c, wl_va0, new_mid);
    add_dram16(c, wl_va1, (uint16_t)(0x8000U | new_mid));
}

static void register_builtin_patches(void)
{
    g_patch_count = 0;
    memset(g_patches, 0, sizeof(g_patches));
    memset(g_saved,   0, sizeof(g_saved));

    lantern_patch_t *p;
    lantern_patch_choice_t *c;

    /* ========================================================================
     * SECTION 1: NOISE REDUCTION — Pure Volatile Code32 Bypasses (0 MMIO, 0 EEPROM!)
     * NOTE: Legacy DRAM16 patches (tdnr_wght, tdnr_bldof, raw_elf) targeted the live
     * eep_fix EEPROM mirror (0x10F88xxxx) and were removed to guarantee zero persistence risk.
     * ======================================================================== */

    /* 1) Temporal 3DNR Manual Alpha 100% Bypass (IM_3DNR_Set_Alpha @0x11DA61544/70/74)
     *    Forces ALPHASEL=1, ALPHAVAL=0x00FFFFFF (Y=255,Cb=255,Cr=255 = 100% current frame!) */
    p = reg_patch(
        "tdnr_alpha", "3DNR Alpha 100% Live (SW)",
        "IM_3DNR_Set_Alpha -> ALPHASEL=1, VAL=0xFFFFFF (TRUE 0% lag!)",
        LPATCH_GRP_ISP_NR, LPATCH_FLAG_NONE, "STOCK (AUTO)");
    c = add_choice(p, "TRUE 0% NR (0xFFFFFF)");
    add_code32(c, S5II_SW_TDNR_ALPHA_SEL_VA, S5II_SW_TDNR_ALPHA_SEL_STOCK, 0x52800023U); /* mov w3, #1 */
    add_code32(c, S5II_SW_TDNR_ALPHA_LO_VA,  S5II_SW_TDNR_ALPHA_LO_STOCK,  0x529FFFE2U); /* mov w2, #0xFFFF */
    add_code32(c, S5II_SW_TDNR_ALPHA_HI_VA,  S5II_SW_TDNR_ALPHA_HI_STOCK,  0x72A01FE2U); /* movk w2, #0xFF, lsl #16 */

    /* 4) R2Y Luma NR Software Bypass (IM_R2Y_Ctrl_Ynr @0x11DABEEC8) */
    p = reg_patch(
        "r2y_ynr", "R2Y Luma NR (SW Bypass)",
        "SW bypass: IM_R2Y_Ctrl_Ynr -> YNREN=0 (PCLK-safe, 0 MMIO bangs)",
        LPATCH_GRP_ISP_NR, LPATCH_FLAG_NONE, "STOCK (ACTIVE)");
    c = add_choice(p, "DISABLED (SW OFF)");
    add_code32(c, S5II_SW_R2Y_YNR_VA, S5II_SW_R2Y_YNR_STOCK, 0xD503201FU);

    /* 5) R2Y Edge NR Software Bypass (IM_R2Y_Ctrl_Edge_NoiseReduction @0x11DABF048) */
    p = reg_patch(
        "r2y_edgenr_cnr", "R2Y EdgeNR (SW Bypass)",
        "SW bypass: IM_R2Y_Ctrl_EdgeNR -> EDGENREN=0 (PCLK-safe in REC)",
        LPATCH_GRP_ISP_NR, LPATCH_FLAG_NONE, "STOCK (ACTIVE)");
    c = add_choice(p, "DISABLED (SW OFF)");
    add_code32(c, S5II_SW_R2Y_EDGENR_VA, S5II_SW_R2Y_EDGENR_STOCK, 0x121F7842U);

    /* 6) Chroma NR: live IM_CNR_OTF_Ctrl_C @0x11DA69C78..CA4 and offline IM_CNR_OFL_Ctrl_C @0x11DA698E4..918 */
    p = reg_patch(
        "cnr_otf_c", "Chroma NR (live + offline)",
        "IM_CNR_OTF_Ctrl_C and IM_CNR_OFL_Ctrl_C: chroma NR off",
        LPATCH_GRP_ISP_NR, LPATCH_FLAG_NONE, "STOCK (ACTIVE)");
    c = add_choice(p, "DISABLED (SW OFF)");
    add_code32(c, S5II_SW_CNR_OTFC_0_VA,  S5II_SW_CNR_OTFC_0_STOCK,  0xD503201FU);
    add_code32(c, S5II_SW_CNR_OTFC_1_VA,  S5II_SW_CNR_OTFC_1_STOCK,  0xD503201FU);
    add_code32(c, S5II_SW_CNR_OTFC_2_VA,  S5II_SW_CNR_OTFC_2_STOCK,  0xD503201FU);
    add_code32(c, S5II_SW_CNR_OTFC_P0_VA, S5II_SW_CNR_OTFC_P0_STOCK, 0xD503201FU);
    add_code32(c, S5II_SW_CNR_OTFC_P1_VA, S5II_SW_CNR_OTFC_P1_STOCK, 0xD503201FU);
    add_code32(c, S5II_SW_CNR_OTFC_P2_VA, S5II_SW_CNR_OTFC_P2_STOCK, 0xD503201FU);

    /* Spatial NR units 0 and 1 in the 3DNR block (SPNR0EN, SPNR1EN) */
    p = reg_patch(
        "tdnr_spnr", "Spatial NR",
        "Second noise filter inside the 3DNR block (both units off)",
        LPATCH_GRP_ISP_NR, LPATCH_FLAG_NONE, "STOCK (ACTIVE)");
    c = add_choice(p, "DISABLED (SW OFF)");
    add_code32(c, 0x11DA61254UL, 0x39400022U, 0x52800002U); /* mov w2, #0 */
    add_code32(c, 0x11DA6126CUL, 0x39400422U, 0x52800002U);

    /* Color suppression (CSYCTL bit 0), tuning path and setup path (B25) */
    p = reg_patch(
        "r2y_csy", "Color Suppression",
        "Fades color in shadows and highlights. Off = color kept",
        LPATCH_GRP_ISP_NR, LPATCH_FLAG_NONE, "STOCK (ACTIVE)");
    c = add_choice(p, "DISABLED (SW OFF)");
    add_code32(c, S5II_SW_R2Y_CSY_VA,     S5II_SW_R2Y_CSY_STOCK,     0xD503201FU); /* nop */
    add_code32(c, S5II_SW_R2Y_CSY_CFG_VA, S5II_SW_R2Y_CSY_CFG_STOCK, 0x121F78E7U); /* and w7, w7, #~1 */

    /* Skin smoothing (IM_R2Y_Fr2y_IQ_Ctrl_SkinLpf, +0x3300) and R2Y color NR (IM_R2Y_Ctrl_Color_NR, +0x3400) */
    p = reg_patch(
        "r2y_lpf", "Skin Smoothing + Color NR",
        "Skin smoothing filter and R2Y color NR off in every setting",
        LPATCH_GRP_ISP_NR, LPATCH_FLAG_NONE, "STOCK (AUTO)");
    c = add_choice(p, "DISABLED (SW OFF)");
    add_code32(c, 0x11DAC4F44UL, 0xB9330002U, 0xB933001FU); /* str wzr */
    add_code32(c, 0x11DAC11D4UL, 0xB9340002U, 0xB934001FU);

    /* 3DNR weights at maximum in every movie NR setting (pq_3dnr.c, B25). Code only:
     * the old table patch (tdnr_wght) wrote eep_fix and was removed in B24. */
    p = reg_patch(
        "tdnr_wght_max", "3DNR Weight Max (code)",
        "Least temporal blending at any NR setting (code, not eep_fix)",
        LPATCH_GRP_ISP_NR, LPATCH_FLAG_NONE, "STOCK (BY NR)");
    c = add_choice(p, "MAX WEIGHT (0x7FF)");
    add_code32(c, S5II_SW_TDNR_WGHT_VA, S5II_SW_TDNR_WGHT_STOCK, 0x52800000U); /* mov w0, #0 */

    /* ========================================================================
     * SECTION 2: SHARPENING / EDGE ENHANCEMENT — Software-Level Bypasses
     * ======================================================================== */

    /* 7) R2Y Sharpening H/M/L: tuning path (IM_R2Y_Fr2y_IQ_Ctrl_*Edge), its .bss shadow,
     *    and the setup path (IM_R2Y_Ctrl_*Edge from ce_imgpipe_r2y_set_config, B25) */
    p = reg_patch(
        "r2y_edge", "R2Y Sharpening H/M/L (SW)",
        "SW bypass: High/Med/Low Edge en=0 inside IM_R2Y (0 MMIO bangs)",
        LPATCH_GRP_SHARPEN, LPATCH_FLAG_NONE, "STOCK (ACTIVE)");
    c = add_choice(p, "ALL 3 OFF (SW)");
    add_code32(c, S5II_SW_R2Y_HIGHEDGE_VA, S5II_SW_R2Y_HIGHEDGE_STOCK, 0x121F7842U);
    add_code32(c, S5II_SW_R2Y_MEDEDGE_VA,  S5II_SW_R2Y_MEDEDGE_STOCK,  0x121F7842U);
    add_code32(c, S5II_SW_R2Y_LOWEDGE_VA,  S5II_SW_R2Y_LOWEDGE_STOCK,  0x121F7842U);
    add_code32(c, S5II_SW_R2Y_HIGHEDGE_CFG_VA, S5II_SW_R2Y_HIGHEDGE_CFG_STOCK, 0x121F7842U);
    add_code32(c, S5II_SW_R2Y_MEDEDGE_CFG_VA,  S5II_SW_R2Y_MEDEDGE_CFG_STOCK,  0x121F7842U);
    add_code32(c, S5II_SW_R2Y_LOWEDGE_CFG_VA,  S5II_SW_R2Y_LOWEDGE_CFG_STOCK,  0x121F7842U);
    add_op(c, LPATCH_OP_DRAM32, S5II_R2Y_HIGHEDGE_SHDW_VA, 0x1U, 0U, 1U, 4U);
    add_op(c, LPATCH_OP_DRAM32, S5II_R2Y_LOWEDGE_SHDW_VA,  0x1U, 0U, 1U, 4U);
    add_op(c, LPATCH_OP_DRAM32, S5II_R2Y_MEDEDGE_SHDW_VA,  0x1U, 0U, 1U, 4U);

    /* 8) Edge dot-noise (IM_R2Y_Ctrl_EdgeDotNoise, +0x3100) and color-reference
     *    edge adjust (IM_R2Y_Ctrl_CRefEdgeAdj, +0x3214) */
    p = reg_patch(
        "r2y_edge_detail", "Edge Dot-Noise + CRef Adj",
        "Edge dot-noise filter and color-reference edge adjust off",
        LPATCH_GRP_SHARPEN, LPATCH_FLAG_NONE, "STOCK (ACTIVE)");
    c = add_choice(p, "DISABLED (SW OFF)");
    add_code32(c, 0x11DAC09B8UL, 0xB9310003U, 0xB931001FU);
    add_code32(c, 0x11DAC0ECCUL, 0xB9321402U, 0xB932141FU);

    /* ========================================================================
     * SECTION 3: RECORDING MODES, CINEMASCOPE, HIGH-FPS & IMX410 SENSOR LAB
     * Every mode updates BOTH encoder tables AND camera GUI (0x10FA4ECE0 + UTF-16LE)!
     * ======================================================================== */

    /* 9) 6K CinemaScope (replaces 5.9K 16:9 with built-in 5952x2512 2.37:1 CS6K + GUI labels!) */
    p = reg_patch(
        "rec_cs6k", "6K CinemaScope (5.9K)",
        "Replaces 5.9K -> 5952x2512 2.37:1 CS6K (+optional 15ms 0x0B!)",
        LPATCH_GRP_EXPERIMENTAL, LPATCH_FLAG_NONE, "STOCK (5.9K 16:9)");
    for (int mode = 0; mode < 2; mode++) {
        c = add_choice(p, mode == 0 ? "CS6K 5952x2512 (2.37)" : "CS6K 15ms FAST (0x0B)");
        /* Repoint 5.9K 23.98/24/25/29.97p Master Table DESC ptrs -> built-in CS6K DESC */
        add_dram32(c, 0x11DD08858UL, 0x1DC3F208U);
        add_dram32(c, 0x11DD08840UL, 0x1DC3F2C8U);
        add_dram32(c, 0x11DD08828UL, 0x1DC3F388U);
        add_dram32(c, 0x11DD08810UL, 0x1DC3F448U);
        /* Repoint 5.9K TILE -> built-in CS6K TILE (5952x2512, 2976+2976) */
        add_dram32(c, 0x11DD0CCF8UL, 0x1DD15D00U);
        /* Patch 5.9K MOVZ dimensions 5888x3312 -> 5952x2512 */
        add_code32(c, 0x11CE5A05CUL, 0x5282E000U, 0x5282E800U);
        add_code32(c, 0x11CE5A064UL, 0x52819E00U, 0x52813A00U);
        add_code32(c, 0x11D153C98UL, 0x5282E000U, 0x5282E800U);
        add_code32(c, 0x11D153CA0UL, 0x52819E00U, 0x52813A00U);
        add_code32(c, 0x11D2AEA2CUL, 0x5282E000U, 0x5282E800U);
        add_code32(c, 0x11D2AEA34UL, 0x52819E00U, 0x52813A00U);
        /* Update all 4 camera GUI UTF-16LE labels (same 22-char length!) */
        add_utf16_diff(c, 0x11F200680UL, "5888x3312(16:9),23.98p", "5952x2512(CS6K),23.98p");
        add_utf16_diff(c, 0x11F200A40UL, "5888x3312(16:9),24.00p", "5952x2512(CS6K),24.00p");
        add_utf16_diff(c, 0x11F2008F0UL, "5888x3312(16:9),25.00p", "5952x2512(CS6K),25.00p");
        add_utf16_diff(c, 0x11F200650UL, "5888x3312(16:9),29.97p", "5952x2512(CS6K),29.97p");
        if (mode == 1) {
            /* Fast ~14.5ms full-width CinemaScope IMX410 readout (Mode 0x0B = 6064x2360) */
            add_dram32(c, 0x11EADA6C8UL, 0x1EADA3B0U);
            add_dram32(c, 0x11EADA758UL, 0x1EADA3B0U);
        }
    }

    /* 10) CinemaScope 4K 48/60p Full-Width (ZERO horizontal crop via IMX410 Mode 0x0B!) */
    p = reg_patch(
        "rec_cs4k_60p", "CinemaScope 4K 48/60p",
        "Full-width 6064x2360 (0x0B) 48/60p: CS4K 4096x1728 or 3840x1600",
        LPATCH_GRP_EXPERIMENTAL, LPATCH_FLAG_NONE, "STOCK (APS-C 4K60)");
    c = add_choice(p, "CS4K 4096x1728 (FF)");
    add_dram32(c, 0x11EADA788UL, 0x1EADA3B0U); /* APS-C 0x0D -> Full-Width 0x0B (6064x2360, ~14.5ms) */
    add_dram32(c, 0x11DC3A588UL + 0x08UL, 1728U);
    add_dram32(c, 0x11DC3A588UL + 0x40UL, 54U);
    add_dram32(c, 0x11DC3A588UL + 0x48UL, 54U);
    add_dram32(c, 0x11DC3A588UL + 0x4CUL, 13824U);
    add_dram32(c, 0x11DC3A348UL + 0x08UL, 1728U);
    add_dram32(c, 0x11DC3A348UL + 0x40UL, 54U);
    add_dram32(c, 0x11DC3A348UL + 0x48UL, 54U);
    add_dram32(c, 0x11DC3A348UL + 0x4CUL, 13824U);
    add_tile2_dims(c, 0x11DD14EA0UL, 4096U, 1728U, 2048U, 2048U);
    add_utf16_diff(c, 0x11F200770UL, "4096x2160(17:9),59.94p", "4096x1728(CS4K),59.94p");

    c = add_choice(p, "UHD 3840x1600 (FF)");
    add_dram32(c, 0x11EADA788UL, 0x1EADA3B0U);
    add_dram32(c, 0x11DC35EA8UL + 0x08UL, 1600U);
    add_dram32(c, 0x11DC35EA8UL + 0x40UL, 50U);
    add_dram32(c, 0x11DC35EA8UL + 0x48UL, 50U);
    add_dram32(c, 0x11DC35EA8UL + 0x4CUL, 12000U);
    add_dram32(c, 0x11DC35C68UL + 0x08UL, 1600U);
    add_dram32(c, 0x11DC35C68UL + 0x40UL, 50U);
    add_dram32(c, 0x11DC35C68UL + 0x48UL, 50U);
    add_dram32(c, 0x11DC35C68UL + 0x4CUL, 12000U);
    add_dram32(c, 0x11DC373A8UL + 0x08UL, 1600U);
    add_dram32(c, 0x11DC373A8UL + 0x40UL, 50U);
    add_dram32(c, 0x11DC373A8UL + 0x48UL, 50U);
    add_dram32(c, 0x11DC373A8UL + 0x4CUL, 12000U);
    add_tile2_dims(c, 0x11DD14AE0UL, 3840U, 1600U, 1920U, 1920U);
    add_utf16_diff(c, 0x11F2004A0UL, "3840x2160(16:9),59.94p", "3840x1600(CS4K),59.94p");

    /* 11) Oversampled 3:2 Open Gate Size Selector (5.4K / 4.6K / 4.2K / 2.88K + GUI labels!) */
    p = reg_patch(
        "rec_og_size", "Open Gate Size (3:2)",
        "Oversampled 3:2 Open Gate (updates DESC + TILE + MOVZ + GUI)",
        LPATCH_GRP_EXPERIMENTAL, LPATCH_FLAG_NONE, "STOCK (6K 5952x3968)");
    add_og_size_choice(p, "5.4K (5376x3584)", 5376U, 3584U, 2688U, 2688U,
                       "5376x3584(3:2),23.98p", "5376x3584(3:2),24.00p");
    add_og_size_choice(p, "4.6K (4608x3072)", 4608U, 3072U, 2304U, 2304U,
                       "4608x3072(3:2),23.98p", "4608x3072(3:2),24.00p");
    add_og_size_choice(p, "4.2K (4224x2816)", 4224U, 2816U, 2176U, 2048U,
                       "4224x2816(3:2),23.98p", "4224x2816(3:2),24.00p");
    add_og_size_choice(p, "2.88K (2880x1920)", 2880U, 1920U, 1536U, 1344U,
                       "2880x1920(3:2),23.98p", "2880x1920(3:2),24.00p");

    /* 12) Extra MOV Menu Modes (adds 6 EXTRA hidden 10-bit LongGOP modes right in NTSC MOV!)
     *     Swaps the 6 bottom redundant FHD 4:2:0 slots in NTSC_MOV_UI + P001_WL IN-PLACE ->
     *     ZERO LIVE_UI_BUF overflow, 100% survives recording ring activity! */
    p = reg_patch(
        "rec_extra_menu", "Extra MOV Menu Modes",
        "Adds True 24p/48p/3.3K60/FHD120 or 4K120[EXP] into NTSC MOV!",
        LPATCH_GRP_EXPERIMENTAL, LPATCH_FLAG_NONE, "STOCK (NTSC MOV)");
    c = add_choice(p, "+24p/48p/3.3K60/120p");
    add_ntsc_menu_swap(c, 0x10FA00718UL, 0x10FA00728UL, 0x11E757204UL, 0x11E757206UL, 0x013BU); /* 6K OG 24.00p */
    add_ntsc_menu_swap(c, 0x10FA00738UL, 0x10FA00748UL, 0x11E75720CUL, 0x11E75720EUL, 0x013FU); /* 5.9K/CS6K 24.00p */
    add_ntsc_menu_swap(c, 0x10FA00758UL, 0x10FA00768UL, 0x11E757210UL, 0x11E757212UL, 0x0154U); /* 6K 17:9 24.00p */
    add_ntsc_menu_swap(c, 0x10FA00778UL, 0x10FA00788UL, 0x11E757214UL, 0x11E757216UL, 0x00E7U); /* 3.3K 4:3 48p 422 */
    add_ntsc_menu_swap(c, 0x10FA00798UL, 0x10FA007A8UL, 0x11E757218UL, 0x11E75721AUL, 0x00D8U); /* 3.3K 4:3 60p 10b */
    add_ntsc_menu_swap(c, 0x10FA007D8UL, 0x10FA007E8UL, 0x11E757224UL, 0x11E757226UL, 0x0112U); /* FHD 120p 10b 422 */

    c = add_choice(p, "+4K120/C4K120 [EXP]");
    add_ntsc_menu_swap(c, 0x10FA00718UL, 0x10FA00728UL, 0x11E757204UL, 0x11E757206UL, 0x00B4U); /* 4K 119.88p 300M */
    add_ntsc_menu_swap(c, 0x10FA00738UL, 0x10FA00748UL, 0x11E75720CUL, 0x11E75720EUL, 0x008EU); /* C4K 120p 300M */
    add_ntsc_menu_swap(c, 0x10FA00758UL, 0x10FA00768UL, 0x11E757210UL, 0x11E757212UL, 0x00D8U); /* 3.3K 4:3 60p 10b */
    add_ntsc_menu_swap(c, 0x10FA00778UL, 0x10FA00788UL, 0x11E757214UL, 0x11E757216UL, 0x0112U); /* FHD 120p 10b 422 */
    add_ntsc_menu_swap(c, 0x10FA00798UL, 0x10FA007A8UL, 0x11E757218UL, 0x11E75721AUL, 0x00FCU); /* FHD 120p 10b 420 */
    add_ntsc_menu_swap(c, 0x10FA007D8UL, 0x10FA007E8UL, 0x11E757224UL, 0x11E757226UL, 0x0094U); /* C4K 48.00p 200M */

    /* 13) 6K Open Gate Custom HEVC Bitrate (GUI-synced!) */
    p = reg_patch(
        "rec_6k_og_br", "6K Open Gate Bitrate",
        "5952x3968 3:2 (all fps): 300M HQ, 150M Bal, or 100M Light",
        LPATCH_GRP_EXPERIMENTAL, LPATCH_FLAG_NONE, "STOCK (200M)");
    c = add_choice(p, "300M HIGH (+50%)");
    add_hevc_br(c, 0x11DD087C0UL, 0x11DC3F808UL, 0x10FA510E4UL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD087A8UL, 0x11DC3F868UL, 0x10FA5110CUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD09930UL, 0x11DC3F8C8UL, 0x10FA510BCUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD09918UL, 0x11DC3F928UL, 0x10FA51094UL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    c = add_choice(p, "150M BALANCED (-25%)");
    add_hevc_br(c, 0x11DD087C0UL, 0x11DC3F808UL, 0x10FA510E4UL, S5II_HEVC_BR_150M_LO32, 0U,   144000000U, 150000U, 150U);
    add_hevc_br(c, 0x11DD087A8UL, 0x11DC3F868UL, 0x10FA5110CUL, S5II_HEVC_BR_150M_LO32, 0U,   144000000U, 150000U, 150U);
    add_hevc_br(c, 0x11DD09930UL, 0x11DC3F8C8UL, 0x10FA510BCUL, S5II_HEVC_BR_150M_LO32, 0U,   144000000U, 150000U, 150U);
    add_hevc_br(c, 0x11DD09918UL, 0x11DC3F928UL, 0x10FA51094UL, S5II_HEVC_BR_150M_LO32, 0U,   144000000U, 150000U, 150U);
    c = add_choice(p, "100M LIGHT (-50%)");
    add_hevc_br(c, 0x11DD087C0UL, 0x11DC3F808UL, 0x10FA510E4UL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);
    add_hevc_br(c, 0x11DD087A8UL, 0x11DC3F868UL, 0x10FA5110CUL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);
    add_hevc_br(c, 0x11DD09930UL, 0x11DC3F8C8UL, 0x10FA510BCUL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);
    add_hevc_br(c, 0x11DD09918UL, 0x11DC3F928UL, 0x10FA51094UL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);

    /* 14) 3.84K Oversampled Open Gate (MP4 Lite) Bitrate Raise (50M -> 200M + GUI!) */
    p = reg_patch(
        "rec_384k_og_br", "3.84K Open Gate 200M",
        "Raises MP4 Lite 3840x2560 3:2 from 50M to 200M HQ (4.0x!)",
        LPATCH_GRP_EXPERIMENTAL, LPATCH_FLAG_NONE, "STOCK (50M LITE)");
    c = add_choice(p, "200M HQ (4.0x!)");
    add_hevc_br(c, 0x11DD0A0C8UL, 0x11DC37768UL, 0x10FA52B24UL, S5II_HEVC_BR_200M_LO32, 0U,   192000000U, 200000U, 200U);
    add_hevc_br(c, 0x11DD0A0E0UL, 0x11DC377C8UL, 0x10FA52B4CUL, S5II_HEVC_BR_200M_LO32, 0U,   192000000U, 200000U, 200U);
    add_hevc_br(c, 0x11DD0A0B0UL, 0x11DC37828UL, 0UL,           S5II_HEVC_BR_200M_LO32, 0U,   192000000U, 200000U, 0U);
    add_hevc_br(c, 0x11DD0A098UL, 0x11DC37888UL, 0UL,           S5II_HEVC_BR_200M_LO32, 0U,   192000000U, 200000U, 0U);
    c = add_choice(p, "150M MED (3.0x)");
    add_hevc_br(c, 0x11DD0A0C8UL, 0x11DC37768UL, 0x10FA52B24UL, S5II_HEVC_BR_150M_LO32, 0U,   144000000U, 150000U, 150U);
    add_hevc_br(c, 0x11DD0A0E0UL, 0x11DC377C8UL, 0x10FA52B4CUL, S5II_HEVC_BR_150M_LO32, 0U,   144000000U, 150000U, 150U);
    add_hevc_br(c, 0x11DD0A0B0UL, 0x11DC37828UL, 0UL,           S5II_HEVC_BR_150M_LO32, 0U,   144000000U, 150000U, 0U);
    add_hevc_br(c, 0x11DD0A098UL, 0x11DC37888UL, 0UL,           S5II_HEVC_BR_150M_LO32, 0U,   144000000U, 150000U, 0U);
    c = add_choice(p, "100M ECO (2.0x)");
    add_hevc_br(c, 0x11DD0A0C8UL, 0x11DC37768UL, 0x10FA52B24UL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);
    add_hevc_br(c, 0x11DD0A0E0UL, 0x11DC377C8UL, 0x10FA52B4CUL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);
    add_hevc_br(c, 0x11DD0A0B0UL, 0x11DC37828UL, 0UL,           S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 0U);
    add_hevc_br(c, 0x11DD0A098UL, 0x11DC37888UL, 0UL,           S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 0U);

    /* 15) 5.9K / CS6K Custom HEVC Bitrate (GUI-synced!) */
    p = reg_patch(
        "rec_59k_br", "5.9K / CS6K Bitrate",
        "5.9K & CS6K (24-30p): 300M HQ (+50%) or 100M Light + GUI sync",
        LPATCH_GRP_EXPERIMENTAL, LPATCH_FLAG_NONE, "STOCK (200M)");
    c = add_choice(p, "300M HIGH (+50%)");
    add_hevc_br(c, 0x11DD08850UL, 0x11DC3ED88UL, 0x10FA51184UL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD08838UL, 0x11DC3EE48UL, 0x10FA511ACUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD08820UL, 0x11DC3EF08UL, 0x10FA511FCUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD08808UL, 0x11DC3EFC8UL, 0x10FA511D4UL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    /* Also boost built-in CS6K DESC avg/tgt so CS6K + 300M work together seamlessly! */
    add_dram32(c, 0x11DC3F208UL + 0x2CUL, 288000000U); add_dram32(c, 0x11DC3F208UL + 0x30UL, 300000U);
    add_dram32(c, 0x11DC3F2C8UL + 0x2CUL, 288000000U); add_dram32(c, 0x11DC3F2C8UL + 0x30UL, 300000U);
    add_dram32(c, 0x11DC3F388UL + 0x2CUL, 288000000U); add_dram32(c, 0x11DC3F388UL + 0x30UL, 300000U);
    add_dram32(c, 0x11DC3F448UL + 0x2CUL, 288000000U); add_dram32(c, 0x11DC3F448UL + 0x30UL, 300000U);
    c = add_choice(p, "100M LIGHT (-50%)");
    add_hevc_br(c, 0x11DD08850UL, 0x11DC3ED88UL, 0x10FA51184UL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);
    add_hevc_br(c, 0x11DD08838UL, 0x11DC3EE48UL, 0x10FA511ACUL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);
    add_hevc_br(c, 0x11DD08820UL, 0x11DC3EF08UL, 0x10FA511FCUL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);
    add_hevc_br(c, 0x11DD08808UL, 0x11DC3EFC8UL, 0x10FA511D4UL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);

    /* 16) 6K 17:9 DCI Custom HEVC Bitrate (GUI-synced!) */
    p = reg_patch(
        "rec_6k_dci_br", "6K 17:9 DCI Bitrate",
        "5952x3136 17:9 DCI (24-30p): 300M HQ (+50%) or 100M Light",
        LPATCH_GRP_EXPERIMENTAL, LPATCH_FLAG_NONE, "STOCK (200M)");
    c = add_choice(p, "300M HIGH (+50%)");
    add_hevc_br(c, 0x11DD09DE0UL, 0x11DC3F688UL, 0x10FA5129CUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD09DF8UL, 0x11DC3F6E8UL, 0x10FA51274UL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD09E10UL, 0x11DC3F748UL, 0x10FA5124CUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD09E28UL, 0x11DC3F7A8UL, 0x10FA51224UL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    c = add_choice(p, "100M LIGHT (-50%)");
    add_hevc_br(c, 0x11DD09DE0UL, 0x11DC3F688UL, 0x10FA5129CUL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);
    add_hevc_br(c, 0x11DD09DF8UL, 0x11DC3F6E8UL, 0x10FA51274UL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);
    add_hevc_br(c, 0x11DD09E10UL, 0x11DC3F748UL, 0x10FA5124CUL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);
    add_hevc_br(c, 0x11DD09E28UL, 0x11DC3F7A8UL, 0x10FA51224UL, S5II_HEVC_BR_100M_LO32, 0U,    96000000U, 100000U, 100U);

    /* 17) 4K & C4K 10-bit 4:2:2 LongGOP (24/25/30p) Bitrate Boost (GUI-synced!) */
    p = reg_patch(
        "rec_4k24_br", "4K/C4K 24-30p Bitrate",
        "Boosts 4K & C4K 10-bit 4:2:2 24-30p from 150M to 200M/300M",
        LPATCH_GRP_EXPERIMENTAL, LPATCH_FLAG_NONE, "STOCK (150M)");
    c = add_choice(p, "200M HIGH (+33%)");
    add_hevc_br(c, 0x11DD083B8UL, 0x11DC32D88UL, 0x10FA51954UL, S5II_HEVC_BR_200M_LO32, 0U,   192000000U, 200000U, 200U);
    add_hevc_br(c, 0x11DD08E20UL, 0x11DC33868UL, 0x10FA5197CUL, S5II_HEVC_BR_200M_LO32, 0U,   192000000U, 200000U, 200U);
    add_hevc_br(c, 0x11DD083A0UL, 0x11DC34528UL, 0x10FA519CCUL, S5II_HEVC_BR_200M_LO32, 0U,   192000000U, 200000U, 200U);
    add_hevc_br(c, 0x11DD08388UL, 0x11DC35608UL, 0x10FA50234UL, S5II_HEVC_BR_200M_LO32, 0U,   192000000U, 200000U, 200U);
    add_hevc_br(c, 0x11DD08748UL, 0x11DC395C8UL, 0x10FA515E4UL, S5II_HEVC_BR_200M_LO32, 0U,   192000000U, 200000U, 200U);
    add_hevc_br(c, 0x11DD08730UL, 0x11DC39988UL, 0x10FA5160CUL, S5II_HEVC_BR_200M_LO32, 0U,   192000000U, 200000U, 200U);
    add_hevc_br(c, 0x11DD08718UL, 0x11DC39CE8UL, 0x10FA5165CUL, S5II_HEVC_BR_200M_LO32, 0U,   192000000U, 200000U, 200U);
    add_hevc_br(c, 0x11DD08700UL, 0x11DC3A048UL, 0x10FA5188CUL, S5II_HEVC_BR_200M_LO32, 0U,   192000000U, 200000U, 200U);
    c = add_choice(p, "300M MAX (2.0x)");
    add_hevc_br(c, 0x11DD083B8UL, 0x11DC32D88UL, 0x10FA51954UL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD08E20UL, 0x11DC33868UL, 0x10FA5197CUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD083A0UL, 0x11DC34528UL, 0x10FA519CCUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD08388UL, 0x11DC35608UL, 0x10FA50234UL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD08748UL, 0x11DC395C8UL, 0x10FA515E4UL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD08730UL, 0x11DC39988UL, 0x10FA5160CUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD08718UL, 0x11DC39CE8UL, 0x10FA5165CUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD08700UL, 0x11DC3A048UL, 0x10FA5188CUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);

    /* 18) 4K & C4K 10-bit 4:2:2 LongGOP (48/50/60p) Bitrate Boost (GUI-synced!) */
    p = reg_patch(
        "rec_4k60_br", "4K/C4K 48-60p Bitrate",
        "Boosts 4K & C4K 48/50/60p LongGOP from 200M to 300M (+50%)",
        LPATCH_GRP_EXPERIMENTAL, LPATCH_FLAG_NONE, "STOCK (200M)");
    c = add_choice(p, "300M HIGH (+50%)");
    add_hevc_br(c, 0x11DD08358UL, 0x11DC373A8UL, 0x10FA4FFB4UL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD08370UL, 0x11DC368C8UL, 0x10FA4FFDCUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD088C8UL, 0x11DC3A588UL, 0x10FA4FD0CUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD088E0UL, 0x11DC3A348UL, 0x10FA4FD5CUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD088F8UL, 0x11DC35EA8UL, 0x10FA51B5CUL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_hevc_br(c, 0x11DD08910UL, 0x11DC35C68UL, 0x10FA51BD4UL, S5II_HEVC_BR_300M_LO32, 600U, 288000000U, 300000U, 300U);
    add_dram32(c, 0x10FA517ECUL, 300U);
    add_dram32(c, 0x10FA51864UL, 300U);

    /* 19) 300M -> 400M Turbo Bitrate Cap (upgrades shared 300M table + GUI '300Mbps'->'400Mbps'!) */
    p = reg_patch(
        "rec_300m_turbo", "300M -> 400M Turbo Cap",
        "Upgrades ALL 300M modes to 400 Mbps (needs V90 SD or USB-SSD)",
        LPATCH_GRP_EXPERIMENTAL, LPATCH_FLAG_NONE, "STOCK (300M CAP)");
    c = add_choice(p, "400M TURBO (V90/SSD)");
    add_dram32(c, S5II_HEVC_BR_300M_VAL0_VA, 400000000U);
    add_dram32(c, S5II_HEVC_BR_300M_VAL1_VA, 400000000U);
    add_utf16_diff(c, 0x11F2097D0UL, "300Mbps", "400Mbps");

    /* 5.9K/6K at 25/29.97p stop after 1800 s; without the csel the normal limit (359,999 s) stays */
    p = reg_patch(
        "rec_time_limit", "5.9K/6K Time Limit",
        "Stock: 5.9K and 6K at 25/30p stop after 30 min. Can get hot",
        LPATCH_GRP_EXPERIMENTAL, LPATCH_FLAG_NONE, "STOCK (30 MIN)");
    c = add_choice(p, "NO LIMIT (LIKE 4K)");
    add_code32(c, 0x11CF7F9B4UL, 0x1A801294U, 0xD503201FU);

    /* 20) IMX410 Sensor Aspect & High-Speed Readout Lab (experimental weird aspect ratios!) */
    p = reg_patch(
        "rec_sensor_lab", "IMX410 Sensor Lab [EXP]",
        "Swaps FF 6K readout (0x01/0A) to fast/ultra-wide IMX410 modes!",
        LPATCH_GRP_EXPERIMENTAL, LPATCH_FLAG_NONE, "STOCK (6064x4040)");
    c = add_choice(p, "2.57:1 6K Scope 15ms");
    add_dram32(c, 0x11EADA6C8UL, 0x1EADA3B0U); add_dram32(c, 0x11EADA758UL, 0x1EADA3B0U);
    c = add_choice(p, "4.52:1 6K Pano 8ms");
    add_dram32(c, 0x11EADA6C8UL, 0x1EAD97B0U); add_dram32(c, 0x11EADA758UL, 0x1EAD97B0U);
    c = add_choice(p, "3:2 Fast 3K OG 10ms");
    add_dram32(c, 0x11EADA6C8UL, 0x1EAD9DB0U); add_dram32(c, 0x11EADA758UL, 0x1EAD9DB0U);
    c = add_choice(p, "2.63:1 120p Scp 5ms");
    add_dram32(c, 0x11EADA6C8UL, 0x1EAD9F30U); add_dram32(c, 0x11EADA758UL, 0x1EAD9F30U);
    c = add_choice(p, "3.18:1 Ultra 3K 4ms");
    add_dram32(c, 0x11EADA6C8UL, 0x1EAD9E70U); add_dram32(c, 0x11EADA758UL, 0x1EAD9E70U);
    c = add_choice(p, "3:2 APS-C 4.1K OG");
    add_dram32(c, 0x11EADA6C8UL, 0x1EADA470U); add_dram32(c, 0x11EADA758UL, 0x1EADA470U);
    c = add_choice(p, "3:1 Strip 2020x672");
    add_dram32(c, 0x11EADA6C8UL, 0x1EAD9C30U); add_dram32(c, 0x11EADA758UL, 0x1EAD9C30U);
}

/* ---------- Public Patch Engine API ---------- */

/* Extra recording modes: one on/off patch each (see lantern_modes.h) */
static void register_modes(void)
{
    for (uint32_t i = 0; i < kern_modes_count(); i++) {
        const kmode_t *m = kern_modes_get(i);
        lantern_patch_t *p = reg_patch(m->id, m->name, m->desc,
                                       m->tested ? LPATCH_GRP_REC_MODE : LPATCH_GRP_EXPERIMENTAL,
                                       LPATCH_FLAG_MODE, "OFF");
        (void)add_choice(p, "ON");
    }
}

/* Switching a mode on switches off the modes it can't be on together with. */
static uint32_t modes_mask_with(const lantern_patch_t *p, bool on)
{
    uint32_t mask = kern_modes_mask();
    for (uint32_t i = 0; i < kern_modes_count(); i++)
        if (strcmp(kern_modes_get(i)->id, p->id) == 0)
            mask = on ? ((mask & ~kern_modes_excl(i)) | (1U << i)) : (mask & ~(1U << i));
    return mask;
}

/* What one slot of a write decides: [addr, addr + width) and which bits. MMIO is its own space.
 * CODE32 keeps the expected stock word in clear_mask and always writes the whole word. */
typedef struct { uintptr_t addr; uint32_t width, bits, val; bool mmio; } slot_t;

static uint32_t op_slots(const lantern_patch_op_t *op) { return op->count ? op->count : 1U; }

static slot_t op_slot(const lantern_patch_op_t *op, uint32_t k)
{
    slot_t s;
    s.width = op->kind == LPATCH_OP_DRAM16 ? 2U : 4U;
    s.addr  = op->addr + (uintptr_t)k * (op->stride ? op->stride : s.width);
    s.mmio  = op->kind == LPATCH_OP_MMIO32;
    s.val   = op->set_val;
    s.bits  = op->kind == LPATCH_OP_CODE32 ? 0xFFFFFFFFU : (op->clear_mask | op->set_val);
    if (s.width == 2U) { s.val &= 0xFFFFU; s.bits &= 0xFFFFU; }
    return s;
}

static bool slots_clash(slot_t a, slot_t b)
{
    if (a.mmio != b.mmio || a.addr + a.width <= b.addr || b.addr + b.width <= a.addr) return false;
    for (uint32_t i = 0; i < a.width; i++) {
        uintptr_t x = a.addr + i;
        if (x < b.addr || x >= b.addr + b.width) continue;
        uint32_t sa = 8U * i, sb = 8U * (uint32_t)(x - b.addr);
        if ((((a.val >> sa) ^ (b.val >> sb)) & (a.bits >> sa) & (b.bits >> sb) & 0xFFU) != 0U) return true;
    }
    return false;
}

/* Patch choices and modes, or two patch choices, that set the same memory to different values can't
 * be on together: the one that loses still writes the rest (like 6K XPan 60p with 3K Open Gate 60p). */
static uint32_t choice_clash_modes(const lantern_patch_t *p, uint8_t c)
{
    uint32_t out = 0U;
    if ((p->flags & LPATCH_FLAG_MODE) || c == 0U || c >= p->choice_count) return 0U;
    for (uint8_t i = 0; i < p->choices[c].op_count; i++)
        for (uint32_t k = 0; k < op_slots(&p->choices[c].ops[i]); k++) {
            slot_t s = op_slot(&p->choices[c].ops[i], k);
            if (!s.mmio) out |= kern_modes_clashing(s.addr, s.width, s.bits, s.val);
        }
    return out;
}

static bool choices_clash(const lantern_patch_t *a, uint8_t ca, const lantern_patch_t *b, uint8_t cb)
{
    if (a == b || ca == 0U || cb == 0U || ca >= a->choice_count || cb >= b->choice_count) return false;
    if ((a->flags | b->flags) & LPATCH_FLAG_MODE) return false;
    for (uint8_t i = 0; i < a->choices[ca].op_count; i++)
        for (uint32_t k = 0; k < op_slots(&a->choices[ca].ops[i]); k++) {
            slot_t s = op_slot(&a->choices[ca].ops[i], k);
            for (uint8_t j = 0; j < b->choices[cb].op_count; j++)
                for (uint32_t n = 0; n < op_slots(&b->choices[cb].ops[j]); n++)
                    if (slots_clash(s, op_slot(&b->choices[cb].ops[j], n))) return true;
        }
    return false;
}

static int mode_index(const lantern_patch_t *p)
{
    for (uint32_t i = 0; i < kern_modes_count(); i++)
        if (strcmp(kern_modes_get(i)->id, p->id) == 0) return (int)i;
    return -1;
}

void kern_patches_init(void)
{
    g_tdnr_all_floor = true;
    register_builtin_patches();
    register_modes();
    kern_modes_init();
}

void kern_patches_set_tdnr_all_floor(bool all_floor)
{
    if (g_tdnr_all_floor == all_floor) return;
    g_tdnr_all_floor = all_floor;
    int idx = kern_patches_find_by_id("tdnr_wght");
    if (idx >= 0 && g_patches[idx].cur_choice > 0U) {
        uint8_t cur = g_patches[idx].cur_choice;
        (void)kern_patches_set_choice((uint32_t)idx, 0U);
        (void)kern_patches_set_choice((uint32_t)idx, cur);
    }
}

uint32_t kern_patches_count(void) { return g_patch_count; }

const lantern_patch_t *kern_patches_get(uint32_t idx)
{
    return (idx < g_patch_count) ? &g_patches[idx] : NULL;
}

int kern_patches_find_by_id(const char *id)
{
    if (!id || !id[0]) return -1;
    for (uint32_t i = 0; i < g_patch_count; i++) {
        if (strcmp(g_patches[i].id, id) == 0)
            return (int)i;
    }
    return -1;
}

int kern_patches_set_choice(uint32_t idx, uint8_t choice)
{
    if (idx >= g_patch_count) return -1;
    lantern_patch_t *p = &g_patches[idx];
    if (p->flags & LPATCH_FLAG_INFO_ONLY) return 0;
    if (choice >= p->choice_count) choice = 0U;
    if (!kern_patches_preconditions_ok()) {
        uint16_t m = 0, f = 0, n = 0;
        kern_patches_get_precond_diag(&m, &f, &n);
        lantern_log_printf("PATCH: precond fail (M=0x%04x F=0x%04x N=0x%04x); refusing '%s'\n",
                           (unsigned)m, (unsigned)f, (unsigned)n, p->id);
        snprintf(g_last_note, sizeof(g_last_note),
                 "%s NOT applied: camera check M=%04X(0157) F=%04X(0374) N=%04X(A680)",
                 p->id, (unsigned)m, (unsigned)f, (unsigned)n);
        g_problem_count++;
        return -2;
    }

    uint8_t prev = p->cur_choice;
    if (prev == choice && choice == 0U) return 0;

    if (p->flags & LPATCH_FLAG_MODE) {
        int mi = mode_index(p);
        if (choice != 0U && mi >= 0)
            for (uint32_t j = 0; j < g_patch_count; j++)
                if (choice_clash_modes(&g_patches[j], g_patches[j].cur_choice) & (1U << mi)) {
                    lantern_log_printf("PATCH: %s -> stock (can't be on together with %s)\n", g_patches[j].id, p->id);
                    (void)kern_patches_set_choice(j, 0U);
                }
        uint32_t before = kern_modes_mask();
        int rc = kern_modes_apply(modes_mask_with(p, choice != 0U));
        if (rc == 0) p->cur_choice = choice;
        if (rc == 0)
            for (uint32_t i = 0; i < kern_modes_count(); i++) {
                if (!(before & ~kern_modes_mask() & (1U << i)) || strcmp(kern_modes_get(i)->id, p->id) == 0) continue;
                int j = kern_patches_find_by_id(kern_modes_get(i)->id);
                if (j >= 0) g_patches[j].cur_choice = 0U;
                lantern_log_printf("PATCH: %s -> OFF (can't be on together with %s)\n", kern_modes_get(i)->id, p->id);
            }
        lantern_log_printf("PATCH: %s -> %s (rc=%d)\n", p->id, p->choices[choice].label, rc);
        if (rc == 0) snprintf(g_last_note, sizeof(g_last_note), "%s -> %s", p->id, p->choices[choice].label);
        else {
            snprintf(g_last_note, sizeof(g_last_note), "%s NOT changed: mode tables not as expected (rc=%d, see log)",
                     p->id, rc);
            g_problem_count++;
        }
        return rc;
    }

    if (choice != 0U) {
        uint32_t off = choice_clash_modes(p, choice) & kern_modes_mask();
        if (off) {
            int rc = kern_modes_apply(kern_modes_mask() & ~off);
            if (rc != 0) {
                snprintf(g_last_note, sizeof(g_last_note), "%s NOT applied: could not switch off a recording mode (rc=%d)", p->id, rc);
                g_problem_count++;
                return rc;
            }
            for (uint32_t i = 0; i < kern_modes_count(); i++) {
                if (!(off & (1U << i))) continue;
                int j = kern_patches_find_by_id(kern_modes_get(i)->id);
                if (j >= 0) g_patches[j].cur_choice = 0U;
                lantern_log_printf("PATCH: %s -> OFF (can't be on together with %s)\n", kern_modes_get(i)->id, p->id);
            }
        }
        for (uint32_t j = 0; j < g_patch_count; j++)
            if (choices_clash(p, choice, &g_patches[j], g_patches[j].cur_choice)) {
                lantern_log_printf("PATCH: %s -> stock (can't be on together with %s)\n", g_patches[j].id, p->id);
                (void)kern_patches_set_choice(j, 0U);
            }
    }

    if (prev > 0U) {
        restore_choice_ops(p, &p->choices[prev]);
    }
    p->cur_choice = choice;
    if (choice == 0U) {
        snprintf(g_last_note, sizeof(g_last_note), "%s: back to stock", p->id);
        lantern_log_printf("PATCH: %s -> [0] %s (restored)\n", p->id, p->choices[0].label);
    } else {
        apply_result_t r = apply_choice_ops(p, &p->choices[choice], false);
        uint32_t bad = (uint32_t)r.blocked + (uint32_t)r.mismatch;
        lantern_log_printf("PATCH: %s -> [%u] %s: %u written, %u already set, %u mode-owned, %u blocked, %u mismatch\n",
                           p->id, (unsigned)choice, p->choices[choice].label, (unsigned)r.written,
                           (unsigned)r.already, (unsigned)r.mode_owned, (unsigned)r.blocked, (unsigned)r.mismatch);
        if (bad != 0U && r.written == 0U && r.already == 0U) {
            /* Nothing took effect: say so and keep showing stock. */
            restore_choice_ops(p, &p->choices[choice]);
            p->cur_choice = 0U;
            if (r.mismatch)
                snprintf(g_last_note, sizeof(g_last_note), "%s NOT applied: 0x%lx is 0x%08x, expected 0x%08x",
                         p->id, (unsigned long)r.first_bad, (unsigned)r.bad_cur, (unsigned)r.bad_exp);
            else
                snprintf(g_last_note, sizeof(g_last_note), "%s NOT applied: 0x%lx refused by address guard",
                         p->id, (unsigned long)r.first_bad);
            lantern_log_printf("PATCH: %s\n", g_last_note);
            g_problem_count++;
            return -3;
        }
        if (bad != 0U) {
            g_problem_count++;
            snprintf(g_last_note, sizeof(g_last_note), "%s partly applied: %u of %u skipped, first 0x%lx (see log)",
                     p->id, (unsigned)bad, (unsigned)(bad + r.written + r.already), (unsigned long)r.first_bad);
        } else
            snprintf(g_last_note, sizeof(g_last_note), "%s: %u written, %u already set",
                     p->id, (unsigned)r.written, (unsigned)r.already);
    }
    /* The menu copies hold what the stock tables had; make them again if this patch changed those. */
    if (kern_modes_mask() != 0U && strcmp(p->id, "rec_extra_menu") == 0)
        (void)kern_modes_apply(kern_modes_mask());
    return 0;
}

int kern_patches_set_by_id(const char *id, uint8_t choice)
{
    int idx = kern_patches_find_by_id(id);
    if (idx < 0) return -1;
    return kern_patches_set_choice((uint32_t)idx, choice);
}

uint8_t kern_patches_active_count(void)
{
    uint8_t n = 0;
    for (uint32_t i = 0; i < g_patch_count; i++) {
        if (g_patches[i].cur_choice > 0U) n++;
    }
    return n;
}

int kern_patches_count_by_group_active(uint8_t group)
{
    int n = 0;
    for (uint32_t i = 0; i < g_patch_count; i++)
        if (g_patches[i].group == group && g_patches[i].cur_choice > 0U) n++;
    return n;
}

void kern_patches_restore_all_stock(void)
{
    if (kern_modes_mask() != 0U) {
        int rc = kern_modes_apply(0U);
        for (uint32_t i = 0; rc == 0 && i < g_patch_count; i++)
            if (g_patches[i].flags & LPATCH_FLAG_MODE) g_patches[i].cur_choice = 0U;
    }
    for (int i = (int)g_patch_count - 1; i >= 0; i--) {
        if (g_patches[i].cur_choice > 0U && !(g_patches[i].flags & LPATCH_FLAG_MODE)) {
            restore_choice_ops(&g_patches[i], &g_patches[i].choices[g_patches[i].cur_choice]);
            g_patches[i].cur_choice = 0U;
        }
    }
    memset(g_saved, 0, sizeof(g_saved));
    lantern_log_printf("PATCH: Restored all patches to stock\n");
}

void kern_patches_tick(void)
{
    if (!kern_patches_preconditions_ok())
        return;
    for (uint32_t i = 0; i < g_patch_count; i++) {
        lantern_patch_t *p = &g_patches[i];
        if ((p->flags & LPATCH_FLAG_REASSERT) && p->cur_choice > 0U) {
            apply_choice_ops(p, &p->choices[p->cur_choice], true);
        }
    }
}

const char *kern_patches_group_label(uint8_t group)
{
    switch (group) {
        case LPATCH_GRP_ALL:      return "ALL";
        case LPATCH_GRP_ISP_NR:   return "NR OFF";
        case LPATCH_GRP_SHARPEN:  return "SHARP OFF";
        case LPATCH_GRP_REC_MODE: return "REC MODES";
        case LPATCH_GRP_EXPERIMENTAL: return "EXPERIMENTAL";
        default:                  return "OTHER";
    }
}

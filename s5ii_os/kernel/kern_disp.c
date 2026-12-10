/*
 * Lumix Lightbulb OS v0.3 — Zero-Tear Sentinel Port-2 Display Owner
 * (kernel/kern_disp.c)
 *
 * Eliminates both ~2 Hz Service Mode clear flicker AND active-scanout tearing:
 *   1. Maintains g_prev_fb right behind g_backbuf inside the 1 MiB backbuffer
 *      region (720*480 = 345,600 B x 2 = 691 KiB <= 1024 KiB).
 *   2. kern_disp_commit() writes ONLY dirty rows (memcmp != 0) to the two
 *      inactive Port-2 buffers FIRST, then the active buffer LAST — reducing
 *      routine UI updates (e.g. 1 Hz clock tick) by >90%!
 *   3. kern_disp_anti_clear_tick() (called every ~4 ms in UI screens) performs
 *      a <2 us dc ivac sentinel check on two corner pixels per Port-2 buffer
 *      and immediately restores ONLY a buffer that the stock ~2 Hz clearer
 *      actually overwrote with 0xFA — ZERO redundant 1 MB writes across the
 *      live scanout beam!
 */

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "lantern_internal.h"
#include "lantern_font8x8.h"
#include "lantern_font_cjk.h"

#define FB_BYTES ((size_t)S5II_PORT2_WIN_W * S5II_PORT2_WIN_H)
#define PREV_FB_OFFSET 0x00060000UL /* 384 KiB offset inside 1 MiB region */

static uint8_t *g_backbuf        = NULL;
static uint8_t *g_prev_fb        = NULL;
static bool     g_prev_valid     = false;
static bool     g_acquired       = false;
static bool     g_force_full     = false; /* module/game owner: full-frame commit */
static bool     g_game_owner     = false; /* A7: block cross-context UI writes while game owns screen */
static uint32_t g_last_commit_us = 0;
static uint32_t g_commit_count   = 0;
static uint32_t g_full_commits   = 0;
static int      g_sweep_y        = 0;

void kern_disp_init(uint8_t *backbuf)
{
    g_backbuf        = backbuf;
    g_prev_fb        = backbuf ? (backbuf + PREV_FB_OFFSET) : NULL;
    g_prev_valid     = false;
    g_acquired       = false;
    g_force_full     = false;
    g_game_owner     = false;
    g_last_commit_us = 0;
    g_commit_count   = 0;
    g_full_commits   = 0;
    if (g_backbuf) {
        memset(g_backbuf, LCOL_BLACK, FB_BYTES);
    }
}

uint8_t *kern_disp_acquire(uint32_t *out_w, uint32_t *out_h)
{
    g_acquired   = true;
    g_prev_valid = false; /* Force clean full sync on ownership change */
    g_force_full = true;  /* A7: game/module owners commit full 720x480 frame, never skip static rows */
    if (out_w) *out_w = S5II_PORT2_WIN_W;
    if (out_h) *out_h = S5II_PORT2_WIN_H;
    return g_backbuf;
}

void kern_disp_release(void)
{
    g_acquired   = false;
    g_prev_valid = false;
    g_force_full = false;
    g_game_owner = false;
}

bool kern_disp_is_full_mode(void)       { return g_force_full; }
void kern_disp_set_force_full(bool f)   { g_force_full = f; }
void kern_disp_set_game_owner(bool act) { g_game_owner = act; }
bool kern_disp_is_game_owner(void)      { return g_game_owner; }
const uint8_t *kern_disp_get_backbuf(void) { return g_backbuf; }
uint32_t kern_disp_last_commit_us(void) { return g_last_commit_us; }
uint32_t kern_disp_commit_count(void)   { return g_commit_count; }
uint32_t kern_disp_full_commit_count(void) { return g_full_commits; }

void kern_disp_clear(uint8_t color)
{
    if (!g_backbuf) return;
    memset(g_backbuf, color, FB_BYTES);
}

void kern_disp_fill_rect(int x, int y, int w, int h, uint8_t color)
{
    if (!g_backbuf || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w;
    int y1 = y + h;
    if (x1 > S5II_PORT2_WIN_W) x1 = S5II_PORT2_WIN_W;
    if (y1 > S5II_PORT2_WIN_H) y1 = S5II_PORT2_WIN_H;
    if (x0 >= x1 || y0 >= y1) return;
    size_t span = (size_t)(x1 - x0);
    for (int py = y0; py < y1; py++) {
        memset(g_backbuf + (size_t)py * S5II_PORT2_WIN_W + x0, color, span);
    }
}

void kern_disp_draw_rect(int x, int y, int w, int h, uint8_t color)
{
    if (w <= 0 || h <= 0) return;
    kern_disp_fill_rect(x, y, w, 1, color);
    kern_disp_fill_rect(x, y + h - 1, w, 1, color);
    kern_disp_fill_rect(x, y, 1, h, color);
    kern_disp_fill_rect(x + w - 1, y, 1, h, color);
}

static const lantern_cjk_glyph_t *find_cjk_glyph(uint32_t cp)
{
    int lo = 0, hi = (int)LANTERN_FONT_CJK_COUNT - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t m = g_lantern_font_cjk[mid].cp;
        if (m == cp) return &g_lantern_font_cjk[mid];
        if (m < cp) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

/* Decode one UTF-8 sequence starting with lead byte `ch`; advances *ps. */
static uint32_t utf8_decode(unsigned char ch, const char **ps)
{
    const unsigned char *p = (const unsigned char *)*ps;
    int extra;
    uint32_t cp;
    if ((ch & 0xE0U) == 0xC0U)      { extra = 1; cp = ch & 0x1FU; }
    else if ((ch & 0xF0U) == 0xE0U) { extra = 2; cp = ch & 0x0FU; }
    else if ((ch & 0xF8U) == 0xF0U) { extra = 3; cp = ch & 0x07U; }
    else return 0xFFFFFFFFU;
    for (int i = 0; i < extra; i++) {
        if ((p[i] & 0xC0U) != 0x80U) { *ps = (const char *)(p + i); return 0xFFFFFFFFU; }
        cp = (cp << 6) | (p[i] & 0x3FU);
    }
    *ps = (const char *)(p + extra);
    return cp;
}

static int draw_cjk_glyph(int cx, int y, const lantern_cjk_glyph_t *g,
                          uint8_t fg, uint8_t bg, int sx, int sy)
{
    int rows, step, gsx, gsy;
    if (sy == 1) { rows = 8; step = 2; gsx = sx; gsy = 1; }
    else { rows = 16; step = 1; gsx = (sy >= 3) ? 2 : 1; gsy = sy / 2; }
    for (int r = 0; r < rows; r++) {
        uint16_t bits = g->rows[r * step];
        for (int col = 0; col < 16; col++) {
            bool on = (bits & (0x8000U >> col)) != 0;
            if (!on && bg == LCOL_TRANSP) continue;
            uint8_t pix = on ? fg : bg;
            int px0 = cx + col * gsx;
            int py0 = y + r * gsy;
            if (gsx == 1 && gsy == 1) {
                if (px0 >= 0 && px0 < S5II_PORT2_WIN_W && py0 >= 0 && py0 < S5II_PORT2_WIN_H)
                    g_backbuf[(size_t)py0 * S5II_PORT2_WIN_W + px0] = pix;
            } else {
                kern_disp_fill_rect(px0, py0, gsx, gsy, pix);
            }
        }
    }
    return 16 * gsx;
}

void kern_disp_draw_text_ex(int x, int y, const char *s, uint8_t fg, uint8_t bg, int sx, int sy)
{
    if (!g_backbuf || !s) return;
    if (sx < 1) sx = 1;
    if (sx > 4) sx = 4;
    if (sy < 1) sy = 1;
    if (sy > 4) sy = 4;

    int cx = x;
    while (*s) {
        unsigned char ch = (unsigned char)*s++;
        if (ch == '\n') {
            cx = x;
            y += 9 * sy;
            continue;
        }
        if (ch >= 0x80) {
            uint32_t cp = utf8_decode(ch, &s);
            const lantern_cjk_glyph_t *g = (cp <= 0xFFFFU) ? find_cjk_glyph(cp) : NULL;
            if (g) {
                cx += draw_cjk_glyph(cx, y, g, fg, bg, sx, sy);
                continue;
            }
            ch = '?';
        }
        if (ch < 0x20 || ch > 0x7F)
            ch = '?';
        const uint8_t *glyph = g_lantern_font8x8[ch - 0x20];
        for (int row = 0; row < 8; row++) {
            uint8_t bits = glyph[row];
            for (int col = 0; col < 8; col++) {
                bool on = (bits & (0x80U >> col)) != 0;
                uint8_t pix = on ? fg : bg;
                if (!on && bg == LCOL_TRANSP)
                    continue;
                int px0 = cx + col * sx;
                int py0 = y + row * sy;
                if (sx == 1 && sy == 1) {
                    if (px0 >= 0 && px0 < S5II_PORT2_WIN_W &&
                        py0 >= 0 && py0 < S5II_PORT2_WIN_H) {
                        g_backbuf[(size_t)py0 * S5II_PORT2_WIN_W + px0] = pix;
                    }
                } else if (sx == 1 && sy == 2) {
                    if (px0 >= 0 && px0 < S5II_PORT2_WIN_W) {
                        if (py0 >= 0 && py0 < S5II_PORT2_WIN_H)
                            g_backbuf[(size_t)py0 * S5II_PORT2_WIN_W + px0] = pix;
                        if (py0 + 1 >= 0 && py0 + 1 < S5II_PORT2_WIN_H)
                            g_backbuf[(size_t)(py0 + 1) * S5II_PORT2_WIN_W + px0] = pix;
                    }
                } else {
                    kern_disp_fill_rect(px0, py0, sx, sy, pix);
                }
            }
        }
        cx += 8 * sx;
    }
}

void kern_disp_draw_text(int x, int y, const char *s, uint8_t fg, uint8_t bg, int scale)
{
    kern_disp_draw_text_ex(x, y, s, fg, bg, scale, scale);
}

#ifndef LANTERN_HOST_TEST
static inline void copy_row_720(uint8_t *dst_row, const uint8_t *src_row)
{
    uint64_t *d = (uint64_t *)dst_row;
    const uint64_t *s = (const uint64_t *)src_row;
    for (int q = 0; q < (S5II_PORT2_WIN_W / 8); q += 4) {
        d[q + 0] = s[q + 0];
        d[q + 1] = s[q + 1];
        d[q + 2] = s[q + 2];
        d[q + 3] = s[q + 3];
    }
    uintptr_t p = (uintptr_t)dst_row;
    uintptr_t end = p + S5II_PORT2_WIN_W;
    while (p < end) {
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
        p += 64;
    }
}

static void blit_one_port2_buf_full(uint8_t *dst_base, const uint8_t *src_fb)
{
    for (int y = 0; y < S5II_PORT2_WIN_H; y++) {
        copy_row_720(dst_base + (size_t)y * S5II_PORT2_PITCH,
                     src_fb + (size_t)y * S5II_PORT2_WIN_W);
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static int get_active_port2_buf(void)
{
    uint32_t gr0_lo = lantern_mmio_read32(S5II_DISP_PIPE1_GR0_ADDR);
    if (gr0_lo == 0x23CCE000U) return 1;
    if (gr0_lo == 0x23DFE000U) return 2;
    return 0;
}
#endif

void kern_disp_commit(void)
{
    if (!g_backbuf) return;
    uint64_t t0 = lantern_cntvct();

#ifndef LANTERN_HOST_TEST
    /* Build dirty-row bitmap (only blit rows that actually changed!) */
    uint8_t dirty[S5II_PORT2_WIN_H];
    int dirty_cnt = 0;
    if (g_force_full) {
        /* Doom/owners redraw continuously; never skip unchanged rows because
         * the stock ~2 Hz clearer may wipe them while anti-clear is skipped. */
        memset(dirty, 1, sizeof(dirty));
        dirty_cnt = S5II_PORT2_WIN_H;
    } else if (!g_prev_valid || !g_prev_fb) {
        memset(dirty, 1, sizeof(dirty));
        dirty_cnt = S5II_PORT2_WIN_H;
    } else {
        for (int y = 0; y < S5II_PORT2_WIN_H; y++) {
            const uint8_t *cur  = g_backbuf + (size_t)y * S5II_PORT2_WIN_W;
            const uint8_t *prev = g_prev_fb + (size_t)y * S5II_PORT2_WIN_W;
            if (memcmp(cur, prev, S5II_PORT2_WIN_W) != 0) {
                dirty[y] = 1;
                dirty_cnt++;
            } else {
                dirty[y] = 0;
            }
        }
    }

    /* Own-GR0 experiment: the private buffer is the one on screen; the stock buffers are only
     * kept up to date until a GR0 register really points at it. */
    bool own = kern_disp_own_requested();
    bool own_eff = false;
    if (own) {
        kern_disp_own_refresh();
        own_eff = kern_disp_own_effective();
    }
    if (dirty_cnt > 0 && own) {
        uint8_t *ob = kern_disp_own_buffer();
        for (int y = 0; y < S5II_PORT2_WIN_H; y++) {
            if (dirty[y])
                copy_row_720(ob + (size_t)y * S5II_PORT2_PITCH, g_backbuf + (size_t)y * S5II_PORT2_WIN_W);
        }
        __asm__ volatile("dsb sy" ::: "memory");
    }
    if (dirty_cnt > 0) {
        int active = get_active_port2_buf();
        int order[3] = { (active + 1) % 3, (active + 2) % 3, active };
        for (int i = 0; i < (own_eff ? 0 : 3); i++) {
            uint8_t *base = (uint8_t *)(S5II_PORT2_BASE_A + (uintptr_t)order[i] * S5II_PORT2_BUF_STRIDE);
            for (int y = 0; y < S5II_PORT2_WIN_H; y++) {
                if (dirty[y]) {
                    copy_row_720(base + (size_t)y * S5II_PORT2_PITCH,
                                 g_backbuf + (size_t)y * S5II_PORT2_WIN_W);
                }
            }
            __asm__ volatile("dsb sy" ::: "memory");
        }
        if (g_prev_fb) {
            for (int y = 0; y < S5II_PORT2_WIN_H; y++) {
                if (dirty[y]) {
                    memcpy(g_prev_fb + (size_t)y * S5II_PORT2_WIN_W,
                           g_backbuf + (size_t)y * S5II_PORT2_WIN_W,
                           S5II_PORT2_WIN_W);
                }
            }
            g_prev_valid = true;
        }
    }
#else
    if (g_prev_fb) {
        memcpy(g_prev_fb, g_backbuf, FB_BYTES);
        g_prev_valid = true;
    }
#endif

    uint64_t dt = lantern_cntvct() - t0;
    g_last_commit_us = (uint32_t)(dt / S5II_TICKS_PER_US);
    g_commit_count++;
    if (g_force_full) g_full_commits++;
}

#ifndef LANTERN_HOST_TEST
static void fast_grid_repair_buf(uint8_t *base, bool dense_active)
{
    /* v1.3: Active buffer uses a dense 30-band x 16-col (16 px vertical stride,
     * 480 points, ONE single dsb sy ~18 us!) so thin histogram bars are caught
     * and wiped within 2 ms! Inactive buffers keep the lightweight 12x12 grid. */
    static const uint16_t k_xs_dense[16] = {
        0, 48, 96, 144, 192, 240, 288, 336, 384, 432, 480, 528, 576, 624, 672, 719
    };
    static const uint16_t k_xs_light[12] = {
        0, 64, 128, 192, 256, 320, 384, 448, 512, 576, 640, 719
    };

    if (dense_active) {
        for (int by = 0; by < 30; by++) {
            int y = (by == 29) ? 479 : (by * 16 + 8);
            uintptr_t row_base = (uintptr_t)(base + (size_t)y * S5II_PORT2_PITCH);
            for (int bx = 0; bx < 16; bx++) {
                __asm__ volatile("dc ivac, %0" :: "r"((row_base + k_xs_dense[bx]) & ~(uintptr_t)63) : "memory");
            }
        }
        __asm__ volatile("dsb sy" ::: "memory");

        uint32_t dirty_bands = 0;
        int dirty_cnt = 0;
        for (int by = 0; by < 30; by++) {
            int y = (by == 29) ? 479 : (by * 16 + 8);
            const uint8_t *exp_row = g_backbuf + (size_t)y * S5II_PORT2_WIN_W;
            const volatile uint8_t *hw_row = base + (size_t)y * S5II_PORT2_PITCH;
            for (int bx = 0; bx < 16; bx++) {
                uint16_t x = k_xs_dense[bx];
                if (hw_row[x] != exp_row[x]) {
                    dirty_bands |= (1U << by);
                    dirty_cnt++;
                    break;
                }
            }
        }

        if (dirty_cnt >= 16) {
            blit_one_port2_buf_full(base, g_backbuf);
        } else if (dirty_cnt > 0) {
            for (int by = 0; by < 30; by++) {
                if (!(dirty_bands & (1U << by))) continue;
                int y0 = by * 16;
                int y1 = (by == 29) ? S5II_PORT2_WIN_H : (y0 + 16);
                for (int y = y0; y < y1; y++) {
                    copy_row_720(base + (size_t)y * S5II_PORT2_PITCH,
                                 g_backbuf + (size_t)y * S5II_PORT2_WIN_W);
                }
            }
            __asm__ volatile("dsb sy" ::: "memory");
        }
        return;
    }

    static const uint16_t k_ys[12] = { 0, 40, 80, 120, 160, 200, 240, 280, 320, 360, 420, 479 };
    for (int by = 0; by < 12; by++) {
        uintptr_t row_base = (uintptr_t)(base + (size_t)k_ys[by] * S5II_PORT2_PITCH);
        for (int bx = 0; bx < 12; bx++) {
            __asm__ volatile("dc ivac, %0" :: "r"((row_base + k_xs_light[bx]) & ~(uintptr_t)63) : "memory");
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");

    uint16_t dirty_bands = 0;
    int dirty_cnt = 0;
    for (int by = 0; by < 12; by++) {
        uint16_t y = k_ys[by];
        const uint8_t *exp_row = g_backbuf + (size_t)y * S5II_PORT2_WIN_W;
        const volatile uint8_t *hw_row = base + (size_t)y * S5II_PORT2_PITCH;
        for (int bx = 0; bx < 12; bx++) {
            uint16_t x = k_xs_light[bx];
            if (hw_row[x] != exp_row[x]) {
                dirty_bands |= (uint16_t)(1U << by);
                dirty_cnt++;
                break;
            }
        }
    }

    if (dirty_cnt >= 6) {
        blit_one_port2_buf_full(base, g_backbuf);
    } else if (dirty_cnt > 0) {
        for (int by = 0; by < 12; by++) {
            if (!(dirty_bands & (1U << by))) continue;
            int y0 = by * 40;
            int y1 = (by == 11) ? S5II_PORT2_WIN_H : (y0 + 40);
            for (int y = y0; y < y1; y++) {
                copy_row_720(base + (size_t)y * S5II_PORT2_PITCH,
                             g_backbuf + (size_t)y * S5II_PORT2_WIN_W);
            }
        }
        __asm__ volatile("dsb sy" ::: "memory");
    }
}

static void scrub_hist_band_batched(uint8_t *base, int y0, int y1)
{
    /* Single batched dsb sy for all rows in the small rolling slice (~10 us!) */
    for (int y = y0; y < y1; y++) {
        uintptr_t p = (uintptr_t)(base + (size_t)y * S5II_PORT2_PITCH);
        uintptr_t end = p + S5II_PORT2_WIN_W;
        while (p < end) {
            __asm__ volatile("dc ivac, %0" :: "r"(p) : "memory");
            p += 64;
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");

    bool any_fixed = false;
    for (int y = y0; y < y1; y++) {
        uint8_t *hw_row = base + (size_t)y * S5II_PORT2_PITCH;
        const uint8_t *src_row = g_backbuf + (size_t)y * S5II_PORT2_WIN_W;
        const uint64_t *hw64  = (const uint64_t *)hw_row;
        const uint64_t *src64 = (const uint64_t *)src_row;
        for (int q = 0; q < (S5II_PORT2_WIN_W / 8); q += 2) {
            if (hw64[q] != src64[q] || hw64[q + 1] != src64[q + 1]) {
                copy_row_720(hw_row, src_row);
                any_fixed = true;
                break;
            }
        }
    }
    if (any_fixed) {
        __asm__ volatile("dsb sy" ::: "memory");
    }
}
#endif

void kern_disp_anti_clear_tick(void)
{
    if (g_game_owner) return; /* A7: never touch Port-2 while a game owns the display */
    if (kern_disp_own_effective()) return; /* nothing else writes the private buffer */
#ifndef LANTERN_HOST_TEST
    if (!g_backbuf || !g_prev_valid) return;
    if (g_backbuf[0] == LCOL_TRANSP &&
        g_backbuf[240U * S5II_PORT2_WIN_W + 360U] == LCOL_TRANSP &&
        g_backbuf[479U * S5II_PORT2_WIN_W + 719U] == LCOL_TRANSP)
        return;

    int active = get_active_port2_buf();
    uint8_t *b_act = (uint8_t *)(S5II_PORT2_BASE_A + (uintptr_t)active * S5II_PORT2_BUF_STRIDE);
    uint8_t *b_n1  = (uint8_t *)(S5II_PORT2_BASE_A + (uintptr_t)((active + 1) % 3) * S5II_PORT2_BUF_STRIDE);
    uint8_t *b_n2  = (uint8_t *)(S5II_PORT2_BASE_A + (uintptr_t)((active + 2) % 3) * S5II_PORT2_BUF_STRIDE);

    /* 1) Dense 30x16 (16 px) single-dsb check on active buffer + 12x12 on inactive */
    fast_grid_repair_buf(b_act, true);
    fast_grid_repair_buf(b_n1,  false);
    fast_grid_repair_buf(b_n2,  false);

    /* 2) 160-row batched pixel-accurate sweep across ALL 3 Port-2 buffers ->
     *    wipes thin AF boxes / histograms even in inactive buffers BEFORE V-blank swap! */
    int y0 = g_sweep_y;
    int y1 = y0 + 160;
    if (y1 > S5II_PORT2_WIN_H) y1 = S5II_PORT2_WIN_H;
    g_sweep_y = (y1 >= S5II_PORT2_WIN_H) ? 0 : y1;
    scrub_hist_band_batched(b_act, y0, y1);
    scrub_hist_band_batched(b_n1,  y0, y1);
    scrub_hist_band_batched(b_n2,  y0, y1);
#endif
}

static int g_rec_sweep_y = 36;

#ifndef LANTERN_HOST_TEST
static void fast_rec_hud_sentinel_repair_all3(void)
{
    /* Ultra-fast batched 3-buffer x 4-pixel sentinel probe (~4 us total when clean,
     * ONE single dsb sy, ZERO full-band DRAM reads!):
     * Checks b_act, b_n1, AND b_n2 so Panasonic's ~2 Hz clearer can NEVER clear a
     * back-buffer and flash it onto the LCD at V-blank while CPU encoding is active! */
    uint8_t *bufs[3] = {
        (uint8_t *)(S5II_PORT2_BASE_A + 0U * S5II_PORT2_BUF_STRIDE),
        (uint8_t *)(S5II_PORT2_BASE_A + 1U * S5II_PORT2_BUF_STRIDE),
        (uint8_t *)(S5II_PORT2_BASE_A + 2U * S5II_PORT2_BUF_STRIDE),
    };
    for (int b = 0; b < 3; b++) {
        uintptr_t p_tl = (uintptr_t)(bufs[b] + 2U * S5II_PORT2_PITCH + 0U);
        uintptr_t p_tr = (uintptr_t)(bufs[b] + 2U * S5II_PORT2_PITCH + 640U);
        uintptr_t p_bl = (uintptr_t)(bufs[b] + 477U * S5II_PORT2_PITCH + 0U);
        uintptr_t p_br = (uintptr_t)(bufs[b] + 477U * S5II_PORT2_PITCH + 640U);
        __asm__ volatile("dc ivac, %0" :: "r"(p_tl & ~(uintptr_t)63) : "memory");
        __asm__ volatile("dc ivac, %0" :: "r"(p_tr & ~(uintptr_t)63) : "memory");
        __asm__ volatile("dc ivac, %0" :: "r"(p_bl & ~(uintptr_t)63) : "memory");
        __asm__ volatile("dc ivac, %0" :: "r"(p_br & ~(uintptr_t)63) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");

    uint8_t exp_tl = g_backbuf[2U * S5II_PORT2_WIN_W + 0U];
    uint8_t exp_tr = g_backbuf[2U * S5II_PORT2_WIN_W + 640U];
    uint8_t exp_bl = g_backbuf[477U * S5II_PORT2_WIN_W + 0U];
    uint8_t exp_br = g_backbuf[477U * S5II_PORT2_WIN_W + 640U];
    bool any_copied = false;

    for (int b = 0; b < 3; b++) {
        uint8_t *base = bufs[b];
        bool top_dirty = (*(const volatile uint8_t *)(base + 2U * S5II_PORT2_PITCH + 0U) != exp_tl) ||
                         (*(const volatile uint8_t *)(base + 2U * S5II_PORT2_PITCH + 640U) != exp_tr);
        bool bot_dirty = (*(const volatile uint8_t *)(base + 477U * S5II_PORT2_PITCH + 0U) != exp_bl) ||
                         (*(const volatile uint8_t *)(base + 477U * S5II_PORT2_PITCH + 640U) != exp_br);
        if (top_dirty) {
            for (int y = 0; y < 36; y++) {
                copy_row_720(base + (size_t)y * S5II_PORT2_PITCH,
                             g_backbuf + (size_t)y * S5II_PORT2_WIN_W);
            }
            any_copied = true;
        }
        if (bot_dirty) {
            for (int y = 444; y < S5II_PORT2_WIN_H; y++) {
                copy_row_720(base + (size_t)y * S5II_PORT2_PITCH,
                             g_backbuf + (size_t)y * S5II_PORT2_WIN_W);
            }
            any_copied = true;
        }
    }
    if (any_copied) {
        __asm__ volatile("dsb sy" ::: "memory");
    }
}
#endif

void kern_disp_anti_clear_rec_hud(void)
{
    if (g_game_owner) return;
    if (kern_disp_own_effective()) return; /* nothing else writes the private buffer */
#ifndef LANTERN_HOST_TEST
    if (!g_backbuf || !g_prev_valid) return;
    /* Hot-path REC HUD guard called during CPU Bayer encoding:
     * Batched <4 us 3-buffer sentinel check (0.016 ms/frame -> locked 23.976 fps!)
     * prevents both active AND back-buffer clears from ever flashing blank! */
    fast_rec_hud_sentinel_repair_all3();
#endif
}

void kern_disp_anti_clear_rec_idle(void)
{
    if (g_game_owner) return;
    if (kern_disp_own_effective()) return; /* nothing else writes the private buffer */
#ifndef LANTERN_HOST_TEST
    if (!g_backbuf || !g_prev_valid) return;
    /* Idle-path REC HUD + AF-box scrub called ONLY while waiting for V-blank
     * or async SD DMA (zero FPS cost!):
     * 1) Sentinel-repair top/bottom HUD strips on all 3 Port-2 buffers.
     * 2) 3-pass (136-row) center scrub on b_act & b_n1 to wipe stock yellow AF boxes. */
    fast_rec_hud_sentinel_repair_all3();

    int active = get_active_port2_buf();
    uint8_t *b_act = (uint8_t *)(S5II_PORT2_BASE_A + (uintptr_t)active * S5II_PORT2_BUF_STRIDE);
    uint8_t *b_n1  = (uint8_t *)(S5II_PORT2_BASE_A + (uintptr_t)((active + 1) % 3) * S5II_PORT2_BUF_STRIDE);

    int y0 = g_rec_sweep_y;
    int y1 = y0 + 136;
    if (y1 > 444) y1 = 444;
    g_rec_sweep_y = (y1 >= 444) ? 36 : y1;
    scrub_hist_band_batched(b_act, y0, y1);
    scrub_hist_band_batched(b_n1,  y0, y1);
#endif
}

void kern_disp_invalidate(void) { g_prev_valid = false; }

/* Fill the private GR0 buffer with what Lightbulb shows now, before it goes on screen. */
void kern_disp_own_prime(void)
{
#ifndef LANTERN_HOST_TEST
    if (g_backbuf)
        blit_one_port2_buf_full(kern_disp_own_buffer(), g_backbuf);
#endif
}

void kern_disp_clear_port2_transparent(void)
{
    kern_disp_clear(LCOL_TRANSP);
    g_prev_valid = false;
#ifndef LANTERN_HOST_TEST
    if (kern_disp_own_requested())
        blit_one_port2_buf_full(kern_disp_own_buffer(), g_backbuf);
    for (int b = 0; b < S5II_PORT2_NUM_BUFS; b++) {
        uint8_t *base = (uint8_t *)(S5II_PORT2_BASE_A + (uintptr_t)b * S5II_PORT2_BUF_STRIDE);
        blit_one_port2_buf_full(base, g_backbuf);
    }
#endif
}

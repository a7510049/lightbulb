/*
 * Lumix Lightbulb OS v0.6 — Two-Tab High-Contrast Home Shell UI (shell/home_ui.c)
 *
 * Cleanly separates everyday camera controls from developer/research tools:
 *   - Tab 0 [CAMERA]    (default): Camera Patches, Settings, Doom (100% data-driven)
 *   - Tab 1 [DEV TOOLS]          : Research Workbench, Timing Inspector
 *
 * Left/Right switches tabs; Up/Down moves selection; SET opens selected module.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "lantern_internal.h"

#define HOME_TAB_CAMERA 0U
#define HOME_TAB_DEV    1U
#define HOME_MAX_TAB_MODS 8U

static uint32_t g_tab             = HOME_TAB_CAMERA;
static uint32_t g_selected        = 0;
static uint32_t g_last_sec_drawn  = 0xFFFFFFFFU;
static uint32_t g_hb_phase        = 0;
static uint32_t g_last_input_ms   = 0;
static char     g_banner[96];
static uint8_t  g_banner_color    = LCOL_CYAN;
static uint32_t g_banner_until_ms = 0;

static const char *status_name(mod_status_t st)
{
    switch (st) {
        case MOD_IDLE:         return os_tr("READY", "就緒");
        case MOD_STARTING:     return os_tr("STARTING", "啟動中");
        case MOD_RUNNING:      return os_tr("RUNNING", "執行中");
        case MOD_STOPPING:     return os_tr("STOPPING", "停止中");
        case MOD_SETTLED:      return os_tr("SETTLED", "已完成");
        case MOD_RECLAIMABLE:  return os_tr("RECLAIM", "可回收");
        case MOD_DEGRADED:     return os_tr("DEGRADED", "降級");
        case MOD_RESULT_READY: return os_tr("RESULT", "有結果");
        case MOD_FAILED:       return os_tr("FAILED", "失敗");
        default:               return os_tr("UNKNOWN", "未知");
    }
}

static uint8_t status_color(const lantern_theme_t *th, mod_status_t st)
{
    switch (st) {
        case MOD_RUNNING:      return th->accent;
        case MOD_RESULT_READY: return th->ok;
        case MOD_FAILED:
        case MOD_DEGRADED:     return th->err;
        default:               return th->fg_dim;
    }
}

static const char *cat_label(uint8_t cat)
{
    if (cat == LANTERN_MOD_CAT_CAMERA)   return os_tr("CAMERA", "相機");
    if (cat == LANTERN_MOD_CAT_RESEARCH) return os_tr("DEV TOOL", "開發工具");
    if (cat == LANTERN_MOD_CAT_GAME)     return os_tr("GAME", "遊戲");
    if (cat == LANTERN_MOD_CAT_SYSTEM)   return os_tr("SYSTEM", "系統");
    return os_tr("MODULE", "模組");
}

static const char *mod_display_name(const lantern_module_t *m)
{
    if (!m) return "";
    if (!os_is_zh()) return m->name;
    switch (m->id) {
        case 0U: return "研究工作台";
        case 1U: return "時序與擷取檢視器";
        case 2U: return "毀滅戰士 (Doom)";
        case 3U: return "系統設定";
        case 5U: return "相機修補";
        default: return m->name;
    }
}

static void copy_utf8_trunc(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0U) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    while (src[i] && i + 1U < cap) {
        unsigned char c = (unsigned char)src[i];
        size_t clen = (c < 0x80U) ? 1U : ((c & 0xE0U) == 0xC0U) ? 2U : ((c & 0xF0U) == 0xE0U) ? 3U : 4U;
        if (i + clen >= cap) break;
        for (size_t k = 0; k < clen && src[i + k]; k++)
            dst[i + k] = src[i + k];
        i += clen;
    }
    dst[i] = '\0';
}

/* Collect registry indices belonging to the active tab, ordered cleanly so
 * LANTERN_MOD_CAT_CAMERA (Camera Patches) always appears first on Tab 0! */
static uint32_t collect_tab_modules(uint32_t tab, uint32_t *out_idxs, uint32_t cap)
{
    uint32_t nmods = kern_module_count();
    uint32_t cnt   = 0;
    if (tab == HOME_TAB_CAMERA) {
        static const uint8_t k_order[3] = {
            LANTERN_MOD_CAT_CAMERA,
            LANTERN_MOD_CAT_SYSTEM,
            LANTERN_MOD_CAT_GAME,
        };
        for (uint32_t p = 0; p < 3U; p++) {
            for (uint32_t i = 0; i < nmods && cnt < cap; i++) {
                const lantern_module_t *m = kern_module_get(i);
                if (m && m->category == k_order[p])
                    out_idxs[cnt++] = i;
            }
        }
    } else {
        for (uint32_t i = 0; i < nmods && cnt < cap; i++) {
            const lantern_module_t *m = kern_module_get(i);
            if (m && m->category == LANTERN_MOD_CAT_RESEARCH)
                out_idxs[cnt++] = i;
        }
    }
    return cnt;
}

void home_ui_init(void)
{
    g_tab             = HOME_TAB_CAMERA;
    g_selected        = 0;
    g_last_sec_drawn  = 0xFFFFFFFFU;
    g_hb_phase        = 0;
    g_last_input_ms   = kern_time_ms();
    g_banner[0]       = '\0';
    g_banner_until_ms = 0;
}

bool home_ui_is_idle(void)
{
    uint32_t now = kern_time_ms();
    return (now >= g_last_input_ms) && ((now - g_last_input_ms) >= 3000U);
}

void home_ui_set_banner(const char *msg, uint8_t color)
{
    if (!msg) return;
    copy_utf8_trunc(g_banner, sizeof(g_banner), msg);
    g_banner_color    = color;
    g_banner_until_ms = kern_time_ms() + 8000U;
}

void home_ui_render(void)
{
    const lantern_theme_t    *th  = kern_get_theme();
    const lantern_settings_t *cfg = kern_get_settings();
    lantern_health_t h;
    kern_get_health(&h);

    uint32_t tab_mods[HOME_MAX_TAB_MODS];
    uint32_t ntab        = collect_tab_modules(g_tab, tab_mods, HOME_MAX_TAB_MODS);
    uint32_t total_items = ntab + 1U; /* tab modules + Shutdown */
    if (g_selected >= total_items) g_selected = 0;

    int sy_sub = cfg->ui_large_font ? 2 : 1;
    int sx_tit = cfg->ui_large_font ? 2 : 1;
    int ty_tab = cfg->ui_large_font ? 63 : 67;
    int ty_ft  = cfg->ui_large_font ? 448 : 452;

    kern_disp_clear(th->bg);

    /* --- Top Header Bar (720x50) --- */
    kern_disp_fill_rect(0, 0, 720, 50, th->header_bg);
    kern_disp_fill_rect(0, 50, 720, 1, th->border);

    kern_disp_draw_text_ex(16, 10, LANTERN_VERSION_STR, th->fg, LCOL_TRANSP, 2, 2);

    uint32_t sec = h.uptime_ms / 1000U;
    uint32_t hh  = (sec / 3600U) % 100U;
    uint32_t mm  = (sec / 60U) % 60U;
    uint32_t ss  = sec % 60U;
    char top_right[48];
    snprintf(top_right, sizeof(top_right), "%02u:%02u:%02u  P:%u  DS:%u",
             (unsigned)hh, (unsigned)mm, (unsigned)ss,
             (unsigned)kern_active_patch_count(), (unsigned)h.dataset_count);
    kern_disp_draw_text_ex(432, cfg->ui_large_font ? 16 : 20, top_right, th->fg_dim, LCOL_TRANSP, 1, sy_sub);

    /* Heartbeat LED */
    uint8_t hb_col = (g_hb_phase & 1U) ? th->ok : th->panel_bg;
    kern_disp_fill_rect(692, 16, 14, 14, hb_col);
    kern_disp_draw_rect(692, 16, 14, 14, th->border);

    /* --- Tab Selector Bar (y=56..86): [ CAMERA & OS ]  [ DEV TOOLS ] --- */
    bool cam_active = (g_tab == HOME_TAB_CAMERA);
    kern_disp_fill_rect(18, 56, 336, 30, cam_active ? th->sel_bg : th->panel_bg);
    kern_disp_draw_rect(18, 56, 336, 30, cam_active ? th->sel_border : th->border);
    kern_disp_draw_text_ex(os_is_zh() ? 142 : 110, ty_tab, os_tr("CAMERA & OS", "相機與系統"),
                           cam_active ? th->sel_fg : th->fg_dim, LCOL_TRANSP, 1, sy_sub);

    kern_disp_fill_rect(366, 56, 336, 30, !cam_active ? th->sel_bg : th->panel_bg);
    kern_disp_draw_rect(366, 56, 336, 30, !cam_active ? th->sel_border : th->border);
    kern_disp_draw_text_ex(os_is_zh() ? 500 : 462, ty_tab, os_tr("DEV TOOLS", "開發工具"),
                           !cam_active ? th->sel_fg : th->fg_dim, LCOL_TRANSP, 1, sy_sub);

    /* --- Live ISP Telemetry Strip or Alert Banner (y=92..120) --- */
    if (g_banner[0] && kern_time_ms() < g_banner_until_ms) {
        kern_disp_fill_rect(18, 92, 684, 28, th->panel_bg);
        kern_disp_draw_rect(18, 92, 684, 28, g_banner_color);
        kern_disp_draw_text_ex(28, cfg->ui_large_font ? 98 : 102, g_banner, g_banner_color, LCOL_TRANSP, 1, sy_sub);
    } else if (cfg->show_isp_bar) {
        lantern_isp_status_t isp;
        kern_get_isp_status(&isp);
        char info[96];
        snprintf(info, sizeof(info), "ISP:%u ON | W=%u %s | R2Y:%c%c%c | IMX:%s",
                 (unsigned)isp.active_patches,
                 (unsigned)isp.tdnr0_wght0,
                 (isp.tdnr_alphasel & 1U) ? "BYP" : "AUT",
                 (isp.r2y_ynr_ctl & 3U) ? 'Y' : '-',
                 ((isp.r2y_high_edge | isp.r2y_med_edge | isp.r2y_low_edge) & 1U) ? 'E' : '-',
                 (isp.cnr_otf_c_en & 1U) ? 'C' : '-',
                 isp.imx410_label);
        kern_disp_fill_rect(18, 92, 684, 28, th->panel_bg);
        kern_disp_draw_rect(18, 92, 684, 28, th->border);
        kern_disp_draw_text_ex(26, cfg->ui_large_font ? 98 : 102, info,
                               isp.active_patches > 0 ? th->ok : th->accent,
                               LCOL_TRANSP, 1, sy_sub);
    }

    /* --- Clean Full-Width Module Cards for Active Tab (y=128..356) --- */
    int card_x = 18;
    int card_w = 684;
    int card_h = (ntab <= 2U) ? 104 : 70;
    int gap_y  = (ntab <= 2U) ? 14  : 8;
    int cur_y  = 128;

    for (uint32_t v = 0; v < ntab; v++) {
        uint32_t reg_idx = tab_mods[v];
        const lantern_module_t *m = kern_module_get(reg_idx);
        mod_status_t st = kern_module_status(reg_idx);
        bool sel = (g_selected == v);

        uint8_t bg  = sel ? th->sel_bg     : th->card_bg;
        uint8_t fg  = sel ? th->sel_fg     : th->fg;
        uint8_t dim = sel ? th->sel_fg     : th->fg_dim;
        uint8_t brd = sel ? th->sel_border : th->border;

        kern_disp_fill_rect(card_x, cur_y, card_w, card_h, bg);
        kern_disp_draw_rect(card_x, cur_y, card_w, card_h, brd);
        if (sel) {
            kern_disp_draw_rect(card_x + 1, cur_y + 1, card_w - 2, card_h - 2, brd);
        }

        /* Category pill + Module Name */
        uint8_t cat_c = sel ? th->sel_fg :
                        ((m->category == LANTERN_MOD_CAT_CAMERA)   ? th->ok :
                         (m->category == LANTERN_MOD_CAT_RESEARCH) ? th->accent :
                         (m->category == LANTERN_MOD_CAT_GAME)     ? th->warn : th->fg_dim);
        kern_disp_draw_text_ex(card_x + 14, cur_y + 10, mod_display_name(m), fg, LCOL_TRANSP, sx_tit, 2);

        kern_disp_draw_text_ex(card_x + 440, cur_y + (cfg->ui_large_font ? 14 : 18), cat_label(m->category),
                               cat_c, LCOL_TRANSP, 1, sy_sub);

        const char *st_s = status_name(st);
        uint8_t st_c = sel ? th->sel_fg : status_color(th, st);
        kern_disp_fill_rect(card_x + 568, cur_y + 10, 102, 24, sel ? th->bg : th->panel_bg);
        kern_disp_draw_rect(card_x + 568, cur_y + 10, 102, 24, st_c);
        kern_disp_draw_text_ex(card_x + 578, cur_y + (cfg->ui_large_font ? 14 : 18), st_s,
                               sel ? status_color(th, st) : st_c, LCOL_TRANSP, 1, sy_sub);

        /* Summary / error line */
        const char *sum = kern_module_summary(reg_idx);
        const char *err = kern_module_last_error(reg_idx);
        const char *line = (st == MOD_FAILED && err && err[0]) ? err : (sum ? sum : "");
        char trunc[96];
        copy_utf8_trunc(trunc, sizeof(trunc), line);
        kern_disp_draw_text_ex(card_x + 14, cur_y + (card_h >= 90 ? 54 : 42), trunc,
                               (st == MOD_FAILED && !sel) ? th->err : dim,
                               LCOL_TRANSP, 1, sy_sub);
        cur_y += card_h + gap_y;
    }

    /* --- Clean Exit / Shutdown Action Bar (y=364..420) --- */
    bool shut_sel = (g_selected == ntab);
    int sx = 18, sy = 364, sw = 684, sh = 56;
    kern_disp_fill_rect(sx, sy, sw, sh, shut_sel ? LCOL_CRIMSON : LCOL_WINE);
    kern_disp_draw_rect(sx, sy, sw, sh, shut_sel ? th->sel_border : th->border);
    if (shut_sel)
        kern_disp_draw_rect(sx + 1, sy + 1, sw - 2, sh - 2, th->sel_border);
    kern_disp_draw_text_ex(sx + 16, sy + 10,
                           os_tr("EXIT LIGHTBULB OS (UNLOAD TO STOCK)", "結束 LIGHTBULB OS（安全卸載）"),
                           LCOL_WHITE, LCOL_TRANSP, sx_tit, 2);
    kern_disp_draw_text_ex(sx + 16, sy + 36,
                           os_tr("Power Switch works anytime in BG-OSAL; tap to unload cleanly",
                                 "隨時可用電源開關關機；按此安全卸載回原廠介面"),
                           shut_sel ? LCOL_CREAM : LCOL_OFFWHITE, LCOL_TRANSP, 1, os_is_zh() ? 2 : 1);

    /* --- Bottom Help Bar (y=432..480) --- */
    kern_disp_fill_rect(0, 432, 720, 48, th->header_bg);
    kern_disp_fill_rect(0, 432, 720, 1, th->border);
    char foot[128];
    if (os_is_zh()) {
        snprintf(foot, sizeof(foot), "左右:分頁  上下:選擇  SET:開啟  %s:隱藏/顯示",
                 kern_toggle_hotkey_label(cfg->toggle_hotkey));
    } else {
        snprintf(foot, sizeof(foot), "L/R:Tab  U/D:Select  SET:Open  %s:Hide/Show",
                 kern_toggle_hotkey_label(cfg->toggle_hotkey));
    }
    kern_disp_draw_text_ex(14, ty_ft, foot, th->fg_dim, LCOL_TRANSP, 1, sy_sub);

    kern_disp_commit();
    g_last_sec_drawn = sec;
}

void home_ui_tick(void)
{
    uint32_t tab_mods[HOME_MAX_TAB_MODS];
    uint32_t ntab        = collect_tab_modules(g_tab, tab_mods, HOME_MAX_TAB_MODS);
    uint32_t total_items = ntab + 1U;
    bool dirty = false;

    lantern_input_ev_t ev;
    while (kern_input_pop(&ev)) {
        g_last_input_ms = kern_time_ms();
        if (!ev.pressed) continue;
        switch ((lantern_btn_t)ev.btn) {
            case LBTN_LEFT:
            case LBTN_RIGHT:
                g_tab      = (g_tab == HOME_TAB_CAMERA) ? HOME_TAB_DEV : HOME_TAB_CAMERA;
                g_selected = 0;
                dirty      = true;
                break;
            case LBTN_UP:
                g_selected = (g_selected + total_items - 1U) % total_items;
                dirty = true;
                break;
            case LBTN_DOWN:
                g_selected = (g_selected + 1U) % total_items;
                dirty = true;
                break;
            case LBTN_SET:
            case LBTN_JOY_PRESS:
                if (g_selected < ntab) {
                    (void)kern_launch_module(tab_mods[g_selected]);
                    return;
                } else {
                    kern_request_shutdown();
                    return;
                }
            default:
                break;
        }
    }

    uint32_t sec = kern_time_ms() / 1000U;
    if (dirty || sec != g_last_sec_drawn) {
        g_hb_phase++;
        home_ui_render();
    }
}

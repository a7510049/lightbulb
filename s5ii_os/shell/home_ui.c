/*
 * Lumix Lightbulb OS v0.6 — Two-Tab High-Contrast Home Shell UI (shell/home_ui.c)
 *
 * Cleanly separates everyday camera controls from developer/research tools:
 *   - Tab 0 [CAMERA]    (default): Camera Patches, Settings, Doom (100% data-driven)
 *   - Tab 1 [DEV TOOLS]          : Research Workbench, Timing Inspector, Display Probe, Sound Preview
 *
 * Left/Right switches tabs; Up/Down moves selection; SET opens selected module.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "lantern_internal.h"

#define HOME_TAB_HOME   0U
#define HOME_TAB_TOOLS  1U
#define HOME_TAB_EXTRAS 2U
#define HOME_TAB_COUNT  3U
#define HOME_MAX_TAB_MODS 8U

static uint32_t g_tab             = HOME_TAB_HOME;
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
    if (cat == LANTERN_MOD_CAT_RAW)      return os_tr("RAW VIDEO", "RAW 錄影");
    if (cat == LANTERN_MOD_CAT_RESEARCH) return os_tr("DEV TOOL", "開發工具");
    if (cat == LANTERN_MOD_CAT_GAME)     return os_tr("GAME", "遊戲");
    if (cat == LANTERN_MOD_CAT_SYSTEM)   return os_tr("SYSTEM", "系統");
    return os_tr("MODULE", "模組");
}

/* Collect registry indices belonging to the active tab:
 *   Tab 0 [HOME]   : Direct RAW Video, Camera Patches, Settings
 *   Tab 1 [TOOLS]  : Research Workbench, Timing Inspector, Display Probe, Sound Preview
 *   Tab 2 [EXTRAS] : Doom */
static uint32_t collect_tab_modules(uint32_t tab, uint32_t *out_idxs, uint32_t cap)
{
    uint32_t nmods = kern_module_count();
    uint32_t cnt   = 0;
    if (tab == HOME_TAB_HOME) {
        static const uint8_t k_order[3] = {
            LANTERN_MOD_CAT_RAW,
            LANTERN_MOD_CAT_CAMERA,
            LANTERN_MOD_CAT_SYSTEM,
        };
        for (uint32_t p = 0; p < 3U; p++) {
            for (uint32_t i = 0; i < nmods && cnt < cap; i++) {
                const lantern_module_t *m = kern_module_get(i);
                if (m && m->category == k_order[p])
                    out_idxs[cnt++] = i;
            }
        }
    } else if (tab == HOME_TAB_TOOLS) {
        for (uint32_t i = 0; i < nmods && cnt < cap; i++) {
            const lantern_module_t *m = kern_module_get(i);
            if (m && m->category == LANTERN_MOD_CAT_RESEARCH)
                out_idxs[cnt++] = i;
        }
    } else {
        for (uint32_t i = 0; i < nmods && cnt < cap; i++) {
            const lantern_module_t *m = kern_module_get(i);
            if (m && m->category == LANTERN_MOD_CAT_GAME)
                out_idxs[cnt++] = i;
        }
    }
    return cnt;
}

void home_ui_init(void)
{
    g_tab             = HOME_TAB_HOME;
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
    strncpy(g_banner, msg, sizeof(g_banner) - 1);
    g_banner[sizeof(g_banner) - 1] = '\0';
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

    int sx_ui  = cfg->ui_large_font ? 2 : 1;
    int sy_ui  = 2;

    kern_disp_clear(th->bg);

    /* --- Top Header Bar (720x52) --- */
    kern_disp_fill_rect(0, 0, 720, 52, th->header_bg);
    kern_disp_fill_rect(0, 52, 720, 2, th->accent);

    kern_disp_draw_text_ex(18, 16, LANTERN_VERSION_STR, th->fg, LCOL_TRANSP, 2, 2);

    uint32_t sec = h.uptime_ms / 1000U;
    uint32_t mm  = (sec / 60U) % 100U;
    uint32_t ss  = sec % 60U;
    char top_right[32];
    snprintf(top_right, sizeof(top_right), "%02u:%02u P:%u",
             (unsigned)mm, (unsigned)ss, (unsigned)kern_active_patch_count());
    kern_disp_draw_text_ex(516, 16, top_right, th->fg_dim, LCOL_TRANSP, 2, 2);

    /* Heartbeat LED */
    uint8_t hb_col = (g_hb_phase & 1U) ? th->ok : th->panel_bg;
    kern_disp_fill_rect(688, 17, 16, 16, hb_col);
    kern_disp_draw_rect(688, 17, 16, 16, th->border);

    /* --- Large Bold Tab Selector Bar (y=60..102): [ HOME ]  [ TOOLS ]  [ EXTRAS ] --- */
    static const char *const k_tab_lbls[HOME_TAB_COUNT] = {
        "HOME", "TOOLS", "EXTRAS"
    };
    static const int k_tab_x[HOME_TAB_COUNT]   = { 18, 248, 478 };
    static const int k_tab_tx[HOME_TAB_COUNT]  = { 98, 320, 542 };
    static const char *const k_tab_zh[] = {"首頁", "工具", "其他"};
    for (uint32_t t = 0; t < HOME_TAB_COUNT; t++) {
        bool act = (g_tab == t);
        kern_disp_fill_rect(k_tab_x[t], 60, 224, 42, act ? th->sel_bg : th->panel_bg);
        kern_disp_draw_rect(k_tab_x[t], 60, 224, 42, act ? th->sel_border : th->border);
        if (act) kern_disp_draw_rect(k_tab_x[t] + 1, 61, 222, 40, th->sel_border);
        kern_disp_draw_text_ex(k_tab_tx[t], 73, os_is_zh() ? k_tab_zh[t] : k_tab_lbls[t],
                               act ? th->sel_fg : th->fg_dim, LCOL_TRANSP, 2, 2);
    }

    /* --- Concise Live ISP / Alert Strip (y=108..138) --- */
    if (g_banner[0] && kern_time_ms() < g_banner_until_ms) {
        char bshort[42];
        strncpy(bshort, g_banner, sizeof(bshort) - 1);
        bshort[sizeof(bshort) - 1] = '\0';
        kern_disp_fill_rect(18, 108, 684, 30, th->panel_bg);
        kern_disp_draw_rect(18, 108, 684, 30, g_banner_color);
        kern_disp_draw_text_ex(28, 115, bshort, g_banner_color, LCOL_TRANSP, sx_ui, sy_ui);
    } else if (cfg->show_isp_bar) {
        lantern_isp_status_t isp;
        kern_get_isp_status(&isp);
        char info[44];
        snprintf(info, sizeof(info), "ISP:%u ON  3DNR:%s  R2Y:%c%c%c",
                 (unsigned)isp.active_patches,
                 (isp.tdnr_alphasel & 1U) ? "OFF" : "ON",
                 (isp.r2y_ynr_ctl & 3U) ? 'Y' : '-',
                 ((isp.r2y_high_edge | isp.r2y_med_edge | isp.r2y_low_edge) & 1U) ? 'E' : '-',
                 (isp.cnr_otf_c_en & 1U) ? 'C' : '-');
        kern_disp_fill_rect(18, 108, 684, 30, th->panel_bg);
        kern_disp_draw_rect(18, 108, 684, 30, th->border);
        kern_disp_draw_text_ex(28, 115, info,
                               isp.active_patches > 0 ? th->ok : th->accent,
                               LCOL_TRANSP, sx_ui, sy_ui);
    }

    /* --- Spacious Full-Width Module Cards (y=146..364) --- */
    int card_x = 18;
    int card_w = 684;
    int card_h = (ntab <= 2U) ? 98 : 66;
    int gap_y  = (ntab <= 2U) ? 14 : 8;
    int cur_y  = 146;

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

        /* Bold 16x16 Module Title + Clean Right Status */
        kern_disp_draw_text_ex(card_x + 18, cur_y + (card_h >= 90 ? 16 : 12), m == &g_mod_sound_preview ? os_tr(m->name, "音效試播") : m->name,
                               fg, LCOL_TRANSP, 2, 2);

        const char *st_s = status_name(st);
        uint8_t st_c = sel ? th->sel_fg : status_color(th, st);
        kern_disp_draw_text_ex(card_x + 544, cur_y + (card_h >= 90 ? 16 : 12), st_s, st_c, LCOL_TRANSP, 2, 2);

        /* Clean concise summary line */
        const char *sum = kern_module_summary(reg_idx);
        const char *err = kern_module_last_error(reg_idx);
        const char *line = (st == MOD_FAILED && err && err[0]) ? err : (sum ? sum : "");
        char trunc[64];
        strncpy(trunc, line, sizeof(trunc) - 1);
        trunc[sizeof(trunc) - 1] = '\0';
        kern_disp_draw_text_ex(card_x + 18, cur_y + (card_h >= 90 ? 56 : 40), trunc,
                               (st == MOD_FAILED && !sel) ? th->err : dim,
                               LCOL_TRANSP, 1, 2);
        cur_y += card_h + gap_y;
    }

    /* --- Clean Exit Action Bar (y=372..424) --- */
    bool shut_sel = (g_selected == ntab);
    int sx = 18, sy = 372, sw = 684, sh = 52;
    kern_disp_fill_rect(sx, sy, sw, sh, shut_sel ? LCOL_CRIMSON : LCOL_WINE);
    kern_disp_draw_rect(sx, sy, sw, sh, shut_sel ? th->sel_border : th->border);
    if (shut_sel)
        kern_disp_draw_rect(sx + 1, sy + 1, sw - 2, sh - 2, th->sel_border);
    kern_disp_draw_text_ex(sx + 18, sy + 18, os_tr("EXIT LIGHTBULB OS (TO STOCK)", "結束 LIGHTBULB OS（還原原廠）"),
                           LCOL_WHITE, LCOL_TRANSP, 2, 2);

    /* --- Bottom Help Bar (y=432..480) --- */
    kern_disp_fill_rect(0, 432, 720, 48, th->header_bg);
    kern_disp_fill_rect(0, 432, 720, 2, th->border);
    char foot[44];
    snprintf(foot, sizeof(foot), "L/R:Tab U/D:Sel SET:Go %s:Hide",
             kern_toggle_hotkey_short_label(cfg->toggle_hotkey));
    kern_disp_draw_text_ex(18, 448, foot, th->fg_dim, LCOL_TRANSP, sx_ui, sy_ui);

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
                g_tab      = (g_tab + HOME_TAB_COUNT - 1U) % HOME_TAB_COUNT;
                g_selected = 0;
                dirty      = true;
                break;
            case LBTN_RIGHT:
                g_tab      = (g_tab + 1U) % HOME_TAB_COUNT;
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

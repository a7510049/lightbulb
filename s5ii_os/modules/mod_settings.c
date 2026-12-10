/*
 * Lumix Lightbulb OS v0.5 — Module 4: Customizable Settings & Live ISP Control
 * (modules/mod_settings.c)
 *
 * Scrollable 18-row Settings page covering:
 *   - Audio & Volume (Rows 0-1)
 *   - Display & Themes: HUD/Histogram Hide, Font, 6 Opaque Themes, 5 Background
 *     Opacity Modes (100% Solid Black default!), 7 Accent Color Overrides (Rows 2-6)
 *   - Reliable OS Toggle Hotkey (Show/Hide <-> Camera Passthrough) (Row 7)
 *   - Live-Proven V-Log 3DNR Floor (0x1_0F88_3E7E..3E9A: Stock/0.75x/0.50x/0.25x/
 *     0.125x/0.00x, NR 0 vs NR 0..7 floor scope, Exit restore policy) (Rows 8-10)
 *   - Live ISP/IMX410 Telemetry Bar, Home Chord, Doom & System options, and
 *     SD Card Config Save (\DATA\BULBCFG.TXT) (Rows 11-17)
 *   - REC Button: learns which button-bank bit the camera's REC button is (SET opens it)
 *
 * Keeps Rows 0..4 identical to v0.4 for 100% host-test compatibility.
 * Least-privilege: SVC_DISP | SVC_INPUT | SVC_SETTINGS only.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "lantern_mod.h"

#define SET_ID_COUNT     19  /* setting ids (switch cases below); id 14 (boot hook) is retired */
#define SET_ROW_COUNT    18
#define SET_ID_REC       17
#define SET_ID_LANG      18
#define SET_VISIBLE_ROWS  6

/* Display order: camera behaviour, then looks, then Doom, then the config file. */
static const int k_order[SET_ROW_COUNT] = { 2, 7, 17, 9, 13, 3, 4, 5, 6, 8, SET_ID_LANG, 15, 0, 1, 10, 11, 12, 16 };

static const lantern_svc_table_t *g_svc = NULL;
static mod_status_t g_status = MOD_IDLE;
static int          g_sel    = 0;
static int          g_scroll = 0;
static char         g_summary[64] = "Themes, Opacity, Toggle, Audio, SD Cfg";
static char         g_save_msg[48] = "SET: Save \\DATA\\BULBCFG.TXT";

/* REC button learning page */
static bool         g_learning      = false;
static uint32_t     g_learn_drawn   = 0;
static uint32_t     g_learn_banks[3];
static int          g_learn_found   = 0;      /* kern state: 1 waiting, 2 found */
static uint8_t      g_learn_bank    = 0;
static uint32_t     g_learn_mask    = 0;

static void learn_start(void);

static bool settings_zh(void)
{
    return g_svc && g_svc->get_settings && g_svc->get_settings()->ui_lang;
}

static const char *s_tr(const char *en, const char *zh)
{
    return settings_zh() ? zh : en;
}

static void settings_format_val(const lantern_settings_t *s, int row, char *buf, size_t cap)
{
    switch (row) {
        case 0: snprintf(buf, cap, "%s", s->audio_enabled ? "ON (48kHz)" : s_tr("OFF", "關閉")); break;
        case 1: snprintf(buf, cap, "%u / 6", (unsigned)s->speaker_vol); break;
        case 2: snprintf(buf, cap, "%s", s->hide_gr1 ? s_tr("HIDDEN", "隱藏") : s_tr("SHOWN", "顯示")); break;
        case 3: snprintf(buf, cap, "%s", s->ui_large_font ? "LARGE (16x16)" : "SMALL (8x16)"); break;
        case 4: {
            static const char *const tn[LTHEME_COUNT] = {
                "AMOLED", "NORD", "TUNGSTEN",
                "FOREST", "MONOCHROME", "ASTRO RED"
            };
            snprintf(buf, cap, "%s", tn[s->theme_id < LTHEME_COUNT ? s->theme_id : 0]);
            break;
        }
        case 5: {
            static const char *const bn[LBG_COUNT] = {
                "SOLID 100%", "DARK 70%", "TRANS 50%",
                "LIGHT 35%", "CLEAR 0%"
            };
            snprintf(buf, cap, "%s", bn[s->bg_mode < LBG_COUNT ? s->bg_mode : 0]);
            break;
        }
        case 6: {
            static const char *const an[LACCENT_COUNT] = {
                "THEME", "CYAN", "YELLOW", "GREEN", "ORANGE", "RED", "WHITE"
            };
            snprintf(buf, cap, "%s", an[s->accent_override < LACCENT_COUNT ? s->accent_override : 0]);
            break;
        }
        case 7: {
            static const char *const hn[LTOGGLE_COUNT] = {
                "AF-ON HOLD", "DISP+Q", "Q HOLD",
                "DISP HOLD", "AF-ON+DISP", "PLAY HOLD", "SET HOLD"
            };
            snprintf(buf, cap, "%s", hn[s->toggle_hotkey < LTOGGLE_COUNT ? s->toggle_hotkey : 0]);
            break;
        }
        case 8:
            snprintf(buf, cap, "%s", s->show_isp_bar ? s_tr("ON", "開啟") : s_tr("OFF", "關閉"));
            break;
        case 9: {
            static const char *const cn[LCHORD_COUNT] = {
                "DISP+Q / Q", "DISP+Q ONLY", "Q-HOLD ONLY"
            };
            snprintf(buf, cap, "%s", cn[s->home_chord_mode < LCHORD_COUNT ? s->home_chord_mode : 0]);
            break;
        }
        case 10: snprintf(buf, cap, "%s", s->doom_warp_e1m1 ? "E1M1 DIRECT" : "TITLE"); break;
        case 11: snprintf(buf, cap, "%s", s->doom_keymap ? "B: DISP=Fire" : "A: AF-ON=Fire"); break;
        case 12: snprintf(buf, cap, "%s", s->wad_keep_cached ? "RAM CACHE" : "RELOAD"); break;
        case 13:
            if (s->auto_shutdown_min == 0) snprintf(buf, cap, s_tr("OFF", "關閉"));
            else snprintf(buf, cap, "%u MIN", (unsigned)s->auto_shutdown_min);
            break;
        case 14:
            snprintf(buf, cap, "OFF (SAFE)");
            break;
        case 15:
            snprintf(buf, cap, "%s", s->show_experimental ? s_tr("ON (UNLOCKED)", "開啟") : s_tr("OFF (HIDDEN)", "隱藏"));
            break;
        case 16:
            snprintf(buf, cap, "%s", g_save_msg);
            break;
        case SET_ID_REC:
            if (s->rec_bank == 0U && s->rec_mask == 0x800U) snprintf(buf, cap, s_tr("LEARN (SET)", "按 SET 學習"));
            else snprintf(buf, cap, "B%u %08X", (unsigned)s->rec_bank, (unsigned)s->rec_mask);
            break;
        case SET_ID_LANG:
            snprintf(buf, cap, "%s", s->ui_lang ? "繁體中文" : "English");
            break;
        default: buf[0] = '\0'; break;
    }
}

static void settings_adjust(int row, int dir)
{
    if (!g_svc || !g_svc->get_settings || !g_svc->settings_apply) return;
    lantern_settings_t s = *g_svc->get_settings();
    switch (row) {
        case 0: s.audio_enabled = s.audio_enabled ? 0U : 1U; break;
        case 1:
            if (dir > 0) s.speaker_vol = (s.speaker_vol < 6U) ? (uint8_t)(s.speaker_vol + 1U) : 1U;
            else         s.speaker_vol = (s.speaker_vol > 1U) ? (uint8_t)(s.speaker_vol - 1U) : 6U;
            break;
        case 2: s.hide_gr1 = s.hide_gr1 ? 0U : 1U; break;
        case 3: s.ui_large_font = s.ui_large_font ? 0U : 1U; break;
        case 4: s.theme_id = (uint8_t)((s.theme_id + LTHEME_COUNT + (dir > 0 ? 1 : -1)) % LTHEME_COUNT); break;
        case 5: s.bg_mode = (uint8_t)((s.bg_mode + LBG_COUNT + (dir > 0 ? 1 : -1)) % LBG_COUNT); break;
        case 6: s.accent_override = (uint8_t)((s.accent_override + LACCENT_COUNT + (dir > 0 ? 1 : -1)) % LACCENT_COUNT); break;
        case 7: s.toggle_hotkey = (uint8_t)((s.toggle_hotkey + LTOGGLE_COUNT + (dir > 0 ? 1 : -1)) % LTOGGLE_COUNT); break;
        case 8: s.show_isp_bar = s.show_isp_bar ? 0U : 1U; break;
        case 9: s.home_chord_mode = (uint8_t)((s.home_chord_mode + LCHORD_COUNT + (dir > 0 ? 1 : -1)) % LCHORD_COUNT); break;
        case 10: s.doom_warp_e1m1 = s.doom_warp_e1m1 ? 0U : 1U; break;
        case 11: s.doom_keymap = s.doom_keymap ? 0U : 1U; break;
        case 12: s.wad_keep_cached = s.wad_keep_cached ? 0U : 1U; break;
        case 13:
            if (s.auto_shutdown_min == 0)       s.auto_shutdown_min = 5;
            else if (s.auto_shutdown_min == 5)  s.auto_shutdown_min = 15;
            else if (s.auto_shutdown_min == 15) s.auto_shutdown_min = 30;
            else                                s.auto_shutdown_min = 0;
            break;
        case 14:
            s.keep_boot_hook = 0U; /* locked off for safe clean-unload */
            break;
        case 15:
            s.show_experimental = s.show_experimental ? 0U : 1U;
            break;
        case SET_ID_LANG: s.ui_lang = s.ui_lang ? 0U : 1U; break;
        case SET_ID_REC:
            learn_start();
            return;
        case 16:
            if (g_svc->settings_save_sd) {
                int rc = g_svc->settings_save_sd();
                snprintf(g_save_msg, sizeof(g_save_msg),
                         rc == 0 ? s_tr("SAVED TO SD!", "已儲存至 SD 卡") : "ERR (%d)", rc);
            }
            return;
        default: break;
    }
    (void)g_svc->settings_apply(&s);
    /* Auto-persist settings to \DATA\BULBCFG.TXT immediately on every change! */
    if (g_svc->settings_save_sd) {
        int src = g_svc->settings_save_sd();
        snprintf(g_save_msg, sizeof(g_save_msg),
                 src == 0 ? s_tr("AUTO-SAVED TO SD!", "已自動儲存至 SD 卡") : "SAVE ERR (rc=%d)", src);
    }
    snprintf(g_summary, sizeof(g_summary), "Theme:%u | BG:%u | Tog:%u",
             (unsigned)s.theme_id, (unsigned)s.bg_mode, (unsigned)s.toggle_hotkey);
}

static void settings_sync_scroll(void)
{
    if (g_sel < g_scroll) g_scroll = g_sel;
    if (g_sel >= g_scroll + SET_VISIBLE_ROWS) g_scroll = g_sel - SET_VISIBLE_ROWS + 1;
    if (g_scroll < 0) g_scroll = 0;
    if (g_scroll > SET_ROW_COUNT - SET_VISIBLE_ROWS) g_scroll = SET_ROW_COUNT - SET_VISIBLE_ROWS;
}

static void learn_render(void)
{
    const lantern_theme_t *th = g_svc->get_theme();
    g_svc->disp_clear(th->bg);
    g_svc->disp_fill_rect(0, 0, 720, 48, th->header_bg);
    g_svc->disp_fill_rect(0, 48, 720, 2, th->accent);
    g_svc->disp_draw_text_ex(18, 15, "REC BUTTON", th->fg, LCOL_TRANSP, 2, 2);

    char line[96];
    if (g_learn_found == 2) {
        g_svc->disp_draw_text_ex(18, 70, "FOUND IT", th->ok, LCOL_TRANSP, 2, 2);
        snprintf(line, sizeof(line), "Bank %u, bit %08X", (unsigned)g_learn_bank, (unsigned)g_learn_mask);
        g_svc->disp_draw_text_ex(18, 110, line, th->fg, LCOL_TRANSP, 2, 2);
        g_svc->disp_draw_text_ex(18, 150, "SET: use it for REC   LEFT: try again", th->fg_dim, LCOL_TRANSP, 1, 2);
    } else {
        g_svc->disp_draw_text_ex(18, 70, "Press and release the red REC button", th->fg, LCOL_TRANSP, 2, 2);
        g_svc->disp_draw_text_ex(18, 110, "Arrows, SET, PLAY, DISP, Q, the joystick and AF-ON", th->fg_dim, LCOL_TRANSP, 1, 2);
        g_svc->disp_draw_text_ex(18, 130, "are ignored, so nothing else gets learned.", th->fg_dim, LCOL_TRANSP, 1, 2);
    }

    g_svc->disp_draw_text_ex(18, 190, "LIVE BUTTON BANKS", th->accent, LCOL_TRANSP, 1, 2);
    snprintf(line, sizeof(line), "B0 %08X   B1 %08X   B2 %08X",
             (unsigned)g_learn_banks[0], (unsigned)g_learn_banks[1], (unsigned)g_learn_banks[2]);
    g_svc->disp_draw_text_ex(18, 212, line, th->fg, LCOL_TRANSP, 2, 2);

    /* Other button-task messages: if REC never shows up in a bank it may arrive as one of these. */
    if (g_svc->input_census) {
        lantern_input_census_t c[6];
        uint32_t n = g_svc->input_census(c, 6U);
        g_svc->disp_draw_text_ex(18, 256, "OTHER MESSAGES (SOURCE EVENT COUNT)", th->accent, LCOL_TRANSP, 1, 2);
        for (uint32_t i = 0; i < n && i < 6U; i++) {
            snprintf(line, sizeof(line), "%04X %08X %u",
                     (unsigned)c[i].src, (unsigned)c[i].event_id, (unsigned)c[i].count);
            g_svc->disp_draw_text_ex(18 + (int)(i % 2U) * 340, 278 + (int)(i / 2U) * 22, line,
                                     th->fg_dim, LCOL_TRANSP, 1, 2);
        }
    }

    g_svc->disp_fill_rect(0, 434, 720, 46, th->header_bg);
    g_svc->disp_fill_rect(0, 434, 720, 2, th->border);
    g_svc->disp_draw_text_ex(18, 449, g_learn_found == 2 ? "SET:Use  L:Again  Q:Cancel" : "Q:Cancel",
                             th->fg_dim, LCOL_TRANSP, 2, 2);
    g_svc->disp_commit();
    g_learn_drawn = g_svc->time_ms();
}

static void learn_start(void)
{
    if (!g_svc->input_rec_learn_start) return;
    g_svc->input_rec_learn_start();
    g_learning    = true;
    g_learn_found = 1;
    if (g_svc->input_raw_banks) g_svc->input_raw_banks(g_learn_banks);
    learn_render();
}

static void learn_end(bool use)
{
    if (g_svc->input_rec_learn_stop) g_svc->input_rec_learn_stop();
    if (g_svc->log_msg && g_svc->input_census) {
        lantern_input_census_t c[16];
        uint32_t n = g_svc->input_census(c, 16U);
        g_svc->log_msg("RECLEARN: %s bank=%u mask=%08x, %u other message kinds\n",
                       use ? "saved" : "cancelled", (unsigned)g_learn_bank, (unsigned)g_learn_mask, (unsigned)n);
        for (uint32_t i = 0; i < n && i < 16U; i++)
            g_svc->log_msg("RECLEARN:   src=%04x ev=%08x n=%u\n",
                           (unsigned)c[i].src, (unsigned)c[i].event_id, (unsigned)c[i].count);
    }
    if (use) {
        lantern_settings_t s = *g_svc->get_settings();
        s.rec_bank = g_learn_bank;
        s.rec_mask = g_learn_mask;
        (void)g_svc->settings_apply(&s);
        if (g_svc->settings_save_sd) {
            int rc = g_svc->settings_save_sd();
            snprintf(g_save_msg, sizeof(g_save_msg), rc == 0 ? s_tr("AUTO-SAVED TO SD!", "已自動儲存至 SD 卡") : "SAVE ERR (rc=%d)", rc);
        }
    }
    g_learning = false;
}

/* Called every tick while learning; true when the page needs drawing. */
static bool learn_tick(void)
{
    bool dirty = false;
    uint32_t b[3] = { 0, 0, 0 };
    if (g_svc->input_raw_banks) g_svc->input_raw_banks(b);
    if (memcmp(b, g_learn_banks, sizeof(b)) != 0) { memcpy(g_learn_banks, b, sizeof(b)); dirty = true; }
    if (g_learn_found != 2 && g_svc->input_rec_learn_state &&
        g_svc->input_rec_learn_state(&g_learn_bank, &g_learn_mask) == 2) {
        g_learn_found = 2;
        dirty = true;
    }
    lantern_input_ev_t ev;
    while (g_svc->input_poll && g_svc->input_poll(&ev)) {
        if (!ev.pressed) continue;
        if (ev.btn == LBTN_Q) { learn_end(false); return true; }
        if (g_learn_found == 2 && (ev.btn == LBTN_SET || ev.btn == LBTN_JOY_PRESS)) { learn_end(true); return true; }
        if (g_learn_found == 2 && ev.btn == LBTN_LEFT) { learn_start(); return false; }
    }
    if (g_svc->time_ms() - g_learn_drawn >= 1000U) dirty = true;   /* message counts */
    if (dirty) learn_render();
    return false;
}

static void settings_render(void)
{
    if (!g_svc || !g_svc->disp_clear) return;
    const lantern_theme_t    *th = g_svc->get_theme();
    const lantern_settings_t *s  = g_svc->get_settings();
    settings_sync_scroll();

    int sx_font = s->ui_large_font ? 2 : 1;
    int sy_font = 2;

    g_svc->disp_clear(th->bg);

    /* Header (y=0..48) */
    g_svc->disp_fill_rect(0, 0, 720, 48, th->header_bg);
    g_svc->disp_fill_rect(0, 48, 720, 2, th->accent);
    g_svc->disp_draw_text_ex(18, 15, s_tr("SETTINGS", "設定"), th->fg, LCOL_TRANSP, 2, 2);

    char pg[24];
    snprintf(pg, sizeof(pg), "%2d / %2d", g_sel + 1, SET_ROW_COUNT);
    g_svc->disp_draw_text_ex(582, 15, pg, th->fg_dim, LCOL_TRANSP, 2, 2);

    static const char *const k_labels[SET_ID_COUNT] = {
        "Doom Sound",
        "Doom Volume",
        "Camera Overlay",
        "UI Font Size",
        "Color Theme",
        "BG Opacity",
        "Accent Color",
        "Toggle Key",
        "Home ISP Bar",
        "Home Chord",
        "Doom Start",
        "Doom Keys",
        "Doom WAD",
        "Auto Off",
        "Boot Hook",
        "Experimental",
        "Config File",
        "REC Button",
        "Language",
    };

    static const char *const k_labels_zh[SET_ID_COUNT] = {
        "Doom 音效",
        "Doom 音量",
        "相機疊圖",
        "字體大小",
        "色彩主題",
        "背景透明度",
        "強調色",
        "切換按鍵",
        "首頁 ISP 資訊",
        "首頁快捷鍵",
        "Doom 啟動畫面",
        "Doom 按鍵",
        "Doom WAD",
        "自動關機",
        "開機掛鉤",
        "實驗功能",
        "設定檔",
        "錄影按鍵",
        "介面語言"
    };

    /* 6 Spacious Bold 16x16 Rows (y=58..424, 54px tall each) */
    for (int vis = 0; vis < SET_VISIBLE_ROWS; vis++) {
        int i = g_scroll + vis;
        if (i >= SET_ROW_COUNT) break;
        int id = k_order[i];
        bool sel = (i == g_sel);
        int y = 58 + vis * 60;
        g_svc->disp_fill_rect(18, y, 672, 52, sel ? th->sel_bg : th->card_bg);
        g_svc->disp_draw_rect(18, y, 672, 52, sel ? th->sel_border : th->border);
        if (sel) g_svc->disp_draw_rect(19, y + 1, 670, 50, th->sel_border);

        char val[64];
        settings_format_val(s, id, val, sizeof(val));

        g_svc->disp_draw_text_ex(30, y + 18, (s->ui_lang ? k_labels_zh : k_labels)[id],
                                 sel ? th->sel_fg : th->fg, LCOL_TRANSP, sx_font, sy_font);
        g_svc->disp_draw_text_ex(416, y + 18, val,
                                 sel ? th->sel_fg : th->accent, LCOL_TRANSP, sx_font, sy_font);
    }

    /* Scrollbar track on right edge (x=698..706) */
    int track_y = 58, track_h = SET_VISIBLE_ROWS * 60 - 8;
    g_svc->disp_fill_rect(698, track_y, 8, track_h, th->panel_bg);
    g_svc->disp_draw_rect(698, track_y, 8, track_h, th->border);
    int thumb_h = (track_h * SET_VISIBLE_ROWS) / SET_ROW_COUNT;
    if (thumb_h < 24) thumb_h = 24;
    int max_scr = SET_ROW_COUNT - SET_VISIBLE_ROWS;
    int thumb_y = track_y + (max_scr > 0 ? ((track_h - thumb_h) * g_scroll) / max_scr : 0);
    g_svc->disp_fill_rect(699, thumb_y, 6, thumb_h, th->accent);

    /* Footer (y=434..480) */
    g_svc->disp_fill_rect(0, 434, 720, 46, th->header_bg);
    g_svc->disp_fill_rect(0, 434, 720, 2, th->border);
    g_svc->disp_draw_text_ex(18, 449,
        "U/D:Sel L/R:Chg SET:Go Q:Home",
        th->fg_dim, LCOL_TRANSP, 2, 2);

    g_svc->disp_commit();
}

static int settings_start(const lantern_svc_table_t *svc)
{
    g_svc = svc;
    if (!g_svc || !g_svc->disp_acquire || !g_svc->settings_apply) {
        g_status = MOD_FAILED;
        return -1;
    }
    g_sel    = 0;
    g_scroll = 0;
    g_learning = false;
    snprintf(g_save_msg, sizeof(g_save_msg), "SAVED ON EVERY CHANGE");
    g_svc->disp_acquire(NULL, NULL);
    g_status = MOD_RUNNING;
    settings_render();
    return 0;
}

static bool settings_tick(void)
{
    if (!g_svc || g_status != MOD_RUNNING)
        return false;

    if (g_learning) {
        if (learn_tick() && !g_learning) settings_render();
        return g_status == MOD_RUNNING;
    }

    bool dirty = false;
    lantern_input_ev_t ev;
    while (g_svc->input_poll && g_svc->input_poll(&ev)) {
        if (!ev.pressed) continue;
        if (g_learning) break;   /* the REC page was opened by this press */
        dirty = true;
        switch ((lantern_btn_t)ev.btn) {
            case LBTN_UP:
                g_sel = (g_sel + SET_ROW_COUNT - 1) % SET_ROW_COUNT;
                break;
            case LBTN_DOWN:
                g_sel = (g_sel + 1) % SET_ROW_COUNT;
                break;
            case LBTN_LEFT:
                if (k_order[g_sel] != SET_ID_REC) settings_adjust(k_order[g_sel], -1);
                break;
            case LBTN_RIGHT:
            case LBTN_SET:
            case LBTN_JOY_PRESS:
                settings_adjust(k_order[g_sel], +1);
                break;
            case LBTN_Q:
                g_status = MOD_IDLE;
                return false;
            default:
                break;
        }
    }

    if (dirty && !g_learning) settings_render();
    return g_status == MOD_RUNNING;
}

static int settings_request_stop(void)
{
    g_status = MOD_IDLE;
    return 0;
}

static mod_status_t settings_get_status(void)  { return g_status; }
static const char  *settings_get_summary(void) { return g_summary; }

static void settings_release(void)
{
    if (g_learning && g_svc && g_svc->input_rec_learn_stop) g_svc->input_rec_learn_stop();
    g_learning = false;
    if (g_svc && g_svc->disp_release) g_svc->disp_release();
    g_svc = NULL;
    if (g_status == MOD_RUNNING || g_status == MOD_STOPPING)
        g_status = MOD_IDLE;
}

const lantern_module_t g_mod_settings = {
    .id            = 3,
    .name          = "Settings",
    .category      = LANTERN_MOD_CAT_SYSTEM,
    .min_abi_major = 0,
    .min_abi_minor = 2,
    .svc_mask      = LANTERN_SVC_DISP | LANTERN_SVC_INPUT | LANTERN_SVC_SETTINGS,
    .start         = settings_start,
    .tick          = settings_tick,
    .request_stop  = settings_request_stop,
    .get_status    = settings_get_status,
    .get_summary   = settings_get_summary,
    .release       = settings_release,
};

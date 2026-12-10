/*
 * Lumix Lightbulb OS — Dedicated Direct RAW Video Module (modules/mod_raw.c)
 *
 * Lives on its own top-level [ RAW VIDEO ] Home Screen tab. Opening it goes straight to
 * the live view with the RAW HUD (REC records, SET/DISP opens the settings, Q goes Home);
 * the settings page has every Direct Internal Bayer RAW tool:
 *   - Direct RAW Recording (STREAM / BURST) with Flicker-Free Transparent
 *     Live-View Cinema REC HUD (top/bottom bars only; unobstructed center!)
 *   - 12-bit lossless RAW (with AUTO: S5RAW 2 HQ while the card is behind) and the
 *     S5RAW 2 noise-matched codecs HQ / STD / CMP / V30, fixed or AUTO
 *   - Hardware Aspect Crop on SRO0_P2M (1080P / 2.39:1 / 16:9 / FULL)
 *   - Live 5-Pass SD Card Speed & 64 MiB Sustained Endurance Test with
 *     plain-English Card Verdict & Mode Readiness Checklist
 *   - RAW Diagnostics (1-Frame Tap, HW 12-Bit Packing Probe, Sensor Probe)
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "lantern_mod.h"
#include "lantern_internal.h"
#include "lantern_raw.h"
#include "s5raw2_codec.h"
extern void kern_disp_set_force_full(bool full);
extern uint32_t kern_inst_camera_iso(void);

static const lantern_svc_table_t *g_svc = NULL;
static mod_status_t g_status = MOD_IDLE;
static char g_summary[96] = "Direct Bayer RAW: 12-bit lossless & S5RAW 2, Live HUD & SD Test";

enum { ROW_REC, ROW_MODE, ROW_CODEC, ROW_ISO, ROW_CROP, ROW_AUDIO, ROW_SPLIT, ROW_HUD, ROW_BENCH, ROW_DIAG,
       ROW_HOME, ROW_COUNT };
static int     g_sel         = ROW_CODEC;
/* What the screen shows: the live view with the RAW HUD (ready to record) or the settings. */
enum { VIEW_LIVE, VIEW_SETTINGS };
static uint8_t  g_view       = VIEW_LIVE;
static uint32_t g_live_drawn_ms = 0;   /* last standby HUD refresh */
/* Loaded from / saved to BULBCFG.TXT through the kernel settings (raw_*). */
static uint8_t g_rec_mode    = S5RV_REC_STREAM;
/* Codec choice: an s5rv_codec_t, or RAW_CODEC_AUTO | top codec for AUTO quality (the recorder
 * steps down per frame when the card falls behind, then climbs back: 12-bit lossless to S5R2
 * HQ and up its noise ladder, S5R2 up its ladder). */
#define RAW_CODEC_AUTO 0x80U
static uint8_t g_rec_codec   = RAW_CODEC_AUTO | S5RV_CODEC_S5R2_LL12;
static uint8_t g_rec_crop    = S5RV_CROP_FULL;       /* Default: FULL 3:2 Open Gate (full-frame!) */
static uint8_t g_rec_audio   = 1U;                   /* Default: ON (48 kHz audio inside the clip) */
static uint8_t g_rec_split   = 0U;                   /* Default: one file per take */
static uint8_t g_rec_hud     = LRAW_HUD_DEFAULT;
/* The ISO the codec quantises to (its sensor noise) and Studio writes into the DNGs: the
 * camera's own (read when recording starts), or a manual S5RAW 2 noise model id (0 = not set). */
static uint8_t g_rec_iso_cam = 1U;                   /* follow the camera */
static uint8_t g_rec_iso     = 12U;                  /* manual: ISO 640 */
static uint8_t g_hud_item    = 0U;                   /* HUD row: which item L/R points at */
static bool    g_cfg_dirty   = false;
static uint8_t g_diag_sel    = 0; /* 0=1-Frame Tap, 1=HW Packing Probe, 2=Sensor, 3=Audio-In, 4=Linux dump */
#define RAW_DIAG_COUNT 5U

static const char *const k_hud_item_lbl[LRAW_HUD_COUNT] = {
    "TIMECODE", "CLIP NAME", "AUDIO L/R", "HISTOGRAM", "TECH STATS", "FRAME LINES",
};

static bool codec_offered(uint8_t c);

static void raw_load_settings(void)
{
    const lantern_settings_t *s = (g_svc && g_svc->get_settings) ? g_svc->get_settings() : NULL;
    if (!s) return;
    if (codec_offered(s->raw_codec)) g_rec_codec = s->raw_codec;
    if (s->raw_crop < S5RV_CROP_COUNT)   g_rec_crop  = s->raw_crop;
    if (s->raw_mode < S5RV_REC_COUNT)    g_rec_mode  = s->raw_mode;
    g_rec_audio = s->raw_audio ? 1U : 0U;
    g_rec_split = s->raw_split ? 1U : 0U;
    g_rec_hud   = s->raw_hud & LRAW_HUD_DEFAULT;
    g_rec_iso   = (s->raw_iso_model <= S5R2_ISO_STEPS) ? s->raw_iso_model : 0U;
    g_rec_iso_cam = s->raw_iso_camera ? 1U : 0U;
    g_cfg_dirty = false;
}

/* Saves the RAW choices to BULBCFG.TXT when they changed (before REC and when leaving). */
static void raw_save_settings(void)
{
    if (!g_cfg_dirty || !g_svc || !g_svc->get_settings || !g_svc->settings_apply) return;
    lantern_settings_t s = *g_svc->get_settings();
    s.raw_codec = g_rec_codec;
    s.raw_crop  = g_rec_crop;
    s.raw_mode  = g_rec_mode;
    s.raw_audio = g_rec_audio;
    s.raw_split = g_rec_split;
    s.raw_hud   = g_rec_hud;
    s.raw_iso_model = g_rec_iso;
    s.raw_iso_camera = g_rec_iso_cam;
    (void)g_svc->settings_apply(&s);
    if (g_svc->settings_save_sd) (void)g_svc->settings_save_sd();
    g_cfg_dirty = false;
}

static bool g_show_sd_card   = false;
static bool g_have_bench     = false;
static bool g_have_rec       = false;
static bool g_have_diag      = false;
static uint8_t g_last_status_kind = 0; /* 0=tip, 1=rec, 2=diag, 3=bench */
static lantern_sd_bench_result_t g_bench;
static lantern_raw_rec_result_t  g_rec;
static char g_diag_msg[96];

/* The codecs offered, best first. The legacy S5RV codecs (LOG6..9, LOSSLESS12/10, packed and
 * uncompressed) still record and decode, but are no longer offered: S5RAW 2 is smaller at the
 * same quality. A saved legacy choice falls back to the first entry. */
#define K_CODEC_CHOICES 8U
static const uint8_t k_codec_order[K_CODEC_CHOICES] = {
    RAW_CODEC_AUTO | S5RV_CODEC_S5R2_LL12, /* 12-bit lossless; S5R2 HQ while the card is behind */
    S5RV_CODEC_S5R2_LL12,                  /* 12-bit lossless, never less */
    RAW_CODEC_AUTO | S5RV_CODEC_S5R2_HQ,   /* S5RAW 2 AUTO from 1.0 sigma */
    RAW_CODEC_AUTO | S5RV_CODEC_S5R2_STD,  /* S5RAW 2 AUTO from 1.25 sigma */
    S5RV_CODEC_S5R2_HQ,                    /* S5RAW 2 1.0 sigma */
    S5RV_CODEC_S5R2_STD,                   /* S5RAW 2 1.25 sigma */
    S5RV_CODEC_S5R2_CMP,                   /* S5RAW 2 1.5 sigma */
    S5RV_CODEC_S5R2_V30,                   /* S5RAW 2 2.0 sigma */
};

static bool codec_offered(uint8_t c)
{
    for (uint32_t i = 0; i < K_CODEC_CHOICES; i++) {
        if (k_codec_order[i] == c) return true;
    }
    return false;
}

static uint32_t codec_order_idx(uint8_t c)
{
    for (uint32_t i = 0; i < K_CODEC_CHOICES; i++) {
        if (k_codec_order[i] == c) return i;
    }
    return 0U;
}

static const char *codec_friendly_label(uint8_t c)
{
    if (c == (RAW_CODEC_AUTO | S5RV_CODEC_S5R2_LL12)) return "12-BIT LOSSLESS AUTO";
    if (c == (RAW_CODEC_AUTO | S5RV_CODEC_S5R2_STD))  return "S5R2 AUTO 1.25s (SMOOTH)";
    if (c == (RAW_CODEC_AUTO | S5RV_CODEC_S5R2_HQ))   return "S5R2 AUTO 1.0s (HQ)";
    switch ((s5rv_codec_t)c) {
        case S5RV_CODEC_S5R2_LL12:  return "12-BIT LOSSLESS";
        case S5RV_CODEC_S5R2_HQ:    return "S5R2 1.0s HQ";
        case S5RV_CODEC_S5R2_STD:   return "S5R2 1.25s STD";
        case S5RV_CODEC_S5R2_CMP:   return "S5R2 1.5s CMP";
        case S5RV_CODEC_S5R2_V30:   return "S5R2 2.0s V30";
        default:                    return s5rv_codec_name((s5rv_codec_t)(c & 0x7FU));
    }
}

static const char *crop_friendly_label(uint8_t crop)
{
    switch ((s5rv_crop_t)crop) {
        case S5RV_CROP_FULL:  return "FULL 3:2 OPEN GATE";
        case S5RV_CROP_16_9:  return "16:9 FULL WIDTH";
        case S5RV_CROP_239:   return "2.39:1 FULL WIDTH";
        case S5RV_CROP_1080P: return "1080P (APS-C CROP)";
        default:              return "FULL 3:2 OPEN GATE";
    }
}

/* Rough 24p bitrate estimate in MB/s for live on-screen guidance */
static uint32_t est_mbps_24p(uint8_t codec, uint8_t crop)
{
    /* Approximate megapixels on 3K live-view sensor */
    uint32_t mp_x10 = 59U; /* FULL 2984x1992 = 5.9 MP */
    if (crop == S5RV_CROP_1080P)      mp_x10 = 21U; /* 1920x1080 = 2.07 MP */
    else if (crop == S5RV_CROP_239)   mp_x10 = 37U; /* 2984x1248 = 3.72 MP */
    else if (crop == S5RV_CROP_16_9)  mp_x10 = 50U; /* 2984x1678 = 5.01 MP */

    /* Approximate bits/pixel * 10 */
    uint32_t bpp_x10 = 41U;
    switch ((s5rv_codec_t)codec) {
        /* S5RAW 2 block Rice (measured 2026-12-08 on 3K OG scenes) less ~5% for BRICE2
         * rows; 12-bit lossless grows with exposure (2.8 dim .. ~4.5 bright). */
        case S5RV_CODEC_S5R2_V30:   bpp_x10 = 27U; break;
        case S5RV_CODEC_S5R2_CMP:   bpp_x10 = 30U; break;
        case S5RV_CODEC_S5R2_STD:   bpp_x10 = 32U; break;
        case S5RV_CODEC_S5R2_HQ:    bpp_x10 = 35U; break;
        case S5RV_CODEC_S5R2_LL12:  bpp_x10 = 36U; break;
        default: break;
    }
    /* MB/s = (mp_x10 / 10) * (bpp_x10 / 80) * 24 = (mp_x10 * bpp_x10 * 3) / 100 */
    return (mp_x10 * bpp_x10 * 3U) / 100U;
}

static void raw_refresh_summary(void)
{
    if (g_have_rec) {
        snprintf(g_summary, sizeof(g_summary), "Last: %u f @ %u.%u fps (%s) -> %s",
                 (unsigned)g_rec.frames_recorded,
                 (unsigned)(g_rec.fps_x10 / 10U), (unsigned)(g_rec.fps_x10 % 10U),
                 s5rv_codec_name((s5rv_codec_t)g_rec.codec_id),
                 g_rec.clip_path[0] ? g_rec.clip_path : "RAW.BIN");
    } else if (g_have_bench) {
        snprintf(g_summary, sizeof(g_summary), "SD Sustained: %u.%u MB/s (64M:%u.%u) | %s %s",
                 (unsigned)(g_bench.mbps_x10 / 10U), (unsigned)(g_bench.mbps_x10 % 10U),
                 (unsigned)(g_bench.sustained_64m_mbps_x10 / 10U), (unsigned)(g_bench.sustained_64m_mbps_x10 % 10U),
                 s5rv_codec_name((s5rv_codec_t)(g_rec_codec & 0x7FU)),
                 s5rv_crop_name((s5rv_crop_t)g_rec_crop));
    } else {
        snprintf(g_summary, sizeof(g_summary), "Ready: %s | %s | %s (est ~%u MB/s)",
                 s5rv_rec_mode_name((s5rv_rec_mode_t)g_rec_mode),
                 s5rv_codec_name((s5rv_codec_t)(g_rec_codec & 0x7FU)),
                 s5rv_crop_name((s5rv_crop_t)g_rec_crop),
                 (unsigned)est_mbps_24p(g_rec_codec & 0x7FU, g_rec_crop));
    }
}

/* ============================================================================
 * Flicker-Free Transparent Live-View Cinema REC HUD
 * Center (y=44..436) is LCOL_TRANSP (0xFA) so camera live view is 100% clear!
 * ============================================================================ */
static void raw_draw_level_bar(int x, int y, int w, int h, uint8_t pct)
{
    g_svc->disp_fill_rect(x, y, w, h, LCOL_BLACK);
    int fill = ((int)pct * w) / 100;
    if (fill > w) fill = w;
    if (fill <= 0) return;
    /* green to -12 dBFS (77%), yellow to -6 dBFS (88%), red above */
    int g_end = (77 * w) / 100, y_end = (88 * w) / 100;
    g_svc->disp_fill_rect(x, y, fill < g_end ? fill : g_end, h, LCOL_GREEN);
    if (fill > g_end) g_svc->disp_fill_rect(x + g_end, y, (fill < y_end ? fill : y_end) - g_end, h, LCOL_YELLOW);
    if (fill > y_end) g_svc->disp_fill_rect(x + y_end, y, fill - y_end, h, LCOL_RED);
}

static void raw_draw_rec_hud(const lantern_raw_rec_progress_t *prog, bool init_clear)
{
    if (!g_svc) return;
    const uint8_t hud = g_rec_hud;
    if (init_clear) {
        /* Make the entire live-view window transparent ONCE!
         * Open Gate (FULL) has NO black bars — full 3:2 live view visible edge-to-edge! */
        kern_disp_set_force_full(true);
        g_svc->disp_clear(LCOL_TRANSP);
        if (hud & LRAW_HUD_GUIDES) {
            if (g_rec_crop == S5RV_CROP_239) {
                g_svc->disp_fill_rect(0, 90, 720, 1, LCOL_DIM_GRAY);
                g_svc->disp_fill_rect(0, 390, 720, 1, LCOL_DIM_GRAY);
            } else if (g_rec_crop == S5RV_CROP_16_9) {
                g_svc->disp_fill_rect(0, 38, 720, 1, LCOL_DIM_GRAY);
                g_svc->disp_fill_rect(0, 442, 720, 1, LCOL_DIM_GRAY);
            }
        }
    }

    /* Sensor frames missing from the clip so far (late loops and frames that never came). */
    uint32_t dropped = prog ? prog->dropped : 0U;
    uint32_t ms      = prog ? prog->elapsed_ms : 0U;
    uint32_t fps10   = prog ? prog->fps_x10 : 0U;
    uint32_t mbps10  = prog ? prog->sd_mbps_x10 : 0U;
    uint32_t sen_hz  = prog ? prog->sensor_hz_x100 : 0U;
    uint16_t clip10  = prog ? prog->clip_pct_x10 : 0U;
    uint16_t rem_s   = prog ? prog->rem_sec : 0U;
    bool     flush   = (prog && prog->phase == 1U);

    /* --- Top strip (y=0..34): REC, time, clip, levels, highlight clipping --- */
    g_svc->disp_fill_rect(0, 0, 720, 34, LCOL_SHADE50);
    g_svc->disp_fill_rect(0, 34, 720, 1, flush ? LCOL_YELLOW : LCOL_RED);

    bool blink = ((ms / 400U) & 1U) == 0U;
    if (flush) {
        g_svc->disp_fill_rect(12, 10, 14, 14, LCOL_YELLOW);
        g_svc->disp_draw_text_ex(34, 9, "FLS", LCOL_YELLOW, LCOL_TRANSP, 2, 2);
    } else {
        g_svc->disp_fill_rect(12, 10, 14, 14, blink ? LCOL_RED : LCOL_WINE);
        g_svc->disp_draw_text_ex(34, 9, "REC", LCOL_RED, LCOL_TRANSP, 2, 2);
    }

    /* Record-run timecode, non-drop, frame base = nominal rate (23.976 -> 24). */
    char tbuf[16];
    int x = 94;
    if (hud & LRAW_HUD_TIMECODE) {
        uint32_t hz100 = sen_hz ? sen_hz : 2400U;
        uint32_t base  = (hz100 + 50U) / 100U;
        if (base == 0U) base = 24U;
        uint64_t tc_frames = ((uint64_t)ms * hz100) / 100000ULL;
        uint32_t ff = (uint32_t)(tc_frames % base);
        uint64_t tsec = tc_frames / base;
        snprintf(tbuf, sizeof(tbuf), "%02u:%02u:%02u:%02u",
                 (unsigned)((tsec / 3600U) % 100U), (unsigned)((tsec / 60U) % 60U),
                 (unsigned)(tsec % 60U), (unsigned)ff);
    } else {
        uint32_t sec = ms / 1000U;
        snprintf(tbuf, sizeof(tbuf), "%02u:%02u", (unsigned)((sec / 60U) % 100U), (unsigned)(sec % 60U));
    }
    g_svc->disp_draw_text_ex(x, 9, tbuf, LCOL_WHITE, LCOL_TRANSP, 2, 2);
    x += (int)strlen(tbuf) * 16 + 14;

    if ((hud & LRAW_HUD_CLIPNAME) && prog) {
        char cbuf[12];
        snprintf(cbuf, sizeof(cbuf), "RAW%03u", (unsigned)(prog->clip_idx % 1000U));
        g_svc->disp_draw_text_ex(x, 9, cbuf, LCOL_OFFWHITE, LCOL_TRANSP, 2, 2);
    }

    /* L/R levels (x=400..534), log-dBFS -54..0 dB. */
    if (hud & LRAW_HUD_AUDIO) {
        if (prog && prog->audio_active && prog->audio_full) {
            /* The card stalled long enough that some audio was lost (gaps are marked in the clip). */
            g_svc->disp_draw_text_ex(400, 9, "A:LOST", LCOL_RED, LCOL_TRANSP, 2, 2);
        } else if ((prog && prog->audio_active) || (!prog && g_rec_audio)) {
            raw_draw_level_bar(400, 9, 134, 7, prog ? prog->audio_peak_pct : 0U);
            raw_draw_level_bar(400, 19, 134, 7, prog ? prog->audio_peak_r_pct : 0U);
        } else if (g_rec_audio) {
            g_svc->disp_draw_text_ex(400, 9, "A:---", LCOL_DIM_GRAY, LCOL_TRANSP, 2, 2);
        }
    }

    /* True-RAW highlight clipping (always shown: it is the exposure warning). */
    char clip_s[16];
    snprintf(clip_s, sizeof(clip_s), "CLP:%u.%u%%", (unsigned)(clip10 / 10U), (unsigned)(clip10 % 10U));
    uint8_t clip_col = (clip10 >= 20U) ? LCOL_RED : (clip10 >= 5U) ? LCOL_YELLOW : LCOL_OFFWHITE;
    g_svc->disp_draw_text_ex(548, 9, clip_s, clip_col, LCOL_TRANSP, 2, 2);

    /* --- Bottom strip (y=446..480): stop hint, stats, storage, drops, histogram --- */
    g_svc->disp_fill_rect(0, 446, 720, 34, LCOL_SHADE50);
    g_svc->disp_fill_rect(0, 445, 720, 1, LCOL_DIM_GRAY);
    g_svc->disp_draw_text_ex(12, 455, os_tr("REC:STOP", "REC：停止"), LCOL_WHITE, LCOL_TRANSP, 2, 2);

    char bot[40];
    size_t n = 0;
    bot[0] = '\0';
    if (hud & LRAW_HUD_TECH) {
        n += (size_t)snprintf(bot + n, sizeof(bot) - n, "%u.%ufps %u.%uM/s ",
                              (unsigned)(fps10 / 10U), (unsigned)(fps10 % 10U),
                              (unsigned)(mbps10 / 10U), (unsigned)(mbps10 % 10U));
    }
    if (g_rec_codec == (RAW_CODEC_AUTO | S5RV_CODEC_S5R2_LL12) && prog && n < sizeof(bot)) {
        /* Lossless AUTO: lossless, or HQ while the card is behind */
        n += (size_t)snprintf(bot + n, sizeof(bot) - n, "%s ",
                              prog->codec_now == S5RV_CODEC_S5R2_LL12 ? "LOSSLESS" : "HQ");
    }
    if (n < sizeof(bot)) {
        if (prog && prog->split_on) {
            /* Time to the next file split. */
            if (rem_s == 0xFFFFU)  n += (size_t)snprintf(bot + n, sizeof(bot) - n, "--:--");
            else if (rem_s >= 6000U) n += (size_t)snprintf(bot + n, sizeof(bot) - n, ">99m");
            else n += (size_t)snprintf(bot + n, sizeof(bot) - n, "-%02u:%02u",
                                       (unsigned)(rem_s / 60U), (unsigned)(rem_s % 60U));
        } else {
            /* Size of this take so far. */
            uint64_t mb = prog ? (prog->bytes_written >> 20) : 0ULL;
            n += (size_t)snprintf(bot + n, sizeof(bot) - n, "%u.%uGB",
                                  (unsigned)(mb / 1024U), (unsigned)(((mb % 1024U) * 10U) / 1024U));
        }
    }
    if (dropped > 0U && n < sizeof(bot))
        (void)snprintf(bot + n, sizeof(bot) - n, " D%u", (unsigned)dropped);
    g_svc->disp_draw_text_ex(152, 455, bot, dropped ? LCOL_ORANGE : LCOL_OFFWHITE, LCOL_TRANSP, 2, 2);

    /* 16-bin live monochrome true-RAW histogram (x=594..708, y=450..474) */
    if (hud & LRAW_HUD_HISTOGRAM) {
        int hx = 594, hy = 450, hw = 114, hh = 24;
        g_svc->disp_fill_rect(hx, hy, hw, hh, LCOL_BLACK);
        g_svc->disp_draw_rect(hx, hy, hw, hh, LCOL_DIM_GRAY);
        if (prog) {
            for (int b = 0; b < 16; b++) {
                int bh = (int)prog->hist16[b];
                if (bh > 22) bh = 22;
                if (bh > 0) {
                    uint8_t bcol = (b >= 14 && clip10 >= 5U) ? LCOL_RED : LCOL_OFFWHITE;
                    g_svc->disp_fill_rect(hx + 2 + b * 7, hy + 23 - bh, 5, bh, bcol);
                }
            }
        }
    }

    g_svc->disp_commit();
    if (init_clear) {
        /* Subsequent HUD ticks blit ONLY the 56 dirty HUD rows (< 0.3 ms!) */
        kern_disp_set_force_full(false);
    }
}

static const char *crop_short_label(uint8_t crop)
{
    switch (crop) {
        case S5RV_CROP_FULL:  return "3:2 OG";
        case S5RV_CROP_16_9:  return "16:9";
        case S5RV_CROP_239:   return "2.39:1";
        case S5RV_CROP_1080P: return "1080P";
        default:              return "CROP?";
    }
}

/* Ready to record: the live view with the same top and bottom strips as during REC, showing the
 * settings that the next take uses and the buttons. Redrawn about once a second (camera ISO). */
static void raw_draw_live_hud(bool init_clear)
{
    if (!g_svc) return;
    if (init_clear) {
        kern_disp_set_force_full(true);
        g_svc->disp_clear(LCOL_TRANSP);
        if (g_rec_hud & LRAW_HUD_GUIDES) {
            if (g_rec_crop == S5RV_CROP_239) {
                g_svc->disp_fill_rect(0, 90, 720, 1, LCOL_DIM_GRAY);
                g_svc->disp_fill_rect(0, 390, 720, 1, LCOL_DIM_GRAY);
            } else if (g_rec_crop == S5RV_CROP_16_9) {
                g_svc->disp_fill_rect(0, 38, 720, 1, LCOL_DIM_GRAY);
                g_svc->disp_fill_rect(0, 442, 720, 1, LCOL_DIM_GRAY);
            }
        }
    }

    /* Top strip: STBY, then codec, crop and ISO of the next take. */
    g_svc->disp_fill_rect(0, 0, 720, 34, LCOL_SHADE50);
    g_svc->disp_fill_rect(0, 34, 720, 1, LCOL_DIM_GRAY);
    g_svc->disp_fill_rect(12, 10, 14, 14, LCOL_DIM_GRAY);
    g_svc->disp_draw_text_ex(34, 9, "STBY", LCOL_OFFWHITE, LCOL_TRANSP, 2, 2);
    char iso[16];
    if (g_rec_iso_cam) {
        uint32_t ci = kern_inst_camera_iso();
        if (ci) snprintf(iso, sizeof(iso), "ISO %u", (unsigned)ci);
        else snprintf(iso, sizeof(iso), "ISO ?");
    } else if (g_rec_iso) {
        snprintf(iso, sizeof(iso), "ISO %u", (unsigned)s5r2_iso_of_model(g_rec_iso));
    } else {
        snprintf(iso, sizeof(iso), "ISO --");
    }
    char top[48];
    snprintf(top, sizeof(top), "%s%s  %s  %s", (g_rec_codec & RAW_CODEC_AUTO) ? "AUTO " : "",
             codec_friendly_label(g_rec_codec & 0x7FU), crop_short_label(g_rec_crop), iso);
    g_svc->disp_draw_text_ex(110, 9, top, LCOL_WHITE, LCOL_TRANSP, 2, 2);

    /* Bottom strip: the buttons, then the last take (or the card speed the settings need). */
    g_svc->disp_fill_rect(0, 446, 720, 34, LCOL_SHADE50);
    g_svc->disp_fill_rect(0, 445, 720, 1, LCOL_DIM_GRAY);
    g_svc->disp_draw_text_ex(12, 455, os_tr("REC:RECORD SET:MENU Q:HOME", "REC：錄影 SET：選單 Q：首頁"), LCOL_WHITE, LCOL_TRANSP, 2, 2);
    char right[20];
    uint8_t rcol = LCOL_OFFWHITE;
    if (g_have_rec && g_rec.stop_reason == 3U) {
        snprintf(right, sizeof(right), "LAST TAKE FAILED");
        rcol = LCOL_RED;
    } else if (g_have_rec) {
        const char *bn = strrchr(g_rec.clip_path, '\\');
        bn = bn ? (bn + 1) : g_rec.clip_path;
        snprintf(right, sizeof(right), "%.6s %uF", bn[0] ? bn : "CLIP", (unsigned)g_rec.frames_recorded);
        if (g_rec.frames_dropped) rcol = LCOL_ORANGE;
    } else if (g_rec_mode == S5RV_REC_BURST) {
        snprintf(right, sizeof(right), "BURST DDR");
    } else {
        snprintf(right, sizeof(right), "~%uMB/s", (unsigned)est_mbps_24p(g_rec_codec & 0x7FU, g_rec_crop));
    }
    g_svc->disp_draw_text_ex(708 - (int)strlen(right) * 16, 455, right, rcol, LCOL_TRANSP, 2, 2);

    g_svc->disp_commit();
    if (init_clear) kern_disp_set_force_full(false);
    g_live_drawn_ms = g_svc->time_ms ? g_svc->time_ms() : 0U;
}

static bool raw_rec_progress_cb(const lantern_raw_rec_progress_t *prog, void *ctx)
{
    (void)ctx;
    raw_draw_rec_hud(prog, false);
    return true;
}

/* ============================================================================
 * 5-Pass SD Card Speed & 64 MiB Sustained Endurance Progress + Verdict Screen
 * ============================================================================ */
typedef struct {
    uint32_t done_mbps10[5];
    bool     done_flag[5];
} raw_sd_prog_t;

static void raw_sd_progress_cb(uint32_t pass_idx, uint32_t pass_total,
                               const char *chunk_label, uint32_t mbps_x10,
                               bool finished_pass, void *ctx)
{
    if (!g_svc || !ctx) return;
    raw_sd_prog_t *st = (raw_sd_prog_t *)ctx;
    if (finished_pass && pass_idx < 5U) {
        st->done_mbps10[pass_idx] = mbps_x10;
        st->done_flag[pass_idx]   = true;
    }

    const lantern_theme_t *th = g_svc->get_theme ? g_svc->get_theme() : NULL;
    uint8_t bg  = th ? th->bg : LCOL_BLACK;
    uint8_t fg  = th ? th->fg : LCOL_WHITE;
    uint8_t dim = th ? th->fg_dim : LCOL_DIM_GRAY;
    uint8_t acc = th ? th->accent : LCOL_CYAN;
    uint8_t ok  = th ? th->ok : LCOL_GREEN;
    uint8_t brd = th ? th->border : LCOL_DIM_GRAY;
    uint8_t pnl = th ? th->panel_bg : LCOL_BLACK;

    g_svc->disp_clear(bg);
    g_svc->disp_fill_rect(0, 0, 720, 48, th ? th->header_bg : LCOL_BLACK);
    g_svc->disp_fill_rect(0, 48, 720, 2, acc);
    g_svc->disp_draw_text_ex(18, 15, os_tr("SD SPEED TEST (64M)", "SD 卡速度測試 (64 MiB)"), fg, LCOL_TRANSP, 2, 2);

    char hdr[40];
    snprintf(hdr, sizeof(hdr), "PASS %u/%u: %s WRITE...",
             (unsigned)(pass_idx + 1U), (unsigned)pass_total,
             chunk_label ? chunk_label : "");
    g_svc->disp_draw_text_ex(24, 64, hdr, acc, LCOL_TRANSP, 2, 2);

    /* Overall progress bar */
    uint32_t done_cnt = 0;
    for (uint32_t i = 0; i < 5U; i++) if (st->done_flag[i]) done_cnt++;
    int fill_w = (int)((done_cnt * 668U) / 5U);
    if (!finished_pass && fill_w < 600) fill_w += 54;
    g_svc->disp_fill_rect(24, 96, 672, 22, pnl);
    g_svc->disp_draw_rect(24, 96, 672, 22, brd);
    if (fill_w > 0) g_svc->disp_fill_rect(26, 98, fill_w, 18, acc);

    static const char *const k_lbls[5] = {
        "64K", "256K", "1M", "4M", "64M"
    };
    for (uint32_t i = 0; i < 5U; i++) {
        int y = 132 + (int)i * 56;
        g_svc->disp_fill_rect(24, y, 672, 48, pnl);
        g_svc->disp_draw_rect(24, y, 672, 48, (i == pass_idx && !finished_pass) ? acc : brd);
        g_svc->disp_draw_text_ex(36, y + 16, k_lbls[i], fg, LCOL_TRANSP, 2, 2);
        if (st->done_flag[i]) {
            char sp[24];
            snprintf(sp, sizeof(sp), "%u.%u MB/s",
                     (unsigned)(st->done_mbps10[i] / 10U), (unsigned)(st->done_mbps10[i] % 10U));
            uint32_t bar_w = (st->done_mbps10[i] * 320U) / 1000U;
            if (bar_w > 320U) bar_w = 320U;
            uint8_t bc = (st->done_mbps10[i] >= 320U) ? ok :
                         (st->done_mbps10[i] >= 200U) ? LCOL_YELLOW : LCOL_RED;
            g_svc->disp_fill_rect(140, y + 14, (int)bar_w, 20, bc);
            g_svc->disp_draw_text_ex(492, y + 16, sp, bc, LCOL_TRANSP, 2, 2);
        } else if (i == pass_idx) {
            g_svc->disp_draw_text_ex(140, y + 16, os_tr("WRITING...", "寫入中…"), acc, LCOL_TRANSP, 2, 2);
        } else {
            g_svc->disp_draw_text_ex(140, y + 16, os_tr("WAITING", "等待中"), dim, LCOL_TRANSP, 2, 2);
        }
    }

    g_svc->disp_fill_rect(0, 434, 720, 46, th ? th->header_bg : LCOL_BLACK);
    g_svc->disp_draw_text_ex(24, 449, os_tr("64M PASS CHECKS SUSTAINED SPEED", "以 64 MiB 寫入測量持續速度"), dim, LCOL_TRANSP, 2, 2);
    g_svc->disp_commit();
}

static void raw_render_sd_verdict(void)
{
    const lantern_theme_t *th = g_svc->get_theme();
    uint32_t mbps10 = g_bench.mbps_x10;
    uint8_t grade_col = (mbps10 >= 500U) ? th->ok :
                        (mbps10 >= 320U) ? LCOL_GREEN :
                        (mbps10 >= 200U) ? LCOL_YELLOW : th->err;
    const char *grade_lbl = (mbps10 >= 1050U) ? "EXCELLENT (V90)" :
                            (mbps10 >= 500U)  ? "GREAT (V60)" :
                            (mbps10 >= 320U)  ? "GOOD (V30)" :
                            (mbps10 >= 200U)  ? "FAIR (BASIC)" : "TOO SLOW";

    g_svc->disp_clear(th->bg);
    g_svc->disp_fill_rect(0, 0, 720, 48, th->header_bg);
    g_svc->disp_fill_rect(0, 48, 720, 2, grade_col);
    g_svc->disp_draw_text_ex(18, 15, os_tr("SD CARD VERDICT", "SD 卡測試結果"), th->fg, LCOL_TRANSP, 2, 2);

    /* Big Rating Banner (y=58..136) */
    g_svc->disp_fill_rect(18, 58, 684, 76, th->panel_bg);
    g_svc->disp_draw_rect(18, 58, 684, 76, grade_col);
    g_svc->disp_draw_rect(19, 59, 682, 74, grade_col);
    g_svc->disp_draw_text_ex(32, 70, grade_lbl, grade_col, LCOL_TRANSP, 2, 2);

    char sp_big[24];
    snprintf(sp_big, sizeof(sp_big), "%u.%u MB/s", (unsigned)(mbps10 / 10U), (unsigned)(mbps10 % 10U));
    g_svc->disp_draw_text_ex(480, 70, sp_big, th->fg, LCOL_TRANSP, 2, 2);

    char sub[48];
    snprintf(sub, sizeof(sub), "64M:%u.%u TAIL:%u.%u MIN:%u.%u (%ums)",
             (unsigned)(g_bench.sustained_64m_mbps_x10 / 10U), (unsigned)(g_bench.sustained_64m_mbps_x10 % 10U),
             (unsigned)(g_bench.sustained_tail_mbps_x10 / 10U), (unsigned)(g_bench.sustained_tail_mbps_x10 % 10U),
             (unsigned)(g_bench.sustained_min_chunk_mbps_x10 / 10U), (unsigned)(g_bench.sustained_min_chunk_mbps_x10 % 10U),
             (unsigned)(g_bench.sustained_max_ms ? g_bench.sustained_max_ms : g_bench.max_chunk_ms));
    g_svc->disp_draw_text_ex(32, 106, sub, th->fg_dim, LCOL_TRANSP, 2, 2);

    /* Bold 16x16 Mode Readiness Checklist (6 clean 44px rows, y=144..408), 24p at the
     * rates est_mbps_24p() assumes (lossless needs less in dim scenes, more in bright ones). */
    struct { const char *name; uint32_t need10; } modes[6] = {
        { "1080P LOSSLESS  (23 MB/s)", 230U },
        { "3K 2.39 S5R2 V30 (30 MB/s)", 300U },
        { "3K 2.39 S5R2 STD (36 MB/s)", 360U },
        { "3K 2.39 LOSSLESS (40 MB/s)", 400U },
        { "3K OG S5R2 V30  (48 MB/s)", 480U },
        { "3K OG LOSSLESS  (64 MB/s)", 640U },
    };
    for (int i = 0; i < 6; i++) {
        int y = 144 + i * 46;
        bool ok = (mbps10 >= modes[i].need10);
        g_svc->disp_fill_rect(18, y, 684, 40, th->panel_bg);
        g_svc->disp_draw_rect(18, y, 684, 40, ok ? th->ok : th->border);
        g_svc->disp_draw_text_ex(30, y + 12, ok ? "[ OK ]" : "[BRST]",
                                 ok ? th->ok : LCOL_YELLOW, LCOL_TRANSP, 2, 2);
        g_svc->disp_draw_text_ex(152, y + 12, modes[i].name, ok ? th->fg : th->fg_dim, LCOL_TRANSP, 2, 2);
    }

    g_svc->disp_fill_rect(0, 434, 720, 46, th->header_bg);
    g_svc->disp_fill_rect(0, 434, 720, 2, th->border);
    g_svc->disp_draw_text_ex(18, 449, "SAVED SDBENCH.TXT | Q/SET:BACK", th->fg, LCOL_TRANSP, 2, 2);
    g_svc->disp_commit();
}

static void raw_render(void)
{
    if (!g_svc) return;
    if (g_show_sd_card && g_have_bench) {
        raw_render_sd_verdict();
        return;
    }

    const lantern_theme_t *th = g_svc->get_theme();
    g_svc->disp_clear(th->bg);

    /* Header (y=0..50) */
    g_svc->disp_fill_rect(0, 0, 720, 50, th->header_bg);
    g_svc->disp_fill_rect(0, 50, 720, 2, th->accent);
    g_svc->disp_draw_text_ex(18, 16, os_tr("RAW VIDEO", "RAW 錄影"), th->fg, LCOL_TRANSP, 2, 2);

    uint32_t est = est_mbps_24p(g_rec_codec & 0x7FU, g_rec_crop);
    char badge[24];
    if (g_rec_mode == S5RV_REC_BURST) {
        snprintf(badge, sizeof(badge), "BURST DDR");
    } else if (est <= 36U) {
        snprintf(badge, sizeof(badge), "~%uMB/s V30", (unsigned)est);
    } else if (est <= 60U) {
        snprintf(badge, sizeof(badge), "~%uMB/s V60", (unsigned)est);
    } else {
        snprintf(badge, sizeof(badge), "~%uMB/s V90", (unsigned)est);
    }
    uint8_t bcol = (g_rec_mode == S5RV_REC_BURST || est <= 36U) ? th->ok :
                   (est <= 60U) ? LCOL_YELLOW : LCOL_ORANGE;
    g_svc->disp_draw_text_ex(484, 16, badge, bcol, LCOL_TRANSP, 2, 2);

    static const char *const k_diag_lbl[RAW_DIAG_COUNT] = {
        "1-FRAME TAP",
        "HW 12B PROBE",
        "SENSOR PROBE",
        "AUDIO-IN PROBE",
        "LINUX DUMP",
    };

    char rows[ROW_COUNT][72];
    snprintf(rows[ROW_REC], sizeof(rows[0]), os_tr("LIVE VIEW (REC READY)", "即時預覽（可錄影）"));
    snprintf(rows[ROW_MODE], sizeof(rows[0]), os_tr("MODE : < %s >", "模式：< %s >"),
             g_rec_mode == S5RV_REC_STREAM ? os_tr("STREAM (SD)", "持續錄影 (SD)") : os_tr("BURST (DDR)", "高速錄影 (DDR)"));
    snprintf(rows[ROW_CODEC], sizeof(rows[0]), os_tr("CODEC: < %s >", "編解碼：< %s >"), codec_friendly_label(g_rec_codec));
    if (g_rec_iso_cam) {
        uint32_t ci = kern_inst_camera_iso();
        if (ci)
            snprintf(rows[ROW_ISO], sizeof(rows[0]), os_tr("ISO  : < CAMERA (%u) >", "ISO：< 相機 (%u) >"), (unsigned)ci);
        else
            snprintf(rows[ROW_ISO], sizeof(rows[0]), os_tr("ISO  : < CAMERA (UNREADABLE) >", "ISO：< 無法讀取 >"));
    } else if (g_rec_iso)
        snprintf(rows[ROW_ISO], sizeof(rows[0]), "ISO  : < %u > SAME AS CAMERA",
                 (unsigned)s5r2_iso_of_model(g_rec_iso));
    else
        snprintf(rows[ROW_ISO], sizeof(rows[0]), os_tr("ISO  : < NOT SET >", "ISO：< 未設定 >"));
    snprintf(rows[ROW_CROP], sizeof(rows[0]), os_tr("CROP : < %s >", "裁切：< %s >"), crop_friendly_label(g_rec_crop));
    snprintf(rows[ROW_AUDIO], sizeof(rows[0]), os_tr("AUDIO: < %s >", "音訊：< %s >"),
             g_rec_audio ? os_tr("ON (48K IN CLIP)", "開啟 (48 kHz)") : "OFF");
    snprintf(rows[ROW_SPLIT], sizeof(rows[0]), os_tr("SPLIT: < %s >", "分割：< %s >"),
             g_rec_split ? "3.5 GB (~4 MIN)" : os_tr("OFF (ONE FILE)", "關閉（單一檔案）"));
    snprintf(rows[ROW_HUD], sizeof(rows[0]), os_tr("HUD  : < %s: %s >", "錄影資訊：< %s: %s >"), k_hud_item_lbl[g_hud_item],
             (g_rec_hud & (1U << g_hud_item)) ? "ON" : "OFF");
    if (g_have_bench) {
        snprintf(rows[ROW_BENCH], sizeof(rows[0]), os_tr("SD SPEED: %u.%u MB/s (SET)", "SD 卡速度：%u.%u MB/s (SET)"),
                 (unsigned)(g_bench.mbps_x10 / 10U), (unsigned)(g_bench.mbps_x10 % 10U));
    } else {
        snprintf(rows[ROW_BENCH], sizeof(rows[0]), os_tr("SD CARD SPEED TEST (64M)", "SD 卡速度測試 (64 MiB)"));
    }
    snprintf(rows[ROW_DIAG], sizeof(rows[0]), os_tr("DIAG : < %s >", "診斷：< %s >"), k_diag_lbl[g_diag_sel]);
    snprintf(rows[ROW_HOME], sizeof(rows[0]), os_tr("LIGHTBULB HOME MENU", "返回 LIGHTBULB 首頁"));

    /* 11 bold 16x16 rows (y=54..383, 29px tall each, 1px gap) */
    for (int i = 0; i < ROW_COUNT; i++) {
        int y = 54 + i * 30;
        bool sel = (i == g_sel);
        uint8_t rbg = sel ? ((i == 0) ? LCOL_CRIMSON : th->sel_bg) :
                            ((i == 0) ? LCOL_WINE : th->card_bg);
        uint8_t rfg = sel ? ((i == 0) ? LCOL_WHITE : th->sel_fg) :
                            ((i == 0) ? LCOL_WHITE : th->fg);
        uint8_t rbr = sel ? th->sel_border : ((i == 0) ? LCOL_RED : th->border);
        g_svc->disp_fill_rect(18, y, 684, 29, rbg);
        g_svc->disp_draw_rect(18, y, 684, 29, rbr);
        if (sel) g_svc->disp_draw_rect(19, y + 1, 682, 27, rbr);
        g_svc->disp_draw_text_ex(32, y + 7, rows[i], rfg, LCOL_TRANSP, 2, 2);
    }

    /* Single Clean Status Strip (y=384..428) — ALWAYS shows most recent action! */
    g_svc->disp_fill_rect(18, 384, 684, 44, th->panel_bg);
    g_svc->disp_draw_rect(18, 384, 684, 44, th->border);
    char stat[44];
    uint8_t scol = th->accent;
    if (g_last_status_kind == 2U && g_have_diag) {
        snprintf(stat, sizeof(stat), "%.41s", g_diag_msg);
        scol = (strstr(g_diag_msg, "ERR") || strstr(g_diag_msg, "FAIL")) ? th->err : th->ok;
    } else if (g_last_status_kind == 1U && g_have_rec && g_rec.stop_reason == 3U) {
        snprintf(stat, sizeof(stat), "%.41s", g_rec.detail);
        scol = th->err;
    } else if (g_last_status_kind == 1U && g_have_rec) {
        const char *bn = strrchr(g_rec.clip_path, '\\');
        bn = bn ? (bn + 1) : g_rec.clip_path;
        snprintf(stat, sizeof(stat), "%.6s %uF %u.%ufps %ums %u.%uM",
                 bn[0] ? bn : "CLIP",
                 (unsigned)g_rec.frames_recorded,
                 (unsigned)(g_rec.fps_x10 / 10U), (unsigned)(g_rec.fps_x10 % 10U),
                 (unsigned)((g_rec.avg_enc_us + 500U) / 1000U),
                 (unsigned)(g_rec.sd_mbps_x10 / 10U), (unsigned)(g_rec.sd_mbps_x10 % 10U));
        scol = th->ok;
    } else if (g_have_diag) {
        snprintf(stat, sizeof(stat), "%.41s", g_diag_msg);
        scol = th->ok;
    } else {
        snprintf(stat, sizeof(stat), "TIP: S5R2 AUTO 1.25s + FULL OG = 24p");
    }
    g_svc->disp_draw_text_ex(30, 398, stat, scol, LCOL_TRANSP, 2, 2);

    /* Footer (y=434..480) */
    g_svc->disp_fill_rect(0, 434, 720, 46, th->header_bg);
    g_svc->disp_fill_rect(0, 434, 720, 2, th->border);
    g_svc->disp_draw_text_ex(18, 449, g_sel == ROW_HUD ? "L/R:Item SET:On/Off DISP:View Q:Home"
                                                       : "L/R:Opt SET:Go DISP:Live view Q:Home",
                             th->fg_dim, LCOL_TRANSP, 2, 2);
    g_svc->disp_commit();
}

static void raw_do_record(void)
{
    if (!g_svc || !g_svc->capture_raw_record) return;
    raw_save_settings();
    /* Switch immediately to the flicker-free transparent Live-View REC HUD! */
    raw_draw_rec_hud(NULL, true);

    lantern_raw_rec_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.codec_id           = g_rec_codec & 0x7FU;
    cfg.auto_quality       = (g_rec_codec & RAW_CODEC_AUTO) ? 1U : 0U;
    cfg.iso_model          = g_rec_iso_cam ? LRAW_ISO_CAMERA : g_rec_iso;
    cfg.crop_id            = g_rec_crop;
    cfg.rec_mode           = g_rec_mode;
    cfg.enable_payload_crc = (g_rec_mode == S5RV_REC_BURST) ? 1U : 0U;
    cfg.enable_audio       = g_rec_audio;
    cfg.max_frames         = 0U;
    cfg.split_bytes        = g_rec_split ? S5RV_DEFAULT_SPLIT_BYTES : 0ULL;

    memset(&g_rec, 0, sizeof(g_rec));
    (void)g_svc->capture_raw_record(&cfg, &g_rec, raw_rec_progress_cb, NULL);
    kern_disp_set_force_full(true);
    g_have_rec = true;
    g_last_status_kind = 1U;
    raw_refresh_summary();
}

static void raw_do_sd_bench(void)
{
    if (!g_svc || !g_svc->capture_sd_bench) return;
    raw_sd_prog_t pst;
    memset(&pst, 0, sizeof(pst));
    memset(&g_bench, 0, sizeof(g_bench));
    if (g_svc->capture_sd_bench_prog) {
        (void)g_svc->capture_sd_bench_prog(16U, &g_bench, raw_sd_progress_cb, &pst);
    } else {
        (void)g_svc->capture_sd_bench(16U, &g_bench);
    }
    g_have_bench       = true;
    g_show_sd_card     = true;
    g_last_status_kind = 3U;
    raw_refresh_summary();
}

/* Progress screen for the Linux image dump (about 40 MB to the card). */
static void raw_lxdump_progress_cb(size_t done, size_t total, void *ctx)
{
    uint32_t *last_pct = (uint32_t *)ctx;
    if (!g_svc || !last_pct) return;
    uint32_t pct = total ? (uint32_t)((done * 100U) / total) : 100U;
    if (pct == *last_pct) return;
    *last_pct = pct;

    const lantern_theme_t *th = g_svc->get_theme ? g_svc->get_theme() : NULL;
    uint8_t acc = th ? th->accent : LCOL_CYAN;
    g_svc->disp_clear(th ? th->bg : LCOL_BLACK);
    g_svc->disp_fill_rect(0, 0, 720, 48, th ? th->header_bg : LCOL_BLACK);
    g_svc->disp_fill_rect(0, 48, 720, 2, acc);
    g_svc->disp_draw_text_ex(18, 15, "LINUX DUMP TO SD", th ? th->fg : LCOL_WHITE, LCOL_TRANSP, 2, 2);
    char line[48];
    snprintf(line, sizeof(line), "COPYING %u / %u MB", (unsigned)(done >> 20), (unsigned)(total >> 20));
    g_svc->disp_draw_text_ex(24, 80, line, acc, LCOL_TRANSP, 2, 2);
    g_svc->disp_fill_rect(24, 120, 672, 22, th ? th->panel_bg : LCOL_BLACK);
    g_svc->disp_draw_rect(24, 120, 672, 22, th ? th->border : LCOL_DIM_GRAY);
    g_svc->disp_fill_rect(26, 122, (int)((pct * 668U) / 100U), 18, acc);
    g_svc->disp_draw_text_ex(24, 170, "KERNEL, DTB, ROOTFS1, ROOTFS2", th ? th->fg_dim : LCOL_DIM_GRAY,
                             LCOL_TRANSP, 2, 2);
    g_svc->disp_draw_text_ex(24, 200, "READ-ONLY. KEEP THE CARD IN.", th ? th->fg_dim : LCOL_DIM_GRAY,
                             LCOL_TRANSP, 2, 2);
    g_svc->disp_commit();
}

static void raw_do_diag(void)
{
    if (!g_svc) return;
    /* Immediate on-screen feedback before running the diagnostic probe! */
    snprintf(g_diag_msg, sizeof(g_diag_msg), "RUNNING PROBE...");
    g_have_diag        = true;
    g_last_status_kind = 2U;
    raw_render();

    g_diag_msg[0] = '\0';
    if (g_diag_sel == 0 && g_svc->capture_raw_tap_1frame) {
        lantern_raw_tap_result_t r;
        memset(&r, 0, sizeof(r));
        (void)g_svc->capture_raw_tap_1frame(&r);
        strncpy(g_diag_msg, r.detail, sizeof(g_diag_msg) - 1);
    } else if (g_diag_sel == 1 && g_svc->capture_raw_fmt_probe) {
        lantern_raw_fmt_result_t r;
        memset(&r, 0, sizeof(r));
        (void)g_svc->capture_raw_fmt_probe(&r);
        strncpy(g_diag_msg, r.detail, sizeof(g_diag_msg) - 1);
    } else if (g_diag_sel == 2 && g_svc->capture_raw_probe_export) {
        lantern_raw_probe_summary_t r;
        memset(&r, 0, sizeof(r));
        (void)g_svc->capture_raw_probe_export(&r);
        strncpy(g_diag_msg, r.detail, sizeof(g_diag_msg) - 1);
    } else if (g_diag_sel == 3 && g_svc->capture_audio_in_probe) {
        (void)g_svc->capture_audio_in_probe(g_diag_msg, sizeof(g_diag_msg));
    } else if (g_diag_sel == 4 && g_svc->abi_minor >= 7U && g_svc->capture_linux_dump) {
        lantern_linux_dump_result_t r;
        uint32_t last_pct = 0xFFFFFFFFU;
        memset(&r, 0, sizeof(r));
        (void)g_svc->capture_linux_dump(&r, raw_lxdump_progress_cb, &last_pct);
        kern_disp_set_force_full(true);
        strncpy(g_diag_msg, r.detail, sizeof(g_diag_msg) - 1);
    }
    if (!g_diag_msg[0]) snprintf(g_diag_msg, sizeof(g_diag_msg), "DIAG COMPLETE");
    g_have_diag        = true;
    g_last_status_kind = 2U;
}

static int raw_start(const lantern_svc_table_t *svc)
{
    g_svc = svc;
    if (!g_svc || !g_svc->disp_acquire || !g_svc->capture_raw_record) {
        g_status = MOD_FAILED;
        return -1;
    }
    g_svc->disp_acquire(NULL, NULL);
    g_status = MOD_RUNNING;
    g_show_sd_card = false;
    raw_load_settings();
    raw_refresh_summary();
    g_view = VIEW_LIVE;
    raw_draw_live_hud(true);
    return 0;
}

static void cycle_option(int dir)
{
    if (g_sel == ROW_MODE) {
        g_rec_mode = (uint8_t)((g_rec_mode + S5RV_REC_COUNT + (uint32_t)dir) % S5RV_REC_COUNT);
        g_cfg_dirty = true;
    } else if (g_sel == ROW_CODEC) {
        uint32_t idx = codec_order_idx(g_rec_codec);
        idx = (idx + K_CODEC_CHOICES + (uint32_t)dir) % K_CODEC_CHOICES;
        g_rec_codec = k_codec_order[idx];
        g_cfg_dirty = true;
    } else if (g_sel == ROW_ISO) {
        /* CAMERA, NOT SET, then the 1/3-stop series 50 .. 204800 (manual starts at the camera's) */
        const uint32_t npos = S5R2_ISO_STEPS + 2U;
        uint32_t pos = g_rec_iso_cam ? 0U : (uint32_t)g_rec_iso + 1U;
        if (g_rec_iso_cam && dir > 0) {
            uint8_t cm = s5r2_iso_model_of(kern_inst_camera_iso());
            if (cm) { g_rec_iso = cm; g_rec_iso_cam = 0U; g_cfg_dirty = true; raw_refresh_summary(); return; }
        }
        pos = (pos + npos + (uint32_t)dir) % npos;
        g_rec_iso_cam = (pos == 0U) ? 1U : 0U;
        if (pos > 0U) g_rec_iso = (uint8_t)(pos - 1U);
        g_cfg_dirty = true;
    } else if (g_sel == ROW_CROP) {
        g_rec_crop = (uint8_t)((g_rec_crop + S5RV_CROP_COUNT + (uint32_t)dir) % S5RV_CROP_COUNT);
        g_cfg_dirty = true;
    } else if (g_sel == ROW_AUDIO) {
        g_rec_audio = g_rec_audio ? 0U : 1U;
        g_cfg_dirty = true;
    } else if (g_sel == ROW_SPLIT) {
        g_rec_split = g_rec_split ? 0U : 1U;
        g_cfg_dirty = true;
    } else if (g_sel == ROW_HUD) {
        g_hud_item = (uint8_t)((g_hud_item + LRAW_HUD_COUNT + (uint32_t)dir) % LRAW_HUD_COUNT);
    } else if (g_sel == ROW_DIAG) {
        g_diag_sel = (uint8_t)((g_diag_sel + RAW_DIAG_COUNT + (uint32_t)dir) % RAW_DIAG_COUNT);
    }
    raw_refresh_summary();
}

static void raw_go_home(void)
{
    raw_save_settings();
    g_status = g_have_rec ? MOD_RESULT_READY : MOD_IDLE;
}

static void raw_show(uint8_t view)
{
    g_view = view;
    if (view == VIEW_LIVE) raw_draw_live_hud(true);
    else raw_render();
}

static bool raw_tick(void)
{
    if (!g_svc || g_status != MOD_RUNNING) return false;

    bool dirty = false;
    lantern_input_ev_t ev;
    while (g_svc->input_poll && g_svc->input_poll(&ev)) {
        if (!ev.pressed) continue;
        lantern_btn_t btn = (lantern_btn_t)ev.btn;
        if (g_show_sd_card) {
            g_show_sd_card = false;
            dirty = true;
            continue;
        }
        /* Everywhere: REC records (and comes back to the live view), Q and PLAY go Home. */
        if (btn == LBTN_REC) {
            raw_do_record();
            raw_show(VIEW_LIVE);
            dirty = false;
            continue;
        }
        if (btn == LBTN_Q || btn == LBTN_PLAY) {
            raw_go_home();
            return false;
        }
        if (g_view == VIEW_LIVE) {
            /* SET, the joystick or DISP opens the settings; other keys do nothing here, so a
             * bump cannot change what the next take records. */
            if (btn == LBTN_SET || btn == LBTN_JOY_PRESS || btn == LBTN_DISP) {
                g_view = VIEW_SETTINGS;
                dirty = true;
            }
            continue;
        }
        dirty = true;
        switch (btn) {
            case LBTN_DISP:
                raw_save_settings();
                raw_show(VIEW_LIVE);
                dirty = false;
                break;
            case LBTN_UP:
                g_sel = (g_sel + ROW_COUNT - 1) % ROW_COUNT;
                break;
            case LBTN_DOWN:
                g_sel = (g_sel + 1) % ROW_COUNT;
                break;
            case LBTN_LEFT:
                cycle_option(-1);
                break;
            case LBTN_RIGHT:
                cycle_option(1);
                break;
            case LBTN_SET:
            case LBTN_JOY_PRESS:
                if (g_sel == ROW_REC) { raw_save_settings(); raw_show(VIEW_LIVE); dirty = false; }
                else if (g_sel == ROW_HOME) { raw_go_home(); return false; }
                else if (g_sel == ROW_BENCH) raw_do_sd_bench();
                else if (g_sel == ROW_DIAG) raw_do_diag();
                else if (g_sel == ROW_HUD) {
                    g_rec_hud ^= (uint8_t)(1U << g_hud_item);
                    g_cfg_dirty = true;
                }
                else cycle_option(1);
                break;
            default:
                break;
        }
    }

    if (g_view == VIEW_LIVE) {
        uint32_t now = g_svc->time_ms ? g_svc->time_ms() : 0U;
        if (dirty || now - g_live_drawn_ms >= 1000U) raw_draw_live_hud(dirty);
    } else if (dirty) {
        raw_render();
    }
    return g_status == MOD_RUNNING;
}

static int raw_request_stop(void)
{
    raw_save_settings();
    g_status = g_have_rec ? MOD_RESULT_READY : MOD_IDLE;
    return 0;
}

static mod_status_t raw_get_status(void)  { return g_status; }
static const char  *raw_get_summary(void) { return g_summary; }

static void raw_release(void)
{
    if (g_svc && g_svc->disp_release) g_svc->disp_release();
    g_svc = NULL;
    if (g_status == MOD_RUNNING || g_status == MOD_STOPPING)
        g_status = g_have_rec ? MOD_RESULT_READY : MOD_IDLE;
}

const lantern_module_t g_mod_raw = {
    .id            = 5,
    .name          = "Direct RAW Video",
    .category      = LANTERN_MOD_CAT_RAW,
    .min_abi_major = 0,
    .min_abi_minor = 2,
    .svc_mask      = LANTERN_SVC_DISP | LANTERN_SVC_INPUT | LANTERN_SVC_FILE_WRITE |
                     LANTERN_SVC_CAPTURE | LANTERN_SVC_JOBS | LANTERN_SVC_SETTINGS,
    .start         = raw_start,
    .tick          = raw_tick,
    .request_stop  = raw_request_stop,
    .get_status    = raw_get_status,
    .get_summary   = raw_get_summary,
    .release       = raw_release,
};

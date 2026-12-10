/*
 * Lumix Lightbulb OS — Module 6: Display Probe (modules/mod_dprobe.c)
 *
 * Shows what goes through the firmware's GR plane commit (calls per pipe and plane, the buffer
 * addresses, the GR0 address registers and the shadow table) and switches the "own GR0"
 * experiment: Lightbulb's picture in a private buffer the firmware cannot clear or draw on.
 * SET turns it on and off; PLAY writes everything to the log on the SD card.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "lantern_mod.h"

static const lantern_svc_table_t *g_svc = NULL;
static mod_status_t g_status = MOD_IDLE;
static char         g_summary[64] = "GR0 commit probe";
static char         g_msg[80];
static uint32_t     g_last_draw_ms = 0;
static uint32_t     g_prev_hits[4][2];
static uint32_t     g_prev_ms = 0;
static uint32_t     g_rate[4][2];
static lantern_disp_probe_t g_pr;

static const char *hook_text(int rc)
{
    switch (rc) {
        case 0:  return "HOOKED";
        case -1: return "NO FIRMWARE (HOST)";
        case -2: return "FW MISMATCH";
        case -3: return "CALL SITE CHANGED";
        case -4: return "CAVE BUSY";
        default: return "NOT HOOKED";
    }
}

static void dp_render(void)
{
    const lantern_theme_t *th = g_svc->get_theme();
    int rc = g_svc->disp_probe(&g_pr);
    uint32_t now = g_pr.uptime_ms;
    uint32_t dt = now - g_prev_ms;
    if (g_prev_ms == 0U || dt >= 900U) {
        for (int p = 0; p < 4; p++)
            for (int k = 0; k < 2; k++) {
                g_rate[p][k] = g_prev_ms ? (g_pr.plane[p][k].hits - g_prev_hits[p][k]) * 1000U / (dt ? dt : 1U) : 0U;
                g_prev_hits[p][k] = g_pr.plane[p][k].hits;
            }
        g_prev_ms = now;
    }

    g_svc->disp_clear(th->bg);
    g_svc->disp_fill_rect(0, 0, 720, 48, th->header_bg);
    g_svc->disp_fill_rect(0, 48, 720, 2, th->accent);
    g_svc->disp_draw_text_ex(18, 15, "DISPLAY PROBE", th->fg, LCOL_TRANSP, 2, 2);
    g_svc->disp_draw_text_ex(430, 15, hook_text(rc), rc == 0 ? th->ok : th->err, LCOL_TRANSP, 1, 2);

    char line[96];
    const char *own = !g_pr.own_on ? "OFF (stock buffers)"
                    : g_pr.own_effective ? "ON - PRIVATE BUFFER ON SCREEN"
                    : "ON - waiting for a GR0 commit";
    snprintf(line, sizeof(line), "OWN GR0: %s", own);
    g_svc->disp_draw_text_ex(18, 62, line, g_pr.own_on ? (g_pr.own_effective ? th->ok : th->warn) : th->fg,
                             LCOL_TRANSP, 1, 2);

    snprintf(line, sizeof(line), "CALLS desc 3B7D0:%u 4E950:%u  addr 3B7B4:%u 4E964:%u",
             (unsigned)g_pr.site_hits[0], (unsigned)g_pr.site_hits[1],
             (unsigned)g_pr.site_hits[2], (unsigned)g_pr.site_hits[3]);
    g_svc->disp_draw_text_ex(18, 90, line, th->fg_dim, LCOL_TRANSP, 1, 2);

    g_svc->disp_draw_text_ex(18, 118, "PIPE PLANE   HITS   /S  ADDRESS       STRIDE  W x H     AGE",
                             th->accent, LCOL_TRANSP, 1, 2);
    int y = 140, rows = 0;
    for (int p = 0; p < 4; p++) {
        for (int k = 0; k < 2; k++) {
            const lantern_disp_plane_t *e = &g_pr.plane[p][k];
            if (!e->hits) continue;
            uint32_t age = now - e->last_ms;
            snprintf(line, sizeof(line), " %d   %s  %7u %4u  %010llx %6u  %4ux%-4u %5us",
                     p, k ? "GR1" : "GR0", (unsigned)e->hits, (unsigned)g_rate[p][k],
                     (unsigned long long)e->addr, (unsigned)e->stride,
                     (unsigned)e->w, (unsigned)e->h, (unsigned)(age / 1000U));
            g_svc->disp_draw_text_ex(18, y, line, th->fg, LCOL_TRANSP, 1, 2);
            y += 20;
            rows++;
        }
    }
    if (rows == 0) {
        g_svc->disp_draw_text_ex(18, y, " no GR commits yet - change a camera setting or wait",
                                 th->fg_dim, LCOL_TRANSP, 1, 2);
        y += 20;
    }

    y = (y < 300) ? 300 : y + 6;
    snprintf(line, sizeof(line), "GR0 REG  p0 %08x  p1 %08x  p2 %08x  p3 %08x",
             (unsigned)g_pr.gr0_reg[0], (unsigned)g_pr.gr0_reg[1],
             (unsigned)g_pr.gr0_reg[2], (unsigned)g_pr.gr0_reg[3]);
    g_svc->disp_draw_text_ex(18, y, line, th->fg, LCOL_TRANSP, 1, 2);
    y += 20;
    snprintf(line, sizeof(line), "SHADOW   p0 %u:%09llx  p1 %u:%09llx",
             (unsigned)g_pr.shadow_plane[0], (unsigned long long)g_pr.shadow_addr[0],
             (unsigned)g_pr.shadow_plane[1], (unsigned long long)g_pr.shadow_addr[1]);
    g_svc->disp_draw_text_ex(18, y, line, th->fg_dim, LCOL_TRANSP, 1, 2);
    y += 20;
    snprintf(line, sizeof(line), "         p2 %u:%09llx  p3 %u:%09llx",
             (unsigned)g_pr.shadow_plane[2], (unsigned long long)g_pr.shadow_addr[2],
             (unsigned)g_pr.shadow_plane[3], (unsigned long long)g_pr.shadow_addr[3]);
    g_svc->disp_draw_text_ex(18, y, line, th->fg_dim, LCOL_TRANSP, 1, 2);
    y += 20;
    snprintf(line, sizeof(line), "REDIRECTED %u  OTHER %u  FORCED %u  PRIVATE 0x%llx",
             (unsigned)g_pr.redirected, (unsigned)g_pr.unmapped, (unsigned)g_pr.forced,
             (unsigned long long)g_pr.own_addr);
    g_svc->disp_draw_text_ex(18, y, line, th->fg_dim, LCOL_TRANSP, 1, 2);
    if (g_msg[0])
        g_svc->disp_draw_text_ex(18, 410, g_msg, th->accent, LCOL_TRANSP, 1, 2);

    g_svc->disp_fill_rect(0, 434, 720, 46, th->header_bg);
    g_svc->disp_fill_rect(0, 434, 720, 2, th->border);
    g_svc->disp_draw_text_ex(18, 440, "SET:Own GR0 on/off  PLAY:Write to log  Q:Home",
                             th->fg_dim, LCOL_TRANSP, 1, 2);
    g_svc->disp_draw_text_ex(18, 460, "Screen wrong? Press SET again or hold AF-ON.",
                             th->fg_dim, LCOL_TRANSP, 1, 2);
    g_svc->disp_commit();
    g_last_draw_ms = g_svc->time_ms();
}

static int dp_start(const lantern_svc_table_t *svc)
{
    g_svc = svc;
    if (!g_svc || !g_svc->disp_acquire || !g_svc->disp_probe || !g_svc->disp_own_set ||
        !g_svc->disp_probe_log) {
        g_status = MOD_FAILED;
        snprintf(g_summary, sizeof(g_summary), "Display probe service missing");
        return -1;
    }
    g_svc->disp_acquire(NULL, NULL);
    memset(g_prev_hits, 0, sizeof(g_prev_hits));
    memset(g_rate, 0, sizeof(g_rate));
    g_prev_ms = 0;
    g_msg[0] = '\0';
    g_status = MOD_RUNNING;
    dp_render();
    return 0;
}

static bool dp_tick(void)
{
    if (!g_svc || g_status != MOD_RUNNING) return false;
    bool dirty = false;
    lantern_input_ev_t ev;
    while (g_svc->input_poll && g_svc->input_poll(&ev)) {
        if (!ev.pressed) continue;
        switch ((lantern_btn_t)ev.btn) {
            case LBTN_SET:
            case LBTN_JOY_PRESS: {
                bool on = !g_pr.own_on;
                int rc = g_svc->disp_own_set(on);
                if (rc == 0) snprintf(g_msg, sizeof(g_msg), "Own GR0 switched %s", on ? "on" : "off");
                else         snprintf(g_msg, sizeof(g_msg), "Own GR0 refused (%d)", rc);
                dirty = true;
                break;
            }
            case LBTN_PLAY:
                if (g_svc->disp_probe_log) g_svc->disp_probe_log();
                snprintf(g_msg, sizeof(g_msg), "Written to the log (LBLOG on the card)");
                dirty = true;
                break;
            case LBTN_Q:
                g_status = MOD_IDLE;
                return false;
            default:
                break;
        }
    }
    if (dirty || g_svc->time_ms() - g_last_draw_ms >= 1000U)
        dp_render();
    return true;
}

static int dp_request_stop(void) { g_status = MOD_IDLE; return 0; }
static mod_status_t dp_get_status(void) { return g_status; }

static const char *dp_get_summary(void)
{
    if (g_pr.own_on)
        snprintf(g_summary, sizeof(g_summary), "Own GR0 ON (%s)", g_pr.own_effective ? "on screen" : "waiting");
    return g_summary;
}

static void dp_release(void)
{
    if (g_svc && g_svc->disp_release) g_svc->disp_release();
    g_svc = NULL;
    if (g_status == MOD_RUNNING || g_status == MOD_STOPPING)
        g_status = MOD_IDLE;
}

const lantern_module_t g_mod_dprobe = {
    .id            = 6,
    .name          = "Display Probe",
    .category      = LANTERN_MOD_CAT_RESEARCH,
    .min_abi_major = 0,
    .min_abi_minor = 9,
    .svc_mask      = LANTERN_SVC_DISP | LANTERN_SVC_INPUT,
    .start         = dp_start,
    .tick          = dp_tick,
    .request_stop  = dp_request_stop,
    .get_status    = dp_get_status,
    .get_summary   = dp_get_summary,
    .release       = dp_release,
};

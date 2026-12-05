/*
 * Lumix Lightbulb OS v0.8 — Precompiled Extensible Camera Patches Menu
 * (modules/mod_patches.c)
 *
 * 100% driven by the precompiled Kernel Patch Registry (kernel/kern_patches.c):
 *   - Category Filter Tabs (cycled with DISP):
 *       [ALL] | [NR OFF] | [SHARP OFF] | [REC MODES] | [EXPERIMENTAL]
 *   - Live hardware status strip for all 5 active V-Log ISP stages + GUARD check
 *   - Plain-English Master Preset + per-row descriptions explaining exact effect
 *   - Zero external patch files; volatile; auto-restores stock on exit
 */

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "lantern_internal.h"
#include "lantern_mod.h"
#include "lantern_patch.h"

#define PATCH_VIS_ROWS   7
#define PATCH_MAX_ROWS   (LANTERN_MAX_PATCHES + 6U)

typedef enum {
    RK_MASTER_PRESET = 0,
    RK_PATCH         = 1,
    RK_EMPTY_HINT    = 2,
    RK_TDNR_SCOPE    = 3,
    RK_KEEP_ON_EXIT  = 4,
    RK_EXIT_TO_REC   = 5,
    RK_SAVE_SD       = 6,
    RK_RESTORE_ALL   = 7,
} row_kind_t;

typedef struct {
    uint8_t  kind;
    uint32_t patch_idx;
} patch_row_t;

enum {
    MPRESET_STOCK       = 0, /* Camera default */
    MPRESET_CLEAN_3DNR  = 1, /* Reduces temporal 3DNR only (WGHT=2047) */
    MPRESET_DISABLE_ALL = 2, /* Disables every NR, softening & sharpening stage */
    MPRESET_TEST_SMOOTH = 3, /* Debug test: max temporal blur (WGHT=0, -93% MAD) */
    MPRESET_CUSTOM      = 4,
};

static const lantern_svc_table_t *g_svc = NULL;
static mod_status_t g_status = MOD_IDLE;
static uint8_t      g_group  = LPATCH_GRP_ALL;
static patch_row_t  g_rows[PATCH_MAX_ROWS];
static int          g_row_count = 0;
static int          g_sel = 0;
static int          g_scroll = 0;
static bool         g_dirty = true;
static char         g_banner[128] = "";
static uint8_t      g_banner_col = LCOL_CYAN;
static char         g_summary[64] = "原廠 (0 項啟用)";

typedef struct {
    const char *id;
    const char *name;
    const char *desc;
} patch_zh_t;

static const patch_zh_t k_patch_zh[] = {
    {"tdnr_alpha",      "3DNR Alpha 即時停用",      "即時關閉時間軸 3DNR 降噪 (真正 0% 拖影)"},
    {"r2y_ynr",         "R2Y 亮度降噪關閉",         "軟體旁路關閉 R2Y 亮度降噪 (零 MMIO)"},
    {"r2y_edgenr_cnr",  "R2Y 邊緣降噪關閉",         "軟體旁路關閉 R2Y 邊緣降噪"},
    {"cnr_otf_c",       "色度降噪關閉",             "關閉即時與離線色度降噪 (Chroma NR)"},
    {"tdnr_spnr",       "空間降噪關閉",             "關閉 3DNR 區塊內第二組空間雜訊濾波器"},
    {"r2y_csy",         "色彩抑制關閉",             "停用暗部與亮部色彩淡化，保留原始色彩"},
    {"r2y_lpf",         "柔膚與色彩降噪關閉",       "所有設定下關閉柔膚濾鏡與 R2Y 色彩降噪"},
    {"tdnr_wght_max",   "3DNR 最大權重",            "任何降噪設定下將時間軸混合降至最低"},
    {"r2y_edge",        "R2Y 銳化高/中/低全關",     "軟體旁路停用高/中/低三段邊緣銳化"},
    {"r2y_edge_detail", "邊緣雜訊與參考色關閉",     "關閉邊緣點狀雜訊濾波與參考色邊緣微調"},
    {"rec_cs6k",        "6K CinemaScope (5.9K)",    "以 5952x2512 2.37:1 取代 5.9K"},
    {"rec_cs4k_60p",    "CinemaScope 4K 48/60p",    "全寬讀出 48/60p：CS4K 或 UHD 2.4:1"},
    {"rec_og_size",     "Open Gate 解析度 (3:2)",   "調整 3:2 Open Gate 超採樣解析度"},
    {"rec_extra_menu",  "額外 MOV 選單模式",        "於 NTSC MOV 加入 24p/48p/3.3K60/120p"},
    {"rec_6k_og_br",    "6K Open Gate 位元率",      "6K 3:2 位元率：300M / 150M / 100M"},
    {"rec_384k_og_br",  "3.84K Open Gate 200M",     "將 MP4 Lite 50M 提升至最高 200M"},
    {"rec_59k_br",      "5.9K / CS6K 位元率",       "5.9K 與 CS6K：300M 高畫質或 100M"},
    {"rec_6k_dci_br",   "6K 17:9 DCI 位元率",       "6K 17:9 DCI：300M 高畫質或 100M"},
    {"rec_4k24_br",     "4K/C4K 24-30p 位元率",     "4K/C4K 10-bit 4:2:2 提升至 200M/300M"},
    {"rec_4k60_br",     "4K/C4K 48-60p 位元率",     "4K/C4K 48-60p LongGOP 提升至 300M"},
    {"rec_300m_turbo",  "300M -> 400M 極速上限",    "所有 300M 升級為 400M (需 V90/SSD)"},
    {"rec_time_limit",  "5.9K/6K 錄影時間限制",     "解除 5.9K/6K 30 分鐘錄影上限"},
    {"rec_sensor_lab",  "IMX410 感光元件實驗室",    "切換全片幅 6K 為高速或超寬讀出模式"},
    {"full_height_48p", "全高度 4:3 48/50p",        "完整感光元件高度 4:3 (2560x1920)"},
    {"6k_xpan_60p",     "6K XPan 50/60p",           "3840x1600 寬銀幕 50/60p (共用 4K)"},
    {"3k_og_60p",       "3K Open Gate 50/60p",      "全感光元件 3:2 (2880x1920 50/60p)"},
    {"3k_og_48p",       "3K Open Gate 48p",         "全感光元件 3:2 (2880x1920 48p)"},
    {"ff_12bit_48p",    "全片幅 12-bit 4K 48p",     "全片幅 12-bit 讀出 4K 48p"},
    {"2k_og_120p",      "2K Open Gate 100/120p",    "全感光元件 3:2 高速 100/120p"},
    {"sensor_xpan_48p", "XPan 感光元件基準 48p",    "僅變更感光元件讀出 (對照比較用)"},
    {"6k_xpan_48p",     "6K XPan 48p",              "3840x1600 / 4096x1728 48p"},
    {"6k_xpan_24p",     "6K XPan 24p",              "5952x2304 寬銀幕 24p"},
    {"3k_og_24p",       "3K Open Gate 24p",         "全感光元件 3:2 (2880x1920 24p)"},
    {"3k_scope_hfr",    "3K CinemaScope 100/120p",  "2880x1152 寬銀幕 100/120p"},
    {"3k_ultra_hfr",    "3K UltraScope 100/120p",   "2880x960 超寬銀幕 100/120p"},
    {"2k_og_60p",       "2K Open Gate 50/60p",      "1920x1280 3:2 50/60p"},
    {"alli_fhd_200",    "All-Intra FHD 200M",       "Full HD 10-bit 4:2:2 幀內編碼"},
    {"alli_fhd_hfr",    "All-Intra FHD 120p 400M",  "Full HD 100/120p 400 Mbps"},
    {"alli_4k_400",     "All-Intra 4K 400M",        "4K 24-30p 400 Mbps 幀內編碼"},
    {"alli_c4k_400",    "All-Intra C4K 400M",       "C4K 24-30p 400 Mbps 幀內編碼"},
    {"alli_33k_400",    "All-Intra 3.3K 400M",      "3.3K 4:3 24-30p 400 Mbps"},
    {"alli_4k_600",     "All-Intra 4K 60p 600M",    "約 75 MB/s，需 V90 記憶卡"},
    {"alli_c4k_600",    "All-Intra C4K 60p 600M",   "約 75 MB/s，需 V90 記憶卡"},
    {"alli_33k_600",    "All-Intra 3.3K 50p 600M",  "約 75 MB/s，需 V90 記憶卡"},
    {"alli_800",        "All-Intra 60p 800M",       "約 100 MB/s，超過 V90 保證寫速"},
    {"prores_fhd",      "ProRes 422/HQ FHD",        "Full HD ProRes (取代 MP4 Lite)"},
    {"prores_c4k",      "ProRes 422 C4K",           "65-81 MB/s，需 V90 記憶卡"},
    {"prores_33k",      "ProRes 422 3.3K 4:3",      "61-76 MB/s，需 V90 記憶卡"},
    {"prores_33k_hq",   "ProRes 422 HQ 3.3K 24p",   "約 91 MB/s，接近 V90 極限"},
    {"prores_c4k_hq",   "ProRes 422 HQ C4K 24p",    "約 97 MB/s，超過 V90 保證寫速"},
    {"prores_max",      "ProRes 422 HQ 800M+",      "101-122 MB/s，SD 卡可能過慢"},
};

static const patch_zh_t *find_patch_zh(const char *id)
{
    if (!id) return NULL;
    for (size_t i = 0; i < sizeof(k_patch_zh) / sizeof(k_patch_zh[0]); i++)
        if (strcmp(k_patch_zh[i].id, id) == 0) return &k_patch_zh[i];
    return NULL;
}

static const char *patch_disp_name(const lantern_patch_t *p)
{
    if (!p) return "";
    if (!os_is_zh()) return p->name;
    const patch_zh_t *z = find_patch_zh(p->id);
    return (z && z->name) ? z->name : p->name;
}

static const char *patch_disp_desc(const lantern_patch_t *p)
{
    if (!p) return "";
    if (!os_is_zh()) return p->desc;
    const patch_zh_t *z = find_patch_zh(p->id);
    return (z && z->desc) ? z->desc : p->desc;
}

static const char *patch_disp_choice(const lantern_patch_t *p, uint8_t idx)
{
    if (!p || idx >= p->choice_count) return "";
    const char *lbl = p->choices[idx].label;
    if (!os_is_zh()) return lbl;
    if (idx == 0U) {
        if (strcmp(lbl, "OFF") == 0) return "關閉";
        if (strcmp(lbl, "STOCK (AUTO)") == 0) return "原廠 (自動)";
        if (strcmp(lbl, "STOCK (ACTIVE)") == 0) return "原廠 (啟用)";
        if (strcmp(lbl, "STOCK (BY NR)") == 0) return "原廠 (依 NR)";
        if (strcmp(lbl, "STOCK (30 MIN)") == 0) return "原廠 (30 分)";
        if (strncmp(lbl, "STOCK", 5) == 0) return "原廠預設";
    } else {
        if (strcmp(lbl, "ON") == 0) return "開啟";
        if (strcmp(lbl, "DISABLED (SW OFF)") == 0) return "已停用 (關閉)";
        if (strcmp(lbl, "ALL 3 OFF (SW)") == 0) return "三段全關";
        if (strcmp(lbl, "TRUE 0% NR (0xFFFFFF)") == 0) return "0% 降噪 (關閉)";
        if (strcmp(lbl, "MAX WEIGHT (0x7FF)") == 0) return "最大權重";
        if (strcmp(lbl, "NO LIMIT (LIKE 4K)") == 0) return "解除時間限制";
    }
    return lbl;
}

static const char *group_disp_label(uint8_t g)
{
    if (!os_is_zh()) return kern_patches_group_label(g);
    switch (g) {
        case LPATCH_GRP_ALL:          return "全部";
        case LPATCH_GRP_ISP_NR:       return "降噪關閉";
        case LPATCH_GRP_SHARPEN:      return "銳化關閉";
        case LPATCH_GRP_REC_MODE:     return "錄影模式";
        case LPATCH_GRP_EXPERIMENTAL: return "實驗性";
        default:                      return "其他";
    }
}

static uint8_t get_patch_choice_by_id(const char *id)
{
    int idx = kern_patches_find_by_id(id);
    if (idx < 0) return 0U;
    const lantern_patch_t *p = kern_patches_get((uint32_t)idx);
    return p ? p->cur_choice : 0U;
}

static void sync_settings_from_patches(lantern_settings_t *s)
{
    s->tdnr_preset              = LTDNR_STOCK;
    s->patch_tdnr_alpha_bypass  = get_patch_choice_by_id("tdnr_alpha") ? 1U : 0U;
    s->patch_r2y_ynr_off        = get_patch_choice_by_id("r2y_ynr") ? 1U : 0U;
    s->patch_r2y_edge_off       = get_patch_choice_by_id("r2y_edge") ? 1U : 0U;
    s->patch_r2y_edgenr_cnr_off = get_patch_choice_by_id("r2y_edgenr_cnr") ? 1U : 0U;
    s->patch_cnr_otf_c_off      = get_patch_choice_by_id("cnr_otf_c") ? 1U : 0U;
    s->patch_b2r_hpf_off        = 0U;
}

static const char *const k_off_ids[] = { "tdnr_spnr", "r2y_csy", "r2y_lpf", "r2y_edge_detail", "tdnr_wght_max" };
#define N_OFF_IDS (sizeof(k_off_ids) / sizeof(k_off_ids[0]))

static int detect_master_preset(void)
{
    uint8_t alpha = get_patch_choice_by_id("tdnr_alpha");
    uint8_t ynr   = get_patch_choice_by_id("r2y_ynr");
    uint8_t edge  = get_patch_choice_by_id("r2y_edge");
    uint8_t enr   = get_patch_choice_by_id("r2y_edgenr_cnr");
    uint8_t cnr   = get_patch_choice_by_id("cnr_otf_c");

    int  off    = 0; /* the stages without their own setting */
    for (uint32_t i = 0; i < N_OFF_IDS; i++) off += get_patch_choice_by_id(k_off_ids[i]) != 0U;
    bool no_other  = !ynr && !edge && !enr && !cnr && off == 0;
    bool all_other =  ynr &&  edge &&  enr &&  cnr && off == (int)N_OFF_IDS;

    if (!alpha && no_other)  return MPRESET_STOCK;
    if ( alpha && no_other)  return MPRESET_CLEAN_3DNR;
    if ( alpha && all_other) return MPRESET_DISABLE_ALL;
    return MPRESET_CUSTOM;
}

static void apply_master_preset(int preset)
{
    lantern_settings_t s = *kern_get_settings();
    sync_settings_from_patches(&s);
    uint8_t want_extra = 0U;
    switch (preset) {
        case MPRESET_STOCK:
            s.tdnr_preset              = LTDNR_STOCK;
            s.patch_tdnr_alpha_bypass  = 0;
            s.patch_r2y_ynr_off        = 0;
            s.patch_r2y_edge_off       = 0;
            s.patch_r2y_edgenr_cnr_off = 0;
            s.patch_cnr_otf_c_off      = 0;
            s.patch_b2r_hpf_off        = 0;
            want_extra                 = 0;
            break;
        case MPRESET_CLEAN_3DNR:
            /* Pure volatile Code32 3DNR bypass (IM_3DNR_Set_Alpha -> 100% live, 0 EEPROM writes) */
            s.tdnr_preset              = LTDNR_STOCK;
            s.patch_tdnr_alpha_bypass  = 1;
            s.patch_r2y_ynr_off        = 0;
            s.patch_r2y_edge_off       = 0;
            s.patch_r2y_edgenr_cnr_off = 0;
            s.patch_cnr_otf_c_off      = 0;
            s.patch_b2r_hpf_off        = 0;
            want_extra                 = 0;
            break;
        case MPRESET_DISABLE_ALL:
            /* Pure volatile Code32 bypasses (ZERO MMIO writes, ZERO EEPROM-mirror writes!) */
            s.tdnr_preset              = LTDNR_STOCK;
            s.patch_tdnr_alpha_bypass  = 1;
            s.patch_r2y_ynr_off        = 1;
            s.patch_r2y_edge_off       = 1;
            s.patch_r2y_edgenr_cnr_off = 1;
            s.patch_cnr_otf_c_off      = 1;
            s.patch_b2r_hpf_off        = 0;
            want_extra                 = 1;
            break;
        default:
            break;
    }
    for (uint32_t i = 0; i < N_OFF_IDS; i++)
        (void)kern_patches_set_by_id(k_off_ids[i], want_extra);
    kern_apply_settings(&s);
}

static void rebuild_rows(void)
{
    g_row_count = 0;
    if (g_group == LPATCH_GRP_ALL || g_group == LPATCH_GRP_ISP_NR) {
        g_rows[g_row_count++] = (patch_row_t){ RK_MASTER_PRESET, 0U };
    }

    uint32_t np = kern_patches_count();
    int matched = 0;
    for (uint32_t i = 0; i < np && g_row_count < (int)PATCH_MAX_ROWS - 4; i++) {
        const lantern_patch_t *p = kern_patches_get(i);
        if (!p) continue;
        if (g_group == LPATCH_GRP_ALL || p->group == g_group) {
            g_rows[g_row_count++] = (patch_row_t){ RK_PATCH, i };
            matched++;
        }
    }

    if (matched == 0 && (g_group == LPATCH_GRP_REC_MODE || g_group == LPATCH_GRP_EXPERIMENTAL)) {
        g_rows[g_row_count++] = (patch_row_t){ RK_EMPTY_HINT, 0U };
    }

    if (g_group == LPATCH_GRP_ALL || g_group == LPATCH_GRP_ISP_NR) {
        g_rows[g_row_count++] = (patch_row_t){ RK_TDNR_SCOPE, 0U };
    }
    if (g_group == LPATCH_GRP_ALL) {
        g_rows[g_row_count++] = (patch_row_t){ RK_KEEP_ON_EXIT, 0U };
    }
    g_rows[g_row_count++] = (patch_row_t){ RK_EXIT_TO_REC, 0U };
    g_rows[g_row_count++] = (patch_row_t){ RK_SAVE_SD, 0U };
    g_rows[g_row_count++] = (patch_row_t){ RK_RESTORE_ALL, 0U };

    if (g_sel >= g_row_count) g_sel = (g_row_count > 0) ? (g_row_count - 1) : 0;
    if (g_sel < 0) g_sel = 0;
    if (g_scroll > g_sel) g_scroll = g_sel;
    if (g_sel >= g_scroll + PATCH_VIS_ROWS) g_scroll = g_sel - PATCH_VIS_ROWS + 1;
    if (g_scroll < 0) g_scroll = 0;
}

static void update_banner_for_selection(void)
{
    if (!kern_patches_preconditions_ok()) {
        uint16_t m = 0, f = 0, n = 0;
        kern_patches_get_precond_diag(&m, &f, &n);
        snprintf(g_banner, sizeof(g_banner),
                 os_is_zh() ? "安全檢查失敗: M=%04X F=%04X N=%04X"
                            : "GUARD FAIL: M=%04X(0157) F=%04X(0374) N=%04X(A680)",
                 (unsigned)m, (unsigned)f, (unsigned)n);
        g_banner_col = LCOL_RED;
        return;
    }
    if (g_sel < 0 || g_sel >= g_row_count) return;
    const patch_row_t *r = &g_rows[g_sel];
    switch (r->kind) {
        case RK_MASTER_PRESET:
            snprintf(g_banner, sizeof(g_banner), "%s",
                     os_tr("ALL NR+SHARP OFF turns every stage off (closest to RAW)",
                           "一鍵關閉全部降噪與銳化（最接近原始 RAW 畫質）"));
            g_banner_col = LCOL_CYAN;
            break;
        case RK_PATCH: {
            const lantern_patch_t *p = kern_patches_get(r->patch_idx);
            const char *d = patch_disp_desc(p);
            if (d && d[0]) {
                snprintf(g_banner, sizeof(g_banner), "%s", d);
                g_banner_col = LCOL_CYAN;
            }
            break;
        }
        case RK_EMPTY_HINT:
            snprintf(g_banner, sizeof(g_banner), "%s", os_tr("Nothing in this tab yet", "此分頁目前沒有項目"));
            g_banner_col = LCOL_YELLOW;
            break;
        case RK_TDNR_SCOPE:
            snprintf(g_banner, sizeof(g_banner), "%s",
                     os_tr("NR 0..7 covers menu NR -5..+2; NR 0 covers menu NR -5 only",
                           "NR 0..7 涵蓋選單 NR -5..+2；NR 0 僅涵蓋 NR -5"));
            g_banner_col = LCOL_CYAN;
            break;
        case RK_KEEP_ON_EXIT:
            snprintf(g_banner, sizeof(g_banner), "%s",
                     os_tr("KEEP ACTIVE keeps patches running after unloading Lightbulb OS",
                           "保持啟用：卸載 Lightbulb OS 後繼續保留目前修補"));
            g_banner_col = LCOL_CYAN;
            break;
        case RK_EXIT_TO_REC:
            snprintf(g_banner, sizeof(g_banner), "%s",
                     os_tr("Unloads OS (0 crashes!) + arms AF-ON+DISP SD reboot hook",
                           "安全卸載 OS 返回錄影並啟用 AF-ON+DISP 快捷重啟"));
            g_banner_col = LCOL_GREEN;
            break;
        case RK_SAVE_SD:
            if (os_is_zh())
                snprintf(g_banner, sizeof(g_banner), "將目前修補設定儲存至 SD 卡 (下次啟動自動套用)");
            else
                snprintf(g_banner, sizeof(g_banner),
                         "Save current patch choices to %s (auto-applied on boot)",
                         LANTERN_CFG_SD_PATH);
            g_banner_col = LCOL_GREEN;
            break;
        case RK_RESTORE_ALL:
            snprintf(g_banner, sizeof(g_banner), "%s",
                     os_tr("Undo every active patch back to Panasonic stock values",
                           "將所有啟用中的修補還原為 Panasonic 原廠預設值"));
            g_banner_col = LCOL_YELLOW;
            break;
        default:
            break;
    }
}

static void refresh_summary(void)
{
    int mp = detect_master_preset();
    uint8_t cnt = kern_active_patch_count();
    if (os_is_zh()) {
        if (cnt == 0U)                        snprintf(g_summary, sizeof(g_summary), "原廠預設 (0 項啟用)");
        else if (mp == MPRESET_CLEAN_3DNR)    snprintf(g_summary, sizeof(g_summary), "3DNR 已關閉 (即時 Alpha)");
        else if (mp == MPRESET_DISABLE_ALL)   snprintf(g_summary, sizeof(g_summary), "全部降噪與銳化已關閉 (%u)", (unsigned)cnt);
        else                                  snprintf(g_summary, sizeof(g_summary), "自訂 (%u 項修補啟用中)", (unsigned)cnt);
    } else {
        if (cnt == 0U)                        snprintf(g_summary, sizeof(g_summary), "STOCK (0 patches)");
        else if (mp == MPRESET_CLEAN_3DNR)    snprintf(g_summary, sizeof(g_summary), "3DNR OFF (100%% LIVE ALPHA)");
        else if (mp == MPRESET_DISABLE_ALL)   snprintf(g_summary, sizeof(g_summary), "ALL NR + SHARP DISABLED (%u)", (unsigned)cnt);
        else                                  snprintf(g_summary, sizeof(g_summary), "CUSTOM (%u patches ON)", (unsigned)cnt);
    }
}

static void render_patches(void)
{
    const lantern_theme_t *th   = kern_get_theme();
    const lantern_settings_t *s = kern_get_settings();
    lantern_isp_status_t isp;
    kern_get_isp_status(&isp);

    if (g_sel < g_scroll) g_scroll = g_sel;
    if (g_sel >= g_scroll + PATCH_VIS_ROWS) g_scroll = g_sel - PATCH_VIS_ROWS + 1;
    if (g_scroll < 0) g_scroll = 0;

    int sy_font = s->ui_large_font ? 2 : 1;
    int ty_off  = s->ui_large_font ? 9 : 13;

    kern_disp_clear(th->bg);

    /* Top Header (y=0..40) */
    kern_disp_fill_rect(0, 0, 720, 40, th->header_bg);
    kern_disp_fill_rect(0, 40, 720, 1, th->border);
    kern_disp_draw_text_ex(16, 8, os_tr("CAMERA PATCHES", "相機修補項目"), th->fg, LCOL_TRANSP, 2, 2);

    char badge[32];
    if (!isp.preconditions_ok) {
        snprintf(badge, sizeof(badge), "%s", os_tr("GUARD FAIL", "檢查失敗"));
        kern_disp_fill_rect(572, 6, 136, 28, th->err);
    } else {
        snprintf(badge, sizeof(badge), os_is_zh() ? "%u/%u 啟用" : "%u/%u ON",
                 (unsigned)isp.active_patches, (unsigned)kern_patches_count());
        kern_disp_fill_rect(572, 6, 136, 28, isp.active_patches ? th->warn : th->ok);
    }
    kern_disp_draw_text_ex(582, s->ui_large_font ? 12 : 16, badge, LCOL_BLACK, LCOL_TRANSP, 1, sy_font);

    /* Live Hardware Readback Strip (all 5 proven-active V-Log stages) */
    kern_disp_fill_rect(12, 44, 696, 46, th->panel_bg);
    kern_disp_draw_rect(12, 44, 696, 46, th->border);

    char line1[96], line2[96];
    snprintf(line1, sizeof(line1), "3DNR: W=%u %s  |  YNR:%s  EdgeNR:%s  |  GUARD:%s",
             (unsigned)isp.tdnr0_wght0,
             (isp.tdnr_alphasel & 1U) ? "BYP" : "AUTO",
             (isp.r2y_ynr_ctl & 3U) ? "ON" : "OFF",
             (isp.r2y_edgenr_ctl & 1U) ? "ON" : "OFF",
             isp.preconditions_ok ? "OK" : "FAIL");
    snprintf(line2, sizeof(line2), "SHARP(H/M/L): %u/%u/%u  |  ChromaNR:%s  HPF:%s  |  %s",
             (unsigned)(isp.r2y_high_edge & 1U),
             (unsigned)(isp.r2y_med_edge & 1U),
             (unsigned)(isp.r2y_low_edge & 1U),
             (isp.cnr_otf_c_en & 1U) ? "ON" : "OFF",
             (isp.b2r_hpf_ctl & 1U) ? "ON" : "OFF",
             isp.imx410_label);
    kern_disp_draw_text_ex(22, s->ui_large_font ? 49 : 53, line1, isp.preconditions_ok ? th->accent : th->err, LCOL_TRANSP, 1, sy_font);
    kern_disp_draw_text_ex(22, s->ui_large_font ? 69 : 72, line2, th->fg, LCOL_TRANSP, 1, sy_font);

    /* Category Filter Tabs Bar (y=94..120) */
    static const int k_tab_w[LPATCH_GRP_COUNT] = { 84, 124, 144, 144, 176 };
    int tx = 12;
    for (uint8_t g = 0; g < LPATCH_GRP_COUNT; g++) {
        bool act = (g == g_group);
        uint8_t tbg = act ? th->sel_bg : th->panel_bg;
        uint8_t tfg = act ? th->sel_fg : th->fg_dim;
        kern_disp_fill_rect(tx, 94, k_tab_w[g], 26, tbg);
        kern_disp_draw_rect(tx, 94, k_tab_w[g], 26, act ? th->sel_border : th->border);
        kern_disp_draw_text_ex(tx + 14, s->ui_large_font ? 99 : 103, group_disp_label(g), tfg, LCOL_TRANSP, 1, sy_font);
        tx += k_tab_w[g] + 6;
    }

    static const char *const k_mp_names_en[5] = {
        "STOCK (CAMERA DEFAULT)",
        "CLEAN 3DNR ONLY (DRAM)",
        "ALL NR+SHARP OFF (SW)",
        "TEST: MAX SMOOTH (DRAM)",
        "CUSTOM",
    };
    static const char *const k_mp_names_zh[5] = {
        "原廠預設",
        "僅關閉 3DNR 降噪",
        "全部降噪與銳化關閉",
        "測試：最大平滑",
        "自訂設定",
    };

    /* Dynamic Scrollable Patch List (y=126..392) */
    for (int v = 0; v < PATCH_VIS_ROWS; v++) {
        int i = g_scroll + v;
        if (i >= g_row_count) break;
        const patch_row_t *r = &g_rows[i];
        int y = 126 + v * 38;
        bool sel = (i == g_sel);
        uint8_t rbg = sel ? th->sel_bg : th->panel_bg;
        uint8_t rfg = sel ? th->sel_fg : th->fg;
        uint8_t vfg = sel ? th->sel_fg : th->accent;

        char label[64];
        char val[48];
        label[0] = '\0';
        val[0] = '\0';

        switch (r->kind) {
            case RK_MASTER_PRESET: {
                int mp = detect_master_preset();
                snprintf(label, sizeof(label), "%s", os_tr("Master Preset", "一鍵整合預設"));
                snprintf(val, sizeof(val), "%s", os_is_zh() ? k_mp_names_zh[mp] : k_mp_names_en[mp]);
                if (!sel && mp != MPRESET_STOCK) vfg = th->warn;
                break;
            }
            case RK_PATCH: {
                const lantern_patch_t *p = kern_patches_get(r->patch_idx);
                if (p) {
                    snprintf(label, sizeof(label), "%s", patch_disp_name(p));
                    snprintf(val, sizeof(val), "%s", patch_disp_choice(p, p->cur_choice));
                    if (!sel) vfg = (p->cur_choice != 0U) ? th->warn : th->accent;
                }
                break;
            }
            case RK_EMPTY_HINT:
                snprintf(label, sizeof(label), "%s", os_tr("Nothing here yet", "尚無項目"));
                snprintf(val, sizeof(val), "-");
                if (!sel) vfg = th->fg_dim;
                break;
            case RK_TDNR_SCOPE:
                snprintf(label, sizeof(label), "%s", os_tr("3DNR Table Scope", "3DNR 表格作用範圍"));
                snprintf(val, sizeof(val), "%s",
                         s->tdnr_all_floor ? os_tr("NR -5..+2 (0..7)", "NR -5..+2 (全部)")
                                           : os_tr("NR -5 ONLY (0)", "僅 NR -5 (槽位 0)"));
                break;
            case RK_KEEP_ON_EXIT:
                snprintf(label, sizeof(label), "%s", os_tr("When Exiting OS", "離開 OS 時"));
                snprintf(val, sizeof(val), "%s",
                         s->tdnr_keep_on_exit ? os_tr("KEEP PATCHES ON", "保留修補繼續生效")
                                              : os_tr("RESTORE STOCK", "還原原廠數值"));
                break;
            case RK_EXIT_TO_REC:
                snprintf(label, sizeof(label), "%s", os_tr("[REC] Keep Patches & Exit OS", "[錄影] 保留修補並返回錄影"));
                snprintf(val, sizeof(val), "%s", os_tr("AF-ON+DISP REBOOTS", "AF-ON+DISP 可重啟"));
                if (!sel) vfg = th->ok;
                break;
            case RK_SAVE_SD:
                snprintf(label, sizeof(label), "%s", os_tr("[SAVE] Save Patches to SD", "[儲存] 儲存修補至 SD 卡"));
                snprintf(val, sizeof(val), "%s", os_tr("PRESS SET", "按 SET 執行"));
                if (!sel) vfg = th->ok;
                break;
            case RK_RESTORE_ALL:
                snprintf(label, sizeof(label), "%s", os_tr("[RESET] Restore All Stock", "[重設] 全部還原原廠"));
                snprintf(val, sizeof(val), "%s", os_tr("PRESS SET", "按 SET 執行"));
                if (!sel) vfg = th->ok;
                break;
            default:
                break;
        }

        kern_disp_fill_rect(14, y, 682, 34, rbg);
        kern_disp_draw_rect(14, y, 682, 34, sel ? th->sel_border : th->border);
        kern_disp_draw_text_ex(24, y + ty_off, label, rfg, LCOL_TRANSP, 1, sy_font);
        kern_disp_draw_text_ex(378, y + ty_off, val, vfg, LCOL_TRANSP, 1, sy_font);
    }

    /* Scrollbar */
    if (g_row_count > PATCH_VIS_ROWS) {
        int sb_y = 126, sb_h = PATCH_VIS_ROWS * 38 - 4;
        kern_disp_fill_rect(702, sb_y, 6, sb_h, th->border);
        int th_h = (sb_h * PATCH_VIS_ROWS) / g_row_count;
        if (th_h < 18) th_h = 18;
        int th_y = sb_y + (sb_h * g_scroll) / g_row_count;
        if (th_y + th_h > sb_y + sb_h) th_y = sb_y + sb_h - th_h;
        kern_disp_fill_rect(702, th_y, 6, th_h, th->accent);
    }

    /* Plain-English Status / Description Banner (y=398..434) */
    kern_disp_fill_rect(12, 398, 696, 34, th->panel_bg);
    kern_disp_draw_rect(12, 398, 696, 34, th->border);
    kern_disp_draw_text_ex(20, s->ui_large_font ? 407 : 411, g_banner, g_banner_col, LCOL_TRANSP, 1, sy_font);

    /* Footer (y=440..480) */
    kern_disp_fill_rect(0, 440, 720, 40, th->header_bg);
    kern_disp_fill_rect(0, 440, 720, 1, th->border);
    kern_disp_draw_text_ex(14, s->ui_large_font ? 452 : 456,
        os_tr("UP/DN:Select  L/R/SET:Toggle  DISP:Tab  Q:Home",
              "上下:選擇  左右/SET:切換  DISP:分頁  Q:主畫面"),
        th->fg_dim, LCOL_TRANSP, 1, sy_font);
    kern_disp_commit();
}

static void adjust_selected_row(int dir)
{
    if (g_sel < 0 || g_sel >= g_row_count) return;
    const patch_row_t *r = &g_rows[g_sel];

    switch (r->kind) {
        case RK_MASTER_PRESET: {
            if (!kern_patches_preconditions_ok()) {
                update_banner_for_selection();
                break;
            }
            int cur = detect_master_preset();
            if (cur == MPRESET_CUSTOM) cur = 0;
            int nxt = (cur + dir + 3) % 3;
            uint32_t problems0 = kern_patches_problem_count();
            apply_master_preset(nxt);
            uint32_t problems = kern_patches_problem_count() - problems0;
            if (problems != 0U) {
                /* Say which one failed instead of showing a preset that is only half on. */
                snprintf(g_banner, sizeof(g_banner),
                         os_is_zh() ? "%u 項失敗：%s" : "%u failed. Last: %s",
                         (unsigned)problems, kern_patches_last_note());
                g_banner_col = LCOL_RED;
                break;
            }
            if (os_is_zh()) {
                snprintf(g_banner, sizeof(g_banner), "%s",
                         nxt == MPRESET_DISABLE_ALL ? "已全部關閉：所有降噪、柔化與銳化階段皆已停用"
                       : nxt == MPRESET_CLEAN_3DNR  ? "已關閉 3DNR：透過 IM_3DNR_Set_Alpha 即時 0% 降噪"
                                                    : "已還原：所有相機修補恢復為原廠預設");
            } else {
                snprintf(g_banner, sizeof(g_banner),
                         nxt == MPRESET_DISABLE_ALL ? "ALL OFF: every volatile NR, softening and sharpening stage"
                       : nxt == MPRESET_CLEAN_3DNR  ? "3DNR OFF: 100%% live frame via IM_3DNR_Set_Alpha (0 EEPROM)"
                                                    : "STOCK: All camera patches restored to Panasonic stock");
            }
            g_banner_col = (nxt == MPRESET_STOCK) ? LCOL_GREEN : LCOL_YELLOW;
            break;
        }
        case RK_PATCH: {
            const lantern_patch_t *p = kern_patches_get(r->patch_idx);
            if (!p || p->choice_count < 2U) break;
            uint8_t nxt = (uint8_t)(((int)p->cur_choice + dir + (int)p->choice_count) % (int)p->choice_count);
            uint32_t problems0 = kern_patches_problem_count();
            static uint8_t was[LANTERN_MAX_PATCHES];
            for (uint32_t i = 0; i < kern_patches_count() && i < LANTERN_MAX_PATCHES; i++) was[i] = kern_patches_get(i)->cur_choice;
            int rc = kern_patches_set_choice(r->patch_idx, nxt);
            const lantern_patch_t *off = NULL;  /* a mode or patch this one switched off */
            for (uint32_t i = 0; i < kern_patches_count() && i < LANTERN_MAX_PATCHES && !off; i++)
                if (i != r->patch_idx && was[i] != 0U && kern_patches_get(i)->cur_choice == 0U) off = kern_patches_get(i);
            if (rc == 0 && kern_patches_problem_count() != problems0) {
                /* Partly applied: show which address and that the log has the rest. */
                lantern_settings_t s = *kern_get_settings();
                sync_settings_from_patches(&s);
                kern_apply_settings(&s);
                snprintf(g_banner, sizeof(g_banner), "%s", kern_patches_last_note());
                g_banner_col = LCOL_RED;
            } else if (rc == 0) {
                lantern_settings_t s = *kern_get_settings();
                sync_settings_from_patches(&s);
                kern_apply_settings(&s);
                if (off) {
                    snprintf(g_banner, sizeof(g_banner),
                             os_is_zh() ? "%s 開啟，已自動關閉互斥項 %s"
                                        : "%s ON, %s OFF: can't be on together",
                             patch_disp_name(p), patch_disp_name(off));
                } else if (p->flags & LPATCH_FLAG_MODE) {
                    snprintf(g_banner, sizeof(g_banner),
                             os_is_zh() ? "%s %s：請切換一次錄製檔案格式以顯示"
                                        : "%s %s: switch Rec File Format once to see it",
                             patch_disp_name(p), patch_disp_choice(p, nxt));
                } else {
                    snprintf(g_banner, sizeof(g_banner), "%s -> %s",
                             patch_disp_name(p), patch_disp_choice(p, nxt));
                }
                g_banner_col = (nxt == 0U) ? LCOL_GREEN : LCOL_YELLOW;
            } else {
                /* rc -2: camera check failed, -3: stock words not found, modes: tables differ */
                snprintf(g_banner, sizeof(g_banner), "%s", kern_patches_last_note());
                g_banner_col = LCOL_RED;
            }
            break;
        }
        case RK_EMPTY_HINT:
            snprintf(g_banner, sizeof(g_banner), "%s", os_tr("Nothing in this tab yet", "此分頁目前沒有項目"));
            g_banner_col = LCOL_YELLOW;
            break;
        case RK_TDNR_SCOPE: {
            lantern_settings_t s = *kern_get_settings();
            sync_settings_from_patches(&s);
            s.tdnr_all_floor ^= 1U;
            kern_apply_settings(&s);
            snprintf(g_banner, sizeof(g_banner), "%s -> %s",
                     os_tr("3DNR scope", "3DNR 作用範圍"),
                     s.tdnr_all_floor ? os_tr("NR -5..+2 (all floor slots)", "NR -5..+2 (全部槽位)")
                                      : os_tr("NR -5 only (slot 0)", "僅 NR -5 (槽位 0)"));
            g_banner_col = LCOL_CYAN;
            break;
        }
        case RK_KEEP_ON_EXIT: {
            lantern_settings_t s = *kern_get_settings();
            sync_settings_from_patches(&s);
            s.tdnr_keep_on_exit ^= 1U;
            kern_apply_settings(&s);
            snprintf(g_banner, sizeof(g_banner), "%s -> %s",
                     os_tr("When exiting OS", "離開 OS 時"),
                     s.tdnr_keep_on_exit ? os_tr("KEEP PATCHES ACTIVE", "保留修補繼續生效")
                                         : os_tr("RESTORE STOCK", "還原原廠數值"));
            g_banner_col = LCOL_CYAN;
            break;
        }
        case RK_EXIT_TO_REC: {
            /* Keep SW/DRAM patches active, arm volatile AF-ON+DISP SD reboot hook
             * in cave 0x1_1FCF_0000 (outside 180 MiB video ring!), save config,
             * and unload Lightbulb OS for 100% crash-free video recording! */
            lantern_settings_t s = *kern_get_settings();
            sync_settings_from_patches(&s);
            s.tdnr_keep_on_exit = 1U;
            s.keep_boot_hook    = 1U;
            kern_apply_settings(&s);
            (void)kern_settings_save_sd();
            kern_request_shutdown();
            g_status = MOD_IDLE;
            return;
        }
        case RK_SAVE_SD: {
            int rc = kern_settings_save_sd();
            if (rc == 0) {
                if (os_is_zh())
                    snprintf(g_banner, sizeof(g_banner), "已儲存全部 %u 項修補設定至 SD 卡",
                             (unsigned)kern_patches_count());
                else
                    snprintf(g_banner, sizeof(g_banner), "Saved all %u patches to %s",
                             (unsigned)kern_patches_count(), LANTERN_CFG_SD_PATH);
                g_banner_col = LCOL_GREEN;
            } else {
                snprintf(g_banner, sizeof(g_banner),
                         os_is_zh() ? "儲存失敗 (rc=%d)" : "Save failed (rc=%d)", rc);
                g_banner_col = LCOL_RED;
            }
            break;
        }
        case RK_RESTORE_ALL: {
            kern_isp_restore_all_stock();
            snprintf(g_banner, sizeof(g_banner), "%s",
                     os_tr("All camera patches restored to Panasonic stock",
                           "所有相機修補已還原為 Panasonic 原廠預設"));
            g_banner_col = LCOL_GREEN;
            break;
        }
        default:
            break;
    }

    refresh_summary();
    g_dirty = true;
}

static int patches_start(const lantern_svc_table_t *svc)
{
    g_svc    = svc;
    g_status = MOD_RUNNING;
    g_group  = LPATCH_GRP_ALL;
    g_sel    = 0;
    g_scroll = 0;
    rebuild_rows();
    update_banner_for_selection();
    refresh_summary();
    render_patches();
    g_dirty  = false;
    return 0;
}

static bool patches_tick(void)
{
    lantern_input_ev_t ev;
    while (kern_input_pop(&ev)) {
        if (!ev.pressed) continue;
        switch (ev.btn) {
            case LBTN_UP:
                if (g_row_count > 0)
                    g_sel = (g_sel + g_row_count - 1) % g_row_count;
                update_banner_for_selection();
                g_dirty = true;
                break;
            case LBTN_DOWN:
                if (g_row_count > 0)
                    g_sel = (g_sel + 1) % g_row_count;
                update_banner_for_selection();
                g_dirty = true;
                break;
            case LBTN_LEFT:
                adjust_selected_row(-1);
                break;
            case LBTN_RIGHT:
            case LBTN_SET:
                adjust_selected_row(+1);
                break;
            case LBTN_DISP:
                g_group = (uint8_t)((g_group + 1U) % LPATCH_GRP_COUNT);
                g_sel = 0;
                g_scroll = 0;
                rebuild_rows();
                snprintf(g_banner, sizeof(g_banner),
                         os_is_zh() ? "分頁：%s（共 %d 項）- 已重新讀取即時狀態"
                                    : "Tab: %s (%d items) - live readback refreshed",
                         group_disp_label(g_group), g_row_count);
                g_banner_col = LCOL_CYAN;
                g_dirty = true;
                break;
            case LBTN_Q:
                g_status = MOD_IDLE;
                return false;
            default:
                break;
        }
    }
    if (g_dirty) {
        render_patches();
        g_dirty = false;
    }
    return true;
}

static int patches_request_stop(void)
{
    g_status = MOD_IDLE;
    return 0;
}

static mod_status_t patches_get_status(void) { return g_status; }

static const char *patches_get_summary(void)
{
    refresh_summary();
    return g_summary;
}

static void patches_release(void) { g_svc = NULL; g_status = MOD_IDLE; }

const lantern_module_t g_mod_patches = {
    .id            = 5U,
    .name          = "Camera Patches",
    .category      = LANTERN_MOD_CAT_CAMERA,
    .min_abi_major = 0U,
    .min_abi_minor = 6U,
    .svc_mask      = LANTERN_SVC_DISP | LANTERN_SVC_INPUT | LANTERN_SVC_SETTINGS,
    .start         = patches_start,
    .tick          = patches_tick,
    .request_stop  = patches_request_stop,
    .get_status    = patches_get_status,
    .get_summary   = patches_get_summary,
    .release       = patches_release,
};

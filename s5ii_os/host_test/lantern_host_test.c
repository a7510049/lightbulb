/*
 * Lumix Lightbulb OS v0.2 — Automated Host x86_64 Integrated Release Test
 * (host_test/lantern_host_test.c)
 *
 * Tests:
 *   - 4-module data-driven Home Shell (Workbench, Inspector, Doom, Settings)
 *   - High-contrast theme + Settings live mutation (GR1 toggle, theme, vol, keymap)
 *   - Workbench PWCH-BASELINE + PARTIAL missing-sample + PWCH00.TXT export
 *   - Timing & Capture Inspector (24 MHz timing profiler + A<->B dataset diff)
 *   - Doom loading \GAMES\FREEDOOM.WAD + E1M1 + DMX SFX audio + fast RAM-cached relaunch
 *   - Isolation & persistence across Doom round-trip
 *   - Failure isolation (missing WAD + induced export failure)
 *   - Ordered shutdown
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>

#include "lantern_internal.h"
#include "lantern_mod.h"
#include "lantern_modes.h"
#include "lantern_patch.h"
#include "lantern_raw.h"
#include "../../s5ii_doom/s5ii_sound.h"

extern void lantern_kernel_boot_common(uint64_t loaded_bytes, uint64_t param0);
extern void lantern_kernel_teardown_common(bool is_bg_task);
extern lantern_audio_mix_cb_t kern_broker_host_get_audio_cb(void);
extern void kern_broker_host_inc_audio_cb_hits(void);
extern void mod_doom_host_set_iwad_path(const char *p);
extern void mod_doom_host_clear_wad_cache(void);

extern uint32_t mod_workbench_base_id(void);
extern uint32_t mod_workbench_follow_id(void);
extern const lantern_regdiff_t *mod_workbench_last_diff(void);
extern const char *mod_workbench_last_export_path(void);
extern const lantern_raw_probe_summary_t *mod_workbench_last_raw_probe(void);
extern const lantern_sd_bench_result_t *mod_workbench_last_sd_bench(void);
extern const lantern_raw_tap_result_t *mod_workbench_last_raw_tap(void);
extern uint32_t mod_inspector_samples(void);
extern bool     mod_inspector_has_diff(void);
extern uint32_t mod_doom_last_frames(void);
extern uint32_t mod_doom_last_tics(void);

typedef struct { uint64_t addr; uint32_t val; } mmio_entry_t;
typedef struct { uint32_t reg;  uint32_t val; int rc; } crus_entry_t;

static mmio_entry_t g_mmio[128];
static size_t       g_mmio_n = 0;
static crus_entry_t g_crus[32];
static size_t       g_crus_n = 0;
static uint64_t     g_sim_ticks = 24000000ULL;
static char         g_sd_root[256];
static uint32_t     g_audio_peak_seen = 0;
static uint32_t     g_audio_frames_mixed = 0;
static uint32_t     g_file_read_calls = 0;

#define HOST_MAX_OPEN_FILES 8
static FILE        *g_host_fds[HOST_MAX_OPEN_FILES];
static uint32_t     g_host_file_opens  = 0;
static uint32_t     g_host_file_closes = 0;
static uint32_t     g_host_file_syncs  = 0;

void host_hal_init(const char *sd_root_dir)
{
    g_mmio_n = 0;
    g_crus_n = 0;
    g_sim_ticks = 24000000ULL;
    g_audio_peak_seen = 0;
    g_audio_frames_mixed = 0;
    g_file_read_calls = 0;
    host_hal_file_close_all();
    host_hal_file_reset_stats();
    strncpy(g_sd_root, sd_root_dir, sizeof(g_sd_root) - 1);
    g_sd_root[sizeof(g_sd_root) - 1] = '\0';

    host_hal_set_mmio(S5II_IMPRO_SENTOP_BASE + 0x00UL, 0x00000000U);
    host_hal_set_mmio(S5II_IMPRO_SENTOP_BASE + 0x10UL, 0x00010203U);
    host_hal_set_mmio(S5II_IMPRO_P2M0_BASE   + 0x00UL, 0x00000001U);
    host_hal_set_mmio(S5II_IMPRO_P2M0_BASE   + 0x58UL, 0x00000870U);
    host_hal_set_mmio(S5II_IMPRO_P2M0_BASE   + 0x5CUL, 0x00000F00U);
    host_hal_set_mmio(S5II_IMPRO_PWCH0_BASE  + 0x00UL, 0x00000001U);
    host_hal_set_mmio(S5II_IMPRO_PWCH0_BASE  + 0x08UL, 0x00000012U);
    host_hal_set_mmio(S5II_IMPRO_PWCH0_BASE  + 0x40UL, 0xC2800000U);
    host_hal_set_mmio(S5II_IMPRO_PWCH0_BASE  + 0x44UL, 0x00000004U);
    host_hal_set_mmio(S5II_IMPRO_PWCH0_BASE  + 0x80UL, 0x00001E00U);
    host_hal_set_mmio(S5II_DISP_PIPE1_BLEND,           0x00003210U);
    host_hal_set_mmio(S5II_DISP_PIPE1_GR0_ADDR,        0x23CCE000U);
    host_hal_set_mmio(S5II_DISP_REQ_MASKS_VA,          0x00000017U);
    host_hal_set_mmio(S5II_DISP_EFF_MASKS_VA,          0x00000015U);
    host_hal_set_mmio(S5II_GPIO_MAIN_PDR,              0x0000003FU);
    host_hal_set_mmio(S5II_GPIO_PMC_PDR,               0x0000004DU);

    /* v0.6: Realistic stock V-Log 6-stage ISP MMIO defaults */
    host_hal_set_mmio(S5II_B2R_HPF_CTL_MMIO,           0x00000001U);
    host_hal_set_mmio(S5II_TDNR0_ALPHASEL_MMIO,        0x00000000U);
    host_hal_set_mmio(S5II_TDNR0_ALPHAVAL_MMIO,        0x00000000U);
    host_hal_set_mmio(S5II_R2Y_YNR_CTL_MMIO,           0x00000001U);
    host_hal_set_mmio(S5II_R2Y_YNR_CTL_MMIO + S5II_R2Y_PIPE1_STRIDE, 0x00000001U);
    host_hal_set_mmio(S5II_R2Y_EDGENR_CTL_MMIO,        0x00000001U);
    host_hal_set_mmio(S5II_R2Y_HIGH_EDGE_MMIO,         0x00000005U);
    host_hal_set_mmio(S5II_R2Y_MED_EDGE_MMIO,          0x08110305U);
    host_hal_set_mmio(S5II_R2Y_LOW_EDGE_MMIO,          0x00550005U);
    host_hal_set_mmio(S5II_R2Y_COLOR_NR_MMIO,          0x00000001U);
    host_hal_set_mmio(S5II_CNR_OTF_C_EN_MMIO,          0x00000001U);
    host_hal_set_mmio(S5II_CNR_OTF_Y_EN_MMIO,          0x00000000U);

    host_hal_set_crus(0x0000U, 0x6360U, 0);
    host_hal_set_crus(0x0400U, 0x0000U, 0);
    host_hal_set_crus(0x0429U, 0x0180U, 0);
    host_hal_set_crus(0x0507U, 0x1820U, 0);
    host_hal_set_crus(0x1700U, 0x0001U, 0);
}

void host_hal_set_mmio(uint64_t addr, uint32_t val)
{
    for (size_t i = 0; i < g_mmio_n; i++) {
        if (g_mmio[i].addr == addr) { g_mmio[i].val = val; return; }
    }
    if (g_mmio_n < 128) { g_mmio[g_mmio_n].addr = addr; g_mmio[g_mmio_n].val = val; g_mmio_n++; }
}

void host_hal_set_crus(uint32_t reg, uint32_t val, int rc)
{
    for (size_t i = 0; i < g_crus_n; i++) {
        if (g_crus[i].reg == reg) { g_crus[i].val = val; g_crus[i].rc = rc; return; }
    }
    if (g_crus_n < 32) { g_crus[g_crus_n].reg = reg; g_crus[g_crus_n].val = val; g_crus[g_crus_n].rc = rc; g_crus_n++; }
}

uint64_t lantern_cntvct(void) { return g_sim_ticks; }
void host_hal_advance_ms(uint32_t ms) { g_sim_ticks += (uint64_t)ms * S5II_TICKS_PER_MS; }

/* RAW take callback: the first call holds the loop up for 100 ms, as a slow HUD redraw would */
static bool host_raw_stall_once(const lantern_raw_rec_progress_t *prog, void *ctx)
{
    uint32_t *stalls = (uint32_t *)ctx;
    (void)prog;
    if (*stalls == 0U) host_hal_advance_ms(100U);
    (*stalls)++;
    return true;
}

/* A whole text file from the fake SD card, NUL-terminated (NULL if missing) */
static char *host_read_text(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = malloc(65536);
    size_t n = buf ? fread(buf, 1, 65535, f) : 0;
    fclose(f);
    if (buf) buf[n] = '\0';
    return buf;
}

uint32_t lantern_mmio_read32(uintptr_t addr)
{
    for (size_t i = 0; i < g_mmio_n; i++) {
        if (g_mmio[i].addr == (uint64_t)addr) return g_mmio[i].val;
    }
    return 0;
}

void lantern_mmio_write32(uintptr_t addr, uint32_t val)
{
    host_hal_set_mmio((uint64_t)addr, val);
    /* Simulate hardware PWF completion when SRO0_PWCH0 TRG is armed to 1 */
    if ((uint64_t)addr == (S5II_IMPRO_SRO0_PWCH0_BASE + 0x00UL) && val == 1U) {
        host_hal_set_mmio(S5II_IMPRO_SRO0_PWCH0_BASE + 0x20UL, 1U);
    }
}

int host_hal_crus_read(uint32_t reg, uint32_t *val_out)
{
    for (size_t i = 0; i < g_crus_n; i++) {
        if (g_crus[i].reg == reg) {
            if (g_crus[i].rc == 0 && val_out) *val_out = g_crus[i].val;
            return g_crus[i].rc;
        }
    }
    return -1;
}

static void dfs_to_host_path(const char *dfs_path, char *out, size_t cap)
{
    size_t p = (size_t)snprintf(out, cap, "%s", g_sd_root);
    for (const char *s = dfs_path; *s && p + 2 < cap; s++)
        out[p++] = (*s == '\\') ? '/' : *s;
    out[p] = '\0';
}

int host_hal_file_read(const char *path, void *dst, size_t max_bytes, size_t *out_bytes)
{
    if (out_bytes) *out_bytes = 0;
    char hp[512];
    dfs_to_host_path(path, hp, sizeof(hp));
    FILE *fp = fopen(hp, "rb");
    if (!fp) return -2;
    size_t got = fread(dst, 1, max_bytes, fp);
    fclose(fp);
    if (out_bytes) *out_bytes = got;
    g_file_read_calls++;
    return 0;
}

int host_hal_file_write(const char *path, const void *src, size_t bytes,
                        char *actual_path_out, size_t actual_path_cap)
{
    char hp[512];
    dfs_to_host_path(path, hp, sizeof(hp));
    const char *used = path;
    FILE *fp = fopen(hp, "wb");
    if (!fp) {
        const char *slash = strrchr(path, '\\');
        if (slash && slash != path) {
            used = slash;
            dfs_to_host_path(used, hp, sizeof(hp));
            fp = fopen(hp, "wb");
        }
    }
    if (!fp) return -3;
    size_t w = fwrite(src, 1, bytes, fp);
    fclose(fp);
    if (w != bytes) return -4;
    if (actual_path_out && actual_path_cap > 0) {
        strncpy(actual_path_out, used, actual_path_cap - 1);
        actual_path_out[actual_path_cap - 1] = '\0';
    }
    return 0;
}

void host_hal_file_reset_stats(void)
{
    g_host_file_opens  = 0;
    g_host_file_closes = 0;
    g_host_file_syncs  = 0;
}
uint32_t host_hal_file_open_count(void)  { return g_host_file_opens; }
uint32_t host_hal_file_close_count(void) { return g_host_file_closes; }
uint32_t host_hal_file_sync_count(void)  { return g_host_file_syncs; }

int host_hal_file_open(const char *path, uint32_t mode,
                       char *actual_path_out, size_t actual_path_cap)
{
    if (!path || !path[0]) return -1;
    int slot = -1;
    for (int i = 0; i < HOST_MAX_OPEN_FILES; i++) {
        if (!g_host_fds[i]) { slot = i; break; }
    }
    if (slot < 0) return -24;

    const char *fmode = (mode == LANTERN_FMODE_READ)   ? "rb" :
                        (mode == LANTERN_FMODE_APPEND) ? "ab" : "wb";
    char hp[512];
    const char *used = path;
    dfs_to_host_path(used, hp, sizeof(hp));
    FILE *fp = fopen(hp, fmode);
    if (!fp) {
        const char *slash = strrchr(path, '\\');
        if (slash && slash != path) {
            used = slash;
            dfs_to_host_path(used, hp, sizeof(hp));
            fp = fopen(hp, fmode);
        }
    }
    if (!fp) return -3;
    g_host_fds[slot] = fp;
    g_host_file_opens++;
    if (actual_path_out && actual_path_cap > 0) {
        strncpy(actual_path_out, used, actual_path_cap - 1);
        actual_path_out[actual_path_cap - 1] = '\0';
    }
    return slot + 1;
}

int host_hal_file_write_fd(int fd, const void *src, size_t bytes, size_t *out_written)
{
    if (out_written) *out_written = 0;
    if (fd < 1 || fd > HOST_MAX_OPEN_FILES || !g_host_fds[fd - 1]) return -9;
    if (bytes == 0) return 0;
    if (!src) return -1;
    size_t w = fwrite(src, 1, bytes, g_host_fds[fd - 1]);
    if (out_written) *out_written = w;
    return (w == bytes) ? 0 : -4;
}

int host_hal_file_seek(int fd, uint64_t offset)
{
    if (fd < 1 || fd > HOST_MAX_OPEN_FILES || !g_host_fds[fd - 1]) return -9;
    return (fseek(g_host_fds[fd - 1], (long)offset, SEEK_SET) == 0) ? 0 : -5;
}

int host_hal_file_sync(int fd)
{
    if (fd < 1 || fd > HOST_MAX_OPEN_FILES || !g_host_fds[fd - 1]) return -9;
    fflush(g_host_fds[fd - 1]);
    g_host_file_syncs++;
    return 0;
}

int host_hal_file_close(int fd)
{
    if (fd < 1 || fd > HOST_MAX_OPEN_FILES || !g_host_fds[fd - 1]) return -9;
    fclose(g_host_fds[fd - 1]);
    g_host_fds[fd - 1] = NULL;
    g_host_file_closes++;
    return 0;
}

int host_hal_file_has_size(const char *path, uint64_t min_bytes, bool *exists_ok)
{
    if (exists_ok) *exists_ok = false;
    if (!path || !path[0]) return -1;
    char hp[512];
    struct stat st;
    dfs_to_host_path(path, hp, sizeof(hp));
    if (stat(hp, &st) != 0) {
        const char *slash = strrchr(path, '\\');
        if (!slash || slash == path) return 0;
        dfs_to_host_path(slash, hp, sizeof(hp));
        if (stat(hp, &st) != 0) return 0;
    }
    if (exists_ok) *exists_ok = ((uint64_t)st.st_size >= min_bytes);
    return 0;
}

void host_hal_file_close_all(void)
{
    for (int i = 0; i < HOST_MAX_OPEN_FILES; i++) {
        if (g_host_fds[i]) {
            fclose(g_host_fds[i]);
            g_host_fds[i] = NULL;
            g_host_file_closes++;
        }
    }
}

void host_hal_tick_audio(uint32_t frames)
{
    lantern_audio_mix_cb_t cb = kern_broker_host_get_audio_cb();
    if (!cb) return;
    int16_t buf[2048];
    while (frames > 0) {
        uint32_t chunk = frames > 1024 ? 1024 : frames;
        cb(buf, chunk, 48000U);
        kern_broker_host_inc_audio_cb_hits();
        for (uint32_t i = 0; i < chunk * 2U; i++) {
            uint32_t a = (uint32_t)(buf[i] < 0 ? -buf[i] : buf[i]);
            if (a > g_audio_peak_seen) g_audio_peak_seen = a;
        }
        g_audio_frames_mixed += chunk;
        frames -= chunk;
    }
}

uint32_t host_hal_audio_peak(void)   { return g_audio_peak_seen; }
uint32_t host_hal_audio_frames(void) { return g_audio_frames_mixed; }

static int g_failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        g_failures++; \
    } else { \
        printf("  PASS: %s\n", (msg)); \
    } \
} while (0)

static void tap_btn(lantern_btn_t btn)
{
    kern_input_inject(btn, true);
    kern_step_once();
    host_hal_advance_ms(20);
    kern_input_inject(btn, false);
    kern_step_once();
    host_hal_advance_ms(20);
}

/* With LB_FB_DUMP_DIR set, writes the 720x480 CLUT8 back buffer to DIR/name.raw (for a look). */
static void dump_fb(const char *name)
{
    const char *dir = getenv("LB_FB_DUMP_DIR");
    if (!dir || !dir[0]) return;
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.raw", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(kern_disp_get_backbuf(), 1, (size_t)S5II_PORT2_WIN_W * S5II_PORT2_WIN_H, f);
    fclose(f);
}

/* With LB_FB_DUMP_DIR set, draws the dumped screens in the default look (MONOCHROME theme,
 * solid background, theme accent) instead of whatever earlier steps left, for the docs. */
static void dump_fb_default_look(void)
{
    const char *dir = getenv("LB_FB_DUMP_DIR");
    if (!dir || !dir[0]) return;
    lantern_settings_t cfg = *kern_get_settings();
    cfg.theme_id = LTHEME_SLATE_MONO;
    cfg.bg_mode = LBG_SOLID_BLACK;
    cfg.accent_override = LACCENT_DEFAULT;
    kern_apply_settings(&cfg);
}

static uint32_t count_nonblack_pixels(const uint8_t *fb)
{
    uint32_t n = 0;
    for (size_t i = 0; i < (size_t)S5II_PORT2_WIN_W * S5II_PORT2_WIN_H; i++) {
        if (fb[i] != LCOL_BLACK && fb[i] != LCOL_TRANSP) n++;
    }
    return n;
}

/* ---------- v0.4 A1/A2 Ad-Hoc Test Modules (ABI, Missing Service, Degraded) ---------- */
static uint32_t g_adhoc_starts = 0;
static uint32_t g_adhoc_abi_seen_major = 99;
static uint32_t g_adhoc_abi_seen_minor = 99;
static uint32_t g_adhoc_struct_sz_seen = 0;
static mod_status_t g_adhoc_st = MOD_IDLE;

static int adhoc_ok_start(const lantern_svc_table_t *svc)
{
    g_adhoc_starts++;
    g_adhoc_abi_seen_major = svc->abi_major;
    g_adhoc_abi_seen_minor = svc->abi_minor;
    g_adhoc_struct_sz_seen = svc->struct_size;
    g_adhoc_st = MOD_RUNNING;
    return 0;
}
static bool adhoc_ok_tick(void) { return g_adhoc_st == MOD_RUNNING; }
static int  adhoc_ok_stop(void) { g_adhoc_st = MOD_SETTLED; return 0; }
static mod_status_t adhoc_ok_status(void) { return g_adhoc_st; }
static const char  *adhoc_ok_summary(void) { return "adhoc-ok"; }
static void adhoc_ok_release(void) { g_adhoc_st = MOD_RECLAIMABLE; }

static int adhoc_stuck_start(const lantern_svc_table_t *svc)
{
    (void)svc;
    g_adhoc_st = MOD_RUNNING;
    return 0;
}
static bool adhoc_stuck_tick(void) { return true; }
static int  adhoc_stuck_stop(void) { g_adhoc_st = MOD_STOPPING; return 0; } /* Refuses to settle! */
static void adhoc_stuck_release(void) { g_adhoc_st = MOD_DEGRADED; }

static const lantern_module_t g_mod_older_v01 = {
    .id = 90, .name = "LegacyV01", .category = LANTERN_MOD_CAT_RESEARCH,
    .min_abi_major = 0, .min_abi_minor = 1,
    .svc_mask = LANTERN_SVC_DISP | LANTERN_SVC_INPUT,
    .start = adhoc_ok_start, .tick = adhoc_ok_tick, .request_stop = adhoc_ok_stop,
    .get_status = adhoc_ok_status, .get_summary = adhoc_ok_summary, .release = adhoc_ok_release,
};

static const lantern_module_t g_mod_future_v09 = {
    .id = 91, .name = "FutureV09", .category = LANTERN_MOD_CAT_RESEARCH,
    .min_abi_major = 0, .min_abi_minor = 10,
    .svc_mask = LANTERN_SVC_DISP,
    .start = adhoc_ok_start, .tick = adhoc_ok_tick, .request_stop = adhoc_ok_stop,
    .get_status = adhoc_ok_status, .get_summary = adhoc_ok_summary, .release = adhoc_ok_release,
};

static const lantern_module_t g_mod_missing_svc = {
    .id = 92, .name = "NeedsUnknownSvc", .category = LANTERN_MOD_CAT_RESEARCH,
    .min_abi_major = 0, .min_abi_minor = 4,
    .svc_mask = LANTERN_SVC_DISP | (1U << 28),
    .start = adhoc_ok_start, .tick = adhoc_ok_tick, .request_stop = adhoc_ok_stop,
    .get_status = adhoc_ok_status, .get_summary = adhoc_ok_summary, .release = adhoc_ok_release,
};

static const lantern_module_t g_mod_stuck_degrade = {
    .id = 93, .name = "StuckWorker", .category = LANTERN_MOD_CAT_RESEARCH,
    .min_abi_major = 0, .min_abi_minor = 4,
    .svc_mask = LANTERN_SVC_DISP,
    .start = adhoc_stuck_start, .tick = adhoc_stuck_tick, .request_stop = adhoc_stuck_stop,
    .get_status = adhoc_ok_status, .get_summary = adhoc_ok_summary, .release = adhoc_stuck_release,
};

int main(int argc, char **argv)
{
    const char *src_wad = "../freedoom1.wad";
    const char *manifest_out_path = "/tmp/lantern_c_manifest.json";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dump-manifest") == 0 && i + 1 < argc) {
            manifest_out_path = argv[++i];
        } else if (argv[i][0] != '-') {
            src_wad = argv[i];
        }
    }

    /* Stage WAD as \GAMES\FREEDOOM.WAD (exact real-world user scenario!) */
    char sd_dir[] = "/tmp/lightbulb_sd_XXXXXX";
    if (!mkdtemp(sd_dir)) { perror("mkdtemp"); return 1; }
    char games_dir[320], data_dir[320], wad_dst[320], abs_wad[512];
    snprintf(games_dir, sizeof(games_dir), "%s/GAMES", sd_dir);
    snprintf(data_dir,  sizeof(data_dir),  "%s/DATA",  sd_dir);
    snprintf(wad_dst,   sizeof(wad_dst),   "%s/GAMES/FREEDOOM.WAD", sd_dir);
    mkdir(games_dir, 0755);
    mkdir(data_dir,  0755);

    if (!realpath(src_wad, abs_wad) || symlink(abs_wad, wad_dst) != 0) {
        fprintf(stderr, "ERROR: cannot stage WAD from %s -> %s\n", src_wad, wad_dst);
        return 1;
    }
    mod_doom_host_set_iwad_path(abs_wad);

    printf("=== Lumix Lightbulb OS v0.4 Integrated Release Test ===\n");
    host_hal_init(sd_dir);

    /* A8: Pre-seed a STALE unacknowledged QUIT in the retained CMD page before boot! */
    lantern_cmd_page_t *stale_cmd = kern_host_cmd_page();
    memset(stale_cmd, 0, sizeof(*stale_cmd));
    stale_cmd->magic   = LANTERN_CMD_MAGIC;
    stale_cmd->seq     = 99;
    stale_cmd->ack_seq = 98;
    stale_cmd->cmd     = RIG_CMD_QUIT;

    uint64_t boot_p0 = LANTERN_PARAM_HIDE_GR1 | LANTERN_PARAM_AUDIO_ENABLE | LANTERN_PARAM_DOOM_WARP;
    lantern_kernel_boot_common(395000UL, boot_p0);
    CHECK(stale_cmd->seq == 0 && stale_cmd->ack_seq == 0 && stale_cmd->cmd == 0,
          "A8: Stale retained RIG! CMD page scrubbed unconditionally on boot");
    CHECK(kern_step_once() == true && !kern_shutdown_requested(),
          "A8: Stale QUIT from prior session does NOT trigger shutdown");
    CHECK(sizeof(lantern_status_page_t) <= LANTERN_STATUS_SIZE,
          "Status page struct fits inside 256 B LANTERN_STATUS_SIZE window");
    CHECK(kern_module_count() == 7,
          "Kernel registry has 7 modules (Workbench, Inspector, Doom, Settings, Camera Patches, Direct RAW Video, Display Probe)");
    CHECK(kern_broker_is_gr1_hidden(), "Boot hides Pipe-0 GR1 HUD");
    CHECK(kern_input_is_hooked(), "Boot installs TSK4302 input manager");
    CHECK(count_nonblack_pixels(kern_disp_get_backbuf()) > 20000, "Home Shell renders large high-contrast UI");

    /* Verify least-privilege masks across all 6 modules */
    CHECK((kern_module_get(0)->svc_mask & LANTERN_SVC_AUDIO) == 0, "Workbench has NO audio");
    CHECK((kern_module_get(1)->svc_mask & (LANTERN_SVC_AUDIO | LANTERN_SVC_FILE_WRITE)) == 0,
          "Inspector has NO audio and NO file_write");
    CHECK((kern_module_get(2)->svc_mask & (LANTERN_SVC_FILE_WRITE | LANTERN_SVC_CAPTURE | LANTERN_SVC_DATASET | LANTERN_SVC_JOBS | LANTERN_SVC_SETTINGS)) == 0,
          "Doom has NO file_write / capture / dataset / jobs / settings");
    CHECK((kern_module_get(3)->svc_mask & (LANTERN_SVC_AUDIO | LANTERN_SVC_CAPTURE | LANTERN_SVC_FILE_WRITE)) == 0,
          "Settings has NO audio / capture / file_write");
    CHECK((kern_module_get(4)->svc_mask & (LANTERN_SVC_AUDIO | LANTERN_SVC_CAPTURE | LANTERN_SVC_FILE_WRITE)) == 0,
          "Camera Patches has NO audio / capture / file_write");
    CHECK((kern_module_get(5)->svc_mask & LANTERN_SVC_AUDIO) == 0,
          "Direct RAW Video has NO audio");

    /* Verify Tab 0 (HOME) puts Direct RAW Video FIRST and Camera Patches SECOND */
    tap_btn(LBTN_SET);   /* mod 5 = Direct RAW Video */
    CHECK(kern_module_status(5) == MOD_RUNNING,
          "Home Tab 0 (HOME) launches Direct RAW Video on 1 tap of SET");
    tap_btn(LBTN_PLAY);  /* PLAY returns to Home */
    CHECK(kern_module_status(5) == MOD_IDLE, "Direct RAW Video returned cleanly to Home");

    tap_btn(LBTN_DOWN);  /* row 1: Camera Patches */
    tap_btn(LBTN_SET);
    CHECK(kern_module_status(4) == MOD_RUNNING,
          "Home Tab 0 launches Camera Patches on DOWN + SET");
    tap_btn(LBTN_Q);
    CHECK(kern_module_status(4) == MOD_IDLE, "Camera Patches returned cleanly to Home");

    /* ======================================================================
     * STEP 1: Research Workbench — PWCH-BASELINE + PARTIAL + Export
     * ====================================================================== */
    printf("\n--- Step 1: Research Workbench (via TOOLS tab) ---\n");
    tap_btn(LBTN_RIGHT); /* Switch Home Tab 0 (HOME) -> Tab 1: TOOLS */
    tap_btn(LBTN_SET);   /* mod 0 = Workbench */
    CHECK(kern_module_status(0) == MOD_RUNNING, "Workbench launched from Home TOOLS tab");

    tap_btn(LBTN_SET); /* Capture Baseline */
    uint32_t base_id = mod_workbench_base_id();
    CHECK(base_id == 1, "Baseline regsnap #1 captured");

    host_hal_set_mmio(S5II_IMPRO_PWCH0_BASE + 0x40UL, 0xC2A00000U);
    host_hal_set_mmio(S5II_IMPRO_P2M0_BASE  + 0x58UL, 0x00000438U);
    host_hal_set_mmio(S5II_IMPRO_PWCH0_BASE + 0x80UL, 0x00000F00U);

    tap_btn(LBTN_SET); /* Capture Follow-up */
    uint32_t foll_id = mod_workbench_follow_id();
    const lantern_regdiff_t *d1 = mod_workbench_last_diff();
    CHECK(foll_id == 2 && d1 && d1->quality == LANTERN_CAP_COMPLETE && d1->changed_count == 3,
          "Follow-up diff COMPLETE with 3 changed registers");

    /* Missing-sample PARTIAL verification */
    host_hal_set_crus(0x0429U, 0x0000U, -7);
    uint32_t pj_id = 0, ps_id = 0;
    CHECK(kern_inst_capture_regsnap("PWCH-PARTIAL", &pj_id, &ps_id) == 0, "Partial regsnap captured");
    lantern_regdiff_t pdiff;
    CHECK(kern_inst_capture_regdiff(base_id, ps_id, &pdiff) == 0 &&
          pdiff.quality == LANTERN_CAP_PARTIAL && pdiff.missing_count == 1,
          "Missing CS47L35 sample yields PARTIAL (never zero-delta)");
    host_hal_set_crus(0x0429U, 0x0180U, 0);

    tap_btn(LBTN_DOWN); /* item 3: Export */
    tap_btn(LBTN_SET);
    CHECK(strstr(mod_workbench_last_export_path(), "PWCH00.TXT") != NULL, "Exported \\DATA\\PWCH00.TXT");

    /* Tab 3 (4:RAW LAB): Direct RAW Studio — G1 Probe, G3 Bench, G2 Tap, P2M Format Probe & S5RV Rec */
    host_hal_set_mmio(S5II_IMPRO_SRO0_PWCH0_BASE + 0x00UL, 0x00000001U);
    host_hal_set_mmio(S5II_IMPRO_SRO0_PWCH0_BASE + 0x80UL, 4548U);
    tap_btn(LBTN_LEFT); /* wrap Tab 0 -> Tab 3 (4:RAW LAB), row 0 */
    tap_btn(LBTN_UP);   /* wrap row 0 -> row 5: SD Bench / HW Probe */
    tap_btn(LBTN_PLAY); /* Row 5 PLAY: Read-Only RAW HW Probe -> \DATA\RAWPROBE.TXT */
    const lantern_raw_probe_summary_t *rp = mod_workbench_last_raw_probe();
    CHECK(rp != NULL && rp->bytes_written > 1024U && rp->sro_active_cnt >= 1U &&
          strstr(rp->out_path, "RAWPROBE.TXT") != NULL,
          "RAW LAB: Gate G1 Read-Only RAW HW Probe exported \\DATA\\RAWPROBE.TXT");
    {
        char rpath[512];
        snprintf(rpath, sizeof(rpath), "%s/DATA/RAWPROBE.TXT", sd_dir);
        FILE *rf = fopen(rpath, "rb");
        char rbuf[8192];
        size_t rn = rf ? fread(rbuf, 1, sizeof(rbuf) - 1, rf) : 0;
        if (rf) fclose(rf);
        rbuf[rn] = '\0';
        CHECK(rn > 1024 && strstr(rbuf, "SCHEMA=rawprobe-v1") != NULL &&
              strstr(rbuf, "TOP SENTOP") != NULL && strstr(rbuf, "TOP SRO0_TOP") != NULL &&
              strstr(rbuf, "TOP B2B0_TOP") != NULL && strstr(rbuf, "PWCH SRO0_PWCH0") != NULL,
              "RAW LAB: RAWPROBE.TXT contains SENTOP, SRO0_TOP, B2B0_TOP, and SRO0_PWCH0");
    }
    tap_btn(LBTN_SET);  /* Row 5 SET: SD Multi-Chunk Write Benchmark */
    const lantern_sd_bench_result_t *sb = mod_workbench_last_sd_bench();
    CHECK(sb != NULL && sb->total_bytes == 4U * 65536U && sb->best_chunk_kib >= 64U &&
          sb->sustained_64m_mbps_x10 > 0U && sb->sustained_tail_mbps_x10 > 0U &&
          strstr(sb->out_path, "SDBENCH.TXT") != NULL,
          "RAW LAB: Gate G3 Multi-Chunk & 64M Sustained SD Write Bench exported \\DATA\\SDBENCH.TXT");

    /* Linux image dump: a fake RAM span with the four headers where the camera keeps them. */
    {
        const size_t span = 0x3580000U;              /* 0x1_0018_0000 .. 0x1_0370_0000 */
        uint8_t *img = (uint8_t *)malloc(span);
        CHECK(img != NULL, "LINUX DUMP: test image allocated");
        if (img) {
            for (size_t i = 0; i < span; i++) img[i] = (uint8_t)((i * 2654435761U) >> 13);
            img[0x80000] = 0x1F; img[0x80001] = 0x8B;                   /* Image.gz */
            uint8_t *dtb = img + 0x1110000;                              /* 0x1_0129_0000 */
            dtb[0] = 0xD0; dtb[1] = 0x0D; dtb[2] = 0xFE; dtb[3] = 0xED;
            dtb[4] = 0; dtb[5] = 0; dtb[6] = 0x67; dtb[7] = 0x14;       /* totalsize 26,388 */
            uint8_t *r1 = img + 0x1120000, *r2 = img + 0x1520000;        /* slram0 / slram1 */
            memcpy(r1, "hsqs", 4); memset(r1 + 0x28, 0, 8); r1[0x28] = 0x23; r1[0x29] = 0x51;
            memcpy(r2, "hsqs", 4); memset(r2 + 0x28, 0, 8);
            r2[0x28] = 0x56; r2[0x29] = 0x34; r2[0x2A] = 0x12;           /* 0x123456 -> 0x124000 */
            kern_inst_linux_dump_set_test_image(img, span);

            lantern_linux_dump_result_t ld;
            memset(&ld, 0, sizeof(ld));
            size_t last_done = 0;
            int lrc = kern_inst_linux_dump(&ld, NULL, &last_done);
            CHECK(lrc == 0 && ld.regions_ok == 4U && ld.regions_changed == 0U &&
                  ld.total_bytes == 0x1110000U + 0x6714U + 0x6000U + 0x124000U &&
                  strstr(ld.out_path, "LXDUMP.TXT") != NULL && strstr(ld.detail, "OK 4/4") != NULL,
                  "LINUX DUMP: kernel, DTB, rootfs1 and rootfs2 written with the sizes from their headers");

            char lp[512];
            snprintf(lp, sizeof(lp), "%s/DATA/LXRFS2.BIN", sd_dir);
            FILE *lf = fopen(lp, "rb");
            uint8_t *back = (uint8_t *)malloc(0x124000U);
            size_t got = (lf && back) ? fread(back, 1, 0x124000U, lf) : 0;
            if (lf) fclose(lf);
            CHECK(got == 0x124000U && memcmp(back, r2, 0x124000U) == 0,
                  "LINUX DUMP: LXRFS2.BIN is byte-identical to the RAM span");
            free(back);

            snprintf(lp, sizeof(lp), "%s/DATA/LXDUMP.TXT", sd_dir);
            lf = fopen(lp, "rb");
            char man[2048];
            size_t mn = lf ? fread(man, 1, sizeof(man) - 1, lf) : 0;
            if (lf) fclose(lf);
            man[mn] = '\0';
            CHECK(strstr(man, "SCHEMA=lxdump-v1") && strstr(man, "REGION kernel") &&
                  strstr(man, "gzip@0x80000") && strstr(man, "0x4016a0000") &&
                  strstr(man, "REGIONS_OK=4/4") && strstr(man, "# END_LXDUMP"),
                  "LINUX DUMP: manifest lists every region with PA, header check and totals");

            dtb[0] = 0x00;                               /* a missing DTB is skipped, not guessed */
            memset(&ld, 0, sizeof(ld));
            lrc = kern_inst_linux_dump(&ld, NULL, NULL);
            CHECK(lrc != 0 && ld.regions_ok == 3U && strstr(ld.detail, "FAIL 3/4") != NULL,
                  "LINUX DUMP: a region without its header is skipped and reported");
            kern_inst_linux_dump_set_test_image(NULL, 0);
            free(img);
        }
    }

    /* Memory snapshot (ISO probe): two regions, one starting inside a page, one unreadable page. */
    {
        const uint64_t va0 = 0x110000000ULL;
        const size_t   ilen = 0x60000U;
        uint8_t *img = (uint8_t *)malloc(ilen);
        CHECK(img != NULL, "MEM SNAP: test image allocated");
        if (img) {
            for (size_t i = 0; i < ilen; i++) img[i] = (uint8_t)((i * 2246822519U) >> 11);
            static const lantern_memsnap_region_t regs[2] = {
                { "data", 0x110000280ULL, 0x00021000U },   /* starts and ends inside pages */
                { "heap", 0x110040000ULL, 0x00010000U },
            };
            const uint64_t hole = 0x110044000ULL;          /* page 4 of "heap" reads as unmapped */
            kern_inst_memsnap_set_test(regs, 2, img, va0, ilen, hole);
            lantern_memsnap_result_t ms;
            memset(&ms, 0, sizeof(ms));
            size_t last = 0;
            int mrc = kern_inst_memsnap(640U, &ms, NULL, &last);
            CHECK(mrc == 0 && ms.index == 0U && ms.iso_label == 640U && ms.zero_pages == 1U &&
                  ms.total_bytes == 0x31000U && strstr(ms.detail, "OK MEMSN00 ISO 640") != NULL,
                  "MEM SNAP: MEMSN00 written, labelled ISO 640, one unreadable page");

            char mp[512];
            snprintf(mp, sizeof(mp), "%s/DATA/MEMSN00.BIN", sd_dir);
            FILE *mf = fopen(mp, "rb");
            uint8_t *back = (uint8_t *)malloc(0x31000U);
            size_t got = (mf && back) ? fread(back, 1, 0x31000U, mf) : 0;
            if (mf) fclose(mf);
            bool same = got == 0x31000U && back &&
                        memcmp(back, img + 0x280U, 0x21000U) == 0 &&
                        memcmp(back + 0x21000U, img + 0x40000U, 0x4000U) == 0 &&
                        memcmp(back + 0x25000U + 0x1000U, img + 0x45000U, 0xB000U) == 0;
            bool zeros = got == 0x31000U && back;
            for (size_t i = 0; zeros && i < 0x1000U; i++) zeros = back[0x25000U + i] == 0;
            CHECK(same && zeros, "MEM SNAP: regions copied byte-identical, the unreadable page as zeros");
            free(back);

            snprintf(mp, sizeof(mp), "%s/DATA/MEMSN00.TXT", sd_dir);
            mf = fopen(mp, "rb");
            char man[2048];
            size_t mn = mf ? fread(man, 1, sizeof(man) - 1, mf) : 0;
            if (mf) fclose(mf);
            man[mn] = '\0';
            CHECK(strstr(man, "SCHEMA=memsnap-v1") && strstr(man, "ISO=640") &&
                  strstr(man, "REGION data 0x110000280 0 135168 0") &&
                  strstr(man, "REGION heap 0x110040000 135168 65536 1") &&
                  strstr(man, "STATUS=OK") && strstr(man, "# END_MEMSNAP"),
                  "MEM SNAP: manifest lists each region's VA, file offset, size and zero pages");

            memset(&ms, 0, sizeof(ms));
            mrc = kern_inst_memsnap(4000U, &ms, NULL, NULL);
            CHECK(mrc == 0 && ms.index == 1U && strstr(ms.detail, "MEMSN01 ISO 4000") != NULL,
                  "MEM SNAP: the next snapshot takes the next free number");
            kern_inst_memsnap_set_test(NULL, 0, NULL, 0, 0, 0);
            free(img);
        }
    }

    /* Camera ISO from the RTOS exposure state: three copies and the 1/6-stop index must agree. */
    {
        const uint64_t cva = 0x115CA5000ULL;
        uint8_t *cimg = (uint8_t *)calloc(1, 0x7000U);
        CHECK(cimg != NULL, "CAMERA ISO: test image allocated");
        if (cimg) {
            #define CAM_PUT(va, v) do { uint32_t t_ = (v); memcpy(cimg + ((va) - cva), &t_, 4); } while (0)
            kern_inst_memsnap_set_test(NULL, 0, cimg, cva, 0x7000U, 0);
            CHECK(kern_inst_camera_iso() == 0U, "CAMERA ISO: all zero is not an ISO");
            CAM_PUT(0x115CA5EACULL, 4000U); CAM_PUT(0x115CA5EB0ULL, 4000U);
            CAM_PUT(0x115CAB704ULL, 4000U); CAM_PUT(0x115CA5EC0ULL, 40U);
            CHECK(kern_inst_camera_iso() == 4000U, "CAMERA ISO: 4000 read from the exposure state");
            CAM_PUT(0x115CA5EACULL, 640U); CAM_PUT(0x115CA5EB0ULL, 640U);
            CAM_PUT(0x115CAB704ULL, 640U); CAM_PUT(0x115CA5EC0ULL, 24U);
            CHECK(kern_inst_camera_iso() == 640U, "CAMERA ISO: 640 read from the exposure state");
            CAM_PUT(0x115CAB704ULL, 800U);
            CHECK(kern_inst_camera_iso() == 0U, "CAMERA ISO: copies that disagree are not trusted");
            CAM_PUT(0x115CAB704ULL, 640U); CAM_PUT(0x115CA5EC0ULL, 26U);
            CHECK(kern_inst_camera_iso() == 0U, "CAMERA ISO: an index that disagrees is not trusted");
            CAM_PUT(0x115CA5EACULL, 700U); CAM_PUT(0x115CA5EB0ULL, 700U);
            CAM_PUT(0x115CAB704ULL, 700U); CAM_PUT(0x115CA5EC0ULL, 24U);
            CHECK(kern_inst_camera_iso() == 0U, "CAMERA ISO: a value off the 1/3-stop series is not trusted");
            kern_inst_memsnap_set_test(NULL, 0, NULL, 0, 0, 0);
            CHECK(kern_inst_camera_iso() == 0U, "CAMERA ISO: unreadable memory gives 0");
            #undef CAM_PUT
            free(cimg);
        }
    }

    /* Set SRO0_PWCH0/1 idle (trg=2, paen=0) and run Row 4: Gate G2 1-Frame Parallel Bayer Tap */
    host_hal_set_mmio(S5II_IMPRO_SRO0_PWCH0_BASE + 0x00UL, 2U);
    host_hal_set_mmio(S5II_IMPRO_SRO0_PWCH0_BASE + 0x04UL, 0U);
    host_hal_set_mmio(S5II_IMPRO_SRO0_PWCH0_BASE + 0x100UL + 0x00UL, 2U);
    host_hal_set_mmio(S5II_IMPRO_SRO0_PWCH0_BASE + 0x100UL + 0x04UL, 0U);
    host_hal_set_mmio(S5II_IMPRO_B2B0_P2M0_BASE  + 0x58UL, 672U);
    host_hal_set_mmio(S5II_IMPRO_B2B0_P2M0_BASE  + 0x5CUL, 2008U);
    host_hal_set_mmio(S5II_IMPRO_B2B0_PWCH0_BASE + 0x80UL, 9216U);
    tap_btn(LBTN_UP);   /* Row 4: 1-Frame Parallel Bayer Tap */
    tap_btn(LBTN_SET);
    const lantern_raw_tap_result_t *rt = mod_workbench_last_raw_tap();
    CHECK(rt != NULL && rt->captured == 1U && rt->source == 1U && rt->non_sentinel_bytes > 0U &&
          lantern_mmio_read32(S5II_IMPRO_SRO0_PWCH0_BASE + 0x00UL) == 2U &&
          lantern_mmio_read32(S5II_IMPRO_SRO0_PWCH0_BASE + 0x04UL) == 0U &&
          strstr(rt->out_path, "RAWTEST.BIN") != NULL,
          "RAW LAB: Gate G2 1-Frame Parallel Bayer Tap captured & restored SRO0_PWCH0 cleanly");

    /* Direct RAW Codec round-trip across ALL 5 codecs (RAW16, RAW12P, LOSSLESS12, LOG8, LOG9) */
    {
        s5rv_codec_init();
        const uint32_t tw = 128U, th = 32U;
        uint16_t src[128 * 32], dec[128 * 32];
        uint8_t  enc[128 * 32 * 2 + 4096];
        for (uint32_t y = 0; y < th; y++) {
            for (uint32_t x = 0; x < tw; x++) {
                uint32_t v = 512U + ((x * 31U + y * 47U) & 0x0FFFU) * 14U;
                if (v > 65535U) v = 65535U;
                src[y * tw + x] = (uint16_t)v;
            }
        }
        bool all_codec_ok = true;
        for (int c = 0; c < S5RV_CODEC_COUNT; c++) {
            const void *in_ptr = src;
            uint32_t in_stride = tw * 2U;
            uint8_t hw12_in[(128 * 32 * 3) / 2];
            if (c == S5RV_CODEC_HW12P) {
                /* Pack src>>4 into standard LE 12-bit packed (exact SRO0 P2MCTL=0x200 hardware format) */
                uint8_t *d = hw12_in;
                for (size_t i = 0; i < tw * th; i += 2U) {
                    uint32_t a = src[i] >> 4, b = src[i + 1U] >> 4;
                    d[0] = (uint8_t)(a & 0xFFU);
                    d[1] = (uint8_t)(((a >> 8) & 0x0FU) | ((b & 0x0FU) << 4));
                    d[2] = (uint8_t)((b >> 4) & 0xFFU);
                    d += 3U;
                }
                in_ptr = hw12_in;
                in_stride = (tw * 3U) / 2U;
            }
            size_t elen = s5rv_codec_encode((s5rv_codec_t)c, (const uint16_t *)in_ptr, tw, th, in_stride, enc, sizeof(enc));
            if (elen == 0U || elen > s5rv_codec_bound((s5rv_codec_t)c, tw, th)) all_codec_ok = false;
            if (s5rv_codec_decode((s5rv_codec_t)c, enc, elen, dec, tw, th) != 0) all_codec_ok = false;
            if (c == S5RV_CODEC_RAW16) {
                if (memcmp(src, dec, sizeof(src)) != 0) all_codec_ok = false;
            } else if (c == S5RV_CODEC_RAW12P || c == S5RV_CODEC_LOSSLESS12 || c == S5RV_CODEC_HW12P) {
                for (size_t i = 0; i < tw * th; i++) {
                    if ((dec[i] >> 4) != (src[i] >> 4)) { all_codec_ok = false; break; }
                }
            }
        }
        CHECK(all_codec_ok, "S5RV Codec: all 9 codecs (RAW16/12P/LOSSLESS12/LOG8/9/8RAW/HW12P/LOG7_5:1/LOG6_6:1) round-trip cleanly");
    }

    /* Cross-block DPCM (S5RV_FLAG_DPCM_XBLK) and row-band encoding */
    {
        const uint32_t tw = 200U, th = 24U;  /* 200 = 12 full blocks + an 8-pixel tail */
        static uint16_t src[200 * 24], d_old[200 * 24], d_new[200 * 24];
        static uint8_t e_old[200 * 24 * 2 + 4096], e_new[200 * 24 * 2 + 4096], e_band[200 * 24 * 2 + 4096];
        uint32_t lcg = 12345U;
        for (uint32_t y = 0; y < th; y++) {
            for (uint32_t x = 0; x < tw; x++) {
                lcg = lcg * 1103515245U + 12345U;
                int32_t noise = (int32_t)((lcg >> 16) % 97U) - 48;          /* sensor-like noise */
                int32_t v = 512 + (int32_t)(x * 40U + y * 90U) + noise * 4;  /* smooth gradient */
                if (y == 10U && x > 100U) v = 60000;                          /* a hard edge, escapes */
                if (v < 0) v = 0;
                if (v > 65535) v = 65535;
                src[y * tw + x] = (uint16_t)v;
            }
        }
        static const s5rv_codec_t dc[5] = { S5RV_CODEC_LOSSLESS12, S5RV_CODEC_LOG9_DPCM, S5RV_CODEC_LOG8_DPCM,
                                            S5RV_CODEC_LOG7_DPCM, S5RV_CODEC_LOG6_DPCM };
        bool same_pixels = true, smaller = true, bands_equal = true, bad_rejected = true;
        for (int i = 0; i < 5; i++) {
            size_t lo = s5rv_codec_encode(dc[i], src, tw, th, tw * 2U, e_old, sizeof(e_old));
            size_t ln = s5rv_codec_encode_rows(dc[i], S5RV_FLAG_DPCM_XBLK, src, tw, 0U, th, tw * 2U,
                                               e_new, sizeof(e_new), NULL, false);
            if (lo == 0U || ln == 0U) { same_pixels = false; continue; }
            if (ln >= lo) smaller = false;
            if (s5rv_codec_decode(dc[i], e_old, lo, d_old, tw, th) != 0 ||
                s5rv_codec_decode_ex(dc[i], S5RV_FLAG_DPCM_XBLK, e_new, ln, d_new, tw, th) != 0 ||
                memcmp(d_old, d_new, sizeof(d_old)) != 0) same_pixels = false;
            /* the new stream must not decode as the old format */
            if (s5rv_codec_decode(dc[i], e_new, ln, d_old, tw, th) == 0 && memcmp(d_old, d_new, sizeof(d_old)) == 0)
                bad_rejected = false;
            /* three bands laid out at row_bound strides, then packed, equal the one-pass stream */
            size_t rb = s5rv_codec_row_bound(dc[i], tw);
            uint32_t cuts[4] = { 0U, 8U, 16U, th };
            size_t pos = 0;
            for (int b = 0; b < 3; b++) {
                size_t n = s5rv_codec_encode_rows(dc[i], S5RV_FLAG_DPCM_XBLK, src, tw, cuts[b], cuts[b + 1],
                                                  tw * 2U, e_band + (size_t)cuts[b] * rb,
                                                  (size_t)(cuts[b + 1] - cuts[b]) * rb, NULL, false);
                if (n == 0U) { bands_equal = false; break; }
                memmove(e_band + pos, e_band + (size_t)cuts[b] * rb, n);
                pos += n;
            }
            if (pos != ln || memcmp(e_band, e_new, ln) != 0) bands_equal = false;
        }
        CHECK(same_pixels, "S5RV Codec: cross-block DPCM decodes to the same pixels as the old format (5 codecs)");
        CHECK(smaller, "S5RV Codec: cross-block DPCM is smaller than per-block literals on every codec");
        CHECK(bands_equal, "S5RV Codec: 3 row bands packed together equal the one-pass encode byte for byte");
        CHECK(bad_rejected, "S5RV Codec: a cross-block stream is not mistaken for the old format");
    }

    /* Hardware P2M 12-bit/8-bit Packing Probe + Multi-frame BURST & STREAM S5RV Recorder */
    {
        /* Simulate PWF=1 on both SRO0_PWCH0 and SRO0_PWCH1 */
        host_hal_set_mmio(S5II_IMPRO_SRO0_PWCH0_BASE + 0x20UL, 1U);
        host_hal_set_mmio(S5II_IMPRO_SRO0_PWCH0_BASE + 0x100UL + 0x20UL, 1U);
        host_hal_set_mmio(S5II_IMPRO_SRO0_PWCH0_BASE + 0x24UL, 0U);
        host_hal_set_mmio(S5II_IMPRO_SRO0_PWCH0_BASE + 0x100UL + 0x24UL, 0U);

        lantern_raw_fmt_result_t fr;
        int frc = kern_raw_fmt_probe(&fr);
        CHECK(frc == 0 && fr.pass_mask == 0x0FU &&
              lantern_mmio_read32(S5II_IMPRO_SRO0_PWCH0_BASE + 0x00UL) == 2U &&
              strstr(fr.out_path, "RAWFMT.TXT") != NULL,
              "RAW LAB: SRO0_P2M 12-bit/8-bit hardware packing probe passed & restored cleanly");

        lantern_raw_rec_cfg_t bcfg = { S5RV_CODEC_LOSSLESS12, S5RV_CROP_FULL, S5RV_REC_BURST, 1U, 4U };
        lantern_raw_rec_result_t bres;
        int brc = kern_raw_record(&bcfg, &bres, NULL, NULL);
        CHECK(brc == 0 && bres.frames_recorded == 4U && bres.stop_reason == 0U &&
              strstr(bres.clip_path, "RAW000.BIN") != NULL &&
              lantern_mmio_read32(S5II_IMPRO_SRO0_PWCH0_BASE + 0x00UL) == 2U,
              "RAW LAB: BURST recorder captured 4 LOSSLESS12 frames -> RAW000.BIN & restored SRO0");
        CHECK(bres.frames_dropped == 0U, "RAW LAB: a burst that keeps up reports no dropped frames");

        lantern_raw_rec_cfg_t scfg = { S5RV_CODEC_LOG8_DPCM, S5RV_CROP_239, S5RV_REC_STREAM, 0U, 6U, 0ULL, 1U };
        lantern_raw_rec_result_t sres;
        int src_rc = kern_raw_record(&scfg, &sres, NULL, NULL);
        CHECK(src_rc == 0 && sres.frames_recorded == 6U && sres.stop_reason == 0U &&
              sres.sensor_hz_x100 >= 2300U && sres.fps_num == 24U && sres.fps_den == 1U &&
              sres.segments_written == 1U &&
              sres.audio_enabled == 1U && sres.audio_bytes == 6U * 4096U &&
              sres.audio_cb_hits == 6U && sres.wav_path[0] == '\0' &&
              strstr(sres.clip_path, "RAW001.BIN") != NULL &&
              lantern_mmio_read32(S5II_IMPRO_SRO0_PWCH0_BASE + 0x00UL) == 2U,
              "RAW LAB: STREAM recorder captured 6 LOG8_DPCM frames + 48kHz audio in the clip -> RAW001.BIN");
        CHECK(sres.frames_dropped == 0U, "RAW LAB: a take that keeps up reports no dropped frames");
        /* One 100 ms stall in the loop (a HUD redraw that ran long): the sensor frames that went by
         * meanwhile are missing from the clip and count as dropped, and the TXT says so too */
        lantern_raw_rec_cfg_t lcfg = { S5RV_CODEC_LOG8_DPCM, S5RV_CROP_239, S5RV_REC_STREAM, 0U, 12U };
        lantern_raw_rec_result_t lres;
        uint32_t stalls = 0U;
        int lrc = kern_raw_record(&lcfg, &lres, host_raw_stall_once, &stalls);
        char ltxt[256];
        snprintf(ltxt, sizeof(ltxt), "%s/%s", sd_dir, lres.txt_path[0] == '\\' ? lres.txt_path + 1 : lres.txt_path);
        for (char *c = ltxt; *c; c++) if (*c == '\\') *c = '/';
        char *lbody = host_read_text(ltxt);
        CHECK(lrc == 0 && stalls >= 1U && lres.frames_recorded == 12U && lres.frames_dropped == 2U &&
              lbody && strstr(lbody, "\nDROPPED=2\n") && strstr(lbody, "\nFRAME_TIMEOUTS=0\n"),
              "RAW LAB: frames the sensor sent while the loop was busy count as dropped (TXT DROPPED=2)");
        free(lbody);

        /* Walk RAW001.BIN: every chunk is a frame or an S5AU audio chunk with a valid
         * header CRC, the audio samples are contiguous and add up to what was captured. */
        {
            static uint8_t clip[4U * 1048576U];
            size_t got = 0;
            int rrc = host_hal_file_read("\\DATA\\RAW001.BIN", clip, sizeof(clip), &got);
            const s5rv_file_hdr_t *fh = (const s5rv_file_hdr_t *)clip;
            bool walk_ok = rrc == 0 && got > sizeof(*fh) && fh->magic == S5RV_FILE_MAGIC &&
                           (fh->flags & S5RV_FLAG_AUDIO_CHUNKS) != 0U;
            size_t pos = sizeof(*fh);
            uint32_t nfr = 0, nau = 0, next_sample = 0, pcm = 0;
            bool footer = false, frames_decode = (fh->flags & S5RV_FLAG_DPCM_XBLK) != 0U;
            static uint16_t fpix[2U * 1048576U];
            while (walk_ok && pos + 32U <= got && !footer) {
                uint32_t magic;
                memcpy(&magic, clip + pos, 4);
                if (magic == S5RV_FRAME_MAGIC) {
                    s5rv_frame_hdr_t h;
                    memcpy(&h, clip + pos, sizeof(h));
                    if ((size_t)fh->width * fh->height > sizeof(fpix) / 2U ||
                        s5rv_codec_decode_ex((s5rv_codec_t)fh->codec_id, fh->flags, clip + pos + sizeof(h),
                                             h.payload_bytes, fpix, fh->width, fh->height) != 0)
                        frames_decode = false;
                    pos += sizeof(h) + h.payload_bytes;
                    nfr++;
                } else if (magic == S5RV_AUDIO_MAGIC) {
                    s5rv_audio_hdr_t a;
                    memcpy(&a, clip + pos, sizeof(a));
                    walk_ok = a.header_crc32 == s5rv_crc32(&a, offsetof(s5rv_audio_hdr_t, header_crc32)) &&
                              a.first_sample == next_sample && (a.payload_bytes % 4U) == 0U &&
                              a.block_frames == 1024U && a.start_ticks != 0ULL;
                    next_sample += a.payload_bytes / 4U;
                    pcm += a.payload_bytes;
                    pos += sizeof(a) + a.payload_bytes;
                    nau++;
                } else {
                    footer = magic == S5RV_END_MAGIC;
                    walk_ok = footer;
                }
            }
            CHECK(walk_ok && footer && nfr == 6U && nau >= 1U && pcm == 6U * 4096U,
                  "RAW LAB: RAW001.BIN interleaves frames and CRC-checked S5AU audio chunks, samples contiguous");
            CHECK(frames_decode, "RAW LAB: STREAM frames are cross-block DPCM, band-encoded, and decode cleanly");
        }

        /* S5RAW 2 codec suite: LOSSLESS10 (10-bit bit-exact), S5R2_LL12 (12-bit bit-exact),
         * noise-matched S5R2_HQ/STD/CMP/V30, 3-band equivalence, raw-slice escape, truncation safety,
         * and full STREAM recording in LOSSLESS10 + S5R2_STD smooth AUTO! */
        {
            const uint32_t W = 256U, H = 132U;
            static uint16_t s5_src[256U * 132U];
            static uint16_t s5_dec[256U * 132U];
            static uint8_t  s5_enc[256U * 132U * 3U];
            static uint8_t  s5_band[256U * 132U * 3U];
            uint32_t rng = 0x12345678U;
            for (uint32_t y = 0; y < H; y++) {
                for (uint32_t x = 0; x < W; x++) {
                    rng = rng * 1664525U + 1013904223U;
                    uint32_t base = 512U + ((x * 200U + y * 120U) & 0xEFFFU);
                    int32_t noise = (int32_t)((rng >> 24) & 31U) - 16;
                    int32_t val = (int32_t)base + noise;
                    if (val < 0) val = 0;
                    if (val > 65535) val = 65535;
                    s5_src[y * W + x] = (uint16_t)val;
                }
            }

            /* 1) Bit-exact 10-bit LOSSLESS10 */
            s5rv_exposure_stats_t st10;
            size_t n10 = s5rv_codec_encode_ex(S5RV_CODEC_LOSSLESS10, s5_src, W, H, W * 2U, s5_enc, sizeof(s5_enc), &st10);
            int rc10 = s5rv_codec_decode_ex(S5RV_CODEC_LOSSLESS10, 0U, s5_enc, n10, s5_dec, W, H);
            bool exact10 = (n10 > 0U && n10 < (size_t)W * H * 2U && rc10 == 0);
            for (size_t i = 0; exact10 && i < (size_t)W * H; i++) {
                if (s5_dec[i] != (uint16_t)((s5_src[i] >> 6) << 6)) exact10 = false;
            }
            CHECK(exact10 && st10.sample_count > 0U, "S5RAW2: LOSSLESS10 10-bit compressed RAW round-trips bit-exact with fused stats");

            /* 2) Bit-exact 12-bit S5R2_LL12 + 3-band parallel equivalence */
            size_t n12 = s5rv_codec_encode_ex(S5RV_CODEC_S5R2_LL12, s5_src, W, H, W * 2U, s5_enc, sizeof(s5_enc), NULL);
            int rc12 = s5rv_codec_decode_ex(S5RV_CODEC_S5R2_LL12, 0U, s5_enc, n12, s5_dec, W, H);
            bool exact12 = (n12 > 0U && rc12 == 0);
            for (size_t i = 0; exact12 && i < (size_t)W * H; i++) {
                if (s5_dec[i] != (uint16_t)((s5_src[i] >> 4) << 4)) exact12 = false;
            }
            size_t bpos = 0U;
            for (uint32_t b = 0; b < 3U; b++) {
                uint32_t y0 = (uint32_t)(((uint64_t)H * b / 3U) & ~1ULL);
                uint32_t y1 = (b == 2U) ? H : (uint32_t)(((uint64_t)H * (b + 1U) / 3U) & ~1ULL);
                size_t bn = s5rv_codec_encode_rows(S5RV_CODEC_S5R2_LL12, 0U, s5_src, W, y0, y1, W * 2U,
                                                   s5_band + bpos, sizeof(s5_band) - bpos, NULL, false);
                if (bn == 0U) exact12 = false;
                bpos += bn;
            }
            int rc12_b = s5rv_codec_decode_ex(S5RV_CODEC_S5R2_LL12, 0U, s5_band, bpos, s5_dec, W, H);
            for (size_t i = 0; exact12 && i < (size_t)W * H; i++) {
                if (s5_dec[i] != (uint16_t)((s5_src[i] >> 4) << 4)) exact12 = false;
            }
            CHECK(exact12 && rc12_b == 0, "S5RAW2: S5R2_LL12 12-bit lossless + 3-core band encode decode bit-exact");

            /* 3) Noise-matched lossy ratios: HQ (0.75s), STD (1.0s), CMP (1.5s), V30 (2.0s) monotonic sizes */
            static const s5rv_codec_t lcodecs[4] = {
                S5RV_CODEC_S5R2_HQ, S5RV_CODEC_S5R2_STD, S5RV_CODEC_S5R2_CMP, S5RV_CODEC_S5R2_V30
            };
            size_t lsizes[4] = { 0, 0, 0, 0 };
            bool lossy_ok = true;
            for (int ci = 0; ci < 4; ci++) {
                lsizes[ci] = s5rv_codec_encode_ex(lcodecs[ci], s5_src, W, H, W * 2U, s5_enc, sizeof(s5_enc), NULL);
                if (lsizes[ci] == 0U || s5rv_codec_decode_ex(lcodecs[ci], 0U, s5_enc, lsizes[ci], s5_dec, W, H) != 0)
                    lossy_ok = false;
            }
            CHECK(lossy_ok && lsizes[0] >= lsizes[1] && lsizes[1] >= lsizes[2] && lsizes[2] >= lsizes[3],
                  "S5RAW2: Noise-matched HQ/STD/CMP/V30 decode cleanly with monotonic compression ratios");

            /* 4) Truncation rejection & raw-slice fallback on incompressible white noise */
            bool trunc_rej = (s5rv_codec_decode_ex(S5RV_CODEC_LOSSLESS10, 0U, s5_enc, lsizes[3] / 2U, s5_dec, W, H) < 0);
            for (size_t i = 0; i < (size_t)W * H; i++) {
                rng = rng * 1664525U + 1013904223U;
                s5_src[i] = (uint16_t)(rng >> 16);
            }
            size_t n_rnd = s5rv_codec_encode_ex(S5RV_CODEC_LOSSLESS10, s5_src, W, H, W * 2U, s5_enc, sizeof(s5_enc), NULL);
            int rc_rnd = s5rv_codec_decode_ex(S5RV_CODEC_LOSSLESS10, 0U, s5_enc, n_rnd, s5_dec, W, H);
            bool rnd_exact = (n_rnd > 0U && n_rnd <= s5rv_codec_bound(S5RV_CODEC_LOSSLESS10, W, H) && rc_rnd == 0);
            for (size_t i = 0; rnd_exact && i < (size_t)W * H; i++) {
                if (s5_dec[i] != (uint16_t)((s5_src[i] >> 6) << 6)) rnd_exact = false;
            }
            CHECK(trunc_rej && rnd_exact, "S5RAW2: rejects truncated payloads and raw-slice escape preserves random noise bit-exact");

            /* 5) Full STREAM recorder in LOSSLESS10 (FULL OG) and S5R2_STD smooth AUTO */
            lantern_raw_rec_cfg_t c10 = { S5RV_CODEC_LOSSLESS10, S5RV_CROP_FULL, S5RV_REC_STREAM, 0U, 3U, 0ULL, 1U, 0U };
            lantern_raw_rec_result_t r10;
            CHECK(kern_raw_record(&c10, &r10, NULL, NULL) == 0 && r10.frames_recorded == 3U,
                  "S5RAW2: STREAM recorder captured 3 LOSSLESS10 Open Gate frames cleanly");
            lantern_raw_rec_cfg_t ca = { S5RV_CODEC_S5R2_STD, S5RV_CROP_FULL, S5RV_REC_STREAM, 0U, 3U, 0ULL, 1U, 1U };
            lantern_raw_rec_result_t ra;
            CHECK(kern_raw_record(&ca, &ra, NULL, NULL) == 0 && ra.frames_recorded == 3U,
                  "S5RAW2: STREAM recorder captured 3 S5R2_STD smooth-AUTO Open Gate frames cleanly");

            /* 12-bit lossless AUTO: lossless while the card keeps up (the host card always does),
             * each frame tagged with its codec, BRICE2 rows starting on the LEFT predictor. */
            lantern_raw_rec_cfg_t cl = { S5RV_CODEC_S5R2_LL12, S5RV_CROP_239, S5RV_REC_STREAM, 0U, 4U, 0ULL, 0U, 1U };
            lantern_raw_rec_result_t rl;
            CHECK(kern_raw_record(&cl, &rl, NULL, NULL) == 0 && rl.frames_recorded == 4U,
                  "S5RAW2: STREAM recorder captured 4 frames in 12-bit lossless AUTO");
            {
                char tpath[64];
                snprintf(tpath, sizeof(tpath), "%s", rl.clip_path);
                char *dot = strrchr(tpath, '.');
                if (dot) strcpy(dot, ".TXT");
                static char txt[8192];
                size_t tn = 0;
                int trc = host_hal_file_read(tpath, txt, sizeof(txt) - 1U, &tn);
                txt[trc == 0 ? tn : 0] = '\0';
                unsigned med = 0, avg = 0, left = 99;
                const char *pm = strstr(txt, "PRED_FRAMES_MED="), *pa = strstr(txt, "PRED_FRAMES_AVG="),
                           *pl = strstr(txt, "PRED_FRAMES_LEFT=");
                if (pm && pa && pl) {
                    med = (unsigned)strtoul(pm + 16, NULL, 10);
                    avg = (unsigned)strtoul(pa + 16, NULL, 10);
                    left = (unsigned)strtoul(pl + 17, NULL, 10);
                }
                CHECK(strstr(txt, "CODEC=S5R2_LL12") != NULL && strstr(txt, "LOSSLESS_FRAMES=4\n") != NULL &&
                      strstr(txt, "S5R2_K_MAX=") == NULL && med + avg + left == 4U && left >= 1U,
                      "S5RAW2: lossless AUTO TXT counts 4 lossless frames, no lossy k, predictor frames add up");

                size_t cap = 32U * 1048576U, got = 0;
                uint8_t *clip = (uint8_t *)malloc(cap);
                bool tagged = clip && host_hal_file_read(rl.clip_path, clip, cap, &got) == 0;
                const s5rv_file_hdr_t *fh = (const s5rv_file_hdr_t *)clip;
                uint32_t nfr = 0;
                if (tagged) tagged = got > sizeof(*fh) && fh->magic == S5RV_FILE_MAGIC &&
                                     fh->codec_id == S5RV_CODEC_S5R2_LL12;
                size_t pos = tagged ? sizeof(*fh) : got;
                while (tagged && pos + 32U <= got) {
                    uint32_t magic;
                    memcpy(&magic, clip + pos, 4);
                    if (magic == S5RV_FRAME_MAGIC) {
                        s5rv_frame_hdr_t h;
                        memcpy(&h, clip + pos, sizeof(h));
                        tagged = ((h.flags >> S5RV_FRAME_CODEC_SHIFT) & 0xFU) == S5RV_CODEC_S5R2_LL12 + 1U;
                        pos += sizeof(h) + h.payload_bytes;
                        nfr++;
                    } else if (magic == S5RV_AUDIO_MAGIC) {
                        s5rv_audio_hdr_t ah;
                        memcpy(&ah, clip + pos, sizeof(ah));
                        pos += sizeof(ah) + ah.payload_bytes;
                    } else {
                        break;
                    }
                }
                CHECK(tagged && nfr == 4U, "S5RAW2: lossless AUTO frames carry the LL12 codec tag (Studio reads it per frame)");
                free(clip);
            }
        }

        /* Seamless automatic segment splitting + read-only Audio-In probe */
        lantern_raw_rec_cfg_t split_cfg = { S5RV_CODEC_RAW16, S5RV_CROP_FULL, S5RV_REC_STREAM, 0U, 6U, 20000ULL };
        lantern_raw_rec_result_t split_res;
        int sp_rc = kern_raw_record(&split_cfg, &split_res, NULL, NULL);
        CHECK(sp_rc == 0 && split_res.frames_recorded == 6U && split_res.segments_written >= 2U,
              "RAW LAB: STREAM auto-split seamlessly rolled over across multiple valid segments");

        char aud_det[96];
        int arc = kern_raw_audio_in_probe(aud_det, sizeof(aud_det));
        CHECK(arc == 0 && strstr(aud_det, "AUDIN.TXT") != NULL,
              "RAW LAB: Read-only CS47L35 Audio-In hardware probe exported \\DATA\\AUDIN.TXT");
    }
    tap_btn(LBTN_RIGHT); /* restore Workbench to Tab 0 */

    kern_input_inject(LBTN_HOME_CHORD, true);
    kern_step_once();
    CHECK(kern_module_status(0) == MOD_RESULT_READY, "Workbench returned to Home");

    /* ======================================================================
     * STEP 1B: 3rd Analysis Tool — Timing & Capture Inspector (mod 1)
     * ====================================================================== */
    printf("\n--- Step 1B: Timing & Capture Inspector (3rd Module) ---\n");
    CHECK(kern_launch_module(1) == 0, "Inspector launched cleanly via registry");
    CHECK(mod_inspector_samples() >= 1, "Inspector ran initial 24 MHz timing jitter probe");
    tap_btn(LBTN_SET); /* extra timing sample */
    CHECK(mod_inspector_samples() >= 2, "Inspector recorded live 24 MHz timing history");

    tap_btn(LBTN_RIGHT); /* Tab 2: Captures A/B */
    tap_btn(LBTN_SET);   /* Pick A = #1 */
    tap_btn(LBTN_DOWN);
    tap_btn(LBTN_SET);   /* Pick B = #2 -> computes A<->B diff */
    CHECK(mod_inspector_has_diff(), "Inspector computed arbitrary A<->B diff over persistent datasets");

    tap_btn(LBTN_RIGHT); /* Tab 3: Jobs/Health */
    kern_input_inject(LBTN_HOME_CHORD, true);
    kern_step_once();
    CHECK(kern_module_status(1) == MOD_RESULT_READY, "Inspector returned cleanly to Home");

    /* ======================================================================
     * STEP 1C: Settings Module (mod 3) — Live Theme, Vol, GR1, Keymap
     * ====================================================================== */
    printf("\n--- Step 1C: Settings Page ---\n");
    CHECK(kern_launch_module(3) == 0, "Settings launched cleanly");
    /* Camera rows first, look rows next, Doom rows last (Row 0 = Camera OSD,
     * Row 4 = Font, Row 5 = Theme, Row 11 = Doom Volume). */
    tap_btn(LBTN_SET);  /* row 0: Camera OSD -> shown */
    CHECK(!kern_broker_is_gr1_hidden(), "Settings restored GR1 HUD live");
    tap_btn(LBTN_SET);  /* toggle GR1 hidden back */
    CHECK(kern_broker_is_gr1_hidden(), "Settings re-hid GR1 HUD live");
    for (int i = 0; i < 6; i++) tap_btn(LBTN_DOWN); /* row 6: Theme */
    CHECK(kern_get_settings()->theme_id == LTHEME_SLATE_MONO, "Default theme is MONOCHROME (SLATE_MONO)");
    tap_btn(LBTN_RIGHT);/* MONOCHROME -> CRIMSON_DARK */
    CHECK(kern_get_settings()->theme_id == LTHEME_CRIMSON_DARK, "Settings switched theme MONOCHROME -> CRIMSON_DARK");
    for (int i = 0; i < 6; i++) tap_btn(LBTN_DOWN); /* row 11: Doom Volume */
    tap_btn(LBTN_LEFT); /* 6 -> 5 */
    CHECK(kern_get_settings()->speaker_vol == 5, "Settings changed Speaker Volume 6 -> 5");
    tap_btn(LBTN_Q);    /* Q exits Settings back to Home */
    CHECK(kern_module_status(3) == MOD_IDLE, "Settings returned cleanly to Home");

    /* ======================================================================
     * STEP 1D: On-Camera Recipe Runner & Passive Frame Probe (v0.3)
     * ====================================================================== */
    printf("\n--- Step 1D: On-Camera Recipe Runner & Passive Frame Probe ---\n");
    /* Passive frame probe when PWCH0 TRG==0 -> UNAVAILABLE (never starts PWCH!) */
    host_hal_set_mmio(S5II_IMPRO_PWCH0_BASE + 0x00UL, 0x00000000U);
    lantern_frame_probe_t fp_off;
    CHECK(kern_inst_frame_probe(&fp_off) == 1 && fp_off.status == LANTERN_FRAME_UNAVAILABLE,
          "Passive frame_probe returns UNAVAILABLE when PWCH0 TRG==0");
    /* Restore PWCH0 streaming -> CAPTURED + 24 MHz vdtime */
    host_hal_set_mmio(S5II_IMPRO_PWCH0_BASE + 0x00UL, 0x00000001U);
    host_hal_set_mmio(S5II_IMPRO_P2M0_BASE  + 0x58UL, 0x00000020U); /* 32 lines for fast host test */
    host_hal_set_mmio(S5II_IMPRO_PWCH0_BASE + 0x80UL, 0x00000800U); /* 2048 B stride */
    lantern_frame_probe_t fp_on;
    CHECK(kern_inst_frame_probe(&fp_on) == 0 && fp_on.status == LANTERN_FRAME_CAPTURED &&
          fp_on.bytes_copied == 65536U && fp_on.vd_period_us == 16667U,
          "Passive frame_probe captures 1 bounded frame + 24 MHz vdtime when streaming");

    /* Whitelisted recipe execution + reject unknown verb */
    char rsum[512];
    const char *good_rcp =
        "# v0.3 test recipe\n"
        "mark start\n"
        "snap base_rcp\n"
        "wait 5\n"
        "snap foll_rcp\n"
        "diff last\n"
        "frame\n"
        "status\n"
        "export\n";
    CHECK(kern_recipe_run_text(good_rcp, rsum, sizeof(rsum)) == 0 &&
          strstr(rsum, "\"steps_err\":0") != NULL,
          "On-camera recipe runner executed snap/diff/frame/status/export with 0 errors");

    const char *bad_rcp = "poke 0x16005800 0x1\n";
    CHECK(kern_recipe_run_text(bad_rcp, rsum, sizeof(rsum)) != 0 &&
          strstr(rsum, "\"steps_err\":1") != NULL,
          "Recipe runner strictly rejects non-whitelisted write verb 'poke'");

    /* A5/B3: Recipe 'shutdown' defers to session owner (no mid-recipe teardown) */
    CHECK(kern_recipe_run_text("mark pre_sd\nshutdown\n", rsum, sizeof(rsum)) == 0 &&
          !kern_shutdown_requested(),
          "A5/B3: Recipe 'shutdown' defers to session owner without forcing mid-run teardown");

    /* B1: Canonical lightbulb-manifest-v0.4 serializer + parity dump for Python */
    {
        char c_manifest[2048];
        size_t mlen = kern_recipe_format_canonical_manifest(
            c_manifest, sizeof(c_manifest),
            "RUN01", "pwch-diff", "service", "RUN00",
            base_id, foll_id, d1,
            LANTERN_EXPORT_DONE, LANTERN_RES_OK);
        CHECK(mlen > 100 &&
              strstr(c_manifest, "\"schema\": \"lightbulb-manifest-v0.4\"") != NULL &&
              strstr(c_manifest, "\"changed_count\": 3") != NULL &&
              strstr(c_manifest, "\"result_vocab\": \"OK\"") != NULL &&
              strstr(c_manifest, "\"export_state\": \"exported\"") != NULL,
              "B1: Canonical C manifest emits lightbulb-manifest-v0.4 with exact sorted keys");
        if (manifest_out_path && manifest_out_path[0]) {
            FILE *mfp = fopen(manifest_out_path, "wb");
            if (mfp) {
                fwrite(c_manifest, 1, mlen, mfp);
                fclose(mfp);
            }
        }
    }

    /* ======================================================================
     * STEP 1E: ABI, Missing-Service, Degraded & Late-Completion Gates
     * ====================================================================== */
    printf("\n--- Step 1E: ABI, Missing-Service, Degraded & Late-Completion ---\n");
    g_adhoc_starts = 0;
    CHECK(kern_launch_module_adhoc(&g_mod_older_v01, LANTERN_SVC_ALL_KNOWN) == 0 &&
          g_adhoc_starts == 1 &&
          g_adhoc_abi_seen_major == LANTERN_SVC_ABI_MAJOR &&
          g_adhoc_abi_seen_minor == LANTERN_SVC_ABI_MINOR &&
          g_adhoc_struct_sz_seen == (uint32_t)sizeof(lantern_svc_table_t),
          "A1: Older v0.1 module launches cleanly on v0.5 runtime with valid ABI header");

    uint32_t commits_before_reject = kern_disp_commit_count();
    uint32_t starts_before_reject  = g_adhoc_starts;
    CHECK(kern_launch_module_adhoc(&g_mod_future_v09, LANTERN_SVC_ALL_KNOWN) == -38 &&
          g_adhoc_starts == starts_before_reject &&
          kern_disp_commit_count() == commits_before_reject,
          "A1: Future ABI v0.10 module rejected BEFORE start() or display/focus grab");

    CHECK(kern_launch_module_adhoc(&g_mod_missing_svc, LANTERN_SVC_ALL_KNOWN) == -95 &&
          g_adhoc_starts == starts_before_reject &&
          kern_disp_commit_count() == commits_before_reject,
          "A1: Missing required service rejected BEFORE start() or display/focus grab");

    /* A3/A4: Late completion after view exit MUST NOT touch departed-view buffer! */
    uint32_t departed_view_buf = 0xA5A5A5A5U;
    uint32_t gen_before_exit = kern_view_generation();
    uint32_t job_gen_id = 0;
    uint32_t async_jid = kern_inst_submit_async_job(LANTERN_JOB_KIND_REGSNAP, true,
                                                    gen_before_exit, &departed_view_buf, &job_gen_id);
    CHECK(async_jid > 0 && job_gen_id > 0, "A3: Async job allocated with owner_view_gen & generation_id");
    /* Exit a view (increments kern_view_generation without cancelling the job) */
    CHECK(kern_launch_module_adhoc(&g_mod_older_v01, LANTERN_SVC_ALL_KNOWN) == 0 &&
          kern_view_generation() > gen_before_exit,
          "A3: View exit advanced view_generation without cancelling live job");
    /* Now complete the async job AFTER the originating view departed */
    bool delivered = kern_inst_complete_async_job(async_jid, job_gen_id, kern_view_generation(),
                                                  0, LANTERN_RES_OK, "late-capture-done");
    lantern_job_t late_job;
    CHECK(!delivered && departed_view_buf == 0xA5A5A5A5U &&
          kern_inst_job_find(async_jid, &late_job) && late_job.late_completed == 1 &&
          late_job.state == LANTERN_JOB_DONE,
          "A3/A4: Late completion dropped departed-view callback; sentinel 0xA5A5A5A5 untouched");

    /* A2: Module that ignores stop deadline transitions runtime to DEGRADED */
    CHECK(kern_launch_module_adhoc(&g_mod_stuck_degrade, LANTERN_SVC_ALL_KNOWN) == -110 &&
          kern_runtime_is_degraded(),
          "A2: Non-settling module marks runtime DEGRADED");
    CHECK(kern_launch_module(0) == -11,
          "A2: Subsequent module launches refused while runtime DEGRADED");
    kern_runtime_clear_degraded();
    CHECK(!kern_runtime_is_degraded(),
          "A2: Explicit recovery clears DEGRADED state cleanly");

    /* ======================================================================
     * STEP 1F: P0 Streaming/Append File Service & Resumable 63-Chunk Dump
     * ====================================================================== */
    printf("\n--- Step 1F: P0 Streaming File Service & Resumable Dump ---\n");
    {
        /* Session log: the boot opened \DATA\LBLOGn.TXT (n from LBLOG.SEQ) and new
         * lines reach it on a flush, alongside module appends to other files. */
        lantern_log_printf("HOSTTEST: session log marker\n");
        kern_log_flush_sd(true);
        char seq_txt[8] = { 0 }, lpath[32];
        size_t sgot = 0;
        static char logf[65536];
        size_t lgot = 0;
        bool seq_ok = kern_broker_file_read("\\DATA\\LBLOG.SEQ", seq_txt, sizeof(seq_txt) - 1, &sgot) == 0 && sgot > 0;
        snprintf(lpath, sizeof(lpath), "\\DATA\\LBLOG%c.TXT", seq_ok ? seq_txt[0] : '0');
        bool log_ok = seq_ok && kern_broker_file_read(lpath, logf, sizeof(logf) - 1, &lgot) == 0;
        logf[lgot] = '\0';
        CHECK(log_ok && strstr(logf, "session log") && strstr(logf, "HOSTTEST: session log marker") &&
              strstr(logf, "LOG: this session is saved to"),
              "Session log: boot opened \\DATA\\LBLOGn.TXT and flushed new lines to it");
    }
    {
        /* 1) Open-once file_append: 10 appends -> exactly 1 open! */
        host_hal_file_reset_stats();
        for (int i = 0; i < 10; i++) {
            char line[32];
            int n = snprintf(line, sizeof(line), "line=%d\n", i);
            CHECK(kern_broker_file_append("\\DATA\\APPEND.LOG", line, (size_t)n) == 0,
                  i == 0 ? "P0: file_append initial write succeeded" : "P0: file_append subsequent write");
        }
        uint32_t app_opens = host_hal_file_open_count();
        uint32_t app_syncs = host_hal_file_sync_count();
        kern_broker_file_close_all();
        char app_read[512];
        size_t app_got = 0;
        CHECK(app_opens == 1 && app_syncs == 10 &&
              kern_broker_file_read("\\DATA\\APPEND.LOG", app_read, sizeof(app_read) - 1, &app_got) == 0 &&
              app_got > 50 && strstr(app_read, "line=0\n") && strstr(app_read, "line=9\n"),
              "P0: file_append performed 10 synced appends through 1 open-once handle");

        /* 2) Full 63-chunk dump (4 ranges matching exact 249 MiB RTOS chunk topology) */
        static uint8_t s_r0[20 * 4096 - 1024]; /* 20 chunks */
        static uint8_t s_r1[14 * 4096 - 512];  /* 14 chunks */
        static uint8_t s_r2[16 * 4096 + 768];  /* 17 chunks */
        static uint8_t s_r3[12 * 4096];        /* 12 chunks -> total 63 chunks! */
        for (size_t i = 0; i < sizeof(s_r0); i++) s_r0[i] = (uint8_t)((i * 31U + 0x11U) & 0xFFU);
        for (size_t i = 0; i < sizeof(s_r1); i++) s_r1[i] = (uint8_t)((i * 17U + 0x22U) & 0xFFU);
        for (size_t i = 0; i < sizeof(s_r2); i++) s_r2[i] = (uint8_t)((i * 13U + 0x33U) & 0xFFU);
        for (size_t i = 0; i < sizeof(s_r3); i++) s_r3[i] = (uint8_t)((i * 29U + 0x44U) & 0xFFU);

        lantern_dump_range_t synth_ranges[4] = {
            { "program", (uint64_t)(uintptr_t)s_r0, (uint32_t)sizeof(s_r0) },
            { "bss",     (uint64_t)(uintptr_t)s_r1, (uint32_t)sizeof(s_r1) },
            { "heap",    (uint64_t)(uintptr_t)s_r2, (uint32_t)sizeof(s_r2) },
            { "app",     (uint64_t)(uintptr_t)s_r3, (uint32_t)sizeof(s_r3) },
        };
        uint64_t exp_total = (uint64_t)sizeof(s_r0) + sizeof(s_r1) + sizeof(s_r2) + sizeof(s_r3);

        char d_det[256];
        host_hal_file_reset_stats();
        int drc = kern_dump_run_ranges(synth_ranges, 4,
                                       "\\DATA\\RTDMP.TXT", "\\DATA\\DUMP.STATE",
                                       4096U, 0U, d_det, sizeof(d_det));
        uint32_t full_opens  = host_hal_file_open_count();
        uint32_t full_closes = host_hal_file_close_count();
        lantern_status_page_t *stp = kern_host_status_page();
        CHECK(drc == 0 && full_opens == 3 && full_closes == 3,
              "P0: 63-chunk dump completed with 3 file opens/closes total (NOT 63!)");
        CHECK(stp->dump_active == 0 && stp->dump_chunks == 63 &&
              stp->dump_bytes == exp_total && stp->dump_total == exp_total &&
              stp->dump_errors == 0 && stp->dump_eta_ms == 0,
              "P0: Status page reflects completed 63-chunk dump progress");

        char st_buf[512];
        size_t st_got = 0;
        CHECK(kern_broker_file_read("\\DATA\\DUMP.STATE", st_buf, sizeof(st_buf) - 1, &st_got) == 0 &&
              st_got > 0 && strstr(st_buf, "chunk_idx=63") && strstr(st_buf, "complete=1") &&
              strstr(st_buf, "build_sha=" LANTERN_BUILD_SHA),
              "P0: DUMP.STATE recorded run_id, build_sha, chunk_idx=63, complete=1");

        /* 3) Simulated interruption after 20 chunks + automatic resume to chunk 63 */
        char rm_dump[512];
        snprintf(rm_dump, sizeof(rm_dump), "rm -f %s/DATA/RTDMP* %s/DATA/DUMP.STATE", sd_dir, sd_dir);
        (void)system(rm_dump);

        host_hal_file_reset_stats();
        int rc_p1 = kern_dump_run_ranges(synth_ranges, 4,
                                         "\\DATA\\RTDMP.TXT", "\\DATA\\DUMP.STATE",
                                         4096U, 20U, d_det, sizeof(d_det));
        CHECK(rc_p1 == 0 && strstr(d_det, "chunks=20/63") && strstr(d_det, "stopped=1") &&
              stp->dump_active == 0 && stp->dump_chunks == 20 && stp->dump_bytes < exp_total &&
              host_hal_file_open_count() == host_hal_file_close_count(),
              "P0: Safe stop after 20 chunks flushed state/manifest & closed all FDs cleanly");

        memset(st_buf, 0, sizeof(st_buf));
        st_got = 0;
        CHECK(kern_broker_file_read("\\DATA\\DUMP.STATE", st_buf, sizeof(st_buf) - 1, &st_got) == 0 &&
              strstr(st_buf, "chunk_idx=20") && strstr(st_buf, "complete=0"),
              "P0: DUMP.STATE persisted resumable checkpoint at chunk_idx=20, complete=0");

        host_hal_file_reset_stats();
        int rc_p2 = kern_dump_run_ranges(synth_ranges, 4,
                                         "\\DATA\\RTDMP.TXT", "\\DATA\\DUMP.STATE",
                                         4096U, 0U, d_det, sizeof(d_det));
        CHECK(rc_p2 == 0 && strstr(d_det, "chunks=63/63") && strstr(d_det, "resumed=1") &&
              strstr(d_det, "stopped=0") && stp->dump_chunks == 63 && stp->dump_bytes == exp_total &&
              host_hal_file_open_count() == 3 && host_hal_file_close_count() == 3,
              "P0: Resumed dump skipped chunks 0..19, streamed 20..62 in 1 continuation segment & completed");

        /* Verify both segment files + exact byte sum match original buffers */
        char seg0_p[512], seg1_p[512];
        snprintf(seg0_p, sizeof(seg0_p), "%s/DATA/RTDMP00.BIN", sd_dir);
        snprintf(seg1_p, sizeof(seg1_p), "%s/DATA/RTDMP01.BIN", sd_dir);
        struct stat st0, st1;
        CHECK(stat(seg0_p, &st0) == 0 && stat(seg1_p, &st1) == 0 &&
              (uint64_t)st0.st_size == (uint64_t)sizeof(s_r0) &&
              (uint64_t)st0.st_size + (uint64_t)st1.st_size == exp_total,
              "P0: Resumed RTDMP00.BIN + RTDMP01.BIN exact byte total matches source ranges");

        /* 4) Truncated-chunk recovery: corrupt/truncate RTDMP00.BIN mid-chunk and verify rollback */
        (void)system(rm_dump);
        (void)kern_dump_run_ranges(synth_ranges, 4,
                                   "\\DATA\\RTDMP.TXT", "\\DATA\\DUMP.STATE",
                                   4096U, 20U, d_det, sizeof(d_det));
        /* Truncate RTDMP00.BIN to 14 intact chunks + 100 partial bytes of chunk 14 */
        CHECK(truncate(seg0_p, 14 * 4096 + 100) == 0,
              "P0: Simulated truncated chunk 14 in RTDMP00.BIN");
        int rc_p3 = kern_dump_run_ranges(synth_ranges, 4,
                                         "\\DATA\\RTDMP.TXT", "\\DATA\\DUMP.STATE",
                                         4096U, 0U, d_det, sizeof(d_det));
        CHECK(rc_p3 == 0 && strstr(d_det, "chunks=63/63") && strstr(d_det, "resumed=1") &&
              stp->dump_chunks == 63 && stp->dump_bytes == exp_total &&
              stat(seg1_p, &st1) == 0 &&
              (uint64_t)st1.st_size == (exp_total - 14ULL * 4096ULL),
              "P0: Resume rolled back past truncated chunk 14 and completed all 63 chunks cleanly");

        /* 5) RIG_CMD_DUMP_STOP safe-stop trigger */
        (void)system(rm_dump);
        lantern_cmd_page_t *cp = kern_host_cmd_page();
        cp->magic   = LANTERN_CMD_MAGIC;
        cp->cmd     = RIG_CMD_DUMP_STOP;
        cp->seq     = cp->ack_seq + 1U;
        int rc_stop = kern_dump_run_ranges(synth_ranges, 4,
                                           "\\DATA\\RTDMP.TXT", "\\DATA\\DUMP.STATE",
                                           4096U, 0U, d_det, sizeof(d_det));
        cp->ack_seq = cp->seq;
        CHECK(rc_stop == 0 && strstr(d_det, "chunks=1/63") && strstr(d_det, "stopped=1") &&
              stp->dump_active == 0 && stp->dump_chunks == 1,
              "P0: RIG_CMD_DUMP_STOP stopped safely right after chunk 1");
    }

    /* ======================================================================
     * STEP 1G: v0.5 Opaque CLUT8, Anti-Clear Sentinel, OS Toggle, 3DNR & Config
     * ====================================================================== */
    printf("\n--- Step 1G: v0.5 Opaque CLUT8, OS Toggle, V-Log 3DNR & SD Config ---\n");
    {
        /* 1) Hardware-verified 100%-opaque CLUT8 background & UI indices */
        CHECK(LCOL_BLACK == 0x01U && LCOL_PANEL == 0x0EU && LCOL_WHITE == 0x02U &&
              LCOL_SHADE70 == 0xFCU && LCOL_SHADE50 == 0xE6U && LCOL_SHADE35 == 0x8FU,
              "v0.5: Opaque CLUT8 indices match live 0x1_1E8A_0640 palette (A=0xFF)");

        /* 2) Background opacity modes + accent override + 6 themes */
        lantern_settings_t cfg = *kern_get_settings();
        cfg.theme_id = LTHEME_AMBER_NIGHT;
        cfg.bg_mode = LBG_SOLID_BLACK;
        cfg.accent_override = LACCENT_GREEN;
        kern_apply_settings(&cfg);
        CHECK(kern_get_theme()->bg == LCOL_BLACK &&
              kern_get_theme()->header_bg == LCOL_PANEL &&
              kern_get_theme()->accent == LCOL_GREEN &&
              kern_get_theme()->sel_border == LCOL_GREEN,
              "v0.5: Dynamic theme builder applies opaque black + accent override");

        cfg.bg_mode = LBG_TINT_70;
        kern_apply_settings(&cfg);
        CHECK(kern_get_theme()->bg == LCOL_SHADE70, "v0.5: Background mode DARK TINT 70% maps to 0xFC");
        cfg.bg_mode = LBG_TINT_50;
        kern_apply_settings(&cfg);
        CHECK(kern_get_theme()->bg == LCOL_SHADE50, "v0.5: Background mode SEMI-TRANS 50% maps to 0xE6");
        cfg.bg_mode = LBG_CLEAR;
        kern_apply_settings(&cfg);
        CHECK(kern_get_theme()->bg == LCOL_TRANSP, "v0.5: Background mode CLEAR OVERLAY maps to 0xFA");

        cfg.theme_id = LTHEME_MIDNIGHT;
        cfg.bg_mode = LBG_SOLID_BLACK;
        cfg.accent_override = LACCENT_DEFAULT;
        kern_apply_settings(&cfg);

        /* 3) Reliable OS Toggle (VISIBLE <-> HIDDEN passthrough mode) */
        CHECK(kern_os_is_visible() && kern_input_get_suppress() && kern_broker_is_gr1_hidden(),
              "v0.5: OS starts visible with input suppression and GR1+GR2 hidden");
        kern_input_inject(LBTN_TOGGLE_OS, true);
        kern_step_once();
        CHECK(!kern_os_is_visible() && !kern_input_get_suppress() &&
              !kern_broker_is_gr1_hidden() && kern_disp_get_backbuf()[0] == LCOL_TRANSP,
              "v0.5: Toggle OS -> HIDDEN restores GR1/GR2, clears Port-2 to 0xFA & disables button suppression");

        /* While hidden, normal buttons (e.g., SET) must NOT launch modules */
        tap_btn(LBTN_SET);
        CHECK(!kern_os_is_visible() && kern_module_status(0) != MOD_RUNNING,
              "v0.5: Normal camera buttons pass through while Lightbulb OS is hidden");

        /* Toggle back to VISIBLE */
        kern_input_inject(LBTN_TOGGLE_OS, true);
        kern_step_once();
        CHECK(kern_os_is_visible() && kern_input_get_suppress() &&
              kern_broker_is_gr1_hidden() && kern_disp_get_backbuf()[0] != LCOL_TRANSP,
              "v0.5: Toggle OS -> VISIBLE re-hides GR1/GR2, re-enables suppression & redraws Home");

        /* 4) Verify EEPROM mirror (0x1_0F87_0000..0x1_0F8B_0000) is strictly blocked! */
        lantern_isp_status_t isp;
        kern_get_isp_status(&isp);
        CHECK(isp.preconditions_ok && isp.tdnr_nr0_word == 0x8080U && isp.tdnr0_wght0 == 1024U,
              "v0.5: ISP status reads stock V-Log 3DNR table (nr0=0x8080, Wght0=1024)");
        CHECK(!kern_patches_addr_allowed(LPATCH_OP_DRAM16, S5II_TDNR_MOVIE_TBL_VA, 2U) &&
              !kern_patches_addr_allowed(LPATCH_OP_DRAM16, S5II_TDNR_BLDOF_TBL_VA, 2U) &&
              !kern_patches_addr_allowed(LPATCH_OP_DRAM16, 0x10F883E56UL, 2U),
              "v1.4: EEPROM mirror 0x10F88xxxx (tdnr_wght/tdnr_bldof/raw_elf) is strictly blocked");

        cfg = *kern_get_settings();
        cfg.tdnr_preset = LTDNR_WGHT_MAX;
        cfg.tdnr_all_floor = 1;
        kern_apply_settings(&cfg);
        kern_get_isp_status(&isp);
        CHECK(isp.tdnr_nr0_word == 0x8080U && isp.tdnr0_wght0 == 1024U,
              "v1.4: Legacy tdnr_preset leaves EEPROM mirror 0x10F883E7E untouched");

        /* 5) SD Card Config Persistence (\DATA\BULBCFG.TXT) */
        cfg.theme_id = LTHEME_SLATE_MONO;
        cfg.bg_mode = LBG_TINT_70;
        cfg.accent_override = LACCENT_ORANGE;
        cfg.toggle_hotkey = LTOGGLE_DISP_Q;
        cfg.show_isp_bar = 1;
        cfg.patch_tdnr_alpha_bypass = 1;
        kern_apply_settings(&cfg);
        CHECK(kern_settings_save_sd() == 0, "v0.5: Settings saved cleanly to \\DATA\\BULBCFG.TXT");

        /* Reset settings in RAM, then reload from SD and verify all persisted fields */
        lantern_settings_t reset_cfg = cfg;
        reset_cfg.theme_id = LTHEME_MIDNIGHT;
        reset_cfg.bg_mode = LBG_SOLID_BLACK;
        reset_cfg.accent_override = LACCENT_DEFAULT;
        reset_cfg.toggle_hotkey = LTOGGLE_PLAY_HOLD;
        reset_cfg.patch_tdnr_alpha_bypass = 0;
        kern_apply_settings(&reset_cfg);
        CHECK(kern_settings_load_sd() == 0 &&
              kern_get_settings()->theme_id == LTHEME_SLATE_MONO &&
              kern_get_settings()->bg_mode == LBG_TINT_70 &&
              kern_get_settings()->accent_override == LACCENT_ORANGE &&
              kern_get_settings()->toggle_hotkey == LTOGGLE_DISP_Q &&
              kern_get_settings()->patch_tdnr_alpha_bypass == 1,
              "v0.5: \\DATA\\BULBCFG.TXT reloaded all theme/bg/accent/hotkey/3DNR settings cleanly");
        /* Reset alpha back to stock before Step 1H preset test */
        reset_cfg.patch_tdnr_alpha_bypass = 0;
        kern_apply_settings(&reset_cfg);

        /* ==================================================================
         * STEP 1H: v0.6 Dedicated Camera Patches Menu & Pure Volatile Code32 Bypasses
         * ================================================================== */
        printf("\n--- Step 1H: v0.6 Dedicated Camera Patches & Pure Volatile Code32 Bypasses ---\n");
        CHECK(kern_launch_module(4) == 0 && kern_module_status(4) == MOD_RUNNING,
              "v0.6: Camera Patches module launched cleanly");
        /* Row 0 = Master Clean Preset: STOCK -> 3DNR OFF (ALPHA) -> ALL OFF */
        tap_btn(LBTN_RIGHT); /* -> 3DNR OFF (IM_3DNR_Set_Alpha 100% live, 0 EEPROM writes) */
        kern_get_isp_status(&isp);
        CHECK(isp.tdnr_nr0_word == 0x8080U && isp.active_patches == 1U &&
              kern_patches_host_read_code32(S5II_SW_TDNR_ALPHA_SEL_VA) == 0x52800023U,
              "v1.4: Master Preset 3DNR OFF activates pure volatile tdnr_alpha (1 active, 0 EEPROM)");

        tap_btn(LBTN_RIGHT); /* -> ALL NR+SHARP OFF (10 pure volatile Code32 patches, 0 MMIO, 0 EEPROM!) */
        kern_get_isp_status(&isp);
        CHECK(isp.active_patches == 10U &&
              isp.tdnr_nr0_word == 0x8080U &&
              kern_patches_host_read_code32(S5II_SW_TDNR_ALPHA_SEL_VA) == 0x52800023U &&
              kern_patches_host_read_code32(S5II_SW_TDNR_ALPHA_LO_VA)  == 0x529FFFE2U &&
              kern_patches_host_read_code32(S5II_SW_TDNR_ALPHA_HI_VA)  == 0x72A01FE2U &&
              kern_patches_host_read_code32(S5II_SW_R2Y_YNR_VA)        == 0xD503201FU &&
              kern_patches_host_read_code32(S5II_SW_R2Y_EDGENR_VA)     == 0x121F7842U &&
              kern_patches_host_read_code32(S5II_SW_R2Y_HIGHEDGE_VA)   == 0x121F7842U &&
              kern_patches_host_read_code32(S5II_SW_R2Y_MEDEDGE_VA)    == 0x121F7842U &&
              kern_patches_host_read_code32(S5II_SW_R2Y_LOWEDGE_VA)    == 0x121F7842U &&
              kern_patches_host_read_code32(S5II_SW_CNR_OTFC_0_VA)     == 0xD503201FU &&
              kern_patches_host_read_code32(S5II_SW_CNR_OTFC_P0_VA)    == 0xD503201FU &&
              (kern_patches_host_read_dram32(S5II_R2Y_MEDEDGE_SHDW_VA) & 1U) == 0U &&
              kern_patches_host_read_code32(0x11DA61254UL) == 0x52800002U && /* spatial NR */
              kern_patches_host_read_code32(0x11DAC1698UL) == 0xD503201FU && /* color suppression */
              kern_patches_host_read_code32(0x11DAC4F44UL) == 0xB933001FU && /* softening filters */
              kern_patches_host_read_code32(0x11DAC0ECCUL) == 0xB932141FU && /* color-reference edge adjust */
              kern_patches_host_read_code32(S5II_SW_R2Y_HIGHEDGE_CFG_VA) == 0x121F7842U && /* setup-path edge */
              kern_patches_host_read_code32(S5II_SW_R2Y_CSY_CFG_VA) == 0x121F78E7U &&      /* setup-path CSY */
              kern_patches_host_read_code32(S5II_SW_TDNR_WGHT_VA) == 0x52800000U &&        /* 3DNR weight max */
              (isp.b2r_hpf_ctl & 1U) == 1U, /* b2r_hpf NOT touched -> 0 live MMIO writes! */
              "v1.4: Master Preset ALL OFF applies all 10 volatile SW bypasses (0 MMIO, 0 EEPROM!)");

        /* v1.0/v1.3 crash-prevention rule: kern_isp_patches_tick must NOT hammer live ISP MMIO
         * mid-frame during recording (prevents APB clock-gate / pipeline hangs). */
        host_hal_set_mmio(S5II_R2Y_YNR_CTL_MMIO, 0x00000001U);
        host_hal_set_mmio(S5II_CNR_OTF_C_EN_MMIO, 0x00000001U);
        for (int k = 0; k < 5; k++) kern_step_once();
        kern_get_isp_status(&isp);
        CHECK((isp.r2y_ynr_ctl & 3U) == 1U && (isp.cnr_otf_c_en & 1U) == 1U,
              "v1.3: kern_isp_patches_tick does NOT bang live ISP MMIO mid-frame (recording crash-safe)");

        /* Save SW ALL OFF patches to SD, restore all stock, then reload from SD */
        CHECK(kern_settings_save_sd() == 0, "v1.3: Saved SW ALL OFF patches to \\DATA\\BULBCFG.TXT");
        kern_isp_restore_all_stock();
        kern_get_isp_status(&isp);
        CHECK(isp.active_patches == 0U &&
              isp.tdnr_nr0_word == 0x8080U &&
              kern_patches_host_read_code32(S5II_SW_TDNR_ALPHA_SEL_VA) == S5II_SW_TDNR_ALPHA_SEL_STOCK &&
              kern_patches_host_read_code32(S5II_SW_TDNR_ALPHA_LO_VA)  == S5II_SW_TDNR_ALPHA_LO_STOCK &&
              kern_patches_host_read_code32(S5II_SW_TDNR_ALPHA_HI_VA)  == S5II_SW_TDNR_ALPHA_HI_STOCK &&
              kern_patches_host_read_code32(S5II_SW_R2Y_YNR_VA)        == S5II_SW_R2Y_YNR_STOCK &&
              kern_patches_host_read_code32(S5II_SW_R2Y_EDGENR_VA)     == S5II_SW_R2Y_EDGENR_STOCK &&
              kern_patches_host_read_code32(S5II_SW_R2Y_HIGHEDGE_VA)   == S5II_SW_R2Y_HIGHEDGE_STOCK &&
              kern_patches_host_read_code32(S5II_SW_CNR_OTFC_0_VA)     == S5II_SW_CNR_OTFC_0_STOCK &&
              kern_patches_host_read_dram32(S5II_R2Y_MEDEDGE_SHDW_VA)  == 0x08110005U &&
              kern_patches_host_read_code32(S5II_SW_R2Y_MEDEDGE_CFG_VA) == S5II_SW_R2Y_MEDEDGE_CFG_STOCK &&
              kern_patches_host_read_code32(S5II_SW_R2Y_CSY_CFG_VA)     == S5II_SW_R2Y_CSY_CFG_STOCK &&
              kern_patches_host_read_code32(S5II_SW_TDNR_WGHT_VA)       == S5II_SW_TDNR_WGHT_STOCK &&
              isp.b2r_hpf_ctl == 1U,
              "v1.3: Restore All Stock cleanly restored exact saved ARM64 opcodes + 3DNR values");

        CHECK(kern_settings_load_sd() == 0 && kern_active_patch_count() == 10U,
              "v1.4: Reloaded all 10 pure volatile SW ISP bypass patch flags from \\DATA\\BULBCFG.TXT");

        tap_btn(LBTN_Q);
        CHECK(kern_module_status(4) == MOD_IDLE, "v0.6: Camera Patches exited cleanly back to Home");

        /* Leave SW ALL OFF active with keep_on_exit=0 to verify full auto-restore at Step 5! */
        lantern_settings_t keep0 = *kern_get_settings();
        keep0.tdnr_keep_on_exit = 0;
        kern_apply_settings(&keep0);
    }

    /* ======================================================================
     * STEP 1I: v1.3 Precompiled Patch Registry, CinemaScope, Extra Menu & Guardrails
     * ====================================================================== */
    printf("\n--- Step 1I: v1.3 Patch Registry, CinemaScope, [REC MODES] & Boot Hook ---\n");
    {
        uint32_t base_cnt = kern_patches_count();
        CHECK(base_cnt == 23U + kern_modes_count() && base_cnt <= LANTERN_MAX_PATCHES,
              "23 patches and every extra recording mode registered");

        /* Verify hardcoded volatile-only address guardrails */
        CHECK(kern_patches_addr_allowed(LPATCH_OP_MMIO32, S5II_R2Y_YNR_CTL_MMIO, 4U),
              "v1.3: Guardrail permits proven ISP MMIO (0x16302F00)");
        CHECK(kern_patches_addr_allowed(LPATCH_OP_CODE32, S5II_SW_TDNR_ALPHA_SEL_VA, 4U) &&
              kern_patches_addr_allowed(LPATCH_OP_CODE32, S5II_SW_R2Y_YNR_VA, 4U) &&
              kern_patches_addr_allowed(LPATCH_OP_CODE32, S5II_SW_CNR_OTFC_0_VA, 4U) &&
              kern_patches_addr_allowed(LPATCH_OP_CODE32, 0x11CE5A05CUL, 4U),
              "v1.3: Guardrail permits proven IM_3DNR_Set_Alpha / IM_R2Y / IM_CNR / MOVZ sites");
        CHECK(kern_patches_addr_allowed(LPATCH_OP_DRAM32, S5II_IMX410_MODE_PTR_VA, 4U) &&
              kern_patches_addr_allowed(LPATCH_OP_DRAM32, 0x11DD087C0UL, 4U) &&
              kern_patches_addr_allowed(LPATCH_OP_DRAM32, 0x10FA510E4UL, 4U) &&
              kern_patches_addr_allowed(LPATCH_OP_DRAM32, 0x11EADA6C8UL, 4U) &&
              kern_patches_addr_allowed(LPATCH_OP_DRAM16, 0x11F200680UL, 2U),
              "v1.3: Guardrail permits proven HEVC/GUI/IMX410/UTF-16LE tables");
        CHECK(!kern_patches_addr_allowed(LPATCH_OP_DRAM32, 0x11FCF0270UL, 4U) &&
              !kern_patches_addr_allowed(LPATCH_OP_CODE32, S5II_TSK4302_IN_VA, 4U) &&
              !kern_patches_addr_allowed(LPATCH_OP_CODE32, 0x11FCF0000UL, 4U) &&
              !kern_patches_addr_allowed(LPATCH_OP_MMIO32, 0x40000000UL, 4U),
              "v1.3: Guardrail strictly blocks cave, TSK4302, & legacy/flash");

        /* B25: setup-path enable bits and the 3DNR weight read are allowed code sites */
        CHECK(kern_patches_addr_allowed(LPATCH_OP_CODE32, S5II_SW_R2Y_HIGHEDGE_CFG_VA, 4U) &&
              kern_patches_addr_allowed(LPATCH_OP_CODE32, S5II_SW_R2Y_MEDEDGE_CFG_VA, 4U) &&
              kern_patches_addr_allowed(LPATCH_OP_CODE32, S5II_SW_R2Y_LOWEDGE_CFG_VA, 4U) &&
              kern_patches_addr_allowed(LPATCH_OP_CODE32, S5II_SW_R2Y_CSY_CFG_VA, 4U) &&
              kern_patches_addr_allowed(LPATCH_OP_CODE32, S5II_SW_TDNR_WGHT_VA, 4U) &&
              !kern_patches_addr_allowed(LPATCH_OP_CODE32, S5II_SW_TDNR_WGHT_VA + 4UL, 4U) &&
              !kern_patches_addr_allowed(LPATCH_OP_CODE32, S5II_SW_R2Y_CSY_CFG_VA - 4UL, 4U),
              "B25: new code sites allowed, their neighbours are not");

        /* B24: the RAM copies that can be saved to flash (0x1_0F81_0000..0x1_0F91_63FF) take no write */
        {
            bool blocked = true;
            for (uintptr_t a = 0x10F810000UL; a < 0x10F916400UL; a += 0x200UL) {
                if (kern_patches_addr_allowed(LPATCH_OP_DRAM16, a, 2U) ||
                    kern_patches_addr_allowed(LPATCH_OP_DRAM32, a, 4U) ||
                    kern_patches_addr_allowed(LPATCH_OP_CODE32, a, 4U)) { blocked = false; break; }
            }
            bool no_op_inside = true;
            for (uint32_t i = 0; i < kern_patches_count(); i++) {
                const lantern_patch_t *pp = kern_patches_get(i);
                for (uint8_t ci = 1; pp && ci < pp->choice_count; ci++) {
                    const lantern_patch_choice_t *ch = &pp->choices[ci];
                    for (uint8_t k = 0; k < ch->op_count; k++) {
                        const lantern_patch_op_t *op = &ch->ops[k];
                        uint32_t n = op->count ? op->count : 1U;
                        uintptr_t end = op->addr + (uintptr_t)n * (op->stride ? op->stride : 4U);
                        if (op->addr < 0x10F916400UL && end > 0x10F810000UL) no_op_inside = false;
                    }
                }
            }
            CHECK(blocked && no_op_inside,
                  "B24/B25: no patch op and no allowed address lies in the flash-backed RAM copies");
        }

        /* B25: the new ops apply and restore exactly */
        CHECK(kern_patches_set_by_id("tdnr_wght_max", 1U) == 0 &&
              kern_patches_host_read_code32(S5II_SW_TDNR_WGHT_VA) == 0x52800000U &&
              kern_patches_set_by_id("r2y_edge", 1U) == 0 &&
              kern_patches_host_read_code32(S5II_SW_R2Y_HIGHEDGE_CFG_VA) == 0x121F7842U &&
              kern_patches_host_read_code32(S5II_SW_R2Y_MEDEDGE_CFG_VA) == 0x121F7842U &&
              kern_patches_host_read_code32(S5II_SW_R2Y_LOWEDGE_CFG_VA) == 0x121F7842U &&
              kern_patches_set_by_id("r2y_csy", 1U) == 0 &&
              kern_patches_host_read_code32(S5II_SW_R2Y_CSY_VA) == 0xD503201FU &&
              kern_patches_host_read_code32(S5II_SW_R2Y_CSY_CFG_VA) == 0x121F78E7U,
              "B25: 3DNR weight, setup-path edge and chroma-suppress sites patched");
        CHECK(kern_patches_set_by_id("tdnr_wght_max", 0U) == 0 &&
              kern_patches_set_by_id("r2y_edge", 0U) == 0 &&
              kern_patches_set_by_id("r2y_csy", 0U) == 0 &&
              kern_patches_host_read_code32(S5II_SW_TDNR_WGHT_VA) == S5II_SW_TDNR_WGHT_STOCK &&
              kern_patches_host_read_code32(S5II_SW_R2Y_HIGHEDGE_CFG_VA) == S5II_SW_R2Y_HIGHEDGE_CFG_STOCK &&
              kern_patches_host_read_code32(S5II_SW_R2Y_LOWEDGE_CFG_VA) == S5II_SW_R2Y_LOWEDGE_CFG_STOCK &&
              kern_patches_host_read_code32(S5II_SW_R2Y_CSY_CFG_VA) == S5II_SW_R2Y_CSY_CFG_STOCK,
              "B25: setting them back to stock restores the original instructions");

        /* The camera rewrites the other bits of the R2Y edge shadow words with its settings: going
         * back to stock puts back bit 0 alone and keeps the camera's newer bits. */
        {
            uint32_t lo0 = kern_patches_host_read_dram32(S5II_R2Y_LOWEDGE_SHDW_VA);
            CHECK(kern_patches_set_by_id("r2y_edge", 1U) == 0 &&
                  (kern_patches_host_read_dram32(S5II_R2Y_LOWEDGE_SHDW_VA) & 1U) == 0U,
                  "r2y_edge clears the low-edge enable bit");
            kern_patches_host_write_dram32(S5II_R2Y_LOWEDGE_SHDW_VA,
                                           kern_patches_host_read_dram32(S5II_R2Y_LOWEDGE_SHDW_VA) ^ 0x0F440000U);
            CHECK(kern_patches_set_by_id("r2y_edge", 0U) == 0 &&
                  kern_patches_host_read_dram32(S5II_R2Y_LOWEDGE_SHDW_VA) == (lo0 ^ 0x0F440000U),
                  "r2y_edge back to stock restores bit 0 and keeps the camera's other bits");
        }

        /* Test [REC MODES] patches: 6K OG 300M (with GUI mbps), CS6K Fast 15ms, Sensor Lab, Extra Menu */
        CHECK(kern_patches_set_by_id("rec_6k_og_br", 1U) == 0 &&
              kern_patches_host_read_dram32(0x11DD087C0UL) == S5II_HEVC_BR_300M_LO32 &&
              kern_patches_host_read_dram32(0x11DC3F834UL) == 288000000U &&
              kern_patches_host_read_dram32(0x11DC3F838UL) == 300000U &&
              kern_patches_host_read_dram32(0x10FA510E4UL) == 300U,
              "v1.3: 6K Open Gate 300M updates Master Table BR + DESC + GUI mbps (300)");
        CHECK(kern_patches_set_by_id("rec_cs6k", 2U) == 0 &&
              kern_patches_host_read_dram32(0x11DD08858UL) == 0x1DC3F208U &&
              kern_patches_host_read_dram32(0x11DD0CCF8UL) == 0x1DD15D00U &&
              kern_patches_host_read_code32(0x11CE5A05CUL) == 0x5282E800U &&
              kern_patches_host_read_code32(0x11CE5A064UL) == 0x52813A00U &&
              kern_patches_host_read_dram32(0x11EADA6C8UL) == 0x1EADA3B0U,
              "v1.3: 6K CinemaScope (CS6K 15ms) updates DESC, TILE, MOVZ & IMX410 0x0B");
        CHECK(kern_patches_set_by_id("rec_384k_og_br", 1U) == 0 &&
              kern_patches_host_read_dram32(0x11DD0A0C8UL) == S5II_HEVC_BR_200M_LO32 &&
              kern_patches_host_read_dram32(0x10FA52B24UL) == 200U,
              "v1.3: 3.84K Open Gate 200M raises MP4 Lite 50M -> 200M + GUI mbps");
        CHECK(kern_patches_set_by_id("rec_extra_menu", 1U) == 0 &&
              kern_patches_set_by_id("rec_300m_turbo", 1U) == 0 &&
              kern_patches_host_read_dram32(S5II_HEVC_BR_300M_VAL0_VA) == 400000000U,
              "v1.3: Extra MOV Menu Modes + 400M Turbo Cap apply cleanly");

        /* Extra recording modes: they add up, and give everything back */
        CHECK(kern_patches_host_read_dram32(0x11CB4AA68UL) == 0x0FA00338U, "Modes: menu is stock before any mode");
        CHECK(kern_patches_set_by_id("2k_og_120p", 1U) == 0 && kern_patches_set_by_id("full_height_48p", 1U) == 0 &&
              kern_patches_host_read_dram32(0x1028CF4C0UL) == 0x010100DBU &&
              kern_patches_host_read_dram32(0x1028CF4F0UL) == 0x010100FBU &&
              kern_patches_host_read_dram32(0x1028CF500UL) == 0xFFFFU &&
              kern_patches_host_read_dram32(0x11CB4AA68UL) == 0x028CF000U &&
              kern_patches_host_read_dram32(0x11D001D40UL) == 0x028D0A00U &&
              kern_patches_host_read_dram32(0x1028D0F00UL) == 0x314D424CU,
              "Modes: two modes add their entries to one menu copy");
        /* PS529169: the 4:2:2 Full HD 120p twin (0x016E) showed the mode's text and recorded green. While a
         * mode that resizes 0x016F is on, its rows (and 0x0111 next to 0x00FB in the PAL list) point at
         * the mode's entry; flag bits stay. Full height does the same for 3.3K 50p (0x00E8 -> 0x00D9). */
        CHECK(kern_patches_host_read_dram32(0x1028CF000UL + 0x380UL) == 0x0101016FU &&
              kern_patches_host_read_dram32(0x1028CF000UL + 0x390UL) == 0x0101816FU &&
              kern_patches_host_read_dram32(0x1028D0000UL + 0x1E0UL) == 0x010100FBU &&
              kern_patches_host_read_dram32(0x1028D0000UL + 0x1F0UL) == 0x010180FBU &&
              kern_patches_host_read_dram32(0x1028D0000UL + 0x060UL) == 0x010100D9U,
              "Modes: 4:2:2 twins in the MOV list point at the mode's own entry");
        CHECK(kern_patches_set_by_id("prores_c4k", 1U) == 0 && kern_patches_set_by_id("alli_4k_400", 1U) == 0 &&
              kern_patches_host_read_code32(0x11D064EC8UL) == 0x7100201FU &&
              kern_patches_host_read_dram32(0x10F9FEF48UL) == 9U &&
              kern_patches_host_read_dram32(0x1028CF500UL) == 0x010100C9U &&
              kern_patches_host_read_dram32(0x11CB4A9F8UL) == 0x028D1000U &&
              kern_patches_host_read_dram32(0x1028D1260UL) == 0x010100D6U,
              "Modes: ProRes and All-Intra entries, gate and 24 Hz list");
        /* 2k_og_120p is tested; full_height_48p is not (its centre strip is still there) */
        CHECK(kern_patches_count_by_group_active(LPATCH_GRP_EXPERIMENTAL) == 8 &&
              kern_patches_count_by_group_active(LPATCH_GRP_REC_MODE) == 1, "Modes: tested and experimental groups");
        /* 3K Scope over 3 encoder pipes: descriptors laid out like 4K 59.94p 3-sl, the 2-slice Full HD tile
         * entry as 6 rows in 3 slices; it can't be on with the 2-pipe 3K Scope, and off is stock again */
        CHECK(kern_patches_set_by_id("2k_og_120p", 0U) == 0, "Modes: 2K Open Gate 120p off (shares the Full HD 120p cells)");
        CHECK(kern_patches_set_by_id("3k_scope_hfr_3p", 1U) == 0 &&
              kern_patches_host_read_dram32(0x11DC2CEA8UL + 0x00UL) == 0x258U &&
              kern_patches_host_read_dram32(0x11DC2CEA8UL + 0x3CUL) == 3U &&
              kern_patches_host_read_dram32(0x11DC2CEA8UL + 0x40UL) == 24U &&
              kern_patches_host_read_dram32(0x11DC2CEA8UL + 0x4CUL) == 4320U &&
              kern_patches_host_read_dram32(0x11DC2CEA8UL + 0x54UL) == 8640U &&
              kern_patches_host_read_dram32(0x11DD0CDF8UL + 0x28UL) == 0x1DBF6F5EU &&
              kern_patches_host_read_dram32(0x11DD13FA0UL + 0x64UL) == 768U &&
              kern_patches_host_read_dram32(0x11DC2CEA8UL + 0x04UL) == 2880U &&
              kern_patches_host_read_dram32(0x11DCA6ADCUL + 0x728UL) == 3U &&
              kern_patches_host_read_dram32(0x11DCA6ADCUL + 0x72CUL) == 2880U &&
              kern_patches_host_read_dram32(0x11DCA6ADCUL + 0x730UL) == 384U &&
              kern_patches_host_read_dram32(0x11DCA6ADCUL + 0x73CUL) == 2880U &&
              kern_patches_host_read_dram32(0x11DCA6ADCUL + 0x740UL) == 384U &&
              kern_patches_set_by_id("3k_scope_hfr", 1U) == 0 &&
              kern_patches_get((uint32_t)kern_patches_find_by_id("3k_scope_hfr_3p"))->cur_choice == 0U &&
              kern_patches_host_read_dram32(0x11DC2CEA8UL + 0x3CUL) == 2U &&
              kern_patches_host_read_dram32(0x11DC2CEA8UL + 0x04UL) == 2880U &&
              kern_patches_host_read_dram32(0x11DCA6ADCUL + 0x728UL) == 2U &&
              kern_patches_host_read_dram32(0x11DCA6ADCUL + 0x730UL) == 576U &&
              kern_patches_host_read_dram32(0x11DCA6ADCUL + 0x73CUL) == 0U &&
              kern_patches_set_by_id("3k_scope_hfr", 0U) == 0 &&
              kern_patches_host_read_dram32(0x11DC2CEA8UL + 0x00UL) == 0x190U &&
              kern_patches_host_read_dram32(0x11DD0CDF8UL + 0x28UL) == 0x1DBF6F4AU &&
              kern_patches_host_read_dram32(0x11DCA6ADCUL + 0x72CUL) == 1920U &&
              kern_patches_host_read_dram32(0x11DCA6ADCUL + 0x730UL) == 544U,
              "Modes: 3K Scope on 3 pipes; the 2-pipe 3K Scope replaces it; then everything is stock");
        CHECK(kern_patches_set_by_id("2k_og_120p", 1U) == 0, "Modes: 2K Open Gate 120p back on");
        /* A size patch and a mode that need the same cells with different values: the mode sets the patch
         * to stock, and switching the mode off leaves everything stock */
        CHECK(kern_patches_set_by_id("rec_og_size", 4U) == 0 && kern_patches_set_by_id("3k_og_24p", 1U) == 0 &&
              kern_patches_get((uint32_t)kern_patches_find_by_id("rec_og_size"))->cur_choice == 0U &&
              kern_patches_host_read_dram32(0x11EADACC0UL) == 7U && kern_patches_set_by_id("3k_og_24p", 0U) == 0 &&
              kern_patches_host_read_code32(0x11CE5A084UL) == 0x5282E800U &&
              kern_patches_host_read_dram32(0x11EADACC0UL) == 2U && kern_patches_host_read_dram32(0x11DD15F98UL) == 3072U,
              "Modes: 3K Open Gate 24p sets Open Gate Size to stock, then everything is stock");
        /* Same values are fine: the mode takes the shared cells, then the patch keeps them */
        CHECK(kern_patches_set_by_id("rec_cs4k_60p", 1U) == 0 && kern_patches_set_by_id("6k_xpan240_48p", 1U) == 0 &&
              kern_patches_set_by_id("6k_xpan240_48p", 0U) == 0 &&
              kern_patches_get((uint32_t)kern_patches_find_by_id("rec_cs4k_60p"))->cur_choice == 1U &&
              kern_patches_host_read_dram32(0x11DD14EBCUL) == 1728U && kern_patches_set_by_id("rec_cs4k_60p", 0U) == 0 &&
              kern_patches_host_read_dram32(0x11DD14EBCUL) == 2160U,
              "Modes: shared cells go to the mode, back to the patch, back to stock");
        /* Unexpected code: refused, nothing written */
        kern_cell_write(LPATCH_OP_CODE32, 0x11D2AEA20UL, 0x12345678U);
        CHECK(kern_patches_set_by_id("6k_xpan240_60p", 1U) == -6 && kern_patches_get((uint32_t)kern_patches_find_by_id("6k_xpan240_60p"))->cur_choice == 0U,
              "Modes: refuses to write over unknown code");
        kern_cell_write(LPATCH_OP_CODE32, 0x11D2AEA20UL, 0x52810E00U);
        /* Modes that need the same settings with different values can't be on together */
        int ix = kern_patches_find_by_id("6k_xpan240_60p"), io = kern_patches_find_by_id("3k_og_60p");
        uint32_t bx = 0, bo = 0;
        for (uint32_t i = 0; i < kern_modes_count(); i++) {
            if (strcmp(kern_modes_get(i)->id, "6k_xpan240_60p") == 0) bx = 1U << i;
            if (strcmp(kern_modes_get(i)->id, "3k_og_60p") == 0) bo = 1U << i;
        }
        uint32_t mask0 = kern_modes_mask();
        CHECK(ix >= 0 && io >= 0 && bx && bo && kern_modes_apply(mask0 | bx | bo) == -7 && kern_modes_mask() == mask0,
              "Modes: XPan 60p with 3K Open Gate 60p refused, nothing changed");
        CHECK(kern_patches_set_by_id("6k_xpan240_60p", 1U) == 0 && kern_patches_set_by_id("3k_og_60p", 1U) == 0 &&
              (kern_modes_mask() & (bx | bo)) == bo && kern_patches_get((uint32_t)ix)->cur_choice == 0U &&
              kern_patches_get((uint32_t)io)->cur_choice == 1U &&
              kern_patches_host_read_code32(0x11CE59E50UL) == (0x52800000U | (2880U << 5)),
              "Modes: switching 3K Open Gate 60p on switches XPan 60p off");
        CHECK(kern_patches_set_by_id("3k_og_60p", 0U) == 0 && kern_modes_mask() == mask0 &&
              kern_patches_host_read_code32(0x11CE59E50UL) == 0x5281E000U, "Modes: and off again, code back to stock");
        /* As many as can be on together fit, and everything goes back */
        uint32_t all = 0;
        for (uint32_t i = 0; i < kern_modes_count(); i++)
            if (!(kern_modes_excl(i) & all)) all |= 1U << i;
        CHECK(kern_modes_apply(all) == 0 && kern_modes_mask() == all, "Modes: every mode that can be on together fits");
        CHECK(kern_modes_apply(0U) == 0 && kern_patches_host_read_dram32(0x11CB4AA68UL) == 0x0FA00338U &&
              kern_patches_host_read_dram32(0x11D001D48UL) == 0x1E757060U &&
              kern_patches_host_read_dram32(0x10F9FEF48UL) == 0xBU &&
              kern_patches_host_read_code32(0x11D064EC8UL) == 0x7100101FU &&
              kern_patches_host_read_dram32(0x11EADACA0UL) == 2U &&
              kern_patches_host_read_dram32(0x1028D0F00UL) == 0U, "Modes: everything back to stock");
        for (uint32_t i = 0; i < kern_modes_count(); i++) (void)kern_patches_set_by_id(kern_modes_get(i)->id, 0U);

        /* Patches that set the same memory as a mode, or as another patch, can't be on together either */
        {
            int pcs = kern_patches_find_by_id("rec_cs4k_60p"), pog = kern_patches_find_by_id("3k_og_60p");
            int pc6 = kern_patches_find_by_id("rec_cs6k"), plab = kern_patches_find_by_id("rec_sensor_lab");
            CHECK(pcs >= 0 && pog >= 0 && pc6 >= 0 && plab >= 0, "Clash: patches found");
            CHECK(kern_patches_set_by_id("3k_og_60p", 1U) == 0 && kern_patches_set_by_id("rec_cs4k_60p", 2U) == 0 &&
                  kern_patches_get((uint32_t)pog)->cur_choice == 0U && kern_patches_get((uint32_t)pcs)->cur_choice == 2U &&
                  kern_modes_mask() == 0U, "Clash: CinemaScope 4K switches 3K Open Gate 60p off");
            CHECK(kern_patches_set_by_id("3k_og_60p", 1U) == 0 && kern_patches_get((uint32_t)pcs)->cur_choice == 0U &&
                  kern_patches_get((uint32_t)pog)->cur_choice == 1U &&
                  kern_patches_host_read_code32(0x11CE59E50UL) == (0x52800000U | (2880U << 5)),
                  "Clash: 3K Open Gate 60p sets CinemaScope 4K back to stock");
            CHECK(kern_patches_set_by_id("3k_og_60p", 0U) == 0 && kern_patches_set_by_id("rec_cs4k_60p", 1U) == 0 &&
                  kern_patches_set_by_id("6k_xpan240_48p", 1U) == 0 && kern_patches_get((uint32_t)pcs)->cur_choice == 1U,
                  "Clash: CinemaScope 4K 2.37 stays on with 6K XPan 2.40:1 48p (same values)");
            CHECK(kern_patches_set_by_id("6k_xpan240_48p", 0U) == 0 && kern_patches_set_by_id("rec_cs4k_60p", 0U) == 0 &&
                  kern_patches_set_by_id("rec_cs6k", 2U) == 0 && kern_patches_set_by_id("rec_sensor_lab", 2U) == 0 &&
                  kern_patches_get((uint32_t)pc6)->cur_choice == 0U && kern_patches_get((uint32_t)plab)->cur_choice == 2U,
                  "Clash: Sensor Lab sets 6K CinemaScope FAST back to stock");
            CHECK(kern_patches_set_by_id("rec_sensor_lab", 0U) == 0 && kern_patches_set_by_id("rec_cs6k", 1U) == 0 &&
                  kern_patches_set_by_id("rec_sensor_lab", 1U) == 0 && kern_patches_get((uint32_t)pc6)->cur_choice == 1U,
                  "Clash: Sensor Lab's first choice goes with 6K CinemaScope");
            (void)kern_patches_set_by_id("rec_sensor_lab", 0U);
            (void)kern_patches_set_by_id("rec_cs6k", 0U);
            /* Processing patches go with every mode */
            static const char *const proc[] = { "tdnr_alpha", "r2y_ynr", "r2y_edgenr_cnr", "cnr_otf_c", "tdnr_spnr",
                                                "r2y_csy", "r2y_lpf", "tdnr_wght_max", "r2y_edge", "r2y_edge_detail" };
            bool on = true;
            for (uint32_t i = 0; i < sizeof(proc) / sizeof(proc[0]); i++) on &= kern_patches_set_by_id(proc[i], 1U) == 0;
            uint32_t most = 0;
            for (uint32_t i = 0; i < kern_modes_count(); i++)
                if (!(kern_modes_excl(i) & most)) { most |= 1U << i; on &= kern_patches_set_by_id(kern_modes_get(i)->id, 1U) == 0; }
            for (uint32_t i = 0; i < sizeof(proc) / sizeof(proc[0]); i++)
                on &= kern_patches_get((uint32_t)kern_patches_find_by_id(proc[i]))->cur_choice == 1U;
            CHECK(on && kern_modes_mask() == most, "Clash: all processing patches stay on with every mode that fits");
            for (uint32_t i = 0; i < kern_modes_count(); i++) (void)kern_patches_set_by_id(kern_modes_get(i)->id, 0U);
            for (uint32_t i = 0; i < sizeof(proc) / sizeof(proc[0]); i++) (void)kern_patches_set_by_id(proc[i], 0U);
        }
        CHECK(kern_patches_set_by_id("rec_time_limit", 1U) == 0 && kern_patches_host_read_code32(0x11CF7F9B4UL) == 0xD503201FU &&
              kern_patches_set_by_id("rec_time_limit", 0U) == 0 && kern_patches_host_read_code32(0x11CF7F9B4UL) == 0x1A801294U,
              "5.9K/6K time limit off and on");

        /* Restore all REC MODES patches back to stock and verify exact values */
        CHECK(kern_patches_set_by_id("rec_6k_og_br", 0U) == 0 &&
              kern_patches_set_by_id("rec_cs6k", 0U) == 0 &&
              kern_patches_set_by_id("rec_384k_og_br", 0U) == 0 &&
              kern_patches_set_by_id("rec_extra_menu", 0U) == 0 &&
              kern_patches_set_by_id("rec_300m_turbo", 0U) == 0 &&
              kern_patches_host_read_dram32(0x11DD087C0UL) == S5II_HEVC_BR_200M_LO32 &&
              kern_patches_host_read_dram32(0x11DD08858UL) == 0x1DC3ED88U &&
              kern_patches_host_read_dram32(0x11DD0CCF8UL) == 0x1DD15BC0U &&
              kern_patches_host_read_code32(0x11CE5A05CUL) == 0x5282E000U &&
              kern_patches_host_read_dram32(0x11EADA6C8UL) == 0x1EAD9570U &&
              kern_patches_host_read_dram32(S5II_HEVC_BR_300M_VAL0_VA) == 300000000U,
              "v1.3: REC MODES & CS6K restore cleanly back to exact stock values");

        /* Verify preconditions diagnostic reports MC8223 FW 3.7 + NR10=0xA680 */
        uint16_t dm = 0, df = 0, dn = 0;
        kern_patches_get_precond_diag(&dm, &df, &dn);
        CHECK(dm == S5II_MODEL_EXPECTED && df == S5II_FW_LOW16_EXPECTED && dn == S5II_TDNR_MOVIE_NR10_STOCK,
              "v1.2: Precondition diag matches MC8223 FW 3.7 (0x0157 / 0x0374 / 0xA680)");

        /* Verify Camera Patches UI category tabs cycle cleanly via DISP */
        CHECK(kern_launch_module(4) == 0, "v1.2: Relaunched Camera Patches");
        tap_btn(LBTN_DISP); /* ALL -> NR OFF */
        tap_btn(LBTN_DISP); /* NR OFF -> SHARP OFF */
        tap_btn(LBTN_DISP); /* SHARP OFF -> REC MODES */
        tap_btn(LBTN_DISP); /* REC MODES -> EXPERIMENTAL */
        for (int k = 0; k < 14; k++) tap_btn(LBTN_DOWN);
        CHECK(strcmp(kern_patches_group_label(LPATCH_GRP_EXPERIMENTAL), "EXPERIMENTAL") == 0, "EXPERIMENTAL tab shown");
        tap_btn(LBTN_DISP); /* EXPERIMENTAL -> ALL */
        tap_btn(LBTN_Q);
        CHECK(kern_module_status(4) == MOD_IDLE, "Camera Patches 5-tab UI cycled cleanly");

        /* Leave all 7 SW ISP patches active with keep_on_exit=0 & keep_boot_hook=0 for Step 5! */
        lantern_settings_t keep0 = *kern_get_settings();
        keep0.tdnr_keep_on_exit = 0;
        keep0.keep_boot_hook    = 0;
        kern_apply_settings(&keep0);
    }

    /* ======================================================================
     * STEP 2: Doom (\GAMES\FREEDOOM.WAD + E1M1 + Audio + Fast RAM-Cached Relaunch)
     * ====================================================================== */
    printf("\n--- Step 2: Doom (\\GAMES\\FREEDOOM.WAD, Audio, Fast Cached Relaunch) ---\n");
    kern_inst_set_sim_active_capture(true);
    CHECK(kern_launch_module(2) < 0, "Doom launch refused while capture job RUNNING");
    kern_inst_set_sim_active_capture(false);

    uint32_t reads_before = g_file_read_calls;
    uint32_t full_commits_before = kern_disp_full_commit_count();
    CHECK(kern_launch_module(2) == 0, "Doom Run #1 loaded \\GAMES\\FREEDOOM.WAD cleanly");
    CHECK(g_file_read_calls == reads_before + 1, "Doom Run #1 read WAD from SD exactly once");
    CHECK(kern_broker_audio_is_active(), "Doom acquired 2ch 48 kHz audio broker");
    CHECK(kern_disp_is_full_mode() && kern_disp_is_game_owner(),
          "A7: Doom owns display in forced full-frame (720x480) mode with anti-clear inhibited");

    for (int t = 0; t < 45; t++) {
        if (t == 25) kern_input_inject(LBTN_AFON, true);
        if (t == 32) kern_input_inject(LBTN_AFON, false);
        host_hal_advance_ms(29);
        kern_step_once();
        host_hal_tick_audio(1024);
    }
    CHECK(mod_doom_last_frames() >= 20 && mod_doom_last_tics() >= 45, "Doom Run #1 rendered E1M1 frames");
    CHECK(kern_disp_full_commit_count() >= full_commits_before + 20,
          "A7: Doom committed >=20 full 720x480 frames (no torn static rows)");
    CHECK(host_hal_audio_frames() >= 40000 && host_hal_audio_peak() > 0 && kern_broker_audio_cb_hits() > 0,
          "Gate #9: Doom Run #1 mixed non-zero DMX SFX audio with cb_hits > 0");
    {
        /* v0.8: Verify ZERO transparent CLUT8 pixels (0x00, 0x0C, 0xF4, 0xFA) in Doom frame! */
        const uint8_t *dfb = kern_disp_get_backbuf();
        uint32_t bad_px = 0;
        for (size_t i = 0; i < (size_t)S5II_PORT2_WIN_W * S5II_PORT2_WIN_H; i++) {
            uint8_t px = dfb[i];
            if (px == 0x00U || px == 0x0CU || px == 0xF4U || px == 0xFAU) bad_px++;
        }
        CHECK(bad_px == 0U, "v0.8: Doom rendered 100% hardware-opaque CLUT8 pixels (0 transparent blacks!)");
    }

    kern_input_inject(LBTN_HOME_CHORD, true);
    kern_step_once();
    CHECK(kern_module_status(2) == MOD_IDLE && !kern_broker_audio_is_active() && !kern_disp_is_game_owner(),
          "Doom Run #1 exited cleanly and released display game-owner lock");

    /* Run #2: Fast RAM-cached relaunch (0 SD reads!) */
    uint32_t reads_before_r2 = g_file_read_calls;
    CHECK(kern_launch_module(2) == 0, "Doom Run #2 relaunched cleanly without reboot");
    CHECK(g_file_read_calls == reads_before_r2, "Doom Run #2 used WAD RAM cache (0 SD reads -> <0.5s launch!)");
    for (int t = 0; t < 25; t++) {
        host_hal_advance_ms(29);
        kern_step_once();
        host_hal_tick_audio(1024);
    }
    CHECK(mod_doom_last_frames() >= 10 && mod_doom_last_tics() == 25, "Doom Run #2 rendered fresh E1M1 frames");
    kern_input_inject(LBTN_HOME_CHORD, true);
    kern_step_once();

    /* ======================================================================
     * STEP 3 & 4: Persistence & Failure Isolation
     * ====================================================================== */
    printf("\n--- Step 3 & 4: Persistence & Failure Isolation ---\n");
    CHECK(kern_inst_dataset_count() == 5, "All 5 persistent datasets survived Doom round-trip");
    lantern_regdiff_t post_diff;
    CHECK(kern_inst_capture_regdiff(base_id, foll_id, &post_diff) == 0 && post_diff.changed_count == 3,
          "Persistent datasets pass CRC32 after Doom");

    /* Clear WAD RAM cache and remove WAD -> graceful MOD_FAILED */
    mod_doom_host_clear_wad_cache();
    unlink(wad_dst);
    CHECK(kern_launch_module(2) != 0 && kern_module_status(2) == MOD_FAILED,
          "Missing WAD handled gracefully (MOD_FAILED, zero crash)");
    CHECK(kern_inst_dataset_count() == 5, "Datasets untouched after missing-WAD failure");

    /* Restore WAD + test export fault isolation */
    symlink(abs_wad, wad_dst);
    kern_broker_set_inject_export_fail(true);
    uint32_t bad_jid = 0;
    CHECK(kern_inst_export_diff(base_id, foll_id, &bad_jid, NULL, 0) < 0, "Induced export failure returned error");
    kern_broker_set_inject_export_fail(false);
    CHECK(kern_launch_module(2) == 0, "Doom still launches after Workbench export failure");
    kern_stop_active_module();

    /* ======================================================================
     * STEP 4B: A9 Home Idle / Thermal Budget Measurement
     * ====================================================================== */
    printf("\n--- Step 4B: A9 Home Idle / Thermal Budget ---\n");
    for (int s = 0; s < 16; s++) {
        host_hal_advance_ms(250);
        kern_step_once();
    }
    lantern_status_page_t *st_page = kern_host_status_page();
    CHECK(home_ui_is_idle() && kern_home_active_ms() > 0 && kern_home_idle_ms() > 0,
          "A9: Home transitions to idle (>3 s) and records active/idle budget counters");
    CHECK(st_page->home_active_ms == kern_home_active_ms() &&
          st_page->home_idle_ms == kern_home_idle_ms() &&
          st_page->audio_cb_hits == kern_broker_audio_cb_hits(),
          "A9: Status page exports home_active_ms, home_idle_ms, audio_cb_hits");
    printf("  INFO: Home budget measured active=%u ms, idle=%u ms, audio_cb_hits=%u\n",
           (unsigned)st_page->home_active_ms, (unsigned)st_page->home_idle_ms,
           (unsigned)st_page->audio_cb_hits);

    /* ======================================================================
     * STEP 4R: RAW mode opens in the live view, SET/DISP toggle the settings
     * ====================================================================== */
    printf("\n--- Step 4R: RAW mode opens in the live view ---\n");
    {
        dump_fb_default_look();
        const uint8_t *fb = kern_disp_get_backbuf();
        const size_t mid = 240U * S5II_PORT2_WIN_W + 360U, top = 10U * S5II_PORT2_WIN_W + 300U;
        CHECK(kern_launch_module(5) == 0 && kern_module_status(5) == MOD_RUNNING, "RAW: module launched");
        kern_step_once();
        CHECK(fb[mid] == LCOL_TRANSP && fb[top] != LCOL_TRANSP,
              "RAW: opens in the live view (clear centre, HUD strip on top)");
        dump_fb("raw_live");
        tap_btn(LBTN_UP);  /* no effect in the live view */
        tap_btn(LBTN_SET);
        CHECK(fb[mid] != LCOL_TRANSP && kern_module_status(5) == MOD_RUNNING, "RAW: SET opens the settings");
        dump_fb("raw_settings");
        tap_btn(LBTN_DISP);
        CHECK(fb[mid] == LCOL_TRANSP && kern_module_status(5) == MOD_RUNNING, "RAW: DISP goes back to the live view");
        tap_btn(LBTN_DISP);
        CHECK(fb[mid] != LCOL_TRANSP, "RAW: DISP opens the settings again");
        tap_btn(LBTN_UP);
        tap_btn(LBTN_UP);
        tap_btn(LBTN_UP);  /* CODEC -> MODE -> LIVE VIEW -> HOME MENU (wraps) */
        dump_fb("raw_settings_home");
        tap_btn(LBTN_SET);
        CHECK(kern_module_status(5) != MOD_RUNNING, "RAW: the HOME MENU row goes back to Home");
        kern_step_once();
        dump_fb("home");
    }

    printf("\n--- Step 4T: AF-ON hold toggles the OS, REC button learning ---\n");
    {
        const uint32_t AFON = 0x00400000U;
        const uint8_t *fb = kern_disp_get_backbuf();
        const size_t top = 10U * S5II_PORT2_WIN_W + 300U;
        lantern_settings_t ts = *kern_get_settings();
        ts.toggle_hotkey = LTOGGLE_AFON_HOLD;
        (void)kern_apply_settings(&ts);
        kern_input_flush();
        kern_input_clear_toggle();
        CHECK(kern_os_is_visible() && kern_launch_module(5) == 0, "Toggle: RAW open before the hold");
        kern_step_once();

        kern_input_host_banks(0, 0, AFON);
        host_hal_advance_ms(300);
        kern_step_once();
        CHECK(kern_os_is_visible(), "Toggle: a 300 ms AF-ON press does not hide the OS");
        host_hal_advance_ms(250);
        kern_step_once();
        CHECK(!kern_os_is_visible() && !kern_input_get_suppress() && kern_module_status(5) != MOD_RUNNING,
              "Toggle: AF-ON held 0.5 s hides the OS and hands the buttons to the camera");
        kern_input_host_banks(0, 0, 0);
        kern_step_once();
        kern_step_once();
        CHECK(!kern_os_is_visible(), "Toggle: releasing AF-ON keeps the camera menus up");

        /* Main loop busy for the whole hold: the hook's own timestamps still count it. */
        kern_input_host_banks(0, 0, AFON);
        host_hal_advance_ms(700);
        kern_input_host_banks(0, 0, 0);
        kern_step_once();
        CHECK(kern_os_is_visible() && kern_module_status(5) == MOD_RUNNING && fb[top] != LCOL_TRANSP,
              "Toggle: a hold that ended while the loop was busy shows the OS and reopens RAW live view");

        kern_input_host_banks(0, 0, AFON);
        host_hal_advance_ms(200);
        kern_input_host_banks(0, 0, 0);
        host_hal_advance_ms(600);
        kern_step_once();
        CHECK(kern_os_is_visible(), "Toggle: a short AF-ON tap does nothing");

        /* The toggle ends a RAW take cleanly instead of being lost while recording blocks. */
        kern_stop_active_module();
        kern_input_host_banks(0, 0, AFON);
        host_hal_advance_ms(600);
        kern_input_poll_hw();
        CHECK(kern_input_toggle_triggered(), "Toggle: hold latched before a take");
        lantern_raw_rec_cfg_t tcfg = { S5RV_CODEC_LOG8_DPCM, S5RV_CROP_FULL, S5RV_REC_STREAM, 0U, 40U };
        lantern_raw_rec_result_t tres;
        memset(&tres, 0, sizeof(tres));
        int trc = kern_raw_record(&tcfg, &tres, NULL, NULL);
        CHECK(trc == 0 && tres.frames_recorded >= 1U && tres.frames_recorded < 40U,
              "Toggle: AF-ON hold stops a RAW take cleanly (file kept)");
        kern_input_host_banks(0, 0, 0);
        kern_step_once();
        CHECK(!kern_os_is_visible(), "Toggle: ...then the OS hides");
        kern_input_host_banks(0, 0, AFON);
        host_hal_advance_ms(600);
        kern_step_once();
        kern_input_host_banks(0, 0, 0);
        kern_step_once();
        CHECK(kern_os_is_visible(), "Toggle: shown again");
        kern_stop_active_module();

        /* REC: default guess, then learn a bit in bank 1 with a press and release. */
        lantern_input_ev_t ev;
        kern_input_flush();
        kern_input_host_banks(0x800U, 0, 0);
        kern_input_poll_hw();
        bool got_rec = false;
        while (kern_input_pop(&ev)) if (ev.btn == LBTN_REC && ev.pressed) got_rec = true;
        CHECK(got_rec, "REC: bank 0 bit 0x800 is REC until learned");
        kern_input_host_banks(0, 0, 0);
        kern_input_poll_hw();
        kern_input_flush();

        uint8_t lb = 9; uint32_t lm = 0;
        kern_input_host_banks(0, 0x00000100U, 0);          /* a dial already in a position */
        kern_input_learn_rec_start();
        kern_input_host_banks(0x10U, 0x00000100U, 0);      /* SET (known) is ignored */
        kern_input_host_banks(0, 0x00000100U, 0);
        CHECK(kern_input_learn_rec_state(&lb, &lm) == 1, "REC learn: known buttons are ignored");
        kern_input_host_banks(0, 0x00080100U, 0);
        CHECK(kern_input_learn_rec_state(&lb, &lm) == 1, "REC learn: waits for the release");
        kern_input_host_banks(0, 0x00000100U, 0);
        CHECK(kern_input_learn_rec_state(&lb, &lm) == 2 && lb == 1U && lm == 0x00080000U,
              "REC learn: found bank 1 bit 0x80000");
        kern_input_learn_rec_stop();
        lantern_settings_t ns = *kern_get_settings();
        ns.rec_bank = lb; ns.rec_mask = lm;
        CHECK(kern_apply_settings(&ns) == 0 && kern_get_settings()->rec_mask == 0x00080000U,
              "REC learn: saved to settings");
        kern_input_flush();
        kern_input_host_banks(0x800U, 0x00080100U, 0);
        kern_input_poll_hw();
        int recs = 0;
        while (kern_input_pop(&ev)) if (ev.btn == LBTN_REC && ev.pressed) recs++;
        CHECK(recs == 1, "REC: the learned bit sends REC, the old guess no longer does");
        kern_input_host_banks(0, 0x00000100U, 0);
        kern_input_poll_hw();
        ns = *kern_get_settings();
        ns.rec_bank = 0U; ns.rec_mask = 0x10U;               /* SET can't become REC */
        (void)kern_apply_settings(&ns);
        CHECK(kern_get_settings()->rec_bank == 0U && kern_get_settings()->rec_mask == 0x800U,
              "REC: a known button is refused and the default comes back");
        kern_input_host_banks(0, 0, 0);
        kern_input_poll_hw();
        kern_input_flush();

        /* Settings > REC Button: the same learning from the page */
        CHECK(kern_launch_module(3) == 0, "REC page: Settings open");
        tap_btn(LBTN_DOWN);
        tap_btn(LBTN_DOWN);           /* row 2: REC Button */
        tap_btn(LBTN_SET);
        kern_input_host_banks(0, 0, 0x00000200U);   /* REC learned in bank 2 this time */
        kern_step_once();
        kern_input_host_banks(0, 0, 0);
        kern_step_once();
        dump_fb("rec_learn");
        tap_btn(LBTN_SET);
        CHECK(kern_get_settings()->rec_bank == 2U && kern_get_settings()->rec_mask == 0x200U &&
              kern_module_status(3) == MOD_RUNNING,
              "REC page: press and release, SET saves bank 2 bit 0x200 and returns to Settings");
        tap_btn(LBTN_Q);
        lantern_settings_t rs = *kern_get_settings();
        rs.rec_bank = 0U; rs.rec_mask = 0x800U;
        (void)kern_apply_settings(&rs);
    }

    printf("\n--- Step 4D: Display Probe and the own-GR0 mapping ---\n");
    {
        uint64_t o = 0;
        CHECK(kern_disp_own_map(S5II_PORT2_BASE_A, &o) && o == LANTERN_DISP_OWN_BASE &&
              kern_disp_own_map(S5II_PORT2_BASE_A + 2U * S5II_PORT2_BUF_STRIDE + 0x40U, &o) &&
              o == LANTERN_DISP_OWN_BASE + 0x40U,
              "Own GR0: each Port-2 buffer (VA form) maps to the private buffer, offset kept");
        CHECK(kern_disp_own_map(0x23CCE000ULL, &o) && o == LANTERN_DISP_OWN_BASE - 0x100000000ULL,
              "Own GR0: the register form (VA - 4 GiB) maps to the private buffer in that form");
        CHECK(kern_disp_own_map(0x423DFE000ULL, &o) && o == LANTERN_DISP_OWN_BASE + 0x300000000ULL &&
              kern_disp_own_map(0x423DFE000ULL + 0x80U, &o) && o == LANTERN_DISP_OWN_BASE + 0x300000080ULL &&
              !kern_disp_own_map(LANTERN_DISP_OWN_BASE + 0x300000000ULL, &o),
              "Own GR0: the uncached alias the firmware commits (0x4_23DFE000, buffer C) maps to the "
              "private buffer's alias");
        CHECK(!kern_disp_own_map(0x123B9E000ULL - 0x1000U, &o) &&
              !kern_disp_own_map(S5II_PORT2_BASE_A + 3U * S5II_PORT2_BUF_STRIDE, &o) &&
              !kern_disp_own_map(LANTERN_DISP_OWN_BASE, &o),
              "Own GR0: other planes' buffers (and the private one) are left alone");
        const uint8_t *fb = kern_disp_get_backbuf();
        CHECK(kern_launch_module(6) == 0 && kern_module_status(6) == MOD_RUNNING &&
              count_nonblack_pixels(fb) > 2000, "Display Probe: opens and draws");
        dump_fb("dprobe");
        tap_btn(LBTN_SET);
        CHECK(!kern_disp_own_requested() && kern_module_status(6) == MOD_RUNNING,
              "Display Probe: own GR0 refused without firmware, screen stays");
        tap_btn(LBTN_Q);
        CHECK(kern_module_status(6) != MOD_RUNNING, "Display Probe: Q goes back to Home");
    }

    /* Docs only (LB_FB_DUMP_DIR set): a tour of the screens for the README, no checks. A few
     * noise reduction patches and a recording mode are on, so the lists show more than stock. */
    if (getenv("LB_FB_DUMP_DIR")) {
        static const char *const k_tour_on[] = {
            "tdnr_alpha", "r2y_ynr", "r2y_edgenr_cnr", "cnr_otf_c", "r2y_edge", "6k_xpan240_48p",
        };
        printf("\n--- Docs: screen tour ---\n");
        dump_fb_default_look();
        for (size_t i = 0; i < sizeof(k_tour_on) / sizeof(k_tour_on[0]); i++)
            (void)kern_patches_set_by_id(k_tour_on[i], 1U);
        home_ui_init();
        kern_step_once();
        dump_fb("tour_home");
        tap_btn(LBTN_RIGHT);
        dump_fb("tour_tools");
        tap_btn(LBTN_RIGHT);
        dump_fb("tour_extras");
        home_ui_init();
        if (kern_launch_module(4) == 0) {           /* Camera Patches: ALL, NR, SHARP, MODES */
            kern_step_once();
            dump_fb("tour_patches_0");
            for (int g = 1; g < 4; g++) {
                char name[32];
                tap_btn(LBTN_DISP);
                snprintf(name, sizeof(name), "tour_patches_%d", g);
                dump_fb(name);
            }
            tap_btn(LBTN_Q);
        }
        if (kern_launch_module(3) == 0) {           /* Settings */
            kern_step_once();
            dump_fb("tour_settings");
            tap_btn(LBTN_Q);
        }
        for (size_t i = 0; i < sizeof(k_tour_on) / sizeof(k_tour_on[0]); i++)
            (void)kern_patches_set_by_id(k_tour_on[i], 0U);
        home_ui_init();
        kern_step_once();
    }

    /* ======================================================================
     * STEP 5: Ordered Shutdown
     * ====================================================================== */
    printf("\n--- Step 5: Ordered Shutdown ---\n");
    kern_request_shutdown();
    CHECK(kern_step_once() == false, "Kernel stopped on shutdown");
    lantern_kernel_teardown_common(false);
    CHECK(!kern_broker_is_gr1_hidden(), "GR1 HUD restored");
    CHECK(!kern_input_is_hooked(), "TSK4302 unhooked");
    CHECK(!kern_input_btn_boot_hook_armed(), "Safe unload: boot hook remains disarmed on exit");
    kern_input_install_btn_boot_hook();
    CHECK(!kern_input_btn_boot_hook_armed(), "Safe unload: kern_input_install_btn_boot_hook() refuses to arm");
    CHECK(!kern_broker_audio_is_active(), "Audio stopped");
    CHECK(kern_disp_get_backbuf()[0] == LCOL_TRANSP, "Port-2 cleared to 0xFA");
    {
        lantern_isp_status_t isp_after;
        kern_get_isp_status(&isp_after);
        CHECK(isp_after.active_patches == 0U &&
              isp_after.tdnr_nr0_word == 0x8080U && isp_after.tdnr0_wght0 == 1024U &&
              kern_patches_host_read_code32(S5II_SW_TDNR_ALPHA_SEL_VA) == S5II_SW_TDNR_ALPHA_SEL_STOCK &&
              kern_patches_host_read_code32(S5II_SW_TDNR_ALPHA_LO_VA)  == S5II_SW_TDNR_ALPHA_LO_STOCK &&
              kern_patches_host_read_code32(S5II_SW_TDNR_ALPHA_HI_VA)  == S5II_SW_TDNR_ALPHA_HI_STOCK &&
              kern_patches_host_read_code32(S5II_SW_R2Y_YNR_VA)        == S5II_SW_R2Y_YNR_STOCK &&
              kern_patches_host_read_code32(S5II_SW_R2Y_EDGENR_VA)     == S5II_SW_R2Y_EDGENR_STOCK &&
              kern_patches_host_read_code32(S5II_SW_R2Y_HIGHEDGE_VA)   == S5II_SW_R2Y_HIGHEDGE_STOCK &&
              kern_patches_host_read_code32(S5II_SW_CNR_OTFC_0_VA)     == S5II_SW_CNR_OTFC_0_STOCK &&
              isp_after.b2r_hpf_ctl == 1U,
              "v1.3: Teardown auto-restored ALL SW ISP bypass opcodes & 3DNR table to stock");
    }

    char rm_cmd[384];
    snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf %s", sd_dir);
    (void)system(rm_cmd);

    printf("\n=== Lightbulb OS v1.8 Release Test: %s (failures=%d) ===\n",
           g_failures == 0 ? "ALL GATES PASSED" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}

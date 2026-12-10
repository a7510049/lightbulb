#ifndef LANTERN_SVC_H
#define LANTERN_SVC_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ============================================================================
 * Lumix Lightbulb OS v0.4 — Internal Service ABI v0 & Instrument Contracts
 *
 * A1: Versioned internal service ABI (no fixed public jump-table). Modules
 *     declare min_abi_major/minor and required_svc_mask; missing service fails
 *     BEFORE focus/display grab. Zero module-facing MMIO.
 * ============================================================================ */

#define LANTERN_SVC_ABI_MAJOR   0U
#define LANTERN_SVC_ABI_MINOR   9U

#define LANTERN_SVC_DISP        (1U << 0)
#define LANTERN_SVC_INPUT       (1U << 1)
#define LANTERN_SVC_AUDIO       (1U << 2)
#define LANTERN_SVC_FILE_READ   (1U << 3)
#define LANTERN_SVC_FILE_WRITE  (1U << 4)
#define LANTERN_SVC_CAPTURE     (1U << 5)
#define LANTERN_SVC_DATASET     (1U << 6)
#define LANTERN_SVC_JOBS        (1U << 7)
#define LANTERN_SVC_SETTINGS    (1U << 8)
#define LANTERN_SVC_ALL_KNOWN   ((1U << 9) - 1U)

/* Hardware-Verified S5 II Port-2 CLUT8 Palette Indices (0x1_1E8A_0640 / 0x1_16DF_9848)
 * Every solid color below is verified A=0xFF (live A=64, 100% opaque — zero live-view bleed!).
 * Translucent dark shades (0xFC/0xE6/0x8F) are provided for customizable background opacity. */
#define LCOL_BLACK              0x01U  /* A=0xFF RGB=(  1,  1,  1) Pure opaque black */
#define LCOL_PANEL              0x0EU  /* A=0xFF RGB=( 26, 26, 26) Opaque dark charcoal */
#define LCOL_DKGRAY             0x16U  /* A=0xFF RGB=( 49, 52, 55) Opaque dark slate */
#define LCOL_MIDGRAY            0x19U  /* A=0xFF RGB=( 60, 60, 60) Opaque mid-dark gray */
#define LCOL_GRAY               0x37U  /* A=0xFF RGB=( 93,105,136) Opaque steel gray */
#define LCOL_LTGRAY             0xB8U  /* A=0xFF RGB=(208,208,208) Opaque light gray */
#define LCOL_WHITE              0x02U  /* A=0xFF RGB=(255,255,255) Opaque pure white */
#define LCOL_YELLOW             0x06U  /* A=0xFF RGB=(255,179, 22) Opaque gold yellow */
#define LCOL_ORANGE             0x83U  /* A=0xFF RGB=(240,110,  0) Opaque orange */
#define LCOL_RED                0x24U  /* A=0xFF RGB=(242,  5,  5) Opaque red */
#define LCOL_DARKRED            0x17U  /* A=0xFF RGB=(125, 27, 19) Opaque dark red */
#define LCOL_GREEN              0x07U  /* A=0xFF RGB=( 28,215, 24) Opaque bright green */
#define LCOL_DARKGREEN          0x80U  /* A=0xFF RGB=( 40, 70, 40) Opaque forest green */
#define LCOL_CYAN               0x08U  /* A=0xFF RGB=( 71,193,216) Opaque cyan */
#define LCOL_BLUE               0x14U  /* A=0xFF RGB=(  2,  3,242) Opaque royal blue */
#define LCOL_NAVY               0x10U  /* A=0xFF RGB=(  6, 47, 64) Opaque deep navy */
/* Refined cinema-grade opaque CLUT8 palette (verified A=0xFF from 0x1_1E8A_0640) */
#define LCOL_SUBTLE             0x1EU  /* A=0xFF RGB=( 68, 71, 73) Hairline AMOLED border */
#define LCOL_BORDER_SOFT        0x32U  /* A=0xFF RGB=( 93, 96, 97) Neutral soft border */
#define LCOL_DIM_GRAY           0x98U  /* A=0xFF RGB=(143,143,143) Muted secondary text */
#define LCOL_OFFWHITE           0xC8U  /* A=0xFF RGB=(222,222,222) Soft clean white */
#define LCOL_ICE                0x69U  /* A=0xFF RGB=(161,200,238) Mild cinema ice-blue */
#define LCOL_SAGE               0x59U  /* A=0xFF RGB=(136,181,173) Muted sage teal */
#define LCOL_TEAL_DARK          0x30U  /* A=0xFF RGB=( 54,104,133) Cinema dark slate-teal */
#define LCOL_MINT               0xE8U  /* A=0xFF RGB=( 95,192,134) Soft mint OK */
#define LCOL_PALE_MINT          0xEAU  /* A=0xFF RGB=(204,236,217) Pale forest text */
#define LCOL_PINE               0x25U  /* A=0xFF RGB=( 44, 99, 70) Deep pine selection */
#define LCOL_SAND               0xC4U  /* A=0xFF RGB=(254,220,124) Mild warm sand warn */
#define LCOL_PEACH              0x66U  /* A=0xFF RGB=(243,172,124) Warm tungsten accent */
#define LCOL_CREAM              0xD3U  /* A=0xFF RGB=(255,239,181) Soft warm off-white */
#define LCOL_BRONZE             0x82U  /* A=0xFF RGB=( 90, 80, 50) Dark bronze selection */
#define LCOL_CRIMSON            0x2FU  /* A=0xFF RGB=(196, 46, 41) Muted cinema crimson */
#define LCOL_WINE               0x13U  /* A=0xFF RGB=(111, 19, 16) Deep dark wine */
#define LCOL_ROSEWOOD           0x84U  /* A=0xFF RGB=( 90, 40, 40) Muted rosewood selection */
#define LCOL_CORAL              0x62U  /* A=0xFF RGB=(218,168,157) Soft astro-red accent */
#define LCOL_SHADE70            0xFCU  /* A=0xB3 RGB=(  1,  1,  1) 70% dark tint */
#define LCOL_SHADE50            0xE6U  /* A=0x80 RGB=(  1,  1,  1) 50% dark tint */
#define LCOL_SHADE35            0x8FU  /* A=0x58 RGB=(  1,  1,  1) 35% dark tint */
#define LCOL_TRANSP             0xFAU  /* A=0x00 100% transparent */

typedef struct {
    uint8_t bg;
    uint8_t header_bg;
    uint8_t panel_bg;
    uint8_t card_bg;
    uint8_t sel_bg;
    uint8_t sel_fg;
    uint8_t border;
    uint8_t sel_border;
    uint8_t fg;
    uint8_t fg_dim;
    uint8_t accent;
    uint8_t ok;
    uint8_t warn;
    uint8_t err;
} lantern_theme_t;

typedef enum {
    LTHEME_MIDNIGHT      = 0,
    LTHEME_HIGH_CONTRAST = 1,
    LTHEME_AMBER_NIGHT   = 2,
    LTHEME_MATRIX_GREEN  = 3,
    LTHEME_SLATE_MONO    = 4,
    LTHEME_CRIMSON_DARK  = 5,
    LTHEME_COUNT         = 6,
} lantern_theme_id_t;

typedef enum {
    LBG_SOLID_BLACK = 0,  /* 0x01 (100% opaque black — zero live-view bleed) */
    LBG_TINT_70     = 1,  /* 0xFC (70% dark translucent HUD) */
    LBG_TINT_50     = 2,  /* 0xE6 (50% dark translucent HUD) */
    LBG_TINT_35     = 3,  /* 0x8F (35% dark translucent HUD) */
    LBG_CLEAR       = 4,  /* 0xFA (0% clear floating overlay) */
    LBG_COUNT       = 5,
} lantern_bg_mode_t;

typedef enum {
    LACCENT_DEFAULT = 0,
    LACCENT_CYAN    = 1,
    LACCENT_YELLOW  = 2,
    LACCENT_GREEN   = 3,
    LACCENT_ORANGE  = 4,
    LACCENT_RED     = 5,
    LACCENT_WHITE   = 6,
    LACCENT_COUNT   = 7,
} lantern_accent_id_t;

typedef enum {
    LTOGGLE_AFON_HOLD = 0,  /* Hold AF-ON >= 500 ms (default: dedicated thumb button!) */
    LTOGGLE_DISP_Q    = 1,  /* Simultaneous DISP + Q chord */
    LTOGGLE_Q_HOLD    = 2,  /* Hold Q >= 600 ms */
    LTOGGLE_DISP_HOLD = 3,  /* Hold DISP >= 600 ms */
    LTOGGLE_AFON_DISP = 4,  /* Simultaneous AF-ON + DISP chord */
    LTOGGLE_PLAY_HOLD = 5,  /* Hold PLAY >= 600 ms */
    LTOGGLE_SET_HOLD  = 6,  /* Hold MENU/SET >= 600 ms */
    LTOGGLE_COUNT     = 7,
} lantern_toggle_mode_t;

typedef enum {
    LTDNR_STOCK      = 0,  /* 0x8080 =  1.00x (Panasonic stock NR -5..+2) */
    LTDNR_WGHT_2X    = 1,  /* 0xFF80 =  1.99x (higher Wght -> less temporal NR) */
    LTDNR_WGHT_4X    = 2,  /* 0xFF40 =  3.98x (4x midtone Wght -> less temporal NR) */
    LTDNR_WGHT_MAX   = 3,  /* 0xFF10 = 15.94x -> Wght=[2047..2047] (hw max) */
    LTDNR_HALF       = 4,  /* 0x4080 =  0.50x (more temporal smoothing) */
    LTDNR_ZERO       = 5,  /* 0x0080 =  0.00x -> Wght=[0..0] (MAX smoothing) */
    LTDNR_COUNT      = 6,
} lantern_tdnr_preset_t;

typedef enum {
    LCHORD_BOTH       = 0,
    LCHORD_DISPQ_ONLY = 1,
    LCHORD_QHOLD_ONLY = 2,
    LCHORD_COUNT      = 3,
} lantern_chord_mode_t;

typedef struct {
    uint8_t audio_enabled;
    uint8_t speaker_vol;
    uint8_t hide_gr1;
    uint8_t ui_large_font;
    uint8_t theme_id;
    uint8_t doom_warp_e1m1;
    uint8_t doom_keymap;
    uint8_t home_chord_mode;
    uint8_t wad_keep_cached;
    uint8_t auto_shutdown_min;
    /* v0.5 customization & v0.6 dedicated Camera Patches ISP controls */
    uint8_t bg_mode;           /* lantern_bg_mode_t (default LBG_SOLID_BLACK) */
    uint8_t accent_override;   /* lantern_accent_id_t */
    uint8_t toggle_hotkey;     /* lantern_toggle_mode_t (default LTOGGLE_PLAY_HOLD) */
    uint8_t tdnr_preset;       /* lantern_tdnr_preset_t (default LTDNR_STOCK) */
    uint8_t tdnr_all_floor;    /* 1 = patch idx 0..14 (NR 0..7), 0 = idx 0 (NR 0) only */
    uint8_t tdnr_keep_on_exit; /* 0 = restore all patches to stock on OS exit, 1 = keep */
    uint8_t show_isp_bar;      /* 1 = show live IMX410 + ISP telemetry on Home */
    uint8_t patch_tdnr_alpha_bypass;  /* 1 = TDNR_ALPHASEL=1, ALPHAVAL=0x00FFFFFF */
    uint8_t patch_r2y_ynr_off;        /* 1 = R2Y YNR (+0x2F00) bits[1:0] = 0 */
    uint8_t patch_r2y_edge_off;       /* 1 = R2Y High/Med/Low Edge (+0x2F80/3000/3080) bit 0 = 0 */
    uint8_t patch_r2y_edgenr_cnr_off; /* 1 = R2Y EdgeNR (+0x2F40) & ColorNR (+0x3400) bit 0 = 0 */
    uint8_t patch_cnr_otf_c_off;      /* 1 = Post-R2Y CNR OTF_C SW bypass (IM_CNR_OTF_Ctrl_C) */
    uint8_t patch_b2r_hpf_off;        /* 1 = B2R Demosaic HPF (+0x970) bit 0 = 0 */
    uint8_t keep_boot_hook;           /* 1 = arm volatile AF-ON+DISP SD boot hook on OS exit */
    uint8_t show_experimental;        /* 0 = hide experimental patches until enabled in Settings */
    /* RAW VIDEO choices, kept across boots in BULBCFG.TXT */
    uint8_t raw_codec;                /* s5rv_codec_t */
    uint8_t raw_crop;                 /* s5rv_crop_t */
    uint8_t raw_mode;                 /* s5rv_rec_mode_t */
    uint8_t raw_audio;                /* 1 = record mic audio into the clip */
    uint8_t raw_split;                /* 0 = one file per take, 1 = new file every 3.5 GB (~4 min) */
    uint8_t raw_hud;                  /* LRAW_HUD_* bits shown on the REC HUD */
    uint8_t raw_iso_model;            /* manual ISO, as s5r2_iso_model_of (0 = not set) */
    uint8_t raw_iso_camera;           /* 1 = follow the camera's ISO (raw_iso_model when unreadable) */
    /* The camera's REC button as a k19 bank bit, learned in Settings > REC Button */
    uint8_t  rec_bank;                /* 0..2 */
    uint8_t  ui_lang;                 /* 0 = English, 1 = Traditional Chinese */
    uint32_t rec_mask;                /* one bit; 0x800 in bank 0 until learned */
} lantern_settings_t;

#define LRAW_ISO_CAMERA 0xFFU         /* lantern_raw_rec_cfg_t.iso_model: read the camera's ISO */

/* REC HUD items (lantern_settings_t.raw_hud) */
#define LRAW_HUD_TIMECODE   (1U << 0) /* HH:MM:SS:FF record-run timecode (else MM:SS) */
#define LRAW_HUD_CLIPNAME   (1U << 1) /* RAWnnn being written */
#define LRAW_HUD_AUDIO      (1U << 2) /* L/R level meters */
#define LRAW_HUD_HISTOGRAM  (1U << 3) /* 16-bin RAW histogram */
#define LRAW_HUD_TECH       (1U << 4) /* fps, MB/s, encode ms */
#define LRAW_HUD_GUIDES     (1U << 5) /* crop frame lines */
#define LRAW_HUD_COUNT      6U
#define LRAW_HUD_DEFAULT    0x3FU

typedef struct {
    uint16_t tdnr_nr0_word;    /* live 0x1_0F88_3E7E */
    uint16_t tdnr0_wght0;      /* live TDNR0 +0x4B0 [15:0] */
    uint32_t b2b_elf_en;       /* live 0x1_10C8_5C9C */
    uint32_t b2r_hpf_ctl;      /* live 0x1622_0970 */
    uint32_t tdnr_alphasel;    /* live 0x162C_0780 */
    uint32_t tdnr_alphaval;    /* live 0x162C_0784 */
    uint32_t tdnr_spnr0_en;    /* live 0x162C_0680 */
    uint32_t tdnr_spnr1_en;    /* live 0x162C_0700 */
    uint32_t r2y_ynr_ctl;      /* live 0x1630_2F00 */
    uint32_t r2y_edgenr_ctl;   /* live 0x1630_2F40 */
    uint32_t r2y_high_edge;    /* live 0x1630_2F80 */
    uint32_t r2y_med_edge;     /* live 0x1630_3000 */
    uint32_t r2y_low_edge;     /* live 0x1630_3080 */
    uint32_t r2y_color_nr;     /* live 0x1630_3400 */
    uint32_t cnr_otf_c_en;     /* live 0x1640_5000 */
    uint32_t cnr_otf_y_en;     /* live 0x1640_5D00 */
    int16_t  imx410_mode_idx;  /* 0..23 or -1 if unknown */
    uint8_t  active_patches;   /* count of enabled camera patches */
    uint8_t  _pad;
    char     imx410_label[24]; /* e.g. "6K 6064x4040 1x1" */
    uint8_t  preconditions_ok; /* 1 if MC8223 FW 3.7 + 0xA680 verified */
    uint8_t  os_visible;       /* 1 = OS visible, 0 = Camera Passthrough */
    uint8_t  _pad2[2];
} lantern_isp_status_t;

typedef enum {
    LBTN_NONE       = 0,
    LBTN_LEFT       = 1,
    LBTN_RIGHT      = 2,
    LBTN_UP         = 3,
    LBTN_DOWN       = 4,
    LBTN_SET        = 5,
    LBTN_PLAY       = 6,
    LBTN_DISP       = 7,
    LBTN_Q          = 8,
    LBTN_REC        = 9,
    LBTN_SHUTTER    = 10,
    LBTN_AFON       = 11,
    LBTN_JOY_PRESS  = 12,
    LBTN_HOME_CHORD = 13,
    LBTN_TOGGLE_OS  = 14,
    LBTN_COUNT
} lantern_btn_t;

typedef struct {
    uint8_t  btn;
    uint8_t  pressed;
    uint16_t _pad;
    uint32_t time_ms;
} lantern_input_ev_t;

/* Display Probe: what goes through the firmware's GR plane commit (see kern_disp_own.c). */
typedef struct {
    uint32_t hits;
    uint32_t last_ms;
    uint64_t addr;            /* buffer address the firmware asked for */
    uint32_t stride, w, h;    /* descriptor words +8/+0xC/+0x10 (set-descriptor calls only) */
    uint32_t caller;          /* low 32 bits of the call site */
} lantern_disp_plane_t;

typedef struct {
    int32_t  hook_rc;         /* 0 hooked; <0 why not (signature, cave busy, host) */
    uint8_t  hooked;
    uint8_t  own_on;          /* experiment requested */
    uint8_t  own_effective;   /* a GR0 address register points at the private buffer */
    uint8_t  pipes_seen;      /* bit per pipe with a GR0 commit */
    uint32_t site_hits[4];    /* desc@3B7D0, desc@4E950, addr@3B7B4, addr@4E964 */
    uint32_t redirected;      /* GR0 commits rewritten to the private buffer */
    uint32_t unmapped;        /* GR0 commits while on that were not a Port-2 buffer */
    uint32_t forced;          /* commits Lightbulb made itself to switch at once */
    uint32_t uptime_ms;
    uint64_t own_addr;        /* private buffer address as handed to the firmware */
    lantern_disp_plane_t plane[4][2];   /* [pipe][0 = GR0, 1 = GR1] */
    uint32_t gr0_reg[4];      /* GR0 address register (pipes seen, and pipe 1) */
    uint32_t shadow_plane[4];
    uint64_t shadow_addr[4];
    uint64_t committed[4][2]; /* first 16 bytes of the committed descriptor */
} lantern_disp_probe_t;

/* A TSK4302 message kind seen while learning the REC button (not a k19 button packet). */
typedef struct {
    uint32_t src;
    uint32_t event_id;
    uint32_t count;
} lantern_input_census_t;

typedef void (*lantern_audio_mix_cb_t)(int16_t *dst_lr, uint32_t frames, uint32_t rate_hz);
typedef void (*lantern_progress_cb_t)(size_t bytes_done, size_t max_bytes, void *ctx);

/* P0: Streaming/append SD file modes */
typedef enum {
    LANTERN_FMODE_READ   = 0,
    LANTERN_FMODE_WRITE  = 1,
    LANTERN_FMODE_APPEND = 2,
} lantern_file_mode_t;

/* ============================================================================
 * Instrument Service Types: regsnap / regdiff / frame_probe / timing / jobs
 * ============================================================================ */
#define LANTERN_MAX_SNAP_REGS   96
#define LANTERN_MAX_DATASETS    16
#define LANTERN_MAX_JOBS        32

typedef enum {
    LANTERN_CAP_INVALID  = 0,
    LANTERN_CAP_COMPLETE = 1,
    LANTERN_CAP_PARTIAL  = 2,
} lantern_cap_quality_t;

typedef enum {
    LANTERN_REG_SRC_MMIO32 = 0,
    LANTERN_REG_SRC_CRUS16 = 1,
    LANTERN_REG_SRC_RAM32  = 2,
} lantern_reg_src_t;

typedef struct {
    const char *group;
    const char *name;
    uint64_t    addr;
    uint8_t     src;
    uint8_t     _pad[3];
} lantern_reg_desc_t;

typedef struct {
    uint32_t              id;
    uint32_t              magic;
    char                  label[32];
    char                  fw_id[20];
    uint64_t              cntvct_ticks;
    uint32_t              cntvct_hz;
    uint32_t              uptime_ms;
    uint32_t              job_id;
    uint8_t               quality;
    uint8_t               reg_count;
    uint8_t               missing_count;
    uint8_t               _pad;
    uint64_t              missing_bitmap[2]; /* supports up to 128 registers */
    uint32_t              values[LANTERN_MAX_SNAP_REGS];
    uint32_t              crc32;
} lantern_regsnap_t;

typedef enum {
    LANTERN_DIFF_SAME           = 0,
    LANTERN_DIFF_CHANGED        = 1,
    LANTERN_DIFF_MISSING_BASE   = 2,
    LANTERN_DIFF_MISSING_FOLLOW = 3,
    LANTERN_DIFF_MISSING_BOTH   = 4,
} lantern_diff_kind_t;

typedef struct {
    uint32_t base_id;
    uint32_t follow_id;
    uint8_t  quality;
    uint8_t  reg_count;
    uint8_t  changed_count;
    uint8_t  missing_count;
    uint8_t  kind[LANTERN_MAX_SNAP_REGS];
    uint32_t base_val[LANTERN_MAX_SNAP_REGS];
    uint32_t follow_val[LANTERN_MAX_SNAP_REGS];
} lantern_regdiff_t;

typedef enum {
    LANTERN_FRAME_UNAVAILABLE = 0,
    LANTERN_FRAME_CAPTURED    = 1,
    LANTERN_FRAME_ERROR       = 2,
} lantern_frame_status_t;

typedef struct {
    uint8_t  status;         /* lantern_frame_status_t */
    uint8_t  _pad[3];
    uint64_t cntvct_ticks;
    uint64_t pwsa_phys;      /* live PWCH0 PWSA0 64-bit DMA address */
    uint32_t width_px;       /* P2M0 P2MHW */
    uint32_t height_lines;   /* P2M0 P2MVW */
    uint32_t stride_bytes;   /* PWCH0 PWLSIZE */
    uint32_t bytes_copied;   /* bounded <= LANTERN_FRAME_POOL_SIZE */
    uint32_t vd_period_us;   /* measured 24 MHz VD/PWSA0 transition period */
    uint32_t vd_samples;     /* transitions observed during vdtime window */
    uint32_t crc32;
    char     detail[64];
} lantern_frame_probe_t;

typedef struct {
    uint64_t cntvct_ticks;
    uint32_t disp_commit_us;
    uint32_t disp_commits;
    uint32_t pwch0_trg;
    uint32_t pwch0_intflg;
    uint32_t pwch0_pwsa0_l;
    uint32_t pwch0_lsize;
    uint32_t disp_gr0_addr;
} lantern_timing_sample_t;

typedef struct {
    uint64_t sensor_ptr;
    uint64_t b2r0_addr;
    uint64_t first_active_pwsa;
    uint32_t first_active_stride;
    uint32_t bytes_written;
    uint8_t  sen_active_cnt;
    uint8_t  sro_active_cnt;
    uint8_t  b2b_active_cnt;
    uint8_t  _pad;
    char     first_active_name[20];
    char     out_path[64];
    char     detail[64];
} lantern_raw_probe_summary_t;

typedef void (*lantern_sd_bench_cb_t)(uint32_t pass_idx, uint32_t pass_total,
                                      const char *chunk_label, uint32_t mbps_x10,
                                      bool finished_pass, void *ctx);

typedef struct {
    uint32_t total_bytes;
    uint32_t chunk_bytes;
    uint32_t chunks_written;
    uint32_t total_ms;
    uint32_t mbps_x10;           /* Honest sustained MB/s * 10 (no FP/NEON in kernel!) */
    uint32_t best_chunk_kib;     /* Winning dfs_write chunk size in KiB (64/256/1024/4096) */
    uint32_t sweep_mbps_x10[4];  /* Per-size MB/s * 10 for [64K, 256K, 1M, 4M] */
    uint32_t sustained_64m_mbps_x10;     /* 64 MiB sustained 4M endurance pass overall MB/s * 10 */
    uint32_t sustained_tail_mbps_x10;    /* Last 48 MiB (post-SLC cache) MB/s * 10 */
    uint32_t sustained_min_chunk_mbps_x10; /* Slowest single 4 MiB chunk MB/s * 10 */
    uint32_t sustained_max_ms;           /* Worst 4 MiB chunk stall (ms) during 64 MiB pass */
    uint32_t min_chunk_ms;
    uint32_t avg_chunk_ms;
    uint32_t max_chunk_ms;
    char     out_path[64];
    char     detail[64];
} lantern_sd_bench_result_t;

/* Copy of the Linux images that stay in RAM (kernel, DTB, both rootfs) to \DATA\LX*.BIN.
 * Read-only: every page is checked with AT S1E1R before it is read. */
typedef struct {
    uint32_t regions_total;
    uint32_t regions_ok;         /* written, re-read equal, size as expected */
    uint32_t regions_changed;    /* memory changed while it was copied (still written) */
    uint32_t total_bytes;
    uint32_t total_ms;
    char     out_path[64];       /* manifest \DATA\LXDUMP.TXT */
    char     detail[64];
} lantern_linux_dump_result_t;

/* Memory snapshot (ISO probe): RTOS settings, program data, bss, heap and app memory to
 * \DATA\MEMSNnn.BIN + .TXT, labelled with the ISO the camera was set to. Read-only. */
typedef struct {
    uint32_t index;              /* nn of MEMSNnn */
    uint32_t iso_label;          /* ISO the user set on the camera before this snapshot */
    uint32_t total_bytes;
    uint32_t zero_pages;         /* 4 KiB pages that were not readable, written as zeros */
    uint32_t total_ms;
    char     out_path[64];
    char     detail[64];
} lantern_memsnap_result_t;

typedef struct {
    uint32_t width_px;
    uint32_t height_lines;
    uint32_t stride_bytes;
    uint32_t frame_bytes;
    uint32_t non_sentinel_bytes;
    uint32_t elapsed_ms;
    uint32_t sro_intflg;
    uint32_t sen_intflg;
    uint32_t crc32;
    uint8_t  captured;           /* 1 if real non-sentinel pixels written to FRAME_POOL */
    uint8_t  source;             /* 0=none, 1=SRO0, 2=SEN */
    uint8_t  _pad[2];
    char     out_path[64];
    char     detail[64];
} lantern_raw_tap_result_t;

typedef struct {
    uint32_t width_px;
    uint32_t height_lines;
    uint32_t non_sentinel[4];    /* [0]=16b baseline, [1]=12p_s4, [2]=12p_dw0, [3]=8b_s8 */
    uint32_t elapsed_ms[4];
    uint32_t intflg[4];
    uint32_t bresp[4];
    uint8_t  pass_mask;          /* bit i = candidate i captured non-sentinel pixels with bresp=0 */
    uint8_t  _pad[3];
    char     out_path[64];
    char     detail[64];
} lantern_raw_fmt_result_t;

typedef struct {
    uint8_t  codec_id;           /* s5rv_codec_t (0..8) */
    uint8_t  crop_id;            /* s5rv_crop_t  (0..3) */
    uint8_t  rec_mode;           /* s5rv_rec_mode_t (0=STREAM, 1=BURST) */
    uint8_t  enable_payload_crc; /* 1=CRC32 each frame payload (BURST default), 0=skip for speed */
    uint32_t max_frames;         /* 0 = unlimited in STREAM (until SET/DISP), or max banks in BURST */
    uint64_t split_bytes;        /* 0 = one file per take; else roll over at this size (3.5 GiB ~ 4 min) */
    uint8_t  enable_audio;       /* 1=record 48kHz 16-bit stereo as S5AU chunks inside the clip */
    uint8_t  auto_quality;       /* 1=step down per frame when the card falls behind (lossless -> S5R2 HQ,
                                  * S5R2 up its noise ladder, legacy LOG9/8 -> 7 -> 6) */
    uint8_t  iso_model;          /* ISO as an S5RAW 2 noise model id (s5r2_iso_model_of), 0 = not set,
                                  * LRAW_ISO_CAMERA = read the camera's ISO when recording starts */
    uint8_t  _pad_cfg[5];
} lantern_raw_rec_cfg_t;

typedef struct {
    uint32_t frames;
    uint32_t dropped;
    uint32_t elapsed_ms;
    uint32_t fps_x10;
    uint32_t last_enc_us;
    uint32_t sd_mbps_x10;
    uint64_t bytes_written;
    uint32_t sensor_hz_x100;     /* measured V-blank rate * 100 (e.g. 2398, 2997, 5994) */
    uint16_t clip_pct_x10;       /* true-RAW highlight clip % * 10 (0..1000) */
    uint16_t rem_sec;            /* estimated remaining seconds before 3.5 GiB segment split */
    uint8_t  phase;              /* 0=CAPTURING, 1=FLUSHING */
    uint8_t  segment_idx;        /* 0-based seamless auto-split segment index */
    uint8_t  hist16[16];         /* normalized 0..24 bar heights for 16-bin RAW histogram */
    uint8_t  audio_active;       /* 1=internal/ext mic 48kHz PCM DMA active */
    uint8_t  audio_peak_pct;     /* 0..100 live mic peak level for HUD meter */
    uint8_t  audio_full;         /* 1=the audio buffer is full: the WAV ends here, video goes on */
    uint8_t  codec_now;          /* codec of the latest frame (changes in AUTO quality) */
    uint16_t audio_rem_sec;      /* seconds of audio buffer left (0xFFFF = not known yet) */
    uint32_t overruns;           /* frames lost because encode+write took longer than a frame */
    uint8_t  audio_peak_r_pct;   /* 0..100 right-channel peak (audio_peak_pct is left) */
    uint8_t  split_on;           /* 1 = rem_sec counts down to the next file split */
    uint16_t clip_idx;           /* nnn of the RAWnnn.BIN being written */
} lantern_raw_rec_progress_t;

typedef bool (*lantern_raw_rec_cb_t)(const lantern_raw_rec_progress_t *prog, void *ctx);

typedef struct {
    uint32_t width_px;
    uint32_t height_lines;
    uint32_t frames_recorded;
    uint32_t frames_dropped;
    uint32_t duration_ms;
    uint32_t fps_x10;
    uint32_t avg_enc_us;
    uint32_t max_enc_us;
    uint32_t sd_mbps_x10;
    uint32_t sd_wait_ms;
    uint64_t total_bytes;
    uint32_t sensor_hz_x100;
    uint32_t fps_num;
    uint32_t fps_den;
    uint32_t audio_bytes;        /* PCM bytes written to RAWnnn.WAV (0 if audio off/failed) */
    uint32_t audio_cb_hits;      /* DMA audio capture blocks received */
    uint16_t clip_pct_x10;
    uint8_t  segments_written;
    uint8_t  codec_id;
    uint8_t  crop_id;
    uint8_t  rec_mode;
    uint8_t  stop_reason;        /* 0=user/max_frames, 1=timeout, 2=bresp, 3=io_err, 4=busy */
    uint8_t  audio_enabled;      /* 1 if audio capture ran */
    char     clip_path[64];
    char     wav_path[64];
    char     txt_path[64];
    char     detail[64];
} lantern_raw_rec_result_t;

typedef enum {
    LANTERN_JOB_QUEUED    = 0,
    LANTERN_JOB_RUNNING   = 1,
    LANTERN_JOB_DONE      = 2,
    LANTERN_JOB_FAILED    = 3,
    LANTERN_JOB_CANCELLED = 4,
} lantern_job_state_t;

typedef enum {
    LANTERN_JOB_KIND_REGSNAP   = 1,
    LANTERN_JOB_KIND_EXPORT    = 2,
    LANTERN_JOB_KIND_HEALTH    = 3,
    LANTERN_JOB_KIND_FRAME     = 4,
    LANTERN_JOB_KIND_RECIPE    = 5,
    LANTERN_JOB_KIND_RAW_PROBE = 6,
    LANTERN_JOB_KIND_SD_BENCH  = 7,
    LANTERN_JOB_KIND_RAW_TAP   = 8,
    LANTERN_JOB_KIND_RAW_FMT   = 9,
    LANTERN_JOB_KIND_RAW_REC   = 10,
    LANTERN_JOB_KIND_LINUX_DUMP = 11,
    LANTERN_JOB_KIND_MEMSNAP    = 12,
} lantern_job_kind_t;

/* B8: First-class result vocabulary (unknown is NEVER zero!) */
typedef enum {
    LANTERN_RES_OK                     = 0,
    LANTERN_RES_UNAVAILABLE            = 1,
    LANTERN_RES_SENSOR_REJECT          = 2,
    LANTERN_RES_PIPELINE_ERROR         = 3,
    LANTERN_RES_INDETERMINATE          = 4,
    LANTERN_RES_UNSUPPORTED_TRANSITION = 5,
} lantern_result_vocab_t;

/* B5: Export semantics ("captured, not exported" is first-class) */
typedef enum {
    LANTERN_EXPORT_NONE                   = 0,
    LANTERN_EXPORT_CAPTURED_NOT_EXPORTED  = 1,
    LANTERN_EXPORT_DONE                   = 2,
    LANTERN_EXPORT_FAILED                 = 3,
} lantern_export_state_t;

typedef struct {
    uint32_t id;
    uint32_t generation_id;  /* A4: monotonic generation for late-completion safety */
    uint32_t owner_view_gen; /* A3/A4: view generation at submission */
    uint8_t  kind;
    uint8_t  state;
    uint8_t  is_capture;
    uint8_t  export_state;   /* lantern_export_state_t */
    uint8_t  result_vocab;   /* lantern_result_vocab_t */
    uint8_t  late_completed; /* 1 if completed after caller view departed */
    uint8_t  _pad[2];
    uint32_t started_ms;
    uint32_t finished_ms;
    int32_t  result_code;
    uint32_t dataset_id;
    uint32_t bytes_written;
    char     detail[64];
} lantern_job_t;

typedef struct {
    const char *fw_id;
    uint32_t    cntvct_hz;
    uint32_t    uptime_ms;
    uint32_t    kheap_used;
    uint32_t    kheap_total;
    uint32_t    doom_arena_peak;
    uint32_t    dataset_count;
    uint32_t    active_jobs;
    uint32_t    last_commit_us;
    uint32_t    home_active_ms;
    uint32_t    home_idle_ms;
    uint32_t    audio_cb_hits;
    uint8_t     anchor_ok;
    uint8_t     gr1_hidden;
    uint8_t     tsk4302_hooked;
    uint8_t     audio_active;
    uint8_t     runtime_degraded;
    uint8_t     _pad[3];
} lantern_health_t;

typedef struct lantern_svc_table {
    uint16_t abi_major;      /* A1: LANTERN_SVC_ABI_MAJOR (0) */
    uint16_t abi_minor;      /* A1: LANTERN_SVC_ABI_MINOR (4) */
    uint32_t struct_size;    /* A1: sizeof(lantern_svc_table_t) */
    uint32_t runtime_caps;   /* A1: all capabilities supported by kernel */
    uint32_t granted_mask;   /* A1: capabilities granted to this module */

    uint32_t (*time_ms)(void);
    uint64_t (*cntvct)(void);
    void     (*sleep_ms)(uint32_t ms);
    void     (*log_msg)(const char *fmt, ...);
    void     (*get_health)(lantern_health_t *out);
    const lantern_settings_t *(*get_settings)(void);
    const lantern_theme_t    *(*get_theme)(void);

    /* LANTERN_SVC_DISP */
    uint8_t *(*disp_acquire)(uint32_t *out_w, uint32_t *out_h);
    void     (*disp_commit)(void);
    void     (*disp_release)(void);
    void     (*disp_clear)(uint8_t color);
    void     (*disp_fill_rect)(int x, int y, int w, int h, uint8_t color);
    void     (*disp_draw_rect)(int x, int y, int w, int h, uint8_t color);
    void     (*disp_draw_text)(int x, int y, const char *s, uint8_t fg, uint8_t bg, int scale);
    void     (*disp_draw_text_ex)(int x, int y, const char *s, uint8_t fg, uint8_t bg, int sx, int sy);

    /* LANTERN_SVC_INPUT */
    int      (*input_poll)(lantern_input_ev_t *ev_out);
    uint32_t (*input_held_mask)(void);
    void     (*input_flush)(void);

    /* LANTERN_SVC_AUDIO */
    int      (*audio_start)(lantern_audio_mix_cb_t cb);
    void     (*audio_stop)(void);
    bool     (*audio_is_active)(void);

    /* LANTERN_SVC_FILE_READ */
    int      (*file_read)(const char *path, void *dst, size_t max_bytes, size_t *out_bytes);
    int      (*file_read_prog)(const char *path, void *dst, size_t max_bytes, size_t *out_bytes,
                               lantern_progress_cb_t cb, void *ctx);

    /* LANTERN_SVC_FILE_WRITE */
    int      (*file_write)(const char *path, const void *src, size_t bytes, char *actual_path_out, size_t actual_path_cap);
    int      (*file_open)(const char *path, uint32_t mode, char *actual_path_out, size_t actual_path_cap);
    int      (*file_write_fd)(int fd, const void *src, size_t bytes, size_t *out_written);
    int      (*file_seek)(int fd, uint64_t offset);
    int      (*file_sync)(int fd);
    int      (*file_close)(int fd);
    int      (*file_append)(const char *path, const void *src, size_t bytes);

    /* LANTERN_SVC_CAPTURE */
    int      (*capture_regsnap)(const char *label, uint32_t *out_job_id, uint32_t *out_snap_id);
    int      (*capture_regdiff)(uint32_t base_id, uint32_t follow_id, lantern_regdiff_t *out_diff);
    const lantern_reg_desc_t *(*capture_reg_table)(size_t *out_count);
    void     (*capture_timing_sample)(lantern_timing_sample_t *out);
    int      (*capture_frame_probe)(lantern_frame_probe_t *out);
    int      (*capture_raw_probe_export)(lantern_raw_probe_summary_t *out);
    int      (*capture_sd_bench)(uint32_t total_mib, lantern_sd_bench_result_t *out);
    int      (*capture_sd_bench_prog)(uint32_t total_mib, lantern_sd_bench_result_t *out,
                                      lantern_sd_bench_cb_t cb, void *cb_ctx);
    int      (*capture_raw_tap_1frame)(lantern_raw_tap_result_t *out);
    int      (*capture_raw_fmt_probe)(lantern_raw_fmt_result_t *out);
    int      (*capture_raw_record)(const lantern_raw_rec_cfg_t *cfg, lantern_raw_rec_result_t *out,
                                   lantern_raw_rec_cb_t cb, void *cb_ctx);
    int      (*capture_audio_in_probe)(char *detail_out, size_t detail_cap);

    /* LANTERN_SVC_DATASET */
    uint32_t (*dataset_count)(void);
    const lantern_regsnap_t *(*dataset_get)(uint32_t index);
    const lantern_regsnap_t *(*dataset_find_by_id)(uint32_t snap_id);
    int      (*dataset_export_diff)(uint32_t base_id, uint32_t follow_id, uint32_t *out_job_id,
                                    char *out_path, size_t out_path_cap);

    /* LANTERN_SVC_JOBS */
    uint32_t (*job_count)(void);
    bool     (*job_get)(uint32_t index, lantern_job_t *out);
    bool     (*job_find)(uint32_t job_id, lantern_job_t *out);

    /* LANTERN_SVC_SETTINGS */
    int      (*settings_apply)(const lantern_settings_t *next);
    void     (*get_isp_status)(lantern_isp_status_t *out);
    int      (*settings_save_sd)(void);

    /* LANTERN_SVC_CAPTURE, ABI 0.7: appended so the older layout stays valid */
    int      (*capture_linux_dump)(lantern_linux_dump_result_t *out, lantern_progress_cb_t cb, void *ctx);

    /* LANTERN_SVC_CAPTURE, ABI 0.8 */
    int      (*capture_memsnap)(uint32_t iso_label, lantern_memsnap_result_t *out,
                                lantern_progress_cb_t cb, void *ctx);

    /* LANTERN_SVC_INPUT, ABI 0.9: raw button banks and REC button learning */
    void     (*input_raw_banks)(uint32_t out[3]);
    void     (*input_rec_learn_start)(void);
    int      (*input_rec_learn_state)(uint8_t *bank, uint32_t *mask);
    void     (*input_rec_learn_stop)(void);
    uint32_t (*input_census)(lantern_input_census_t *out, uint32_t cap);

    /* LANTERN_SVC_DISP, ABI 0.9: display commit probe and the own-GR0 experiment */
    int      (*disp_probe)(lantern_disp_probe_t *out);
    int      (*disp_own_set)(bool on);
    void     (*disp_probe_log)(void);
} lantern_svc_table_t;

#endif /* LANTERN_SVC_H */

/*
 * Lumix Lightbulb OS v0.2 — OSAL Hardware Broker (kernel/kern_broker.c)
 *
 * Key v0.2 improvements:
 *   - Progress-aware broker watchdog (resets whenever out_len advances, up to
 *     120 s max) so large 28.8 MiB WAD reads NEVER falsely time out at 15 s!
 *   - 2 MiB DFS read chunks (cuts DFS IPC round-trips in half) + live progress
 *     callback invoked on the Shell thread so the LCD displays a smooth progress
 *     bar at ~30 Hz during first WAD load!
 *   - Dynamic audio enable + speaker volume (1..6) controlled from Settings.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "lantern_internal.h"

static bool    g_bg_mode            = false;
static bool    g_audio_allowed      = true;
static uint8_t g_target_spk_vol     = 6U;
static bool    g_inject_export_fail = false;

/* P0: Internal open-once append handle shared by both AArch64 and host builds */
static int     g_append_cache_fd        = -1;
static char    g_append_cache_path[128] = {0};

void kern_broker_set_audio_allowed(bool allowed) { g_audio_allowed = allowed; }
void kern_broker_set_speaker_vol(uint8_t vol)
{
    if (vol < 1U) vol = 1U;
    if (vol > 6U) vol = 6U;
    g_target_spk_vol = vol;
}
void kern_broker_set_inject_export_fail(bool enable) { g_inject_export_fail = enable; }
bool kern_broker_get_inject_export_fail(void)        { return g_inject_export_fail; }

#ifndef LANTERN_HOST_TEST

typedef uint16_t (*dfs_open_fn)(uint64_t vol, uint64_t *fh_out, const char *path,
                                uint16_t access_mode, uint16_t open_flags, void *opt);
typedef uint16_t (*dfs_read_fn)(uint64_t fh, void *buf, uint32_t len,
                                uint32_t *bytes_out, uint8_t flag, uint8_t *opt);
typedef uint16_t (*dfs_write_fn)(uint64_t fh, const void *buf, uint32_t len,
                                 uint32_t *bytes_out, uint8_t flag, uint8_t *opt);
typedef uint16_t (*dfs_seek_fn)(uint64_t fh, int64_t offset, uint16_t whence,
                                uint16_t flag, void *opt);
typedef uint16_t (*dfs_close_fn)(uint64_t fh, void *opt);

typedef uint32_t (*disp_set_mask_fn)(uint32_t pipe, uint32_t mask, void *arg, void (*cb)(void *));
typedef void     (*aud_void_fn)(void);
typedef void     (*aud_play_init_fn)(uint32_t fs, uint32_t bits, uint32_t ch, uint32_t hdmi_dc);
typedef void     (*aud_play_start_fn)(void *buf, uint32_t total, uint32_t page, void (*cb)(void *));
typedef void     (*aud_rec_init_fn)(uint32_t fs, uint32_t bits, uint32_t fil_mode, uint8_t fade_in);
typedef void     (*aud_rec_start_fn)(void *buf, uint32_t total, uint32_t page, void (*cb)(void *), uint32_t fil_mode);
typedef void     (*aud_rec_stop_fn)(uint32_t fil_mode);
typedef void     (*aud_set_vol_fn)(uint8_t val);
typedef void     (*osal_dly_fn)(uint32_t ms);
typedef int32_t  (*crus_reg_read_fn)(uint32_t reg, uint32_t *val_out);
typedef int32_t  (*tk_slp_tsk_fn)(int32_t tmout);

#define LANTERN_AUD_CH           2U
#define LANTERN_AUD_BLOCK_BYTES  8192U
#define LANTERN_AUD_NUM_BLOCKS   4U
#define LANTERN_AUD_RING_BYTES   (LANTERN_AUD_BLOCK_BYTES * LANTERN_AUD_NUM_BLOCKS)
#define LANTERN_AUD_BLOCK_FRAMES (LANTERN_AUD_BLOCK_BYTES / (LANTERN_AUD_CH * 4U))

/* Audio-In (Mic/Line 48 kHz 16-bit Stereo PCM) DMA Capture Ring */
#define LANTERN_AUDREC_CH           2U
#define LANTERN_AUDREC_BLOCK_BYTES  4096U  /* 1024 stereo 16-bit frames = 21.33 ms (256-aligned!) */
#define LANTERN_AUDREC_NUM_BLOCKS   16U    /* 64 KiB DMA ring = 341 ms headroom */
#define LANTERN_AUDREC_RING_BYTES   (LANTERN_AUDREC_BLOCK_BYTES * LANTERN_AUDREC_NUM_BLOCKS)
#define LANTERN_AUDREC_BLOCK_FRAMES (LANTERN_AUDREC_BLOCK_BYTES / (LANTERN_AUDREC_CH * 2U))

typedef struct {
    uint32_t unit;
    uint32_t _pad;
    void    *buf;
    uint32_t bytes;
    uint32_t block_idx;
} lantern_aud_cb_info_t;

static uint8_t g_audio_ring[LANTERN_AUD_RING_BYTES]
    __attribute__((aligned(128), section(".bss.audio_ring")));
static uint8_t g_audrec_ring[LANTERN_AUDREC_RING_BYTES]
    __attribute__((aligned(128), section(".bss.audio_ring")));
static int16_t g_audio_scratch_s16[LANTERN_AUD_BLOCK_FRAMES * 2U];

static volatile lantern_audio_mix_cb_t g_audio_client_cb = NULL;
static volatile uint32_t g_audio_running     = 0;
static volatile uint32_t g_audio_started     = 0;
static volatile uint32_t g_audio_acquired    = 0;
static volatile uint32_t g_audio_vol_changed = 0;
static volatile uint32_t g_audio_cb_hits     = 0;
static uint8_t           g_audio_saved_vol   = 0;

static volatile lantern_audrec_cb_t g_audrec_client_cb = NULL;
static volatile uint32_t g_audrec_running    = 0;
static volatile uint32_t g_audrec_started    = 0;
static volatile uint32_t g_audrec_cb_hits    = 0;

static volatile uint32_t g_gr1_hidden        = 0;
static uint32_t          g_gr1_saved_mask[4] = { 0, 0, 0, 0 };
static uint8_t           g_gr1_saved_valid[4] = { 0, 0, 0, 0 };
static volatile uint32_t g_gr1_by_vote       = 0;  /* our slot-19 vote is cast */
static int8_t            g_vote_api          = -1; /* -1 unchecked, 0 missing, 1 ok */
static uint32_t          g_vote_recasts      = 0;  /* slot 19 found overwritten */
static uint32_t          g_vote_bypasses     = 0;  /* GR1/GR2 on despite the vote */

typedef enum {
    BROK_OP_NONE           = 0,
    BROK_OP_HIDE_GR1       = 1,
    BROK_OP_RESTORE_GR1    = 2,
    BROK_OP_FILE_READ      = 3,
    BROK_OP_FILE_WRITE     = 4,
    BROK_OP_CRUS_READ      = 5,
    BROK_OP_AUDIO_START    = 6,
    BROK_OP_AUDIO_STOP     = 7,
    BROK_OP_FILE_OPEN      = 8,
    BROK_OP_FILE_WRITE_FD  = 9,
    BROK_OP_FILE_SEEK      = 10,
    BROK_OP_FILE_SYNC      = 11,
    BROK_OP_FILE_CLOSE     = 12,
    BROK_OP_FILE_HAS_SIZE  = 13,
    BROK_OP_FILE_CLOSE_ALL = 14,
    BROK_OP_AUDREC_START   = 15,
    BROK_OP_AUDREC_STOP    = 16,
} broker_op_t;

typedef struct {
    volatile uint32_t pending;
    volatile uint32_t op;
    volatile int32_t  rc;
    char              path[128];
    char              actual_path[128];
    void             *buf;
    const void       *cbuf;
    size_t            len;
    volatile size_t   out_len;
    uint32_t          reg;
    uint32_t          reg_val;
    int32_t           fd;
    uint32_t          fmode;
    uint64_t          offset;
    uint32_t          exists_ok;
    lantern_audio_mix_cb_t mix_cb;
    lantern_audrec_cb_t    rec_cb;
} broker_req_t;

#define LANTERN_MAX_OPEN_FILES      8U
#define LANTERN_APPEND_PRESERVE_MAX 65536U

typedef struct {
    bool     in_use;
    uint8_t  mode;
    uint64_t dfs_fh;
    uint64_t pos;
    char     actual_path[128];
} osal_file_slot_t;

static osal_file_slot_t g_open_files[LANTERN_MAX_OPEN_FILES];
static uint8_t          g_append_preserve_buf[LANTERN_APPEND_PRESERVE_MAX] __attribute__((aligned(64)));
static uint8_t          g_size_probe_buf[64] __attribute__((aligned(64)));

static broker_req_t g_brok_req;
static volatile uint32_t g_osal_loop_active = 0;
static volatile uint32_t g_async_write_active = 0;
static volatile int32_t  g_async_inline_rc    = 0;
static volatile size_t   g_async_inline_wrote = 0;

static void lantern_audio_dma_cb(void *arg)
{
    if (!__atomic_load_n(&g_audio_running, __ATOMIC_ACQUIRE))
        return;

    uintptr_t ring_va  = (uintptr_t)g_audio_ring;
    uintptr_t ring_dma = ring_va + LANTERN_UNCACHED_DELTA;
    uintptr_t raw      = (uintptr_t)arg;
    uintptr_t blk_va   = 0;
    uint32_t  bytes    = LANTERN_AUD_BLOCK_BYTES;

    /* The live AVIO manager wrapper (0x1_1DA5_4420) passes the PCM block
     * pointer directly, not &info.  Accept both the direct 0x1_/0x4_ ring
     * pointer and the fallback ce_aud_cb_info_t form. */
    if (raw >= ring_dma && raw < ring_dma + LANTERN_AUD_RING_BYTES) {
        blk_va = raw - LANTERN_UNCACHED_DELTA;
    } else if (raw >= ring_va && raw < ring_va + LANTERN_AUD_RING_BYTES) {
        blk_va = raw;
    } else if (arg != NULL) {
        const lantern_aud_cb_info_t *info = (const lantern_aud_cb_info_t *)arg;
        if (!info->buf || info->bytes == 0 || info->bytes > LANTERN_AUD_BLOCK_BYTES)
            return;
        uintptr_t blk_in = (uintptr_t)info->buf;
        if (blk_in >= ring_dma && blk_in < ring_dma + LANTERN_AUD_RING_BYTES)
            blk_va = blk_in - LANTERN_UNCACHED_DELTA;
        else
            blk_va = blk_in;
        if (blk_va < ring_va || blk_va + info->bytes > ring_va + LANTERN_AUD_RING_BYTES)
            return;
        bytes = info->bytes;
    } else {
        return;
    }

    if (blk_va < ring_va || blk_va + bytes > ring_va + LANTERN_AUD_RING_BYTES ||
        (blk_va & 3U) != 0U || (bytes % (LANTERN_AUD_CH * 4U)) != 0U)
        return;

    uint32_t frames = bytes / (LANTERN_AUD_CH * 4U);
    if (frames > LANTERN_AUD_BLOCK_FRAMES)
        frames = LANTERN_AUD_BLOCK_FRAMES;

    lantern_audio_mix_cb_t cb = __atomic_load_n(&g_audio_client_cb, __ATOMIC_ACQUIRE);
    if (cb) {
        cb(g_audio_scratch_s16, frames, 48000U);
    } else {
        memset(g_audio_scratch_s16, 0, (size_t)frames * 4U);
    }
    __atomic_fetch_add(&g_audio_cb_hits, 1U, __ATOMIC_RELAXED);

    int32_t *dst = (int32_t *)blk_va;
    for (uint32_t i = 0; i < frames; i++) {
        int32_t l = (int32_t)g_audio_scratch_s16[i * 2U + 0U];
        int32_t r = (int32_t)g_audio_scratch_s16[i * 2U + 1U];
        dst[i * 2U + 0U] = (int32_t)((uint32_t)l << 16);
        dst[i * 2U + 1U] = (int32_t)((uint32_t)r << 16);
    }
    lantern_dc_cvac_range(blk_va, bytes);
}

static volatile uint32_t g_in_broker_poll   = 0;
static volatile uint64_t g_last_gr1_check_t = 0;

typedef uint32_t (*disp_layer_vote_fn)(uint32_t disp, uint32_t slot, uint32_t vote, void *cb);

/* The vote setter is used only when its first instructions and its table
 * literal match FW 3.7; anything else falls back to direct set_mask. */
static bool disp_vote_api_ok(void)
{
    if (g_vote_api < 0) {
        const volatile uint32_t *fn = (const volatile uint32_t *)S5II_DISP_LAYER_VOTE_VA;
        uint64_t tbl = *(const volatile uint64_t *)S5II_DISP_LAYER_VOTE_TBL_LIT;
        g_vote_api = (fn[0] == S5II_DISP_LAYER_VOTE_SIG0 && fn[3] == S5II_DISP_LAYER_VOTE_SIG3 &&
                      tbl == S5II_DISP_LAYER_VOTES_VA) ? 1 : 0;
        lantern_log_printf("DISP: layer vote API %s (fn=0x%08x tbl=0x%llx)\n",
                           g_vote_api ? "found" : "not found, using set_mask",
                           (unsigned)fn[0], (unsigned long long)tbl);
    }
    return g_vote_api == 1;
}

static inline uint8_t disp_our_vote(uint32_t disp)
{
    const volatile uint8_t *votes = (const volatile uint8_t *)S5II_DISP_LAYER_VOTES_VA;
    return votes[disp * S5II_DISP_LAYER_SLOTS + S5II_DISP_LAYER_VOTE_SLOT];
}

/* True when a pipe that is in use (not the 0x0C "both GR0/GR1-fmt" invalid
 * state) still has GR1 or GR2 requested. */
static inline bool disp_pipe_shows_hud(uint32_t pipe)
{
    volatile uint32_t *req_masks = (volatile uint32_t *)S5II_DISP_REQ_MASKS_VA;
    uint32_t m = req_masks[pipe];
    return (m & 0x0CU) != 0x0CU && (m & S5II_DISP_MASK_HUD_OVERLAY) != 0U;
}

static int osal_do_hide_gr1_impl(bool quiet)
{
    volatile uint32_t *req_masks = (volatile uint32_t *)S5II_DISP_REQ_MASKS_VA;
    disp_set_mask_fn set_mask = (disp_set_mask_fn)S5II_DISP_SET_MASK_VA;
    int any_err = 0;

    if (disp_vote_api_ok()) {
        /* Cast (or re-cast) our vote: Panasonic's own layer logic then keeps
         * GR1/GR2 off, so AF and face boxes never reach the screen. */
        disp_layer_vote_fn vote = (disp_layer_vote_fn)S5II_DISP_LAYER_VOTE_VA;
        bool recast = __atomic_load_n(&g_gr1_by_vote, __ATOMIC_ACQUIRE) != 0U;
        for (uint32_t d = 0; d < S5II_DISP_LAYER_DISPLAYS; d++) {
            if (disp_our_vote(d) == S5II_DISP_VOTE_HIDE_GR1_GR2) continue;
            uint32_t rc = vote(d, S5II_DISP_LAYER_VOTE_SLOT, S5II_DISP_VOTE_HIDE_GR1_GR2, NULL);
            if (rc != 0U) any_err = -1;
            if (recast && g_vote_recasts++ < 8U)
                lantern_log_printf("DISP: slot %u vote on disp%u was overwritten, recast rc=%u\n",
                                   (unsigned)S5II_DISP_LAYER_VOTE_SLOT, (unsigned)d, (unsigned)rc);
            else if (!quiet)
                lantern_log_printf("DISP: vote hide GR1/GR2 disp%u req=0x%x rc=%u\n",
                                   (unsigned)d, (unsigned)req_masks[d], (unsigned)rc);
        }
        __atomic_store_n(&g_gr1_by_vote, 1U, __ATOMIC_RELEASE);
        /* Safety net: a path that bypassed the vote table. Hide directly
         * without saving a mask; releasing the vote restores Panasonic's state. */
        for (uint32_t pipe = 0; pipe < 4U; pipe++) {
            if (!disp_pipe_shows_hud(pipe)) continue;
            uint32_t rc = set_mask(pipe, req_masks[pipe] & ~S5II_DISP_MASK_HUD_OVERLAY, NULL, NULL);
            if (g_vote_bypasses++ < 8U)
                lantern_log_printf("DISP: pipe%u showed GR1/GR2 despite the vote, set_mask rc=%u\n",
                                   (unsigned)pipe, (unsigned)rc);
        }
        __atomic_store_n(&g_gr1_hidden, 1U, __ATOMIC_RELEASE);
        return any_err;
    }

    /* Fallback (unknown firmware): hide GR1 + GR2 on all 4 DISP pipes directly.
     * Check req_masks ONLY (checking stale eff_masks on inactive pipes floods the
     * async DISP compositor mailbox queue and breaks layer hiding!). This races
     * Panasonic's layer updates: boxes can flash for a frame until re-hidden. */
    for (uint32_t pipe = 0; pipe < 4U; pipe++) {
        uint32_t orig = req_masks[pipe];
        if (!disp_pipe_shows_hud(pipe))
            continue;
        if (!g_gr1_saved_valid[pipe]) {
            g_gr1_saved_mask[pipe]  = orig;
            g_gr1_saved_valid[pipe] = 1U;
        }
        uint32_t new_mask = orig & ~S5II_DISP_MASK_HUD_OVERLAY;
        uint32_t rc = set_mask(pipe, new_mask, NULL, NULL);
        if (rc != 0U) any_err = -1;
        if (!quiet) {
            lantern_log_printf("DISP: hide HUD pipe%u req=0x%x -> 0x%x rc=%u\n",
                               (unsigned)pipe, (unsigned)orig,
                               (unsigned)new_mask, (unsigned)rc);
        }
    }
    __atomic_store_n(&g_gr1_hidden, 1U, __ATOMIC_RELEASE);
    return any_err;
}

static int osal_do_hide_gr1(void)
{
    return osal_do_hide_gr1_impl(false);
}

/* True when the stock overlay could be visible again: our vote was
 * overwritten, or a pipe in use requests GR1/GR2. */
static bool gr1_needs_rehide(void)
{
    if (__atomic_load_n(&g_gr1_by_vote, __ATOMIC_ACQUIRE)) {
        for (uint32_t d = 0; d < S5II_DISP_LAYER_DISPLAYS; d++)
            if (disp_our_vote(d) != S5II_DISP_VOTE_HIDE_GR1_GR2) return true;
    }
    for (uint32_t pipe = 0; pipe < 4U; pipe++)
        if (disp_pipe_shows_hud(pipe)) return true;
    return false;
}

/* Rate-limited lock-free OSAL-context enforcement (called inside TSK4302):
 * Checks at most every 16 ms so it NEVER floods the DISP mailbox queue, and
 * never touches g_brok_req so it cannot race with async SD writes! With the
 * vote in place this is only a few byte reads. */
void kern_broker_osal_enforce_gr1_fast(void)
{
    if (!__atomic_load_n(&g_gr1_hidden, __ATOMIC_ACQUIRE))
        return;
    uint64_t now = lantern_cntvct();
    if (now < g_last_gr1_check_t + 16ULL * S5II_TICKS_PER_MS)
        return;
    g_last_gr1_check_t = now;
    if (gr1_needs_rehide())
        (void)osal_do_hide_gr1_impl(true);
}

static int osal_do_restore_gr1(void)
{
    int any_err = 0;
    if (__atomic_exchange_n(&g_gr1_hidden, 0U, __ATOMIC_ACQ_REL) == 1U) {
        disp_set_mask_fn set_mask = (disp_set_mask_fn)S5II_DISP_SET_MASK_VA;
        for (uint32_t pipe = 0; pipe < 4U; pipe++) {
            if (!g_gr1_saved_valid[pipe]) continue;
            uint32_t rc = set_mask(pipe, g_gr1_saved_mask[pipe], NULL, NULL);
            if (rc != 0U) any_err = -1;
            lantern_log_printf("DISP: restore HUD pipe%u -> 0x%x rc=%u\n",
                               (unsigned)pipe, (unsigned)g_gr1_saved_mask[pipe], (unsigned)rc);
            g_gr1_saved_valid[pipe] = 0U;
            g_gr1_saved_mask[pipe]  = 0U;
        }
        if (__atomic_exchange_n(&g_gr1_by_vote, 0U, __ATOMIC_ACQ_REL) == 1U) {
            /* Release our vote: Panasonic recomputes and shows whatever its
             * own state wants now (never a stale saved mask). */
            disp_layer_vote_fn vote = (disp_layer_vote_fn)S5II_DISP_LAYER_VOTE_VA;
            for (uint32_t d = 0; d < S5II_DISP_LAYER_DISPLAYS; d++) {
                uint32_t rc = vote(d, S5II_DISP_LAYER_VOTE_SLOT, S5II_DISP_VOTE_ALLOW_ALL, NULL);
                if (rc != 0U) any_err = -1;
                lantern_log_printf("DISP: vote release disp%u rc=%u\n", (unsigned)d, (unsigned)rc);
            }
            lantern_log_printf("DISP: vote recasts=%u bypasses=%u this session\n",
                               (unsigned)g_vote_recasts, (unsigned)g_vote_bypasses);
        }
    }
    return any_err;
}

static int osal_do_file_read(const char *path, void *dst, size_t max_bytes, volatile size_t *out_bytes)
{
    if (out_bytes) *out_bytes = 0;
    if (!path || !dst || max_bytes == 0) return -1;

    dfs_open_fn  dfs_open  = (dfs_open_fn)S5II_DFS_OPEN_VA;
    dfs_read_fn  dfs_read  = (dfs_read_fn)S5II_DFS_READ_VA;
    dfs_close_fn dfs_close = (dfs_close_fn)S5II_DFS_CLOSE_VA;

    uint64_t vol_a = *(volatile uint64_t *)S5II_DFS_VOL_TBL;
    if (vol_a == 0ULL) {
        lantern_log_printf("DFS: open(R) '%s' skipped (SD unmounted)\n", path);
        return -19;
    }
    uint64_t fh = 0;
    uint16_t rc = dfs_open(vol_a, &fh, path, 0, 2, NULL);
    if (rc != 0) {
        lantern_log_printf("DFS: open(R) '%s' rc=0x%x\n", path, (unsigned)rc);
        return -(int)rc;
    }

    size_t total = 0;
    /* Proven 1 MiB DFS read chunks (matching doomgeneric_s5ii.c & Stage-1 loader) */
    const uint32_t chunk = 0x00100000U;
    uint16_t last_read_rc = 0;
    while (total < max_bytes) {
        size_t rem = max_bytes - total;
        uint32_t req = (rem < chunk) ? (uint32_t)rem : chunk;
        uint32_t got = 0;
        rc = dfs_read(fh, (uint8_t *)dst + total, req, &got, 0, NULL);
        if (got > 0) {
            total += got;
            if (out_bytes) {
                *out_bytes = total;
                __asm__ volatile("dmb ishst" ::: "memory");
            }
        }
        if (rc != 0) {
            last_read_rc = rc;
            lantern_log_printf("DFS: read '%s' off=0x%x rc=0x%x (total=%u)\n",
                               path, (unsigned)total, (unsigned)rc, (unsigned)total);
            /* On S5 II DFS, EOF after a complete read can return non-zero rc:
             * break cleanly and invalidate cache if total > 0 (proven in doomgeneric_s5ii.c). */
            break;
        }
        if (got == 0)
            break;
    }
    dfs_close(fh, NULL);
    if (total > 0) {
        lantern_dc_ivac_range((uintptr_t)dst, total);
        if (out_bytes) {
            *out_bytes = total;
            __asm__ volatile("dmb ishst" ::: "memory");
        }
        lantern_log_printf("DFS: read '%s' ok (%u B)\n", path, (unsigned)total);
        return 0;
    }
    return last_read_rc ? -(int)last_read_rc : -1;
}

static int osal_do_file_write(const char *path, const void *src, size_t bytes,
                              char *actual_out, size_t actual_cap)
{
    if (g_inject_export_fail) {
        lantern_log_printf("DFS: write '%s' failed (injected fault)\n", path ? path : "");
        return -5;
    }
    if (!path || !src) return -1;

    dfs_open_fn  dfs_open  = (dfs_open_fn)S5II_DFS_OPEN_VA;
    dfs_write_fn dfs_write = (dfs_write_fn)S5II_DFS_WRITE_VA;
    dfs_close_fn dfs_close = (dfs_close_fn)S5II_DFS_CLOSE_VA;

    uint64_t vol_a = *(volatile uint64_t *)S5II_DFS_VOL_TBL;
    if (vol_a == 0ULL) {
        lantern_log_printf("DFS: open(W) '%s' skipped (SD unmounted)\n", path);
        return -19;
    }
    uint64_t fh = 0;
    const char *used_path = path;
    uint16_t rc = dfs_open(vol_a, &fh, used_path, 1, 3, NULL);
    if (rc != 0) {
        const char *slash = strrchr(path, '\\');
        if (slash && slash != path) {
            used_path = slash;
            rc = dfs_open(vol_a, &fh, used_path, 1, 3, NULL);
        }
    }
    if (rc != 0) {
        lantern_log_printf("DFS: open(W) '%s' failed rc=0x%x\n", path, (unsigned)rc);
        return -(int)rc;
    }

    lantern_dc_cvac_range((uintptr_t)src, bytes);
    size_t sent = 0;
    const uint32_t chunk = 0x00010000U;
    while (sent < bytes) {
        size_t rem = bytes - sent;
        uint32_t req = (rem < chunk) ? (uint32_t)rem : chunk;
        uint32_t wrote = 0;
        rc = dfs_write(fh, (const uint8_t *)src + sent, req, &wrote, 0, NULL);
        if (rc != 0 || wrote == 0) {
            lantern_log_printf("DFS: write '%s' failed off=%u rc=0x%x\n", used_path, (unsigned)sent, (unsigned)rc);
            dfs_close(fh, NULL);
            return rc ? -(int)rc : -6;
        }
        sent += wrote;
        g_brok_req.out_len = sent;
        __asm__ volatile("dmb ishst" ::: "memory");
    }
    dfs_close(fh, NULL);
    if (actual_out && actual_cap > 0) {
        strncpy(actual_out, used_path, actual_cap - 1);
        actual_out[actual_cap - 1] = '\0';
    }
    lantern_log_printf("DFS: write '%s' ok (%u B)\n", used_path, (unsigned)sent);
    return 0;
}

static int osal_do_file_open(const char *path, uint32_t mode,
                             char *actual_out, size_t actual_cap)
{
    if (g_inject_export_fail && mode != LANTERN_FMODE_READ) {
        lantern_log_printf("DFS: stream open '%s' failed (injected fault)\n", path ? path : "");
        return -5;
    }
    if (!path || !path[0]) return -1;

    uint32_t slot_idx = LANTERN_MAX_OPEN_FILES;
    for (uint32_t i = 0; i < LANTERN_MAX_OPEN_FILES; i++) {
        if (!g_open_files[i].in_use) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx >= LANTERN_MAX_OPEN_FILES) return -24; /* EMFILE */

    dfs_open_fn  dfs_open  = (dfs_open_fn)S5II_DFS_OPEN_VA;
    dfs_read_fn  dfs_read  = (dfs_read_fn)S5II_DFS_READ_VA;
    dfs_write_fn dfs_write = (dfs_write_fn)S5II_DFS_WRITE_VA;
    dfs_close_fn dfs_close = (dfs_close_fn)S5II_DFS_CLOSE_VA;

    uint64_t vol_a = *(volatile uint64_t *)S5II_DFS_VOL_TBL;
    if (vol_a == 0ULL) {
        lantern_log_printf("DFS: stream open '%s' skipped (SD unmounted)\n", path);
        return -19;
    }
    const char *used_path = path;
    uint64_t fh = 0;
    uint64_t pos = 0;

    if (mode == LANTERN_FMODE_READ) {
        uint16_t rc = dfs_open(vol_a, &fh, used_path, 0, 2, NULL);
        if (rc != 0) {
            const char *slash = strrchr(path, '\\');
            if (slash && slash != path) {
                used_path = slash;
                rc = dfs_open(vol_a, &fh, used_path, 0, 2, NULL);
            }
        }
        if (rc != 0) return -(int)rc;
    } else if (mode == LANTERN_FMODE_WRITE) {
        uint16_t rc = dfs_open(vol_a, &fh, used_path, 1, 3, NULL);
        if (rc != 0) {
            const char *slash = strrchr(path, '\\');
            if (slash && slash != path) {
                used_path = slash;
                rc = dfs_open(vol_a, &fh, used_path, 1, 3, NULL);
            }
        }
        if (rc != 0) return -(int)rc;
    } else if (mode == LANTERN_FMODE_APPEND) {
        /* Preserve existing bytes using ONLY live-proven DFS ops:
         * Open(0,2) + Read + Close -> Open(1,3) + Write(existing) -> keep fh open at EOF. */
        size_t existing = 0;
        uint64_t rfh = 0;
        uint16_t rrc = dfs_open(vol_a, &rfh, used_path, 0, 2, NULL);
        if (rrc != 0) {
            const char *slash = strrchr(path, '\\');
            if (slash && slash != path) {
                uint16_t rrc2 = dfs_open(vol_a, &rfh, slash, 0, 2, NULL);
                if (rrc2 == 0) {
                    used_path = slash;
                    rrc = 0;
                }
            }
        }
        if (rrc == 0) {
            while (existing < LANTERN_APPEND_PRESERVE_MAX) {
                uint32_t got = 0;
                uint32_t req = (uint32_t)(LANTERN_APPEND_PRESERVE_MAX - existing);
                if (req > 0x00010000U) req = 0x00010000U;
                uint16_t rdrc = dfs_read(rfh, g_append_preserve_buf + existing, req, &got, 0, NULL);
                if (rdrc != 0 || got == 0) break;
                existing += got;
            }
            dfs_close(rfh, NULL);
            if (existing > 0)
                lantern_dc_ivac_range((uintptr_t)g_append_preserve_buf, existing);
        }

        uint16_t wrc = dfs_open(vol_a, &fh, used_path, 1, 3, NULL);
        if (wrc != 0) {
            const char *slash = strrchr(path, '\\');
            if (slash && slash != path) {
                used_path = slash;
                wrc = dfs_open(vol_a, &fh, used_path, 1, 3, NULL);
            }
        }
        if (wrc != 0) return -(int)wrc;

        if (existing > 0) {
            lantern_dc_cvac_range((uintptr_t)g_append_preserve_buf, existing);
            size_t sent = 0;
            while (sent < existing) {
                uint32_t req = (uint32_t)(existing - sent);
                if (req > 0x00010000U) req = 0x00010000U;
                uint32_t wrote = 0;
                uint16_t wr = dfs_write(fh, g_append_preserve_buf + sent, req, &wrote, 0, NULL);
                if (wr != 0 || wrote == 0) {
                    dfs_close(fh, NULL);
                    return wr ? -(int)wr : -6;
                }
                sent += wrote;
            }
            pos = existing;
        }
    } else {
        return -22;
    }

    g_open_files[slot_idx].in_use = true;
    g_open_files[slot_idx].mode   = (uint8_t)mode;
    g_open_files[slot_idx].dfs_fh = fh;
    g_open_files[slot_idx].pos    = pos;
    strncpy(g_open_files[slot_idx].actual_path, used_path,
            sizeof(g_open_files[slot_idx].actual_path) - 1);
    g_open_files[slot_idx].actual_path[sizeof(g_open_files[slot_idx].actual_path) - 1] = '\0';

    if (actual_out && actual_cap > 0) {
        strncpy(actual_out, used_path, actual_cap - 1);
        actual_out[actual_cap - 1] = '\0';
    }
    return (int)(slot_idx + 1U);
}

static int osal_do_file_write_fd(int fd, const void *src, size_t bytes,
                                 uint32_t dfs_chunk_bytes, volatile size_t *out_written)
{
    if (out_written) *out_written = 0;
    if (g_inject_export_fail) return -5;
    if (fd < 1 || (uint32_t)fd > LANTERN_MAX_OPEN_FILES) return -9;
    osal_file_slot_t *slot = &g_open_files[(uint32_t)fd - 1U];
    if (!slot->in_use || slot->mode == LANTERN_FMODE_READ) return -9;
    if (bytes == 0) return 0;
    if (!src) return -1;

    dfs_write_fn dfs_write = (dfs_write_fn)S5II_DFS_WRITE_VA;
    lantern_dc_cvac_range((uintptr_t)src, bytes);
    size_t sent = 0;
    const uint32_t chunk = (dfs_chunk_bytes >= 0x1000U && dfs_chunk_bytes <= 0x01000000U)
                               ? dfs_chunk_bytes
                               : 0x00010000U;
    while (sent < bytes) {
        size_t rem = bytes - sent;
        uint32_t req = (rem < chunk) ? (uint32_t)rem : chunk;
        uint32_t wrote = 0;
        uint16_t rc = dfs_write(slot->dfs_fh, (const uint8_t *)src + sent, req, &wrote, 0, NULL);
        if (rc != 0 || wrote == 0) {
            lantern_log_printf("DFS: write_fd[%d] '%s' failed off=%u chunk=%u rc=0x%x\n",
                               fd, slot->actual_path, (unsigned)sent, (unsigned)chunk, (unsigned)rc);
            return rc ? -(int)rc : -6;
        }
        sent += wrote;
        slot->pos += wrote;
        if (out_written) {
            *out_written = sent;
            __asm__ volatile("dmb ishst" ::: "memory");
        }
    }
    return 0;
}

static int osal_do_file_seek(int fd, uint64_t offset)
{
    if (fd < 1 || (uint32_t)fd > LANTERN_MAX_OPEN_FILES) return -9;
    osal_file_slot_t *slot = &g_open_files[(uint32_t)fd - 1U];
    if (!slot->in_use) return -9;
    dfs_seek_fn dfs_seek = (dfs_seek_fn)S5II_DFS_SEEK_VA;
    uint16_t rc = dfs_seek(slot->dfs_fh, (int64_t)offset, 0 /* SEEK_SET */, 0, NULL);
    if (rc != 0) return -(int)rc;
    slot->pos = offset;
    return 0;
}

static int osal_do_file_sync(int fd)
{
    if (fd < 1 || (uint32_t)fd > LANTERN_MAX_OPEN_FILES) return -9;
    osal_file_slot_t *slot = &g_open_files[(uint32_t)fd - 1U];
    if (!slot->in_use) return -9;
    /* Each DFS_Write RPC completes synchronously on the Linux dfs proxy;
     * issue a full barrier without invoking any unverified flush opcode. */
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

static int osal_do_file_close(int fd)
{
    if (fd < 1 || (uint32_t)fd > LANTERN_MAX_OPEN_FILES) return -9;
    osal_file_slot_t *slot = &g_open_files[(uint32_t)fd - 1U];
    if (!slot->in_use) return -9;
    dfs_close_fn dfs_close = (dfs_close_fn)S5II_DFS_CLOSE_VA;
    uint16_t rc = dfs_close(slot->dfs_fh, NULL);
    slot->in_use = false;
    slot->dfs_fh = 0;
    slot->pos    = 0;
    return rc ? -(int)rc : 0;
}

static int osal_do_file_has_size(const char *path, uint64_t min_bytes, uint32_t *exists_ok_out)
{
    if (exists_ok_out) *exists_ok_out = 0U;
    if (!path || !path[0]) return -1;

    dfs_open_fn  dfs_open  = (dfs_open_fn)S5II_DFS_OPEN_VA;
    dfs_seek_fn  dfs_seek  = (dfs_seek_fn)S5II_DFS_SEEK_VA;
    dfs_read_fn  dfs_read  = (dfs_read_fn)S5II_DFS_READ_VA;
    dfs_close_fn dfs_close = (dfs_close_fn)S5II_DFS_CLOSE_VA;

    uint64_t vol_a = *(volatile uint64_t *)S5II_DFS_VOL_TBL;
    if (vol_a == 0ULL) {
        lantern_log_printf("DFS: has_size '%s' skipped (SD unmounted)\n", path);
        return -19;
    }
    uint64_t fh = 0;
    uint16_t rc = dfs_open(vol_a, &fh, path, 0, 2, NULL);
    if (rc != 0) {
        const char *slash = strrchr(path, '\\');
        if (slash && slash != path)
            rc = dfs_open(vol_a, &fh, slash, 0, 2, NULL);
    }
    if (rc != 0) return 0; /* file does not exist -> exists_ok = 0 */

    if (min_bytes == 0ULL) {
        dfs_close(fh, NULL);
        if (exists_ok_out) *exists_ok_out = 1U;
        return 0;
    }

    rc = dfs_seek(fh, (int64_t)(min_bytes - 1ULL), 0 /* SEEK_SET */, 0, NULL);
    if (rc == 0) {
        uint32_t got = 0;
        rc = dfs_read(fh, g_size_probe_buf, 1U, &got, 0, NULL);
        if (rc == 0 && got == 1U && exists_ok_out)
            *exists_ok_out = 1U;
    }
    dfs_close(fh, NULL);
    return 0;
}

static void osal_do_file_close_all(void)
{
    dfs_close_fn dfs_close = (dfs_close_fn)S5II_DFS_CLOSE_VA;
    for (uint32_t i = 0; i < LANTERN_MAX_OPEN_FILES; i++) {
        if (g_open_files[i].in_use) {
            (void)dfs_close(g_open_files[i].dfs_fh, NULL);
            g_open_files[i].in_use = false;
            g_open_files[i].dfs_fh = 0;
            g_open_files[i].pos    = 0;
        }
    }
}

static int osal_do_crus_read(uint32_t reg, uint32_t *val_out)
{
    if (!val_out) return -1;
    aud_void_fn      lock   = (aud_void_fn)S5II_CRUS_BUS_LOCK_VA;
    crus_reg_read_fn rread  = (crus_reg_read_fn)S5II_CRUS_REG_READ_VA;
    aud_void_fn      unlock = (aud_void_fn)S5II_CRUS_BUS_UNLOCK_VA;
    uint32_t val = 0;
    lock();
    int32_t rc = rread(reg, &val);
    unlock();
    if (rc == 0) *val_out = val;
    return (int)rc;
}

static int osal_do_audio_start(lantern_audio_mix_cb_t cb)
{
    if (!g_audio_allowed) return -1;
    if (g_audio_started)  return 0;

    uint64_t cb0      = *(volatile uint64_t *)S5II_AUD_MGR_CB0_VA;
    uint8_t  ch0_st   = *(volatile uint8_t  *)S5II_AUD_CH0_STATE_VA;
    uint32_t fsm_mode = *(volatile uint32_t *)S5II_AUD_FSM_MODE_VA;
    uint32_t fsm_busy = *(volatile uint32_t *)S5II_AUD_FSM_BUSY_VA;
    uintptr_t ring_va  = (uintptr_t)g_audio_ring;
    uintptr_t ring_dma = ring_va + LANTERN_UNCACHED_DELTA;

    if (cb0 != 0UL || ch0_st != 0U || fsm_mode != 0U || fsm_busy != 0U) {
        lantern_log_printf("AUDIO: refused (cb0=0x%x ch0=%u fsm=%u busy=%u)\n",
                           (unsigned)(cb0 & 0xFFFFFFFFU), (unsigned)ch0_st,
                           (unsigned)fsm_mode, (unsigned)fsm_busy);
        return -2;
    }
    if ((ring_dma & 0x7FUL) != 0UL ||
        (ring_dma >> 26) != ((ring_dma + sizeof(g_audio_ring)) >> 26)) {
        return -3;
    }

    memset(g_audio_ring, 0, sizeof(g_audio_ring));
    lantern_dc_cvac_range(ring_va, sizeof(g_audio_ring));

    aud_void_fn       acq_fn   = (aud_void_fn)S5II_AUD_ACQUIRE_VA;
    aud_play_init_fn  init_fn  = (aud_play_init_fn)S5II_AUD_PLAY_INIT_VA;
    aud_play_start_fn start_fn = (aud_play_start_fn)S5II_AUD_PLAY_START_SRV;
    aud_set_vol_fn    vol_fn   = (aud_set_vol_fn)S5II_AUD_SET_VOL_VA;
    osal_dly_fn       dly_fn   = (osal_dly_fn)S5II_OSAL_DLY_TSK_VA;

    uint8_t orig_vol = *(volatile uint8_t *)S5II_AUD_SPK_VOL_VA;
    if (orig_vol != g_target_spk_vol) {
        g_audio_saved_vol = orig_vol;
        vol_fn(g_target_spk_vol);
        __atomic_store_n(&g_audio_vol_changed, 1U, __ATOMIC_RELEASE);
    }

    acq_fn();
    if (*(volatile uint32_t *)S5II_AUD_FSM_MODE_VA != 2U) {
        if (__atomic_exchange_n(&g_audio_vol_changed, 0U, __ATOMIC_ACQ_REL) == 1U)
            vol_fn(g_audio_saved_vol);
        return -4;
    }
    __atomic_store_n(&g_audio_acquired, 1U, __ATOMIC_RELEASE);

    init_fn(2U, 1U, LANTERN_AUD_CH, 0U);
    dly_fn(80U);

    __atomic_store_n(&g_audio_client_cb, cb, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audio_running, 1U, __ATOMIC_RELEASE);
    start_fn((void *)ring_dma, LANTERN_AUD_RING_BYTES, LANTERN_AUD_BLOCK_BYTES, lantern_audio_dma_cb);
    dly_fn(80U);

    uint64_t cb0_after = *(volatile uint64_t *)S5II_AUD_MGR_CB0_VA;
    uint8_t  ch0_after = *(volatile uint8_t  *)S5II_AUD_CH0_STATE_VA;
    if (cb0_after == (uint64_t)(uintptr_t)lantern_audio_dma_cb && ch0_after == 2U) {
        __atomic_store_n(&g_audio_started, 1U, __ATOMIC_RELEASE);
        lantern_log_printf("AUDIO: started 48k/24b/2ch vol=%u(was %u)\n",
                           (unsigned)g_target_spk_vol, (unsigned)orig_vol);
        return 0;
    }

    __atomic_store_n(&g_audio_running, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audio_client_cb, NULL, __ATOMIC_RELEASE);
    if (ch0_after == 0U && __atomic_exchange_n(&g_audio_acquired, 0U, __ATOMIC_ACQ_REL) == 1U) {
        aud_void_fn rel_fn = (aud_void_fn)S5II_AUD_RELEASE_VA;
        rel_fn();
    }
    if (__atomic_exchange_n(&g_audio_vol_changed, 0U, __ATOMIC_ACQ_REL) == 1U)
        vol_fn(g_audio_saved_vol);
    return -5;
}

static void osal_do_audio_stop(void)
{
    __atomic_store_n(&g_audio_running, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audio_client_cb, NULL, __ATOMIC_RELEASE);
    osal_dly_fn dly_fn = (osal_dly_fn)S5II_OSAL_DLY_TSK_VA;

    if (__atomic_exchange_n(&g_audio_started, 0U, __ATOMIC_ACQ_REL) == 1U) {
        aud_void_fn stop_fn = (aud_void_fn)S5II_AUD_PLAY_STOP_SRV;
        stop_fn();
        dly_fn(40U);
    }
    if (__atomic_exchange_n(&g_audio_acquired, 0U, __ATOMIC_ACQ_REL) == 1U) {
        aud_void_fn rel_fn = (aud_void_fn)S5II_AUD_RELEASE_VA;
        rel_fn();
        dly_fn(40U);
    }
    if (__atomic_exchange_n(&g_audio_vol_changed, 0U, __ATOMIC_ACQ_REL) == 1U) {
        aud_set_vol_fn vol_fn = (aud_set_vol_fn)S5II_AUD_SET_VOL_VA;
        vol_fn(g_audio_saved_vol);
    }
}

/* DMA capture completion callback invoked by Panasonic AUD_IN manager (0x11DA582CC -> 0x11CE191C0) */
static void lantern_audrec_dma_cb(void *arg)
{
    if (!__atomic_load_n(&g_audrec_running, __ATOMIC_ACQUIRE))
        return;

    uintptr_t ring_va  = (uintptr_t)g_audrec_ring;
    uintptr_t ring_dma = ring_va + LANTERN_UNCACHED_DELTA;
    uintptr_t raw      = (uintptr_t)arg;
    uintptr_t blk_va   = 0;

    if (raw >= ring_dma && raw + LANTERN_AUDREC_BLOCK_BYTES <= ring_dma + LANTERN_AUDREC_RING_BYTES) {
        blk_va = raw - LANTERN_UNCACHED_DELTA;
    } else if (raw >= ring_va && raw + LANTERN_AUDREC_BLOCK_BYTES <= ring_va + LANTERN_AUDREC_RING_BYTES) {
        blk_va = raw;
    } else {
        return;
    }
    if ((blk_va & 3U) != 0U)
        return;

    lantern_dc_ivac_range(blk_va, LANTERN_AUDREC_BLOCK_BYTES);
    __atomic_fetch_add(&g_audrec_cb_hits, 1U, __ATOMIC_RELAXED);

    lantern_audrec_cb_t cb = __atomic_load_n(&g_audrec_client_cb, __ATOMIC_ACQUIRE);
    if (cb) {
        cb((const int16_t *)blk_va, LANTERN_AUDREC_BLOCK_FRAMES, 48000U);
    }
}

static int osal_do_audrec_start(lantern_audrec_cb_t cb)
{
    if (!cb) return -1;
    if (g_audrec_started) return 0;
    if (g_audio_started) {
        lantern_log_printf("AUDREC: refused (playback audio active)\n");
        return -16;
    }

    uint32_t aif_flags = *(volatile uint32_t *)S5II_AUD_AIF_FLAGS_VA;
    uint64_t rec_cb0   = *(volatile uint64_t *)S5II_AUD_REC_CB_VA;
    uint32_t fsm_mode  = *(volatile uint32_t *)S5II_AUD_FSM_MODE_VA;
    uint32_t fsm_busy  = *(volatile uint32_t *)S5II_AUD_FSM_BUSY_VA;

    uintptr_t ring_va  = (uintptr_t)g_audrec_ring;
    uintptr_t ring_dma = ring_va + LANTERN_UNCACHED_DELTA;

    if ((aif_flags & 0x00040001U) != 0x00040001U || rec_cb0 != 0UL ||
        fsm_mode != 0U || fsm_busy != 0U) {
        lantern_log_printf("AUDREC: refused (aif=0x%x cb=0x%x fsm=%u busy=%u)\n",
                           (unsigned)aif_flags, (unsigned)(rec_cb0 & 0xFFFFFFFFU),
                           (unsigned)fsm_mode, (unsigned)fsm_busy);
        return -2;
    }
    if ((ring_dma & 0x7FUL) != 0UL ||
        (ring_dma >> 26) != ((ring_dma + LANTERN_AUDREC_RING_BYTES) >> 26)) {
        lantern_log_printf("AUDREC: ring alignment/64M bank check failed\n");
        return -3;
    }

    memset(g_audrec_ring, 0, sizeof(g_audrec_ring));
    lantern_dc_cvac_range(ring_va, sizeof(g_audrec_ring));

    aud_rec_init_fn  rec_init  = (aud_rec_init_fn)S5II_AUD_REC_INIT_VA;
    aud_rec_start_fn rec_start = (aud_rec_start_fn)S5II_AUD_REC_START_VA;
    osal_dly_fn      dly_fn    = (osal_dly_fn)S5II_OSAL_DLY_TSK_VA;

    __atomic_store_n(&g_audrec_cb_hits, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audrec_client_cb, cb, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audrec_running, 1U, __ATOMIC_RELEASE);

    /* Official Panasonic FW 3.7 sequence:
     *   AVIO_AUDIO_Rec_Init(sample_freq=2 [48kHz], bit_depth=0 [16-bit], fil_mode=0, fade_in=0)
     *   AVIO_AUDIO_Rec_Start(ring_dma, 65536, 4096, cb, 0) */
    rec_init(2U, 0U, 0U, 0U);
    dly_fn(50U);

    rec_start((void *)ring_dma, LANTERN_AUDREC_RING_BYTES, LANTERN_AUDREC_BLOCK_BYTES,
              lantern_audrec_dma_cb, 0U);
    dly_fn(40U);

    uint64_t rec_cb_after = *(volatile uint64_t *)S5II_AUD_REC_CB_VA;
    uint32_t aif_after    = *(volatile uint32_t *)S5II_AUD_AIF_FLAGS_VA;
    if (rec_cb_after != 0UL) {
        __atomic_store_n(&g_audrec_started, 1U, __ATOMIC_RELEASE);
        lantern_log_printf("AUDREC: started 48k/16b/2ch (aif=0x%x hits=%u)\n",
                           (unsigned)aif_after, (unsigned)g_audrec_cb_hits);
        return 0;
    }

    __atomic_store_n(&g_audrec_running, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audrec_client_cb, NULL, __ATOMIC_RELEASE);
    lantern_log_printf("AUDREC: start did not arm (aif=0x%x)\n", (unsigned)aif_after);
    return -5;
}

static void osal_do_audrec_stop(void)
{
    __atomic_store_n(&g_audrec_running, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audrec_client_cb, NULL, __ATOMIC_RELEASE);
    osal_dly_fn dly_fn = (osal_dly_fn)S5II_OSAL_DLY_TSK_VA;

    if (__atomic_exchange_n(&g_audrec_started, 0U, __ATOMIC_ACQ_REL) == 1U) {
        aud_rec_stop_fn rec_stop = (aud_rec_stop_fn)S5II_AUD_REC_STOP_VA;
        rec_stop(0U);
        dly_fn(40U);
        lantern_log_printf("AUDREC: stopped (hits=%u)\n", (unsigned)g_audrec_cb_hits);
    }
}

void kern_broker_osal_poll_once(void)
{
    /* Strict re-entrancy guard: never re-enter DFS/DISP if a callback nests */
    uint32_t re_exp = 0U;
    if (!__atomic_compare_exchange_n(&g_in_broker_poll, &re_exp, 1U, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return;

    /* Rate-limited direct AF-box/GR1 enforcement before checking g_brok_req */
    kern_broker_osal_enforce_gr1_fast();

    /* SMP-safe atomic claim (1 -> 2 -> 0) so TSK4302 (BG-OSAL) and op 0x66
     * can NEVER execute the same broker request concurrently. */
    uint32_t exp = 1U;
    if (!__atomic_compare_exchange_n(&g_brok_req.pending, &exp, 2U, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        __atomic_store_n(&g_in_broker_poll, 0U, __ATOMIC_RELEASE);
        return;
    }

    int rc = 0;
    switch ((broker_op_t)g_brok_req.op) {
        case BROK_OP_HIDE_GR1:    rc = osal_do_hide_gr1(); break;
        case BROK_OP_RESTORE_GR1: rc = osal_do_restore_gr1(); break;
        case BROK_OP_FILE_READ:
            rc = osal_do_file_read(g_brok_req.path, g_brok_req.buf, g_brok_req.len, &g_brok_req.out_len);
            break;
        case BROK_OP_FILE_WRITE:
            rc = osal_do_file_write(g_brok_req.path, g_brok_req.cbuf, g_brok_req.len,
                                    g_brok_req.actual_path, sizeof(g_brok_req.actual_path));
            break;
        case BROK_OP_CRUS_READ:
            rc = osal_do_crus_read(g_brok_req.reg, &g_brok_req.reg_val);
            break;
        case BROK_OP_AUDIO_START:
            rc = osal_do_audio_start(g_brok_req.mix_cb);
            break;
        case BROK_OP_AUDIO_STOP:
            osal_do_audio_stop();
            rc = 0;
            break;
        case BROK_OP_FILE_OPEN:
            rc = osal_do_file_open(g_brok_req.path, g_brok_req.fmode,
                                   g_brok_req.actual_path, sizeof(g_brok_req.actual_path));
            break;
        case BROK_OP_FILE_WRITE_FD:
            rc = osal_do_file_write_fd(g_brok_req.fd, g_brok_req.cbuf, g_brok_req.len,
                                       (uint32_t)g_brok_req.offset, &g_brok_req.out_len);
            break;
        case BROK_OP_FILE_SEEK:
            rc = osal_do_file_seek(g_brok_req.fd, g_brok_req.offset);
            break;
        case BROK_OP_FILE_SYNC:
            rc = osal_do_file_sync(g_brok_req.fd);
            break;
        case BROK_OP_FILE_CLOSE:
            rc = osal_do_file_close(g_brok_req.fd);
            break;
        case BROK_OP_FILE_HAS_SIZE:
            rc = osal_do_file_has_size(g_brok_req.path, g_brok_req.offset, &g_brok_req.exists_ok);
            break;
        case BROK_OP_FILE_CLOSE_ALL:
            osal_do_file_close_all();
            rc = 0;
            break;
        case BROK_OP_AUDREC_START:
            rc = osal_do_audrec_start(g_brok_req.rec_cb);
            break;
        case BROK_OP_AUDREC_STOP:
            osal_do_audrec_stop();
            rc = 0;
            break;
        default:
            rc = -1;
            break;
    }
    g_brok_req.rc = rc;
    __atomic_store_n(&g_brok_req.pending, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&g_in_broker_poll, 0U, __ATOMIC_RELEASE);
}

static int submit_broker_req_prog(broker_op_t op, lantern_progress_cb_t prog_cb, void *prog_ctx)
{
    if (!__atomic_load_n(&g_osal_loop_active, __ATOMIC_ACQUIRE)) {
        g_brok_req.op = (uint32_t)op;
        g_brok_req.pending = 1U;
        kern_broker_osal_poll_once();
        if (prog_cb) prog_cb(g_brok_req.out_len, g_brok_req.len, prog_ctx);
        return g_brok_req.rc;
    }
    /* Never clobber an in-flight async/sync broker request: wait cleanly first! */
    tk_slp_tsk_fn slp = (tk_slp_tsk_fn)S5II_TK_SLP_TSK_VA;
    uint64_t wait_dl = lantern_cntvct() + 20000UL * S5II_TICKS_PER_MS;
    while (__atomic_load_n(&g_brok_req.pending, __ATOMIC_ACQUIRE) != 0U) {
        if (lantern_cntvct() >= wait_dl) {
            lantern_log_printf("BROKER: busy timeout before op=%u\n", (unsigned)op);
            return -16;
        }
        slp(1);
    }

    g_brok_req.op = (uint32_t)op;
    g_brok_req.rc = -1;
    __atomic_store_n(&g_brok_req.pending, 1U, __ATOMIC_RELEASE);

    uint64_t start_t    = lantern_cntvct();
    uint64_t stall_dl   = start_t + 20000UL * S5II_TICKS_PER_MS;  /* 20 s without progress */
    uint64_t hard_dl    = start_t + 120000UL * S5II_TICKS_PER_MS; /* 120 s max */
    size_t   last_bytes = 0;

    uint64_t last_ac_t  = start_t;
    while (__atomic_load_n(&g_brok_req.pending, __ATOMIC_ACQUIRE)) {
        uint64_t now = lantern_cntvct();
        size_t cur_bytes = g_brok_req.out_len;
        if (cur_bytes != last_bytes) {
            last_bytes = cur_bytes;
            stall_dl   = now + 20000UL * S5II_TICKS_PER_MS;
        }
        if (prog_cb) {
            prog_cb(cur_bytes, g_brok_req.len, prog_ctx);
        }
        /* Keep Port-2 UI rock-solid & flicker-free during long blocking SD writes
         * (e.g. 64 MiB SD Card Speed Test & WAD loads)! */
        if (now >= last_ac_t + 6ULL * S5II_TICKS_PER_MS) {
            last_ac_t = now;
            if (kern_os_is_visible() && !kern_disp_is_game_owner()) {
                kern_disp_anti_clear_tick();
            }
        }
        if (now >= stall_dl || now >= hard_dl) {
            __atomic_store_n(&g_brok_req.pending, 0U, __ATOMIC_RELEASE);
            lantern_log_printf("BROKER: timeout op=%u bytes=%u\n", (unsigned)op, (unsigned)cur_bytes);
            return -110;
        }
        slp(prog_cb ? 8 : 2);
    }
    if (prog_cb) prog_cb(g_brok_req.out_len, g_brok_req.len, prog_ctx);
    return g_brok_req.rc;
}

static int submit_broker_req(broker_op_t op)
{
    return submit_broker_req_prog(op, NULL, NULL);
}

void kern_broker_set_osal_loop_active(bool active)
{
    __atomic_store_n(&g_osal_loop_active, active ? 1U : 0U, __ATOMIC_RELEASE);
}

void kern_broker_init(bool bg_mode, bool audio_allowed)
{
    g_bg_mode            = bg_mode;
    g_audio_allowed      = audio_allowed;
    g_target_spk_vol     = 6U;
    g_inject_export_fail = false;
    g_gr1_hidden         = 0;
    g_gr1_by_vote        = 0;
    g_vote_recasts       = 0;
    g_vote_bypasses      = 0;
    for (int p = 0; p < 4; p++) {
        g_gr1_saved_mask[p]  = 0;
        g_gr1_saved_valid[p] = 0;
    }
    g_audio_running      = 0;
    g_audio_started      = 0;
    g_audio_acquired     = 0;
    g_audio_vol_changed  = 0;
    g_audio_client_cb    = NULL;
    memset(&g_brok_req, 0, sizeof(g_brok_req));
    memset(g_open_files, 0, sizeof(g_open_files));
    g_append_cache_fd    = -1;
    g_append_cache_path[0] = '\0';
    g_osal_loop_active   = 0;
    g_async_write_active = 0;
    g_async_inline_rc    = 0;
    g_async_inline_wrote = 0;
}

int kern_broker_disp_hide_gr1(void)    { return submit_broker_req(BROK_OP_HIDE_GR1); }
int kern_broker_disp_restore_gr1(void) { return submit_broker_req(BROK_OP_RESTORE_GR1); }
void kern_broker_disp_keep_gr1_hidden(void)
{
    if (!__atomic_load_n(&g_gr1_hidden, __ATOMIC_ACQUIRE))
        return;
    /* Never contend with an in-flight async SD write or active broker op:
     * TSK4302's 60 Hz kern_broker_osal_enforce_gr1_fast() handles it directly on Core 2! */
    if (__atomic_load_n(&g_async_write_active, __ATOMIC_ACQUIRE) == 1U ||
        __atomic_load_n(&g_brok_req.pending, __ATOMIC_ACQUIRE) != 0U)
        return;
    if (gr1_needs_rehide())
        (void)submit_broker_req(BROK_OP_HIDE_GR1);
}
bool kern_broker_is_gr1_hidden(void)   { return __atomic_load_n(&g_gr1_hidden, __ATOMIC_ACQUIRE) != 0; }

int kern_broker_file_read_prog(const char *path, void *dst, size_t max_bytes, size_t *out_bytes,
                               lantern_progress_cb_t cb, void *ctx)
{
    if (!path || !dst) return -1;
    strncpy(g_brok_req.path, path, sizeof(g_brok_req.path) - 1);
    g_brok_req.path[sizeof(g_brok_req.path) - 1] = '\0';
    g_brok_req.buf     = dst;
    g_brok_req.len     = max_bytes;
    g_brok_req.out_len = 0;
    int rc = submit_broker_req_prog(BROK_OP_FILE_READ, cb, ctx);
    if (out_bytes) *out_bytes = g_brok_req.out_len;
    return rc;
}

int kern_broker_file_read(const char *path, void *dst, size_t max_bytes, size_t *out_bytes)
{
    return kern_broker_file_read_prog(path, dst, max_bytes, out_bytes, NULL, NULL);
}

int kern_broker_file_write(const char *path, const void *src, size_t bytes,
                           char *actual_path_out, size_t actual_path_cap)
{
    if (!path || !src) return -1;
    strncpy(g_brok_req.path, path, sizeof(g_brok_req.path) - 1);
    g_brok_req.path[sizeof(g_brok_req.path) - 1] = '\0';
    g_brok_req.actual_path[0] = '\0';
    g_brok_req.cbuf = src;
    g_brok_req.len  = bytes;
    g_brok_req.out_len = 0;
    int rc = submit_broker_req(BROK_OP_FILE_WRITE);
    if (rc == 0 && actual_path_out && actual_path_cap > 0) {
        strncpy(actual_path_out, g_brok_req.actual_path, actual_path_cap - 1);
        actual_path_out[actual_path_cap - 1] = '\0';
    }
    return rc;
}

int kern_broker_file_open(const char *path, uint32_t mode,
                          char *actual_path_out, size_t actual_path_cap)
{
    if (!path || !path[0]) return -1;
    strncpy(g_brok_req.path, path, sizeof(g_brok_req.path) - 1);
    g_brok_req.path[sizeof(g_brok_req.path) - 1] = '\0';
    g_brok_req.actual_path[0] = '\0';
    g_brok_req.fmode = mode;
    int rc = submit_broker_req(BROK_OP_FILE_OPEN);
    if (rc > 0 && actual_path_out && actual_path_cap > 0) {
        strncpy(actual_path_out, g_brok_req.actual_path, actual_path_cap - 1);
        actual_path_out[actual_path_cap - 1] = '\0';
    }
    return rc;
}

int kern_broker_file_write_fd_chunk(int fd, const void *src, size_t bytes,
                                    uint32_t dfs_chunk_bytes, size_t *out_written)
{
    if (out_written) *out_written = 0;
    if (fd < 1) return -9;
    g_brok_req.fd      = fd;
    g_brok_req.cbuf    = src;
    g_brok_req.len     = bytes;
    g_brok_req.offset  = (uint64_t)dfs_chunk_bytes;
    g_brok_req.out_len = 0;
    int rc = submit_broker_req(BROK_OP_FILE_WRITE_FD);
    if (out_written) *out_written = g_brok_req.out_len;
    return rc;
}

int kern_broker_file_write_fd_async_start(int fd, const void *src, size_t bytes,
                                          uint32_t dfs_chunk_bytes)
{
    if (fd < 1 || !src || bytes == 0) return -9;
    if (g_async_write_active) return -16; /* EBUSY */
    if (__atomic_load_n(&g_brok_req.pending, __ATOMIC_ACQUIRE) != 0U) return -16;

    g_brok_req.fd      = fd;
    g_brok_req.cbuf    = src;
    g_brok_req.len     = bytes;
    g_brok_req.offset  = (uint64_t)dfs_chunk_bytes;
    g_brok_req.out_len = 0;
    g_brok_req.op      = (uint32_t)BROK_OP_FILE_WRITE_FD;
    g_brok_req.rc      = -1;

    if (!__atomic_load_n(&g_osal_loop_active, __ATOMIC_ACQUIRE)) {
        /* Fallback when OSAL loop isn't running on a separate task */
        g_brok_req.pending = 1U;
        kern_broker_osal_poll_once();
        g_async_inline_rc    = g_brok_req.rc;
        g_async_inline_wrote = g_brok_req.out_len;
        g_async_write_active = 2U; /* completed inline */
        return 0;
    }

    g_async_write_active = 1U;
    __atomic_store_n(&g_brok_req.pending, 1U, __ATOMIC_RELEASE);
    return 0;
}

bool kern_broker_file_write_fd_async_busy(void)
{
    if (g_async_write_active != 1U) return false;
    return __atomic_load_n(&g_brok_req.pending, __ATOMIC_ACQUIRE) != 0U;
}

int kern_broker_file_write_fd_async_wait(size_t *out_written)
{
    if (out_written) *out_written = 0;
    if (g_async_write_active == 0U) return 0;
    if (g_async_write_active == 2U) {
        g_async_write_active = 0U;
        if (out_written) *out_written = g_async_inline_wrote;
        return g_async_inline_rc;
    }

    tk_slp_tsk_fn slp = (tk_slp_tsk_fn)S5II_TK_SLP_TSK_VA;
    uint64_t start_t    = lantern_cntvct();
    uint64_t stall_dl   = start_t + 20000UL * S5II_TICKS_PER_MS;
    uint64_t last_hud_t = start_t;
    size_t   last_bytes = 0;
    while (__atomic_load_n(&g_brok_req.pending, __ATOMIC_ACQUIRE) != 0U) {
        uint64_t now = lantern_cntvct();
        if (now >= last_hud_t + 6ULL * S5II_TICKS_PER_MS) {
            last_hud_t = now;
            if (kern_os_is_visible() && !kern_disp_is_game_owner()) {
                kern_disp_anti_clear_rec_idle();
            }
        }
        size_t cur = g_brok_req.out_len;
        if (cur != last_bytes) {
            last_bytes = cur;
            stall_dl   = now + 20000UL * S5II_TICKS_PER_MS;
        }
        if (now >= stall_dl) {
            __atomic_store_n(&g_brok_req.pending, 0U, __ATOMIC_RELEASE);
            g_async_write_active = 0U;
            return -110;
        }
        slp(1);
    }
    g_async_write_active = 0U;
    if (out_written) *out_written = g_brok_req.out_len;
    return g_brok_req.rc;
}

int kern_broker_file_write_fd(int fd, const void *src, size_t bytes, size_t *out_written)
{
    return kern_broker_file_write_fd_chunk(fd, src, bytes, 0U, out_written);
}

int kern_broker_file_seek(int fd, uint64_t offset)
{
    if (fd < 1) return -9;
    g_brok_req.fd     = fd;
    g_brok_req.offset = offset;
    return submit_broker_req(BROK_OP_FILE_SEEK);
}

int kern_broker_file_sync(int fd)
{
    if (fd < 1) return -9;
    g_brok_req.fd = fd;
    return submit_broker_req(BROK_OP_FILE_SYNC);
}

int kern_broker_file_close(int fd)
{
    if (fd < 1) return -9;
    if (fd == g_append_cache_fd) {
        g_append_cache_fd = -1;
        g_append_cache_path[0] = '\0';
    }
    g_brok_req.fd = fd;
    return submit_broker_req(BROK_OP_FILE_CLOSE);
}

int kern_broker_file_has_size(const char *path, uint64_t min_bytes, bool *exists_ok)
{
    if (exists_ok) *exists_ok = false;
    if (!path || !path[0]) return -1;
    strncpy(g_brok_req.path, path, sizeof(g_brok_req.path) - 1);
    g_brok_req.path[sizeof(g_brok_req.path) - 1] = '\0';
    g_brok_req.offset    = min_bytes;
    g_brok_req.exists_ok = 0U;
    int rc = submit_broker_req(BROK_OP_FILE_HAS_SIZE);
    if (exists_ok) *exists_ok = (g_brok_req.exists_ok != 0U);
    return rc;
}

void kern_broker_file_close_all(void)
{
    g_append_cache_fd = -1;
    g_append_cache_path[0] = '\0';
    (void)submit_broker_req(BROK_OP_FILE_CLOSE_ALL);
}

int kern_broker_crus_read(uint32_t reg, uint32_t *val_out)
{
    g_brok_req.reg     = reg;
    g_brok_req.reg_val = 0;
    int rc = submit_broker_req(BROK_OP_CRUS_READ);
    if (rc == 0 && val_out) *val_out = g_brok_req.reg_val;
    return rc;
}

int kern_broker_audio_start(lantern_audio_mix_cb_t cb)
{
    g_brok_req.mix_cb = cb;
    return submit_broker_req(BROK_OP_AUDIO_START);
}

void kern_broker_audio_stop(void)
{
    (void)submit_broker_req(BROK_OP_AUDIO_STOP);
}

bool kern_broker_audio_is_active(void)
{
    return __atomic_load_n(&g_audio_started, __ATOMIC_ACQUIRE) != 0;
}

uint32_t kern_broker_audio_cb_hits(void)
{
    return __atomic_load_n(&g_audio_cb_hits, __ATOMIC_ACQUIRE);
}

int kern_broker_audrec_start(lantern_audrec_cb_t cb)
{
    g_brok_req.rec_cb = cb;
    return submit_broker_req(BROK_OP_AUDREC_START);
}

void kern_broker_audrec_stop(void)
{
    (void)submit_broker_req(BROK_OP_AUDREC_STOP);
}

bool kern_broker_audrec_is_active(void)
{
    return __atomic_load_n(&g_audrec_started, __ATOMIC_ACQUIRE) != 0;
}

uint32_t kern_broker_audrec_cb_hits(void)
{
    return __atomic_load_n(&g_audrec_cb_hits, __ATOMIC_ACQUIRE);
}

#else /* LANTERN_HOST_TEST */

static bool     g_host_gr1_hidden    = false;
static bool     g_host_audio_active  = false;
static uint32_t g_host_audio_cb_hits = 0;
static lantern_audio_mix_cb_t g_host_audio_cb = NULL;
static bool     g_host_audrec_active  = false;
static uint32_t g_host_audrec_cb_hits = 0;
static lantern_audrec_cb_t g_host_audrec_cb = NULL;
static int      g_host_async_rc      = 0;
static size_t   g_host_async_wrote   = 0;
static bool     g_host_async_have    = false;

void kern_broker_init(bool bg_mode, bool audio_allowed)
{
    g_bg_mode            = bg_mode;
    g_audio_allowed      = audio_allowed;
    g_target_spk_vol     = 6U;
    g_inject_export_fail = false;
    g_host_gr1_hidden    = false;
    g_host_audio_active  = false;
    g_host_audio_cb_hits = 0;
    g_host_audio_cb      = NULL;
    g_host_async_rc      = 0;
    g_host_async_wrote   = 0;
    g_host_async_have    = false;
    g_append_cache_fd    = -1;
    g_append_cache_path[0] = '\0';
    host_hal_file_close_all();
}

void kern_broker_osal_poll_once(void) {}
void kern_broker_osal_enforce_gr1_fast(void) {}
int  kern_broker_disp_hide_gr1(void)    { g_host_gr1_hidden = true;  return 0; }
int  kern_broker_disp_restore_gr1(void) { g_host_gr1_hidden = false; return 0; }
void kern_broker_disp_keep_gr1_hidden(void) {}
bool kern_broker_is_gr1_hidden(void)    { return g_host_gr1_hidden; }

int kern_broker_file_read_prog(const char *path, void *dst, size_t max_bytes, size_t *out_bytes,
                               lantern_progress_cb_t cb, void *ctx)
{
    int rc = host_hal_file_read(path, dst, max_bytes, out_bytes);
    if (cb && out_bytes) cb(*out_bytes, max_bytes, ctx);
    return rc;
}

int kern_broker_file_read(const char *path, void *dst, size_t max_bytes, size_t *out_bytes)
{
    return host_hal_file_read(path, dst, max_bytes, out_bytes);
}

int kern_broker_file_write(const char *path, const void *src, size_t bytes,
                           char *actual_path_out, size_t actual_path_cap)
{
    if (g_inject_export_fail) return -5;
    return host_hal_file_write(path, src, bytes, actual_path_out, actual_path_cap);
}

int kern_broker_file_open(const char *path, uint32_t mode,
                          char *actual_path_out, size_t actual_path_cap)
{
    if (g_inject_export_fail && mode != LANTERN_FMODE_READ) return -5;
    return host_hal_file_open(path, mode, actual_path_out, actual_path_cap);
}

int kern_broker_file_write_fd_chunk(int fd, const void *src, size_t bytes,
                                    uint32_t dfs_chunk_bytes, size_t *out_written)
{
    (void)dfs_chunk_bytes;
    if (g_inject_export_fail) return -5;
    return host_hal_file_write_fd(fd, src, bytes, out_written);
}

int kern_broker_file_write_fd_async_start(int fd, const void *src, size_t bytes,
                                          uint32_t dfs_chunk_bytes)
{
    (void)dfs_chunk_bytes;
    if (g_host_async_have) return -16;
    g_host_async_wrote = 0;
    if (g_inject_export_fail) {
        g_host_async_rc = -5;
    } else {
        g_host_async_rc = host_hal_file_write_fd(fd, src, bytes, &g_host_async_wrote);
    }
    g_host_async_have = true;
    return 0;
}

bool kern_broker_file_write_fd_async_busy(void)
{
    return false;
}

int kern_broker_file_write_fd_async_wait(size_t *out_written)
{
    if (out_written) *out_written = g_host_async_have ? g_host_async_wrote : 0;
    if (!g_host_async_have) return 0;
    g_host_async_have = false;
    return g_host_async_rc;
}

int kern_broker_file_write_fd(int fd, const void *src, size_t bytes, size_t *out_written)
{
    return kern_broker_file_write_fd_chunk(fd, src, bytes, 0U, out_written);
}

int kern_broker_file_seek(int fd, uint64_t offset)
{
    return host_hal_file_seek(fd, offset);
}

int kern_broker_file_sync(int fd)
{
    return host_hal_file_sync(fd);
}

int kern_broker_file_close(int fd)
{
    if (fd == g_append_cache_fd) {
        g_append_cache_fd = -1;
        g_append_cache_path[0] = '\0';
    }
    return host_hal_file_close(fd);
}

int kern_broker_file_has_size(const char *path, uint64_t min_bytes, bool *exists_ok)
{
    return host_hal_file_has_size(path, min_bytes, exists_ok);
}

void kern_broker_file_close_all(void)
{
    g_append_cache_fd = -1;
    g_append_cache_path[0] = '\0';
    host_hal_file_close_all();
}

int kern_broker_crus_read(uint32_t reg, uint32_t *val_out)
{
    return host_hal_crus_read(reg, val_out);
}

int kern_broker_audio_start(lantern_audio_mix_cb_t cb)
{
    if (!g_audio_allowed) return -1;
    g_host_audio_cb     = cb;
    g_host_audio_active = true;
    return 0;
}

void kern_broker_audio_stop(void)
{
    g_host_audio_active = false;
    g_host_audio_cb     = NULL;
}

bool kern_broker_audio_is_active(void) { return g_host_audio_active; }
uint32_t kern_broker_audio_cb_hits(void) { return g_host_audio_cb_hits; }
void kern_broker_host_inc_audio_cb_hits(void) { g_host_audio_cb_hits++; }
lantern_audio_mix_cb_t kern_broker_host_get_audio_cb(void) { return g_host_audio_cb; }

int kern_broker_audrec_start(lantern_audrec_cb_t cb)
{
    if (!cb || g_host_audio_active) return -1;
    g_host_audrec_cb      = cb;
    g_host_audrec_active  = true;
    g_host_audrec_cb_hits = 0U;
    return 0;
}

void kern_broker_audrec_stop(void)
{
    g_host_audrec_active = false;
    g_host_audrec_cb     = NULL;
}

bool kern_broker_audrec_is_active(void) { return g_host_audrec_active; }
uint32_t kern_broker_audrec_cb_hits(void) { return g_host_audrec_cb_hits; }

#endif

/* P0: Open-once streaming append helper (shared across AArch64 and host builds) */
int kern_broker_file_append(const char *path, const void *src, size_t bytes)
{
    if (!path || !path[0]) return -1;
    if (g_inject_export_fail) return -5;
    if (g_append_cache_fd < 1 || strcmp(g_append_cache_path, path) != 0) {
        if (g_append_cache_fd >= 1) {
            (void)kern_broker_file_sync(g_append_cache_fd);
            (void)kern_broker_file_close(g_append_cache_fd);
        }
        int fd = kern_broker_file_open(path, LANTERN_FMODE_APPEND, NULL, 0);
        if (fd < 1) return fd ? fd : -5;
        g_append_cache_fd = fd;
        strncpy(g_append_cache_path, path, sizeof(g_append_cache_path) - 1);
        g_append_cache_path[sizeof(g_append_cache_path) - 1] = '\0';
    }
    size_t wrote = 0;
    int rc = kern_broker_file_write_fd(g_append_cache_fd, src, bytes, &wrote);
    if (rc != 0 || wrote != bytes) return rc ? rc : -6;
    return kern_broker_file_sync(g_append_cache_fd);
}

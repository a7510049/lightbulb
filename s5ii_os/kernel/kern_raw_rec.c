/*
 * Lumix Lightbulb OS — Direct Internal Bayer RAW Video Recorder & Format Probe
 * (kernel/kern_raw_rec.c)
 *
 * Uses the Gate-G2-proven idle SRO0_P2M0/1 -> SRO0_PWCH0/1 parallel Bayer tap
 * WITHOUT touching live B2B0, SRO0_TOP, SENTOP, or IMX410 registers!
 *
 * Features:
 *   1. kern_raw_fmt_probe(): Self-restoring 1-frame hardware packing probe
 *      testing P2MCTL=0x300 (16b), 0x200 (12b packed, PWDW=1/0), 0x000 (8b)
 *      -> \DATA\RAWFMT.TXT (+ \DATA\RAW12P.BIN if 12-bit packed succeeds).
 *   2. kern_raw_record(): Multi-frame Direct Bayer RAW recorder supporting:
 *      - STREAM mode: ping-pong SRO0 DMA banks + pure-integer ARM64 encoding
 *        + async non-blocking 4 MiB dfs_write() via OSAL Broker (V30-ready!).
 *      - BURST mode: max-FPS consecutive DDR capture into up to 60 MiB ring,
 *        then encode & flush in 4 MiB chunks to SD (works on ANY SD card!).
 *      - Hardware aspect crop on SRO0_P2M0/1 (FULL / 16:9 / 2.39:1 / 1080P)
 *        preserving even crop offsets (strict RGGB CFA phase invariance).
 *      - Self-describing S5RV v1 append-only container (\DATA\RAWnnn.BIN + .TXT).
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "lantern_internal.h"
#include "lantern_raw.h"
#include "s5raw2_codec.h"

static uint8_t *g_raw_pool     = NULL;
static size_t   g_raw_pool_cap = 0;
static char    *g_raw_txt      = NULL;
static size_t   g_raw_txt_cap  = 0;
static uint64_t g_last_keepalive_tick      = 0;
static uint64_t g_last_idle_keepalive_tick = 0;

void kern_raw_keepalive_tick(void)
{
#ifndef LANTERN_HOST_TEST
    if (!kern_os_is_visible()) return;
    uint64_t now = lantern_cntvct();
    if (now >= g_last_keepalive_tick + 3ULL * S5II_TICKS_PER_MS) {
        g_last_keepalive_tick = now;
        /* Hot-path: ONLY the <4 us 3-buffer sentinel HUD guard (zero broker waits, zero full-band scrubs!) */
        kern_disp_anti_clear_rec_hud();
    }
#endif
}

static void kern_raw_idle_keepalive_tick(void)
{
#ifndef LANTERN_HOST_TEST
    if (!kern_os_is_visible()) return;
    uint64_t now = lantern_cntvct();
    if (now >= g_last_idle_keepalive_tick + 5ULL * S5II_TICKS_PER_MS) {
        g_last_idle_keepalive_tick = now;
        kern_broker_disp_keep_gr1_hidden();
        kern_disp_anti_clear_rec_idle();
    }
#endif
}

void kern_raw_rec_init(void *frame_pool, size_t frame_pool_bytes,
                       void *export_mem, size_t export_bytes)
{
    g_raw_pool     = (uint8_t *)frame_pool;
    g_raw_pool_cap = frame_pool_bytes;
    g_raw_txt      = (char *)export_mem;
    g_raw_txt_cap  = export_bytes;
    s5rv_codec_init();
}

/* ===================== Multi-core frame encoding =====================
 * The encoder is CPU-bound (one Cortex-A53 needs ~62 ms for a 3K open-gate frame; 24p allows
 * 41.7 ms). The RTOS schedules tasks across cores 0-2, so two worker tasks encode row bands of
 * the frame while the recorder task encodes the first band. Rows are self-contained in the
 * Block-16 DPCM format, so the bands are moved together afterwards and the result is identical
 * to a one-core encode. Workers only touch the frame, the output buffer and the codec tables:
 * no DFS, OSAL or display calls. If they cannot be created, encoding stays on one core. */
#define ENC_WORKERS      2U
#define ENC_BANDS_MAX    (ENC_WORKERS + 1U)
#define ENC_SLICES_MAX   64U   /* up to 64 * 64 = 4096 rows */

typedef struct {
    s5rv_codec_t codec;
    uint32_t     flags;
    const uint16_t *src;
    uint32_t     width, height, stride;
    /* Dynamic 64-row slice work-stealing (S5RAW 2 codecs) */
    bool         slice_mode;
    bool         do_ivac;
    uint32_t     nslices;
    size_t       slice_cap;
    uint8_t     *out_base;
    size_t       slice_len[ENC_SLICES_MAX];
    volatile uint32_t next_slice;
    /* Legacy 3-band static split (LOG6/7/8/9/LOSSLESS12) */
    uint32_t     nbands;
    uint32_t     y0[ENC_BANDS_MAX], y1[ENC_BANDS_MAX];
    uint8_t     *out[ENC_BANDS_MAX];
    size_t       cap[ENC_BANDS_MAX];
    size_t       len[ENC_BANDS_MAX];
    s5rv_exposure_stats_t st[ENC_BANDS_MAX];
    bool         want_stats;
    bool         packed;
} enc_job_t;

static enc_job_t         g_enc_job;
static volatile uint32_t g_enc_seq;                    /* job number posted by the recorder */
static uint32_t          g_enc_init_seq[ENC_WORKERS];  /* seq snapshot BEFORE tk_sta_tsk */
static volatile uint32_t g_enc_done[ENC_WORKERS];      /* job number each worker finished */
static volatile uint32_t g_enc_alive[ENC_WORKERS];
static volatile uint32_t g_enc_stop_w[ENC_WORKERS];
static volatile uint32_t g_enc_band_cpu[ENC_BANDS_MAX];/* physical core mask (MPIDR_EL1 & 3) */
static int32_t           g_enc_tid[ENC_WORKERS];
static int32_t           g_enc_main_tid;
static uint32_t          g_enc_workers;                /* 0 = one core */
static bool              g_enc_broken;                 /* a worker missed a frame: stay on one core */
static bool              g_enc_pool_poisoned;          /* a worker failed to exit cleanly: stay 1-core */
static uint64_t          g_enc_band_ticks[ENC_BANDS_MAX];
static uint32_t          g_enc_frames_mt;

static void accum_stats(s5rv_exposure_stats_t *dst, const s5rv_exposure_stats_t *add)
{
    for (uint32_t i = 0; i < 16U; i++) dst->hist16[i] += add->hist16[i];
    dst->sample_count  += add->sample_count;
    dst->clipped_count += add->clipped_count;
    if (add->peak_12b > dst->peak_12b) dst->peak_12b = add->peak_12b;
}

static void enc_run_band(uint32_t b)
{
    enc_job_t *j = &g_enc_job;
#ifndef LANTERN_HOST_TEST
    uint64_t mpidr = 0ULL;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    g_enc_band_cpu[b] |= (1U << (uint32_t)(mpidr & 3ULL));
#endif
    uint64_t t0 = lantern_cntvct();
    if (j->slice_mode) {
        s5rv_exposure_stats_t st_acc;
        if (j->want_stats) memset(&st_acc, 0, sizeof(st_acc));
        const uint16_t k_ov = (uint16_t)((j->flags >> S5RV_FLAG_S5R2_K_SHIFT) & 0xFFFFU);
        for (;;) {
            uint32_t s = __atomic_fetch_add(&j->next_slice, 1U, __ATOMIC_RELAXED);
            if (s >= j->nslices) break;
            uint32_t sy0 = s * S5R2_SLICE_ROWS;
            uint32_t sy1 = sy0 + S5R2_SLICE_ROWS;
            if (sy1 > j->height) sy1 = j->height;
#ifndef LANTERN_HOST_TEST
            if (j->do_ivac) {
                lantern_dc_ivac_range((uintptr_t)((const uint8_t *)j->src + (size_t)sy0 * j->stride),
                                      (size_t)(sy1 - sy0) * j->stride);
            }
#endif
            uint8_t *sout = j->out_base + (size_t)s * j->slice_cap;
            s5rv_exposure_stats_t st_one;
            j->slice_len[s] = s5r2_encode_rows(j->codec, k_ov, j->src, j->width, sy0, sy1, j->stride,
                                               sout, j->slice_cap,
                                               j->want_stats ? &st_one : NULL, b == 0U);
            if (j->want_stats) accum_stats(&st_acc, &st_one);
        }
        if (j->want_stats) j->st[b] = st_acc;
    } else {
#ifndef LANTERN_HOST_TEST
        if (j->do_ivac) {
            lantern_dc_ivac_range((uintptr_t)((const uint8_t *)j->src + (size_t)j->y0[b] * j->stride),
                                  (size_t)(j->y1[b] - j->y0[b]) * j->stride);
        }
#endif
        j->len[b] = s5rv_codec_encode_rows(j->codec, j->flags, j->src, j->width, j->y0[b], j->y1[b], j->stride,
                                           j->out[b], j->cap[b], j->want_stats ? &j->st[b] : NULL, b == 0U);
    }
    uint64_t t1 = lantern_cntvct();
    g_enc_band_ticks[b] += (t1 > t0) ? (t1 - t0) : 0ULL;
}

#ifndef LANTERN_HOST_TEST
typedef int32_t (*enc_cre_tsk_fn)(const void *pk_ctsk);
typedef int32_t (*enc_sta_tsk_fn)(int32_t tskid, int32_t stacd);
typedef void    (*enc_exd_tsk_fn)(void);
typedef int32_t (*enc_slp_tsk_fn)(int32_t tmout);
typedef int32_t (*enc_tid_fn)(int32_t tskid);
typedef int32_t (*enc_get_tid_fn)(void);
#define ENC_TK_WUP_TSK_VA  0x10F959E60UL  /* svc 0x801C0100: tk_wup_tsk(tskid) */
#define ENC_TK_CAN_WUP_VA  0x10F959420UL  /* svc 0x801D0100: tk_can_wup(tskid), 0 = self */
#define ENC_TK_GET_TID_VA  0x10F959A40UL  /* svc 0x800D0000: tk_get_tid() */

typedef struct {
    void     *exinf;
    uint32_t  tskatr;
    uint32_t  _pad0;
    void    (*task)(int32_t stacd, void *exinf);
    int32_t   itskpri;
    int32_t   stksz;
    int32_t   sstksz;
    uint32_t  _pad1;
    void     *bufptr;
    uint64_t  ttbr0;
    uint32_t  asid;
    int32_t   slicetime;
    uint32_t  domid;
    uint32_t  _pad2;
    uint64_t  assprc;
    char      dsname[8];
} enc_T_CTSK;

static void enc_worker_entry(int32_t stacd, void *exinf)
{
    (void)exinf;
    uint32_t w = (uint32_t)stacd;
    /* Read the sequence snapshot captured BEFORE tk_sta_tsk() so Frame 0 can never be missed! */
    uint32_t seen = g_enc_init_seq[w];
    enc_slp_tsk_fn slp = (enc_slp_tsk_fn)S5II_TK_SLP_TSK_VA;
    enc_tid_fn wup = (enc_tid_fn)ENC_TK_WUP_TSK_VA;
    __atomic_store_n(&g_enc_alive[w], 1U, __ATOMIC_RELEASE);
    for (;;) {
        if (__atomic_load_n(&g_enc_stop_w[w], __ATOMIC_ACQUIRE)) break;
        uint32_t seq = __atomic_load_n(&g_enc_seq, __ATOMIC_ACQUIRE);
        if (seq == seen) {
            (void)slp(5);   /* woken by tk_wup_tsk; 5 ms backup covers any missed wakeup */
            continue;
        }
        seen = seq;
        enc_run_band(w + 1U);
        __atomic_store_n(&g_enc_done[w], seq, __ATOMIC_RELEASE);
        (void)wup(g_enc_main_tid);
    }
    __atomic_store_n(&g_enc_alive[w], 0U, __ATOMIC_RELEASE);
    enc_exd_tsk_fn exd = (enc_exd_tsk_fn)S5II_TK_EXD_TSK_VA;
    exd();
    for (;;) {}
}
#endif

static void enc_pool_stop(void)
{
#ifndef LANTERN_HOST_TEST
    if (g_enc_workers == 0U) return;
    enc_tid_fn wup = (enc_tid_fn)ENC_TK_WUP_TSK_VA;
    for (uint32_t w = 0; w < g_enc_workers; w++) {
        __atomic_store_n(&g_enc_stop_w[w], 1U, __ATOMIC_RELEASE);
        (void)wup(g_enc_tid[w]);
    }
    bool still_alive = false;
    for (uint32_t ms = 0; ms < 1000U; ms++) {
        bool any = false;
        for (uint32_t w = 0; w < g_enc_workers; w++) {
            if (__atomic_load_n(&g_enc_alive[w], __ATOMIC_ACQUIRE) != 0U) {
                any = true;
                if ((ms % 10U) == 0U) (void)wup(g_enc_tid[w]);
            }
        }
        if (!any) { still_alive = false; break; }
        still_alive = true;
        kern_sleep_ms(1);
    }
    if (still_alive) {
        g_enc_pool_poisoned = true;
        lantern_log_printf("RAWENC: worker did not exit in 1 s, staying 1-core for safety\n");
    }
    enc_tid_fn can = (enc_tid_fn)ENC_TK_CAN_WUP_VA;
    (void)can(0);
#endif
    g_enc_workers = 0U;
}

/* Starts the worker tasks for one take. Returns the number of cores used (1..3). */
static uint32_t enc_pool_start(void)
{
    memset(g_enc_band_ticks, 0, sizeof(g_enc_band_ticks));
    for (uint32_t b = 0; b < ENC_BANDS_MAX; b++) g_enc_band_cpu[b] = 0U;
    g_enc_frames_mt = 0U;
    g_enc_broken = false;
#ifndef LANTERN_HOST_TEST
    if (g_enc_pool_poisoned) return 1U;
    if (g_enc_workers != 0U) return g_enc_workers + 1U;
    g_enc_main_tid = ((enc_get_tid_fn)ENC_TK_GET_TID_VA)();
    if (g_enc_main_tid <= 0) {
        lantern_log_printf("RAWENC: no task id (%d), encoding on one core\n", (int)g_enc_main_tid);
        return 1U;
    }
    enc_cre_tsk_fn cre = (enc_cre_tsk_fn)S5II_TK_CRE_TSK_VA;
    enc_sta_tsk_fn sta = (enc_sta_tsk_fn)S5II_TK_STA_TSK_VA;
    uint32_t base_seq = __atomic_load_n(&g_enc_seq, __ATOMIC_ACQUIRE);
    for (uint32_t w = 0; w < ENC_WORKERS; w++) {
        enc_T_CTSK c;
        memset(&c, 0, sizeof(c));
        c.tskatr  = 0x00000043U;  /* TA_HLNG | TA_SSTKSZ | TA_DSNAME, no FP (general regs only) */
        c.task    = enc_worker_entry;
        c.itskpri = 120;          /* same as the Lightbulb task, below USB/DFS/ISP */
        c.sstksz  = 0x8000;       /* 32 KiB stack margin */
        memcpy(c.dsname, w == 0U ? "LBENC1\0\0" : "LBENC2\0\0", 8);
        g_enc_init_seq[w] = base_seq;
        __atomic_store_n(&g_enc_done[w],   base_seq, __ATOMIC_RELEASE);
        __atomic_store_n(&g_enc_alive[w],  0U,       __ATOMIC_RELEASE);
        __atomic_store_n(&g_enc_stop_w[w], 0U,       __ATOMIC_RELEASE);
        __asm__ volatile("dsb ish" ::: "memory");
        int32_t tid = cre(&c);
        if (tid <= 0) {
            lantern_log_printf("RAWENC: worker %u not created (%d)\n", (unsigned)w, (int)tid);
            break;
        }
        int32_t rc = sta(tid, (int32_t)w);
        if (rc != 0) {
            lantern_log_printf("RAWENC: worker %u not started (%d)\n", (unsigned)w, (int)rc);
            break;
        }
        /* Wait for worker to actually enter its loop before accepting jobs! */
        bool ready = false;
        for (uint32_t ms = 0; ms < 200U; ms++) {
            if (__atomic_load_n(&g_enc_alive[w], __ATOMIC_ACQUIRE) != 0U) { ready = true; break; }
            kern_sleep_ms(1);
        }
        if (!ready) {
            lantern_log_printf("RAWENC: worker %u did not become ready in 200 ms\n", (unsigned)w);
            __atomic_store_n(&g_enc_stop_w[w], 1U, __ATOMIC_RELEASE);
            g_enc_pool_poisoned = true;
            enc_pool_stop();
            return 1U;
        }
        g_enc_tid[w] = tid;
        g_enc_workers = w + 1U;
    }
    lantern_log_printf("RAWENC: encoding on %u core%s\n", (unsigned)(g_enc_workers + 1U), g_enc_workers ? "s" : "");
    return g_enc_workers + 1U;
#else
    return ENC_BANDS_MAX;  /* host: bands run one after another, same split and layout */
#endif
}

static void merge_stats(s5rv_exposure_stats_t *dst, const s5rv_exposure_stats_t *src, uint32_t n)
{
    memset(dst, 0, sizeof(*dst));
    for (uint32_t b = 0; b < n; b++) {
        for (uint32_t i = 0; i < 16U; i++) dst->hist16[i] += src[b].hist16[i];
        dst->sample_count  += src[b].sample_count;
        dst->clipped_count += src[b].clipped_count;
        if (src[b].peak_12b > dst->peak_12b) dst->peak_12b = src[b].peak_12b;
    }
    dst->clip_pct_x10 = dst->sample_count
        ? (uint16_t)(((uint64_t)dst->clipped_count * 1000ULL) / dst->sample_count) : 0U;
}

/* Encodes one frame, on all cores when the codec allows it.
 * - do_ivac: invalidate each slice/band's DMA lines in parallel on the encoding cores.
 * - pack_output: if false (STREAM w/o payload CRC), leave slices/bands in place for zero-memmove scatter append! */
static size_t enc_frame_ex(s5rv_codec_t codec, uint32_t flags, const uint16_t *src, uint32_t width,
                           uint32_t height, uint32_t stride, uint8_t *out, size_t out_cap,
                           s5rv_exposure_stats_t *stats, bool do_ivac, bool pack_output)
{
    enc_job_t *j = &g_enc_job;
    size_t rb = s5rv_codec_row_bound(codec, width);
#ifndef LANTERN_HOST_TEST
    uint32_t nb = (g_enc_broken || rb == 0U) ? 1U : g_enc_workers + 1U;
#else
    uint32_t nb = (rb == 0U) ? 1U : ENC_BANDS_MAX;
#endif
    j->packed = true;
    if (rb == 0U) {
#ifndef LANTERN_HOST_TEST
        if (do_ivac) lantern_dc_ivac_range((uintptr_t)src, (size_t)height * stride);
#endif
        return s5rv_codec_encode_ex(codec, src, width, height, stride, out, out_cap, stats);
    }
    if (nb == 1U) {
        if ((size_t)height * rb > out_cap) return 0;
#ifndef LANTERN_HOST_TEST
        if (do_ivac) lantern_dc_ivac_range((uintptr_t)src, (size_t)height * stride);
#endif
        return s5rv_codec_encode_rows(codec, flags, src, width, 0U, height, stride, out, out_cap, stats, true);
    }

    bool use_slices = s5r2_codec_is_s5r2(codec);
    uint32_t nslices = (height + S5R2_SLICE_ROWS - 1U) / S5R2_SLICE_ROWS;
    size_t slice_cap = (size_t)S5R2_SLICE_ROWS * rb;
    if (use_slices && (nslices == 0U || nslices > ENC_SLICES_MAX || (size_t)nslices * slice_cap > out_cap)) {
        use_slices = false;
    }
    if (!use_slices && (size_t)height * rb > out_cap) return 0;

    j->codec      = codec;
    j->flags      = flags;
    j->src        = src;
    j->width      = width;
    j->height     = height;
    j->stride     = stride;
    j->want_stats = stats != NULL;
    j->do_ivac    = do_ivac;
    j->slice_mode = use_slices;
    j->nbands     = nb;
    j->out_base   = out;

    if (use_slices) {
        j->nslices   = nslices;
        j->slice_cap = slice_cap;
        for (uint32_t s = 0; s < nslices; s++) j->slice_len[s] = 0U;
        for (uint32_t b = 0; b < nb; b++) memset(&j->st[b], 0, sizeof(j->st[b]));
        __atomic_store_n(&j->next_slice, 0U, __ATOMIC_RELEASE);
    } else {
        for (uint32_t b = 0; b < nb; b++) {
            uint32_t y0 = (uint32_t)(((uint64_t)height * b / nb) & ~1ULL);
            uint32_t y1 = (b + 1U == nb) ? height : (uint32_t)(((uint64_t)height * (b + 1U) / nb) & ~1ULL);
            j->y0[b] = y0;
            j->y1[b] = y1;
            j->out[b] = out + (size_t)y0 * rb;
            j->cap[b] = (size_t)(y1 - y0) * rb;
            j->len[b] = 0U;
            memset(&j->st[b], 0, sizeof(j->st[b]));
        }
    }

#ifndef LANTERN_HOST_TEST
    uint32_t seq = __atomic_load_n(&g_enc_seq, __ATOMIC_ACQUIRE) + 1U;
    __atomic_store_n(&g_enc_seq, seq, __ATOMIC_RELEASE);
    __asm__ volatile("dsb ish" ::: "memory");
    enc_tid_fn wup = (enc_tid_fn)ENC_TK_WUP_TSK_VA;
    for (uint32_t w = 0; w < g_enc_workers; w++) (void)wup(g_enc_tid[w]);
    enc_run_band(0U);
    uint64_t t0 = lantern_cntvct();
    enc_slp_tsk_fn slp = (enc_slp_tsk_fn)S5II_TK_SLP_TSK_VA;
    for (;;) {
        bool all = true;
        for (uint32_t w = 0; w < g_enc_workers; w++)
            all &= __atomic_load_n(&g_enc_done[w], __ATOMIC_ACQUIRE) == seq;
        if (all) break;
        uint64_t wait_ticks = lantern_cntvct() - t0;
        if (wait_ticks > 3000ULL * S5II_TICKS_PER_MS) {
            /* A worker never ran: it may still write into this buffer, so stop the take. */
            lantern_log_printf("RAWENC: worker did not finish a frame in 3 s, stopping\n");
            g_enc_broken = true;
            return 0;
        }
        kern_raw_keepalive_tick();
        if (wait_ticks < 12ULL * S5II_TICKS_PER_MS) {
            /* Zero-tick-latency spin for the final slice (< 1 ms with work-stealing!) */
            __asm__ volatile("yield" ::: "memory");
        } else {
            (void)slp(1);
        }
    }
    enc_tid_fn can = (enc_tid_fn)ENC_TK_CAN_WUP_VA;
    (void)can(0);  /* drop wakeups that arrived while this task was busy */
#else
    for (uint32_t b = 0; b < nb; b++) enc_run_band(b);
#endif

    size_t pos = 0;
    if (use_slices) {
        if (pack_output) {
            for (uint32_t s = 0; s < nslices; s++) {
                size_t sl = j->slice_len[s];
                if (sl == 0U) return 0;
                uint8_t *src_s = out + (size_t)s * slice_cap;
                if (out + pos != src_s) memmove(out + pos, src_s, sl);
                pos += sl;
            }
            j->packed = true;
        } else {
            for (uint32_t s = 0; s < nslices; s++) {
                if (j->slice_len[s] == 0U) return 0;
                pos += j->slice_len[s];
            }
            j->packed = false;
        }
    } else {
        if (pack_output) {
            for (uint32_t b = 0; b < nb; b++) {
                if (j->len[b] == 0U) return 0;
                if (b > 0U) memmove(out + pos, j->out[b], j->len[b]);
                pos += j->len[b];
            }
            j->packed = true;
        } else {
            for (uint32_t b = 0; b < nb; b++) {
                if (j->len[b] == 0U) return 0;
                pos += j->len[b];
            }
            j->packed = false;
        }
    }
    if (stats) merge_stats(stats, j->st, nb);
    g_enc_frames_mt++;
    return pos;
}

static size_t enc_frame(s5rv_codec_t codec, uint32_t flags, const uint16_t *src, uint32_t width,
                        uint32_t height, uint32_t stride, uint8_t *out, size_t out_cap,
                        s5rv_exposure_stats_t *stats)
{
    return enc_frame_ex(codec, flags, src, width, height, stride, out, out_cap, stats, false, true);
}

static inline size_t align_up_sz(size_t v, size_t a)
{
    return (v + (a - 1U)) & ~(a - 1U);
}

static inline uint32_t align_up_u32(uint32_t v, uint32_t a)
{
    return (v + (a - 1U)) & ~(a - 1U);
}

typedef struct {
    uint32_t p2m_ctl, p2m_ofs, p2m_bsft, p2m_clph;
    uint32_t p2m_v, p2m_h, p2m_vw, p2m_hw;
    uint32_t pw_pws, pw_ax, pw_ctl, pw_sc, pw_ab;
    uint32_t pw_sa0_l, pw_sa0_h, pw_lsize, pw_dw;
} sro_saved_ch_t;

static bool sro_pair_is_busy(void)
{
    uintptr_t pw0 = S5II_IMPRO_SRO0_PWCH0_BASE;
    uintptr_t pw1 = pw0 + 0x100UL;
    return ((lantern_mmio_read32(pw0 + 0x00UL) & 1U) != 0U ||
            lantern_mmio_read32(pw0 + 0x04UL) != 0U ||
            (lantern_mmio_read32(pw1 + 0x00UL) & 1U) != 0U ||
            lantern_mmio_read32(pw1 + 0x04UL) != 0U);
}

static void sro_save_ch(uintptr_t p2m, uintptr_t pwch, sro_saved_ch_t *s)
{
    s->p2m_ctl  = lantern_mmio_read32(p2m  + 0x08UL);
    s->p2m_ofs  = lantern_mmio_read32(p2m  + 0x0CUL);
    s->p2m_bsft = lantern_mmio_read32(p2m  + 0x10UL);
    s->p2m_clph = lantern_mmio_read32(p2m  + 0x14UL);
    s->p2m_v    = lantern_mmio_read32(p2m  + 0x50UL);
    s->p2m_h    = lantern_mmio_read32(p2m  + 0x54UL);
    s->p2m_vw   = lantern_mmio_read32(p2m  + 0x58UL);
    s->p2m_hw   = lantern_mmio_read32(p2m  + 0x5CUL);
    s->pw_pws   = lantern_mmio_read32(pwch + 0x08UL);
    s->pw_ax    = lantern_mmio_read32(pwch + 0x0CUL);
    s->pw_ctl   = lantern_mmio_read32(pwch + 0x10UL);
    s->pw_sc    = lantern_mmio_read32(pwch + 0x14UL);
    s->pw_ab    = lantern_mmio_read32(pwch + 0x18UL);
    s->pw_sa0_l = lantern_mmio_read32(pwch + 0x40UL);
    s->pw_sa0_h = lantern_mmio_read32(pwch + 0x44UL);
    s->pw_lsize = lantern_mmio_read32(pwch + 0x80UL);
    s->pw_dw    = lantern_mmio_read32(pwch + 0x84UL);
}

static void sro_restore_ch(uintptr_t p2m, uintptr_t pwch, const sro_saved_ch_t *s)
{
    lantern_mmio_write32(p2m  + 0x00UL, 2U); /* stop */
    lantern_mmio_write32(pwch + 0x00UL, 2U); /* stop */
    lantern_mmio_write32(p2m  + 0x04UL, 0U); /* PAEN=0 */
    lantern_mmio_write32(pwch + 0x04UL, 0U); /* PAEN=0 */
    lantern_mmio_write32(p2m  + 0x08UL, s->p2m_ctl);
    lantern_mmio_write32(p2m  + 0x0CUL, s->p2m_ofs);
    lantern_mmio_write32(p2m  + 0x10UL, s->p2m_bsft);
    lantern_mmio_write32(p2m  + 0x14UL, s->p2m_clph);
    lantern_mmio_write32(p2m  + 0x50UL, s->p2m_v);
    lantern_mmio_write32(p2m  + 0x54UL, s->p2m_h);
    lantern_mmio_write32(p2m  + 0x58UL, s->p2m_vw);
    lantern_mmio_write32(p2m  + 0x5CUL, s->p2m_hw);
    lantern_mmio_write32(pwch + 0x08UL, s->pw_pws);
    lantern_mmio_write32(pwch + 0x0CUL, s->pw_ax);
    lantern_mmio_write32(pwch + 0x10UL, s->pw_ctl);
    lantern_mmio_write32(pwch + 0x14UL, s->pw_sc);
    lantern_mmio_write32(pwch + 0x18UL, s->pw_ab);
    lantern_mmio_write32(pwch + 0x40UL, s->pw_sa0_l);
    lantern_mmio_write32(pwch + 0x44UL, s->pw_sa0_h);
    lantern_mmio_write32(pwch + 0x80UL, s->pw_lsize);
    lantern_mmio_write32(pwch + 0x84UL, s->pw_dw);
    lantern_mmio_write32(pwch + 0x20UL, 0x111U);
}

typedef struct {
    uint32_t w_px;
    uint32_t h_half;
    uint32_t vstart;
    uint32_t hstart;
    uint32_t p2m_ctl;
    uint32_t p2m_ofs;
    uint32_t p2m_bsft;
    uint32_t p2m_clph;
    uint32_t pw_ax;
    uint32_t pw_ctl;
    uint32_t pw_dw;
    uint32_t row_stride;
    uint32_t pair_lsize;
} sro_geom_t;

static void read_live_b2b0_geom(sro_geom_t *g)
{
    memset(g, 0, sizeof(*g));
    g->w_px     = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x5CUL) & 0xFFFFU;
    g->h_half   = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x58UL) & 0xFFFFU;
    g->vstart   = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x50UL) & 0xFFFFU;
    g->hstart   = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x54UL) & 0xFFFFU;
    g->p2m_ctl  = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x08UL);
    g->p2m_ofs  = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x0CUL);
    g->p2m_bsft = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x10UL);
    g->p2m_clph = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x14UL);
    g->pw_ax    = lantern_mmio_read32(S5II_IMPRO_B2B0_PWCH0_BASE + 0x0CUL);
    g->pw_ctl   = lantern_mmio_read32(S5II_IMPRO_B2B0_PWCH0_BASE + 0x10UL);
    g->pw_dw    = lantern_mmio_read32(S5II_IMPRO_B2B0_PWCH0_BASE + 0x84UL);

    if (g->w_px < 64U || g->w_px > 4096U || g->h_half < 16U || g->h_half > 2048U) {
        /* Proven 2K Open Gate defaults (bounds-guarded against corrupted MMIO) */
        g->w_px     = 2008U;
        g->h_half   = 672U;
        g->vstart   = 16U;
        g->hstart   = 0U;
        g->p2m_ctl  = 0x00000300U;
        g->p2m_ofs  = 0x00000200U;
        g->p2m_bsft = 0U;
        g->p2m_clph = 0xFFFFU;
        g->pw_ax    = 0x00000203U;
        g->pw_ctl   = 0x00000101U;
        g->pw_dw    = 1U;
    }
    if (g->p2m_clph == 0U) g->p2m_clph = 0xFFFFU;
    g->row_stride = align_up_u32(g->w_px * 2U, 64U);
    g->pair_lsize = g->row_stride * 2U;
}

static void apply_crop_to_geom(sro_geom_t *g, s5rv_crop_t crop)
{
    uint32_t w0 = g->w_px;
    uint32_t h0 = g->h_half * 2U;
    uint32_t tw = w0, th = h0;

    if (crop == S5RV_CROP_16_9) {
        th = (w0 * 9U) / 16U;
    } else if (crop == S5RV_CROP_239) {
        th = (w0 * 100U) / 239U;
    } else if (crop == S5RV_CROP_1080P) {
        tw = (w0 > 1920U) ? 1920U : w0;
        th = (h0 > 1080U) ? 1080U : h0;
    }

    if (tw > w0) tw = w0;
    if (th > h0) th = h0;
    tw &= ~3U; /* even & multiple of 4 */
    th &= ~3U; /* h_half even */
    if (tw < 64U) tw = (w0 & ~3U);
    if (th < 32U) th = (h0 & ~3U);

    uint32_t new_h_half = th / 2U;
    /* Strictly preserve RGGB CFA phase: hstart delta is EVEN, vstart is in line-pairs (2 rows) */
    uint32_t dx = ((w0 - tw) / 2U) & ~1U;
    uint32_t dy_half = (g->h_half - new_h_half) / 2U;

    g->w_px       = tw;
    g->h_half     = new_h_half;
    g->hstart    += dx;
    g->vstart    += dy_half;
    g->row_stride = align_up_u32(g->w_px * 2U, 64U);
    g->pair_lsize = g->row_stride * 2U;
}

static uint64_t va_to_dma_pa(const void *va)
{
#ifndef LANTERN_HOST_TEST
    return (uint64_t)(uintptr_t)va + LANTERN_UNCACHED_DELTA;
#else
    (void)va;
    return 0x4C8D60000ULL;
#endif
}

static void sro_configure_regs(const sro_geom_t *g, uint64_t pa0)
{
    uintptr_t p2ms[2]  = { S5II_IMPRO_SRO0_P2M0_BASE,  S5II_IMPRO_SRO0_P2M0_BASE  + 0x100UL };
    uintptr_t pwchs[2] = { S5II_IMPRO_SRO0_PWCH0_BASE, S5II_IMPRO_SRO0_PWCH0_BASE + 0x100UL };
    uint64_t  pas[2]   = { pa0, pa0 + (uint64_t)g->row_stride };

    for (int i = 0; i < 2; i++) {
        lantern_mmio_write32(p2ms[i]  + 0x08UL, g->p2m_ctl);
        lantern_mmio_write32(p2ms[i]  + 0x0CUL, g->p2m_ofs);
        lantern_mmio_write32(p2ms[i]  + 0x10UL, g->p2m_bsft);
        lantern_mmio_write32(p2ms[i]  + 0x14UL, g->p2m_clph);
        lantern_mmio_write32(p2ms[i]  + 0x50UL, g->vstart);
        lantern_mmio_write32(p2ms[i]  + 0x54UL, g->hstart);
        lantern_mmio_write32(p2ms[i]  + 0x58UL, g->h_half);
        lantern_mmio_write32(p2ms[i]  + 0x5CUL, g->w_px);

        lantern_mmio_write32(pwchs[i] + 0x08UL, 0U);
        lantern_mmio_write32(pwchs[i] + 0x0CUL, g->pw_ax);
        lantern_mmio_write32(pwchs[i] + 0x10UL, g->pw_ctl);
        lantern_mmio_write32(pwchs[i] + 0x14UL, 0U); /* linear */
        lantern_mmio_write32(pwchs[i] + 0x18UL, 0U); /* single bank */
        lantern_mmio_write32(pwchs[i] + 0x40UL, (uint32_t)(pas[i] & 0xFFFFFFFFULL));
        lantern_mmio_write32(pwchs[i] + 0x44UL, (uint32_t)(pas[i] >> 32));
        lantern_mmio_write32(pwchs[i] + 0x80UL, g->pair_lsize);
        lantern_mmio_write32(pwchs[i] + 0x84UL, g->pw_dw);
        lantern_mmio_write32(pwchs[i] + 0x20UL, 0x111U);
    }

    lantern_mmio_write32(pwchs[0] + 0x04UL, 1U);
    lantern_mmio_write32(p2ms[0]  + 0x04UL, 1U);
    lantern_mmio_write32(pwchs[1] + 0x04UL, 1U);
    lantern_mmio_write32(p2ms[1]  + 0x04UL, 1U);
}

static inline void sro_arm_bank(uint64_t pa0, uint32_t row_stride)
{
    uintptr_t p2m0  = S5II_IMPRO_SRO0_P2M0_BASE;
    uintptr_t p2m1  = p2m0 + 0x100UL;
    uintptr_t pwch0 = S5II_IMPRO_SRO0_PWCH0_BASE;
    uintptr_t pwch1 = pwch0 + 0x100UL;
    uint64_t  pa1   = pa0 + (uint64_t)row_stride;

    lantern_mmio_write32(p2m0  + 0x00UL, 2U);
    lantern_mmio_write32(p2m1  + 0x00UL, 2U);
    lantern_mmio_write32(pwch0 + 0x00UL, 2U);
    lantern_mmio_write32(pwch1 + 0x00UL, 2U);

    lantern_mmio_write32(pwch0 + 0x40UL, (uint32_t)(pa0 & 0xFFFFFFFFULL));
    lantern_mmio_write32(pwch0 + 0x44UL, (uint32_t)(pa0 >> 32));
    lantern_mmio_write32(pwch1 + 0x40UL, (uint32_t)(pa1 & 0xFFFFFFFFULL));
    lantern_mmio_write32(pwch1 + 0x44UL, (uint32_t)(pa1 >> 32));

    lantern_mmio_write32(pwch0 + 0x20UL, 0x111U);
    lantern_mmio_write32(pwch1 + 0x20UL, 0x111U);

    lantern_mmio_write32(pwch0 + 0x00UL, 1U);
    lantern_mmio_write32(p2m0  + 0x00UL, 1U);
    lantern_mmio_write32(pwch1 + 0x00UL, 1U);
    lantern_mmio_write32(p2m1  + 0x00UL, 1U);
}

static inline void sro_stop_pair(void)
{
    uintptr_t p2m0  = S5II_IMPRO_SRO0_P2M0_BASE;
    uintptr_t pwch0 = S5II_IMPRO_SRO0_PWCH0_BASE;
    lantern_mmio_write32(p2m0  + 0x00UL, 2U);
    lantern_mmio_write32(p2m0  + 0x100UL, 2U);
    lantern_mmio_write32(pwch0 + 0x00UL, 2U);
    lantern_mmio_write32(pwch0 + 0x100UL, 2U);
}

/* Sensor frames that went by between two recorded frames without being recorded: the loop was
 * still busy when they landed (a VSYNC overrun skips one or more) or no frame came in time. */
static uint32_t frames_skipped(uint64_t prev_ticks, uint64_t ticks, uint64_t period_ticks)
{
    if (period_ticks == 0ULL || ticks <= prev_ticks) return 0U;
    uint64_t n = (ticks - prev_ticks + period_ticks / 2ULL) / period_ticks;
    return (n > 1ULL) ? (uint32_t)(n - 1ULL) : 0U;
}

static bool sro_wait_pwf_sync(uint32_t timeout_ms, bool require_fresh_edge,
                              uint32_t *overrun_out,
                              uint32_t *iflg0_out, uint32_t *iflg1_out,
                              uint32_t *bresp_out, uint64_t *done_ticks_out)
{
    uintptr_t pwch0 = S5II_IMPRO_SRO0_PWCH0_BASE;
    uintptr_t pwch1 = pwch0 + 0x100UL;
    uint32_t f0 = 0, f1 = 0;

#ifndef LANTERN_HOST_TEST
    /* ZERO-TEAR GUARANTEE: SRO0_PWCH runs continuously while TRG=1. If PWF is
     * ALREADY set at entry (because CPU encode exceeded 1 frame period), the
     * bank is currently being overwritten mid-scanout! Clear stale PWF (W1C)
     * and wait for the NEXT fresh 0->1 V-blank completion edge so every frame
     * is 100% locked to V-blank with zero horizontal tearing. */
    if (require_fresh_edge) {
        uint32_t init0 = lantern_mmio_read32(pwch0 + 0x20UL);
        uint32_t init1 = lantern_mmio_read32(pwch1 + 0x20UL);
        if (((init0 | init1) & 1U) != 0U) {
            if (overrun_out) (*overrun_out)++;
            lantern_mmio_write32(pwch0 + 0x20UL, 0x111U);
            lantern_mmio_write32(pwch1 + 0x20UL, 0x111U);
        }
    }

    uint64_t deadline = lantern_cntvct() + (uint64_t)timeout_ms * S5II_TICKS_PER_MS;
    while (lantern_cntvct() < deadline) {
        f0 = lantern_mmio_read32(pwch0 + 0x20UL);
        f1 = lantern_mmio_read32(pwch1 + 0x20UL);
        /* Wait until BOTH even (ch0) and odd (ch1) channels report PWF (or any error flag) */
        if (((f0 & 1U) != 0U && (f1 & 1U) != 0U) || (((f0 | f1) & 0x110U) != 0U))
            break;
        kern_raw_idle_keepalive_tick();
        kern_sleep_ms(1);
    }
#else
    (void)timeout_ms;
    (void)require_fresh_edge;
    (void)overrun_out;
    f0 = lantern_mmio_read32(pwch0 + 0x20UL) & 1U;
    f1 = lantern_mmio_read32(pwch1 + 0x20UL) & 1U;
    host_hal_advance_ms(41U);
#endif
    uint64_t t_done = lantern_cntvct();
    uint32_t br = lantern_mmio_read32(pwch0 + 0x24UL) | lantern_mmio_read32(pwch1 + 0x24UL);
    if (iflg0_out)      *iflg0_out = f0;
    if (iflg1_out)      *iflg1_out = f1;
    if (bresp_out)      *bresp_out = br;
    if (done_ticks_out) *done_ticks_out = t_done;
    return ((f0 & 1U) != 0U && (f1 & 1U) != 0U && ((f0 | f1) & 0x110U) == 0U);
}

static bool sro_wait_pwf(uint32_t timeout_ms, uint32_t *iflg0_out, uint32_t *iflg1_out,
                         uint32_t *bresp_out, uint64_t *done_ticks_out)
{
    return sro_wait_pwf_sync(timeout_ms, false, NULL, iflg0_out, iflg1_out, bresp_out, done_ticks_out);
}

/* ============================================================================
 * 1. Self-Restoring P2MCTL 12-Bit / 8-Bit Hardware Packing Probe (\DATA\RAWFMT.TXT)
 * ============================================================================ */
int kern_raw_fmt_probe(lantern_raw_fmt_result_t *out)
{
    if (!g_raw_pool || g_raw_pool_cap < 65536U || !g_raw_txt || g_raw_txt_cap < 4096U)
        return -1;

    lantern_raw_fmt_result_t res;
    memset(&res, 0, sizeof(res));

    if (sro_pair_is_busy()) {
        snprintf(res.detail, sizeof(res.detail), "REFUSED: SRO0_PWCH busy");
        if (out) *out = res;
        return -16;
    }

    sro_geom_t base_g;
    read_live_b2b0_geom(&base_g);
    res.width_px     = base_g.w_px;
    res.height_lines = base_g.h_half * 2U;

    typedef struct {
        const char *name;
        uint32_t    p2m_ctl;
        uint32_t    p2m_bsft;
        uint32_t    pw_dw;
        uint32_t    bpp_num; /* bytes/px numerator */
        uint32_t    bpp_den; /* bytes/px denominator */
    } fmt_cand_t;

    static const fmt_cand_t k_cands[4] = {
        { "16B_BASE",   0x00000300U, 0U, 1U, 2U, 1U },
        { "12P_S4_DW1", 0x00000200U, 4U, 1U, 3U, 2U },
        { "12P_S4_DW0", 0x00000200U, 4U, 0U, 3U, 2U },
        { "8B_S8_DW0",  0x00000000U, 8U, 0U, 1U, 1U },
    };

    size_t pos = 0, cap = g_raw_txt_cap;
    pos += (size_t)snprintf(g_raw_txt + pos, cap - pos,
        "# LUMIX LIGHTBULB OS — SRO0_P2M HARDWARE PACKING PROBE\n"
        "SCHEMA=rawfmt-v1\n"
        "FW_ID=%s\n"
        "GEOM=%ux%u\n"
        "# IDX NAME P2MCTL PBSFT PWDW ROW_STRIDE FRAME_B NON_SENT IFLG0 IFLG1 BRESP MS FIRST16\n",
        LANTERN_FW_ID_STR, (unsigned)res.width_px, (unsigned)res.height_lines);

    bool saved_12p = false;
    sro_saved_ch_t sv0, sv1;
    uintptr_t p2m0  = S5II_IMPRO_SRO0_P2M0_BASE;
    uintptr_t pwch0 = S5II_IMPRO_SRO0_PWCH0_BASE;

    for (uint32_t c = 0; c < 4U; c++) {
        sro_geom_t g = base_g;
        g.p2m_ctl    = k_cands[c].p2m_ctl;
        g.p2m_bsft   = k_cands[c].p2m_bsft;
        g.pw_dw      = k_cands[c].pw_dw;
        uint32_t rb  = (g.w_px * k_cands[c].bpp_num) / k_cands[c].bpp_den;
        g.row_stride = align_up_u32(rb, 64U);
        g.pair_lsize = g.row_stride * 2U;

        size_t fbytes = (size_t)g.pair_lsize * (size_t)g.h_half;
        if (fbytes > g_raw_pool_cap) {
            g.h_half = (uint32_t)(g_raw_pool_cap / (size_t)g.pair_lsize);
            fbytes   = (size_t)g.pair_lsize * (size_t)g.h_half;
        }

        memset(g_raw_pool, 0xA5, fbytes);
#ifndef LANTERN_HOST_TEST
        lantern_dc_cvac_range((uintptr_t)g_raw_pool, fbytes);
        lantern_dc_ivac_range((uintptr_t)g_raw_pool, fbytes);
#endif
        sro_save_ch(p2m0, pwch0, &sv0);
        sro_save_ch(p2m0 + 0x100UL, pwch0 + 0x100UL, &sv1);

        uint64_t pa0 = va_to_dma_pa(g_raw_pool);
        sro_configure_regs(&g, pa0);
        uint64_t t0 = lantern_cntvct();
        sro_arm_bank(pa0, g.row_stride);

        uint32_t f0 = 0, f1 = 0, br = 0;
        uint64_t t1 = t0;
        bool ok = sro_wait_pwf(180U, &f0, &f1, &br, &t1);

        sro_restore_ch(p2m0, pwch0, &sv0);
        sro_restore_ch(p2m0 + 0x100UL, pwch0 + 0x100UL, &sv1);

#ifndef LANTERN_HOST_TEST
        lantern_dc_ivac_range((uintptr_t)g_raw_pool, fbytes);
#else
        if (ok) {
            for (size_t i = 0; i < fbytes; i++)
                g_raw_pool[i] = (uint8_t)((i * (11U + c * 7U) + 0x22U) & 0xFFU);
        }
#endif
        uint32_t non_sent = 0;
        for (size_t i = 0; i < fbytes; i++) {
            if (g_raw_pool[i] != 0xA5U) non_sent++;
        }

        res.non_sentinel[c] = non_sent;
        res.elapsed_ms[c]   = (uint32_t)((t1 > t0 ? (t1 - t0) : 0ULL) / S5II_TICKS_PER_MS);
        res.intflg[c]       = f0 | (f1 << 16);
        res.bresp[c]        = br;
        if (ok && br == 0U && non_sent > 0U) {
            res.pass_mask |= (uint8_t)(1U << c);
            if (!saved_12p && (c == 1U || c == 2U)) {
                int fd = kern_broker_file_open("\\DATA\\RAW12P.BIN", LANTERN_FMODE_WRITE, NULL, 0);
                if (fd >= 1) {
                    size_t w = 0;
                    (void)kern_broker_file_write_fd_chunk(fd, g_raw_pool, fbytes, 4194304U, &w);
                    (void)kern_broker_file_close(fd);
                    saved_12p = true;
                }
            }
        }

        char hex32[36];
        size_t hp = 0;
        for (size_t i = 0; i < 16U && i < fbytes; i++) {
            hp += (size_t)snprintf(hex32 + hp, sizeof(hex32) - hp, "%02x", (unsigned)g_raw_pool[i]);
        }
        if (pos + 180U < cap) {
            pos += (size_t)snprintf(g_raw_txt + pos, cap - pos,
                "CAND %u %-10s 0x%03x %u %u %u %u %u 0x%x 0x%x 0x%x %u %s\n",
                (unsigned)c, k_cands[c].name, (unsigned)g.p2m_ctl, (unsigned)g.p2m_bsft,
                (unsigned)g.pw_dw, (unsigned)g.row_stride, (unsigned)fbytes,
                (unsigned)non_sent, (unsigned)f0, (unsigned)f1, (unsigned)br,
                (unsigned)res.elapsed_ms[c], hex32);
        }
    }

    char outp[64];
    outp[0] = '\0';
    int wrc = kern_broker_file_write("\\DATA\\RAWFMT.TXT", g_raw_txt, pos, outp, sizeof(outp));
    strncpy(res.out_path, outp[0] ? outp : "\\DATA\\RAWFMT.TXT", sizeof(res.out_path) - 1);
    snprintf(res.detail, sizeof(res.detail), "MASK=0x%x (16b:%u 12pA:%u 12pB:%u 8b:%u) -> RAWFMT.TXT",
             (unsigned)res.pass_mask,
             (res.pass_mask & 1U) ? 1U : 0U, (res.pass_mask & 2U) ? 1U : 0U,
             (res.pass_mask & 4U) ? 1U : 0U, (res.pass_mask & 8U) ? 1U : 0U);
    lantern_log_printf("RAWFMT: %s\n", res.detail);
    if (out) *out = res;
    return wrc;
}

/* ============================================================================
 * 2. Multi-Frame Direct Internal Bayer RAW Recorder (STREAM & BURST)
 *    + Synced Internal 48 kHz 16-bit Stereo WAV Audio Capture
 * ============================================================================ */
/* Audio ring: the capture callback writes at g_aud_w, the recorder loop drains
 * from g_aud_r into S5AU chunks in the clip, so takes are not limited by RAM.
 * Both counters only grow (bytes since take start); the ring offset is
 * counter % g_aud_pcm_cap. Only the callback writes g_aud_w and the gap
 * fields, only the recorder writes g_aud_r. */
static uint8_t          *g_aud_pcm_buf       = NULL;
static size_t            g_aud_pcm_cap       = 0;
static volatile uint64_t g_aud_w             = 0;
static volatile uint64_t g_aud_r             = 0;
static volatile uint32_t g_aud_cb_hits       = 0;
static volatile uint32_t g_aud_overflow      = 0; /* callbacks dropped because the ring was full */
static volatile uint64_t g_aud_gap_at        = 0; /* g_aud_w where the first unhandled loss happened */
static volatile uint64_t g_aud_gap_bytes     = 0; /* bytes lost there (ring stalls are back to back) */
static volatile uint32_t g_aud_block_bytes   = 0; /* size of the first capture block */
static volatile uint64_t g_aud_first_ticks   = 0; /* CNTVCT at the first audio block (for A/V sync) */
static volatile uint64_t g_aud_last_ticks    = 0; /* CNTVCT at the latest audio block */
static volatile uint8_t  g_aud_peak_hold     = 0;
static volatile uint8_t  g_aud_peak_hold_r   = 0;
static uint32_t          g_txt_audio_chunks  = 0; /* for the clip TXT of the segment being closed */
static uint8_t           g_txt_audio_4ch     = 0;
static uint8_t           g_txt_enc_cores     = 1;
static uint8_t           g_txt_auto_q        = 0;
static uint32_t          g_txt_q_frames[4];    /* frames per LOG9/8/7/6 in AUTO quality */
static uint16_t          g_txt_s5r2_k_min    = 0;
static uint16_t          g_txt_s5r2_k_max    = 0;
static const char       *g_txt_iso_src       = "MANUAL";  /* ISO_SOURCE in RAWnnn.TXT */
/* STREAM loop timing: the HUD is redrawn only while the frame still has room for it. */
static uint32_t          g_txt_hud_draws     = 0;
static uint32_t          g_txt_hud_skips     = 0;  /* redraws put off because the frame ran late */
static uint32_t          g_txt_hud_max_us    = 0;
static uint32_t          g_txt_loop_max_us   = 0;  /* frame done -> back waiting for the next one */
static uint32_t          g_txt_late_frames   = 0;  /* loops longer than one frame period */
static uint32_t          g_txt_timeouts      = 0;  /* waits of 220 ms that saw no frame */
static uint32_t          g_txt_pred_frames[3];     /* S5RAW 2 frames per BRICE2 predictor (MED/AVG/LEFT) */
static uint32_t          g_txt_ll_frames     = 0;  /* lossless frames of a 12-bit lossless AUTO take */
/* Where a frame's time goes: frame done -> loop awake, encode, copy into the write ring. */
static uint32_t          g_txt_wake_max_us   = 0;
static uint32_t          g_txt_append_max_us = 0;
static uint64_t          g_txt_late_wake_us  = 0;  /* sums over the late loops */
static uint64_t          g_txt_late_enc_us   = 0;
static uint64_t          g_txt_late_app_us   = 0;
static volatile uint32_t g_aud_hud_epoch     = 0;
static uint32_t          g_aud_cb_seen_epoch = 0;

/* Pure-integer log-dBFS meter (-54 dBFS..0 dBFS -> 0..100%, zero FP/NEON!):
 * peak<=64 (-54 dB)->0%, 256 (-42 dB)->22%, 1024 (-30 dB)->44%,
 * 4096 (-18 dB)->66%, 8192 (-12 dB)->77%, 16384 (-6 dB)->88%, 32768->100%. */
static inline uint8_t pcm_peak_to_db_pct(uint32_t peak)
{
    if (peak <= 64U) return 0U;
    if (peak >= 32768U) return 100U;
    uint32_t msb  = 31U - (uint32_t)__builtin_clz(peak); /* 6..14 */
    uint32_t oct  = msb - 6U;                            /* 0..8 */
    uint32_t frac = ((peak - (1U << msb)) << 4) >> msb;  /* 0..15 */
    uint32_t pct  = ((oct * 16U + frac) * 100U) / 144U;
    return (pct > 100U) ? 100U : (uint8_t)pct;
}

static void raw_audrec_cb(const int16_t *pcm_s16, uint32_t frames, uint32_t sample_rate)
{
    (void)sample_rate;
    if (!pcm_s16 || frames == 0U) return;
    if (__atomic_load_n(&g_aud_first_ticks, __ATOMIC_RELAXED) == 0ULL)
        __atomic_store_n(&g_aud_first_ticks, lantern_cntvct(), __ATOMIC_RELEASE);
    __atomic_store_n(&g_aud_last_ticks, lantern_cntvct(), __ATOMIC_RELEASE);
    size_t bytes = (size_t)frames * 4U; /* 16-bit stereo = 4 B/frame */
    if (__atomic_load_n(&g_aud_block_bytes, __ATOMIC_RELAXED) == 0U)
        __atomic_store_n(&g_aud_block_bytes, (uint32_t)bytes, __ATOMIC_RELEASE);

    /* Log-dBFS peak VU per channel with single-writer epoch peak-hold (zero FP/NEON, zero LSE!) */
    uint32_t peak_l = 0U, peak_r = 0U;
    uint32_t nsamp = frames * 2U;
    for (uint32_t i = 0; i < nsamp; i += 2U) {
        int32_t l = (int32_t)pcm_s16[i];
        int32_t r = (int32_t)pcm_s16[i + 1U];
        uint32_t al = (l < 0) ? (uint32_t)(-l) : (uint32_t)l;
        uint32_t ar = (r < 0) ? (uint32_t)(-r) : (uint32_t)r;
        if (al > peak_l) peak_l = al;
        if (ar > peak_r) peak_r = ar;
    }
    uint8_t pct_l = pcm_peak_to_db_pct(peak_l);
    uint8_t pct_r = pcm_peak_to_db_pct(peak_r);
    uint32_t ep = __atomic_load_n(&g_aud_hud_epoch, __ATOMIC_ACQUIRE);
    bool fresh = (ep != g_aud_cb_seen_epoch);
    uint8_t prev_l = fresh ? 0U : __atomic_load_n(&g_aud_peak_hold, __ATOMIC_RELAXED);
    uint8_t prev_r = fresh ? 0U : __atomic_load_n(&g_aud_peak_hold_r, __ATOMIC_RELAXED);
    g_aud_cb_seen_epoch = ep;
    if (pct_l > prev_l) prev_l = pct_l;
    if (pct_r > prev_r) prev_r = pct_r;
    __atomic_store_n(&g_aud_peak_hold, prev_l, __ATOMIC_RELEASE);
    __atomic_store_n(&g_aud_peak_hold_r, prev_r, __ATOMIC_RELEASE);

    uint8_t *dst = g_aud_pcm_buf;
    size_t   cap = g_aud_pcm_cap;
    if (dst && cap > 0U) {
        uint64_t w = __atomic_load_n(&g_aud_w, __ATOMIC_RELAXED);
        uint64_t r = __atomic_load_n(&g_aud_r, __ATOMIC_ACQUIRE);
        if (w - r + bytes <= cap) {
            size_t off   = (size_t)(w % cap);
            size_t first = (cap - off < bytes) ? (cap - off) : bytes;
            memcpy(dst + off, pcm_s16, first);
            if (first < bytes) memcpy(dst, (const uint8_t *)pcm_s16 + first, bytes - first);
            __atomic_store_n(&g_aud_w, w + bytes, __ATOMIC_RELEASE);
        } else {
            /* Ring full (the recorder could not drain): remember where the
             * hole is so the next chunk is placed after it, keeping sync. */
            if (__atomic_load_n(&g_aud_gap_bytes, __ATOMIC_ACQUIRE) == 0ULL)
                __atomic_store_n(&g_aud_gap_at, w, __ATOMIC_RELEASE);
            __atomic_fetch_add(&g_aud_gap_bytes, (uint64_t)bytes, __ATOMIC_ACQ_REL);
            __atomic_fetch_add(&g_aud_overflow, 1U, __ATOMIC_RELAXED);
        }
    }
    __atomic_fetch_add(&g_aud_cb_hits, 1U, __ATOMIC_RELAXED);
}


#define AW_SLOTS_MAX 8U  /* up to 8 x 4 MiB = 32 MiB non-blocking async SD write ring */

typedef struct {
    int      fd;
    uint8_t *slot[AW_SLOTS_MAX];
    uint32_t nslots;
    size_t   slot_cap;
    size_t   wr_len;
    uint32_t wr_idx;
    uint32_t rd_idx;
    uint32_t queued;
    bool     async_inflight;
    uint64_t total_written;
    uint64_t sd_wait_ticks;
    int      io_err;
} async_writer_t;

static void aw_init(async_writer_t *aw, int fd, uint8_t *base, uint32_t nslots, size_t slot_cap,
                    uint64_t prev_wait_ticks)
{
    memset(aw, 0, sizeof(*aw));
    if (nslots < 2U) nslots = 2U;
    if (nslots > AW_SLOTS_MAX) nslots = AW_SLOTS_MAX;
    aw->fd            = fd;
    aw->nslots        = nslots;
    aw->slot_cap      = slot_cap;
    aw->sd_wait_ticks = prev_wait_ticks;
    for (uint32_t i = 0; i < nslots; i++) {
        aw->slot[i] = base + (size_t)i * slot_cap;
    }
}

/* Non-blocking pump: reap a completed async write and immediately start the next queued slot. */
static void aw_pump(async_writer_t *aw)
{
    if (!aw) return;
    if (aw->async_inflight && !kern_broker_file_write_fd_async_busy()) {
        size_t wrote = 0;
        int rc = kern_broker_file_write_fd_async_wait(&wrote);
        aw->async_inflight = false;
        aw->total_written += wrote;
        aw->rd_idx = (aw->rd_idx + 1U) % aw->nslots;
        if (aw->queued > 0U) aw->queued--;
        if (rc != 0 && aw->io_err == 0) aw->io_err = rc;
    }
    if (!aw->async_inflight && aw->queued > 0U && aw->io_err == 0 && aw->fd >= 1) {
        int rc = kern_broker_file_write_fd_async_start(
            aw->fd, aw->slot[aw->rd_idx], aw->slot_cap, (uint32_t)aw->slot_cap);
        if (rc != 0) {
            aw->io_err = rc;
        } else {
            aw->async_inflight = true;
        }
    }
}

static int aw_wait_one(async_writer_t *aw)
{
    if (!aw->async_inflight) {
        aw_pump(aw);
        if (!aw->async_inflight) return aw->io_err;
    }
    uint64_t w0 = lantern_cntvct();
    size_t wrote = 0;
    int rc = kern_broker_file_write_fd_async_wait(&wrote);
    uint64_t w1 = lantern_cntvct();
    if (w1 > w0) aw->sd_wait_ticks += (w1 - w0);
    aw->async_inflight = false;
    aw->total_written += wrote;
    aw->rd_idx = (aw->rd_idx + 1U) % aw->nslots;
    if (aw->queued > 0U) aw->queued--;
    if (rc != 0 && aw->io_err == 0) aw->io_err = rc;
    aw_pump(aw);
    return aw->io_err;
}

static int aw_append(async_writer_t *aw, const void *data, size_t len)
{
    if (!aw || aw->fd < 1 || !data || len == 0U) return aw ? (aw->io_err ? aw->io_err : -22) : -22;
    if (aw->io_err != 0) return aw->io_err;
    const uint8_t *p = (const uint8_t *)data;
    while (len > 0U) {
        size_t space = aw->slot_cap - aw->wr_len;
        size_t take  = (len < space) ? len : space;
        memcpy(aw->slot[aw->wr_idx] + aw->wr_len, p, take);
        aw->wr_len += take;
        p          += take;
        len        -= take;

        if (aw->wr_len == aw->slot_cap) {
            aw->wr_idx = (aw->wr_idx + 1U) % aw->nslots;
            aw->wr_len = 0U;
            aw->queued++;
            aw_pump(aw);
            while (aw->queued >= aw->nslots && aw->io_err == 0) {
                if (aw_wait_one(aw) != 0) return aw->io_err;
            }
            if (aw->io_err != 0) return aw->io_err;
        }
    }
    return 0;
}

static int aw_finish(async_writer_t *aw)
{
    aw_pump(aw);
    while ((aw->async_inflight || aw->queued > 0U) && aw->io_err == 0) {
        if (aw_wait_one(aw) != 0) break;
    }
    if (aw->io_err == 0 && aw->wr_len > 0U) {
        uint64_t w0 = lantern_cntvct();
        size_t wrote = 0;
        int rc = kern_broker_file_write_fd_chunk(
            aw->fd, aw->slot[aw->wr_idx], aw->wr_len, (uint32_t)aw->slot_cap, &wrote);
        uint64_t w1 = lantern_cntvct();
        if (w1 > w0) aw->sd_wait_ticks += (w1 - w0);
        aw->total_written += wrote;
        aw->wr_len = 0U;
        if (rc != 0 && aw->io_err == 0) aw->io_err = rc;
    }
    return aw->io_err;
}

/* Recorder-side drain state for one take. */
typedef struct {
    bool     decided;       /* 2ch vs 4ch split pages known */
    bool     four_ch;       /* keep the first 2048 B of each 4096 B page */
    bool     gap_pending;   /* next chunk follows lost audio */
    uint32_t seq;
    uint64_t next_sample;   /* stereo sample index of the next drained byte */
    uint64_t payload_bytes; /* PCM bytes written to the clip */
    uint32_t chunks;
} aud_drain_t;

#define AUD_PAGE_BYTES     4096U
#define AUD_DRAIN_MIN      (48U * 1024U)  /* ~0.25 s stereo: fewer, larger chunks */
#define AUD_CHUNK_MAX_RAW  (512U * 1024U)

static int aud_append_ring(async_writer_t *aw, uint64_t pos, size_t len)
{
    size_t cap = g_aud_pcm_cap;
    size_t off = (size_t)(pos % cap);
    size_t first = (cap - off < len) ? (cap - off) : len;
    int rc = aw_append(aw, g_aud_pcm_buf + off, first);
    if (rc == 0 && first < len) rc = aw_append(aw, g_aud_pcm_buf, len - first);
    return rc;
}

/* Move captured audio from the ring into one S5AU chunk. Returns the bytes
 * appended to the clip (0 when nothing was due). final drains everything. */
static uint64_t aud_drain(async_writer_t *aw, aud_drain_t *st, bool final)
{
    if (!g_aud_pcm_buf || g_aud_pcm_cap == 0U || aw->io_err != 0) return 0ULL;
    uint64_t w = __atomic_load_n(&g_aud_w, __ATOMIC_ACQUIRE);
    uint64_t r = __atomic_load_n(&g_aud_r, __ATOMIC_RELAXED);
    uint32_t hits = __atomic_load_n(&g_aud_cb_hits, __ATOMIC_ACQUIRE);
    uint64_t t0 = __atomic_load_n(&g_aud_first_ticks, __ATOMIC_ACQUIRE);

    if (!st->decided) {
        /* The S5 II delivers either ~46.9 blocks/s of 4096 B stereo or ~93.75
         * blocks/s of 4096 B pages holding CH1/2 then CH3/4. Decide after 1 s. */
        uint64_t t1 = __atomic_load_n(&g_aud_last_ticks, __ATOMIC_ACQUIRE);
        uint64_t span = (t0 != 0ULL && t1 > t0) ? (t1 - t0) : 0ULL;
        if (!final && (span < S5II_CNTVCT_HZ || hits < 16U)) return 0ULL;
        uint64_t per_sec = (span > 0ULL && hits > 1U)
                               ? ((uint64_t)(hits - 1U) * S5II_CNTVCT_HZ) / span : 0ULL;
        /* Same rule as the old WAV path: needs 16 blocks over 200 ms to call it 4ch. */
        st->four_ch = per_sec >= 70ULL && hits >= 16U && span >= S5II_CNTVCT_HZ / 5U &&
                      __atomic_load_n(&g_aud_block_bytes, __ATOMIC_ACQUIRE) == AUD_PAGE_BYTES;
        st->decided = true;
        lantern_log_printf("RAWREC: audio %u blocks/s -> %s\n", (unsigned)per_sec,
                           st->four_ch ? "4ch split pages, keeping CH1/2" : "stereo");
    }

    /* Stop at a pending hole: what follows it belongs later in time. */
    uint64_t gap_bytes = __atomic_load_n(&g_aud_gap_bytes, __ATOMIC_ACQUIRE);
    uint64_t gap_at    = __atomic_load_n(&g_aud_gap_at, __ATOMIC_RELAXED);
    uint64_t end = w;
    if (gap_bytes != 0ULL && gap_at < r) gap_at = r; /* raced with a drain: account it here */
    if (gap_bytes != 0ULL && gap_at <= w) end = gap_at;

    uint64_t avail = end - r;
    uint32_t unit  = st->four_ch ? AUD_PAGE_BYTES : 4U;
    avail -= avail % unit;
    if (avail > AUD_CHUNK_MAX_RAW) avail = AUD_CHUNK_MAX_RAW - (AUD_CHUNK_MAX_RAW % unit);
    if (avail == 0ULL || (!final && avail < AUD_DRAIN_MIN && end == w)) {
        if (avail == 0ULL && gap_bytes != 0ULL && r == end) goto skip_gap;
        return 0ULL;
    }

    {
        uint32_t out_bytes = (uint32_t)(st->four_ch ? (avail / 2U) : avail);
        uint32_t block = __atomic_load_n(&g_aud_block_bytes, __ATOMIC_ACQUIRE);
        s5rv_audio_hdr_t ah;
        memset(&ah, 0, sizeof(ah));
        ah.magic         = S5RV_AUDIO_MAGIC;
        ah.seq           = st->seq;
        ah.start_ticks   = t0;
        ah.payload_bytes = out_bytes;
        ah.first_sample  = (uint32_t)st->next_sample;
        ah.block_frames  = (uint16_t)(st->four_ch ? (block / 8U) : (block / 4U));
        ah.flags         = (uint16_t)((st->gap_pending ? S5RV_AUDIO_FLAG_GAP_BEFORE : 0U) |
                                      (st->four_ch ? S5RV_AUDIO_FLAG_4CH_PAGES : 0U));
        ah.header_crc32  = s5rv_crc32(&ah, offsetof(s5rv_audio_hdr_t, header_crc32));
        if (aw_append(aw, &ah, sizeof(ah)) != 0) return 0ULL;
        if (st->four_ch) {
            for (uint64_t pg = 0; pg < avail; pg += AUD_PAGE_BYTES)
                if (aud_append_ring(aw, r + pg, AUD_PAGE_BYTES / 2U) != 0) return 0ULL;
        } else if (aud_append_ring(aw, r, (size_t)avail) != 0) {
            return 0ULL;
        }
        __atomic_store_n(&g_aud_r, r + avail, __ATOMIC_RELEASE);
        st->seq++;
        st->chunks++;
        st->gap_pending    = false;
        st->next_sample   += out_bytes / 4U;
        st->payload_bytes += out_bytes;
        r += avail;
        if (!(gap_bytes != 0ULL && r == end)) return sizeof(ah) + (uint64_t)out_bytes;
        /* Reached the hole: account for it now, the next chunk starts after it. */
        uint64_t appended = sizeof(ah) + (uint64_t)out_bytes;
        uint64_t lost = __atomic_exchange_n(&g_aud_gap_bytes, 0ULL, __ATOMIC_ACQ_REL);
        st->next_sample += st->four_ch ? (lost / 8U) : (lost / 4U);
        st->gap_pending  = true;
        return appended;
    }

skip_gap:
    {
        uint64_t lost = __atomic_exchange_n(&g_aud_gap_bytes, 0ULL, __ATOMIC_ACQ_REL);
        st->next_sample += st->four_ch ? (lost / 8U) : (lost / 4U);
        st->gap_pending  = true;
    }
    return 0ULL;
}

/* RAW000..RAW999. Opening for write truncates, so an index whose .BIN exists (or can't be
 * checked) is never used: with no free index the recorder refuses instead of overwriting a take.
 * The search starts after the last index used, so each new take (and each split) costs one probe. */
#define RAW_CLIP_INDEX_COUNT 1000U
#define RAW_CLIP_INDEX_NONE  0xFFFFFFFFU
static uint32_t g_next_clip_hint = 0U;

static uint32_t pick_next_clip_index(void)
{
    for (uint32_t n = 0; n < RAW_CLIP_INDEX_COUNT; n++) {
        uint32_t idx = (g_next_clip_hint + n) % RAW_CLIP_INDEX_COUNT;
        char path[32];
        snprintf(path, sizeof(path), "\\DATA\\RAW%03u.BIN", (unsigned)idx);
        bool exists = false;
        if (kern_broker_file_has_size(path, 1ULL, &exists) == 0 && !exists) {
            g_next_clip_hint = (idx + 1U) % RAW_CLIP_INDEX_COUNT;
            return idx;
        }
    }
    return RAW_CLIP_INDEX_NONE;
}

static bool poll_user_stop_btn(void)
{
    kern_input_poll_hw();
    /* The OS toggle (AF-ON hold) ends the take cleanly; the main loop then hides the OS. */
    if (kern_input_toggle_triggered())
        return true;
    lantern_input_ev_t ev;
    while (kern_input_pop(&ev)) {
        if (!ev.pressed) continue;
        if (ev.btn == LBTN_SET || ev.btn == LBTN_DISP ||
            ev.btn == LBTN_JOY_PRESS || ev.btn == LBTN_REC ||
            ev.btn == LBTN_HOME_CHORD) {
            return true;
        }
    }
    return false;
}

#ifdef LANTERN_HOST_TEST
static void synth_host_bayer(uint8_t *buf, uint32_t w, uint32_t h, uint32_t row_stride, uint32_t seq, bool hw12p)
{
    if (hw12p) {
        size_t rb = (size_t)(w * 3U) / 2U;
        for (uint32_t y = 0; y < h; y++) {
            uint8_t *dst = buf + (size_t)y * row_stride;
            for (uint32_t x = 0; x < w; x += 2U) {
                uint32_t a = 32U + ((x * 3U + y * 2U + seq * 12U) & 0x3FFU);
                uint32_t c = 32U + (((x + 1U) * 3U + y * 2U + seq * 12U) & 0x3FFU);
                dst[0] = (uint8_t)(a & 0xFFU);
                dst[1] = (uint8_t)(((a >> 8) & 0x0FU) | ((c & 0x0FU) << 4));
                dst[2] = (uint8_t)((c >> 4) & 0xFFU);
                dst += 3U;
            }
            (void)rb;
        }
        return;
    }
    for (uint32_t y = 0; y < h; y++) {
        uint16_t *row = (uint16_t *)(buf + (size_t)y * row_stride);
        for (uint32_t x = 0; x < w; x++) {
            /* Realistic smooth gradient + Bayer color ratio + moving bar (black ~512) */
            uint32_t base = 512U + ((x * 24U + y * 16U + seq * 192U) & 0x3FFFU);
            if (((y & 1U) == 0U) && ((x & 1U) == 0U)) base = (base * 5U) / 4U; /* R */
            if (((y & 1U) == 1U) && ((x & 1U) == 1U)) base = (base * 3U) / 4U; /* B */
            if (base > 65535U) base = 65535U;
            row[x] = (uint16_t)base;
        }
    }
}
#endif

static void snap_sensor_hz_rational(uint32_t hz_x100, uint32_t *num_out, uint32_t *den_out)
{
    uint32_t n = 24U, d = 1U;
    if (hz_x100 >= 2340U && hz_x100 <= 2399U)      { n = 24000U; d = 1001U; }
    else if (hz_x100 >= 2400U && hz_x100 <= 2450U) { n = 24U;    d = 1U;    }
    else if (hz_x100 >= 2451U && hz_x100 <= 2650U) { n = 25U;    d = 1U;    }
    else if (hz_x100 >= 2900U && hz_x100 <= 2998U) { n = 30000U; d = 1001U; }
    else if (hz_x100 >= 2999U && hz_x100 <= 3200U) { n = 30U;    d = 1U;    }
    else if (hz_x100 >= 4700U && hz_x100 <= 4850U) { n = 48U;    d = 1U;    }
    else if (hz_x100 >= 4851U && hz_x100 <= 5250U) { n = 50U;    d = 1U;    }
    else if (hz_x100 >= 5800U && hz_x100 <= 5996U) { n = 60000U; d = 1001U; }
    else if (hz_x100 >= 5997U && hz_x100 <= 6300U) { n = 60U;    d = 1U;    }
    if (num_out) *num_out = n;
    if (den_out) *den_out = d;
}

static void normalize_hist16(const s5rv_exposure_stats_t *st, uint8_t out_bars[16])
{
    uint32_t max_b = 1U;
    for (uint32_t i = 0; i < 16U; i++) {
        if (st->hist16[i] > max_b) max_b = st->hist16[i];
    }
    for (uint32_t i = 0; i < 16U; i++) {
        uint32_t v = st->hist16[i];
        uint32_t h = v ? (1U + (v * 23U) / max_b) : 0U;
        if (h > 24U) h = 24U;
        out_bars[i] = (uint8_t)h;
    }
}

static void write_clip_sidecar_txt(const char *txt_req, const char *clip_path,
                                   const lantern_raw_rec_cfg_t *cfg,
                                   uint32_t width_px, uint32_t height_lines,
                                   uint32_t frames, uint32_t dropped,
                                   uint32_t duration_ms, uint32_t fps_x10,
                                   uint32_t sensor_hz_x100, uint32_t fps_num, uint32_t fps_den,
                                   uint32_t avg_enc_us, uint32_t max_enc_us,
                                   uint64_t total_bytes, uint32_t sd_mbps_x10,
                                   uint32_t sd_wait_ms, uint32_t overruns,
                                   uint16_t clip_pct_x10, uint8_t seg_idx,
                                   uint64_t t_start, uint64_t t_first, uint64_t t_end,
                                   uint8_t stop_reason,
                                   const char *wav_path, uint32_t audio_bytes, uint32_t audio_cb_hits,
                                   char *txt_path_out, size_t txt_path_cap)
{
    if (!g_raw_txt || g_raw_txt_cap < 1024U) return;
    size_t pos = 0, cap = g_raw_txt_cap;
    pos += (size_t)snprintf(g_raw_txt + pos, cap - pos,
        "# LUMIX LIGHTBULB OS — DIRECT BAYER RAW CLIP TELEMETRY\n"
        "SCHEMA=rawrec-v2\n"
        "FW_ID=%s\n"
        "CLIP=%s\n"
        "SEGMENT=%u\n"
        "MODE=%s\n"
        "CODEC=%s\n"
        "CROP=%s\n"
        "GEOM=%ux%u\n"
        "FRAMES=%u\n"
        "DROPPED=%u\n"
        "DURATION_MS=%u\n"
        "FPS=%u.%u\n"
        "SENSOR_HZ=%u.%02u\n"
        "FPS_RATIONAL=%u/%u\n"
        "CLIP_PCT=%u.%u\n"
        "AVG_ENCODE_US=%u\n"
        "MAX_ENCODE_US=%u\n"
        "TOTAL_BYTES=%lu\n"
        "AVG_SD_MBPS=%u.%u\n"
        "SD_WAIT_MS=%u\n"
        "VSYNC_OVERRUNS=%u\n"
        "CNTVCT_HZ=%lu\n"
        "CNTVCT_START=%lu\n"
        "CNTVCT_FIRST_FRAME=%lu\n"
        "CNTVCT_END=%lu\n"
        "STOP_REASON=%u\n"
        "AUDIO_WAV=%s\n"
        "AUDIO_BYTES=%u\n"
        "AUDIO_CB_HITS=%u\n",
        LANTERN_FW_ID_STR, clip_path, (unsigned)seg_idx,
        s5rv_rec_mode_name((s5rv_rec_mode_t)cfg->rec_mode),
        s5rv_codec_name((s5rv_codec_t)cfg->codec_id),
        s5rv_crop_name((s5rv_crop_t)cfg->crop_id),
        (unsigned)width_px, (unsigned)height_lines,
        (unsigned)frames, (unsigned)dropped,
        (unsigned)duration_ms,
        (unsigned)(fps_x10 / 10U), (unsigned)(fps_x10 % 10U),
        (unsigned)(sensor_hz_x100 / 100U), (unsigned)(sensor_hz_x100 % 100U),
        (unsigned)fps_num, (unsigned)fps_den,
        (unsigned)(clip_pct_x10 / 10U), (unsigned)(clip_pct_x10 % 10U),
        (unsigned)avg_enc_us, (unsigned)max_enc_us,
        (unsigned long)total_bytes,
        (unsigned)(sd_mbps_x10 / 10U), (unsigned)(sd_mbps_x10 % 10U),
        (unsigned)sd_wait_ms, (unsigned)overruns,
        (unsigned long)S5II_CNTVCT_HZ,
        (unsigned long)t_start, (unsigned long)t_first, (unsigned long)t_end,
        (unsigned)stop_reason,
        (wav_path && wav_path[0]) ? wav_path : "NONE",
        (unsigned)audio_bytes, (unsigned)audio_cb_hits);
    if (pos < cap) {
        /* Blocks the full audio buffer had to drop: non-zero means the WAV ends before the video. */
        /* AUDIO_FIRST_CB_TICKS: CNTVCT when the first audio block arrived (it holds the block's
         * samples, so the WAV starts one block earlier). Compare with CNTVCT_FIRST_FRAME for sync. */
        pos += (size_t)snprintf(g_raw_txt + pos, cap - pos, "AUDIO_OVERFLOW_BLOCKS=%u\nAUDIO_FIRST_CB_TICKS=%lu\n",
                                (unsigned)__atomic_load_n(&g_aud_overflow, __ATOMIC_ACQUIRE),
                                (unsigned long)__atomic_load_n(&g_aud_first_ticks, __ATOMIC_ACQUIRE));
        if (pos > cap) pos = cap;
        /* Audio lives in S5AU chunks inside the .BIN (48 kHz 16-bit stereo); Studio extracts it. */
        if (pos < cap && g_txt_audio_chunks > 0U)
            pos += (size_t)snprintf(g_raw_txt + pos, cap - pos,
                                    "AUDIO_IN_BIN=1\nAUDIO_CHUNKS=%u\nAUDIO_RATE=48000\nAUDIO_LAYOUT=%s\n",
                                    (unsigned)g_txt_audio_chunks,
                                    g_txt_audio_4ch ? "4CH_PAGES_CH12" : "STEREO");
        if (pos > cap) pos = cap;
        if (pos < cap)
            pos += (size_t)snprintf(g_raw_txt + pos, cap - pos,
                                    "ENCODE_CORES=%u\nENCODE_CPUS=0x%x/0x%x/0x%x\n",
                                    (unsigned)g_txt_enc_cores,
                                    (unsigned)g_enc_band_cpu[0],
                                    (unsigned)g_enc_band_cpu[1],
                                    (unsigned)g_enc_band_cpu[2]);
        if (pos > cap) pos = cap;
        if (pos < cap && g_txt_auto_q)
            pos += (size_t)snprintf(g_raw_txt + pos, cap - pos,
                                    "AUTO_QUALITY=1\nFRAMES_LOG9=%u\nFRAMES_LOG8=%u\nFRAMES_LOG7=%u\nFRAMES_LOG6=%u\n",
                                    (unsigned)g_txt_q_frames[0], (unsigned)g_txt_q_frames[1],
                                    (unsigned)g_txt_q_frames[2], (unsigned)g_txt_q_frames[3]);
        if (pos > cap) pos = cap;
        if (pos < cap && g_txt_s5r2_k_max > 0U)
            pos += (size_t)snprintf(g_raw_txt + pos, cap - pos,
                                    "S5R2_K_MIN=%u\nS5R2_K_MAX=%u\n",
                                    (unsigned)g_txt_s5r2_k_min, (unsigned)g_txt_s5r2_k_max);
        if (pos > cap) pos = cap;
        if (pos < cap && g_txt_ll_frames > 0U)
            pos += (size_t)snprintf(g_raw_txt + pos, cap - pos, "LOSSLESS_FRAMES=%u\n", (unsigned)g_txt_ll_frames);
        if (pos > cap) pos = cap;
        if (pos < cap && (g_txt_pred_frames[0] | g_txt_pred_frames[1] | g_txt_pred_frames[2]))
            pos += (size_t)snprintf(g_raw_txt + pos, cap - pos,
                                    "PRED_FRAMES_MED=%u\nPRED_FRAMES_AVG=%u\nPRED_FRAMES_LEFT=%u\n",
                                    (unsigned)g_txt_pred_frames[0], (unsigned)g_txt_pred_frames[1],
                                    (unsigned)g_txt_pred_frames[2]);
        if (pos > cap) pos = cap;
        if (pos < cap) {
            /* The camera's ISO (read at the start) or the one set in the RAW module. */
            uint8_t im = s5r2_encode_noise_model();
            if (im)
                pos += (size_t)snprintf(g_raw_txt + pos, cap - pos, "ISO=%u\nISO_SOURCE=%s\nNOISE_MODEL=ISO%u\n",
                                        (unsigned)s5r2_iso_of_model(im), g_txt_iso_src,
                                        (unsigned)s5r2_iso_of_model(im));
            else
                pos += (size_t)snprintf(g_raw_txt + pos, cap - pos, "ISO=0\nISO_SOURCE=%s\nNOISE_MODEL=V3\n",
                                        g_txt_iso_src);
        }
        if (pos > cap) pos = cap;
        if (pos < cap && (g_txt_hud_draws > 0U || g_txt_loop_max_us > 0U))
            pos += (size_t)snprintf(g_raw_txt + pos, cap - pos,
                                    "HUD_DRAWS=%u\nHUD_SKIPS=%u\nHUD_MAX_US=%u\nLOOP_MAX_US=%u\nLATE_LOOPS=%u\n"
                                    "WAKE_MAX_US=%u\nAPPEND_MAX_US=%u\n"
                                    "LATE_AVG_WAKE_US=%u\nLATE_AVG_ENCODE_US=%u\nLATE_AVG_APPEND_US=%u\n",
                                    (unsigned)g_txt_hud_draws, (unsigned)g_txt_hud_skips,
                                    (unsigned)g_txt_hud_max_us, (unsigned)g_txt_loop_max_us,
                                    (unsigned)g_txt_late_frames,
                                    (unsigned)g_txt_wake_max_us, (unsigned)g_txt_append_max_us,
                                    (unsigned)(g_txt_late_frames ? g_txt_late_wake_us / g_txt_late_frames : 0U),
                                    (unsigned)(g_txt_late_frames ? g_txt_late_enc_us / g_txt_late_frames : 0U),
                                    (unsigned)(g_txt_late_frames ? g_txt_late_app_us / g_txt_late_frames : 0U));
        if (pos > cap) pos = cap;
        if (pos < cap)
            pos += (size_t)snprintf(g_raw_txt + pos, cap - pos, "FRAME_TIMEOUTS=%u\n", (unsigned)g_txt_timeouts);
        if (pos > cap) pos = cap;
    }

    char actual_txt[64];
    actual_txt[0] = '\0';
    (void)kern_broker_file_write(txt_req, g_raw_txt, pos, actual_txt, sizeof(actual_txt));
    if (txt_path_out && txt_path_cap > 0U) {
        strncpy(txt_path_out, actual_txt[0] ? actual_txt : txt_req, txt_path_cap - 1U);
        txt_path_out[txt_path_cap - 1U] = '\0';
    }
}

/* Safe Read-Only Audio-In / CS47L35 Mic Path Probe (\DATA\AUDIN.TXT) */
int kern_raw_audio_in_probe(char *detail_out, size_t detail_cap)
{
    if (!g_raw_txt || g_raw_txt_cap < 4096U) return -1;

    static const struct { uint32_t reg; const char *name; } k_crus_regs[] = {
        { 0x0000U, "DEVID"        }, { 0x0001U, "REVID"        },
        { 0x0100U, "SYSCLK1"      }, { 0x0102U, "SAMPLE_RATE1" },
        { 0x0300U, "INPUT_EN"     }, { 0x0310U, "IN1L_CTL"     },
        { 0x0311U, "ADC1L_VOL"    }, { 0x0314U, "IN1R_CTL"     },
        { 0x0315U, "ADC1R_VOL"    }, { 0x0318U, "IN2L_CTL"     },
        { 0x0319U, "ADC2L_VOL"    }, { 0x0400U, "OUT_EN"       },
        { 0x0429U, "DAC_VOL"      }, { 0x0500U, "AIF1_BCLK"    },
        { 0x0502U, "AIF1_TX_LR"   }, { 0x0503U, "AIF1_RX_LR"   },
        { 0x0507U, "AIF1_FMT"     }, { 0x0519U, "AIF1_TX_EN"   },
        { 0x051AU, "AIF1_RX_EN"   }, { 0x0800U, "AIF1TX1_SRC"  },
        { 0x0808U, "AIF1TX2_SRC"  }, { 0x1700U, "IRQ1_STATUS"  },
    };

    size_t pos = 0, cap = g_raw_txt_cap;
    pos += (size_t)snprintf(g_raw_txt + pos, cap - pos,
        "# LUMIX LIGHTBULB OS — READ-ONLY AUDIO-IN & CS47L35 MIC PROBE\n"
        "SCHEMA=audin-v1\nFW_ID=%s\nCNTVCT_NOW=%lu\n",
        LANTERN_FW_ID_STR, (unsigned long)lantern_cntvct());

#ifndef LANTERN_HOST_TEST
    uint32_t fsm_mode = *(volatile uint32_t *)S5II_AUD_FSM_MODE_VA;
    uint32_t fsm_busy = *(volatile uint32_t *)S5II_AUD_FSM_BUSY_VA;
    uint32_t ch0_st   = *(volatile uint32_t *)S5II_AUD_CH0_STATE_VA;
#else
    uint32_t fsm_mode = 0U, fsm_busy = 0U, ch0_st = 0U;
#endif
    pos += (size_t)snprintf(g_raw_txt + pos, cap - pos,
        "AUD_FSM_MODE=0x%08x\nAUD_FSM_BUSY=0x%08x\nAUD_CH0_STATE=0x%08x\n# CS47L35_REG NAME RC VALUE\n",
        (unsigned)fsm_mode, (unsigned)fsm_busy, (unsigned)ch0_st);

    uint32_t ok_cnt = 0U, devid = 0U, in_en = 0U;
    for (size_t i = 0; i < sizeof(k_crus_regs) / sizeof(k_crus_regs[0]); i++) {
        uint32_t val = 0U;
        int rc = kern_broker_crus_read(k_crus_regs[i].reg, &val);
        if (rc == 0) {
            ok_cnt++;
            if (k_crus_regs[i].reg == 0x0000U) devid = val;
            if (k_crus_regs[i].reg == 0x0300U) in_en = val;
        }
        if (pos + 96U < cap) {
            pos += (size_t)snprintf(g_raw_txt + pos, cap - pos,
                "CRUS 0x%04x %-12s %d 0x%04x\n",
                (unsigned)k_crus_regs[i].reg, k_crus_regs[i].name, rc, (unsigned)val);
        }
    }

    char outp[64];
    outp[0] = '\0';
    int wrc = kern_broker_file_write("\\DATA\\AUDIN.TXT", g_raw_txt, pos, outp, sizeof(outp));
    if (detail_out && detail_cap > 0U) {
        if (wrc == 0) {
            snprintf(detail_out, detail_cap, "AUDIN OK: IN=0x%04x (%u regs) -> AUDIN.TXT",
                     (unsigned)in_en, (unsigned)ok_cnt);
        } else {
            snprintf(detail_out, detail_cap, "AUDIN ERR rc=%d (IN=0x%04x %u regs)",
                     wrc, (unsigned)in_en, (unsigned)ok_cnt);
        }
    }
    return wrc;
}

/* The kernel log lives in RAM and is lost at power-off, so each take saves its tail next to the
 * clip (\DATA\RAWnnn.LOG): what happened during the take can be read from the card later. */
static void write_take_log(uint32_t clip_idx)
{
    const char *log = lantern_log_text();
    uint32_t len = lantern_log_length();
    if (!log || len == 0U || !g_raw_txt || g_raw_txt_cap < 4096U || clip_idx == RAW_CLIP_INDEX_NONE) return;
    size_t keep = (g_raw_txt_cap > 32768U) ? 32768U : g_raw_txt_cap - 1U;
    size_t from = (len > keep) ? (size_t)len - keep : 0U;
    size_t n = (size_t)len - from;
    /* Byte reads out of the uncached log ring (no wide or unaligned access on that mapping). */
    const volatile uint8_t *src = (const volatile uint8_t *)log + from;
    for (size_t i = 0; i < n; i++) g_raw_txt[i] = (char)src[i];
    char path[32], actual[64];
    snprintf(path, sizeof(path), "\\DATA\\RAW%03u.LOG", (unsigned)clip_idx);
    actual[0] = '\0';
    (void)kern_broker_file_write(path, g_raw_txt, n, actual, sizeof(actual));
}

int kern_raw_record(const lantern_raw_rec_cfg_t *cfg, lantern_raw_rec_result_t *out,
                    lantern_raw_rec_cb_t cb, void *cb_ctx)
{
    if (!cfg || !g_raw_pool || g_raw_pool_cap < 65536U || !g_raw_txt || g_raw_txt_cap < 4096U)
        return -1;
    s5rv_codec_init();

    lantern_raw_rec_result_t res;
    memset(&res, 0, sizeof(res));
    res.codec_id = cfg->codec_id;
    res.crop_id  = cfg->crop_id;
    res.rec_mode = cfg->rec_mode;

    if (cfg->codec_id >= S5RV_CODEC_COUNT || cfg->crop_id >= S5RV_CROP_COUNT ||
        cfg->rec_mode >= S5RV_REC_COUNT) {
        snprintf(res.detail, sizeof(res.detail), "Invalid RAW rec config");
        if (out) *out = res;
        return -22;
    }
    /* Noise-matched S5RAW 2 codecs quantise to the noise of the ISO the camera is set to;
     * the clip's slices name it. Not set or unreadable: noise model v3. Before any encoder runs. */
    {
        uint8_t im = cfg->iso_model;
        g_txt_iso_src = "MANUAL";
        if (im == LRAW_ISO_CAMERA) {
            uint32_t ci = kern_inst_camera_iso();
            im = s5r2_iso_model_of(ci);
            g_txt_iso_src = ci ? "CAMERA" : "CAMERA_UNREADABLE";
            lantern_log_printf("RAWREC: camera ISO %u%s\n", (unsigned)ci, ci ? "" : " (unreadable: noise model v3)");
        } else if (im > S5R2_ISO_STEPS) {
            im = 0U;
        }
        s5r2_set_encode_noise_model(im);
    }

    if (sro_pair_is_busy()) {
        res.stop_reason = 4U;
        snprintf(res.detail, sizeof(res.detail), "REFUSED: SRO0_PWCH busy");
        if (out) *out = res;
        return -16;
    }

    sro_geom_t g;
    read_live_b2b0_geom(&g);
    apply_crop_to_geom(&g, (s5rv_crop_t)cfg->crop_id);

    /* Hardware 12-bit packed mode (proven in RAWFMT.TXT: P2MCTL=0x200, PBSFT=4, PWDW=0):
     * cuts DDR footprint & bandwidth by 25% with ZERO CPU packing! */
    if (cfg->codec_id == S5RV_CODEC_HW12P) {
        g.p2m_ctl    = 0x00000200U;
        g.p2m_bsft   = 4U;
        g.pw_dw      = 0U;
        g.row_stride = align_up_u32((g.w_px * 3U) / 2U, 64U);
        g.pair_lsize = g.row_stride * 2U;
    }

#ifdef LANTERN_HOST_TEST
    /* On host tests, scale dimensions down if g_host_frame_pool is small */
    if (g_raw_pool_cap < 8U * 1048576U) {
        g.w_px       = 128U;
        g.h_half     = 32U;
        uint32_t rb  = (cfg->codec_id == S5RV_CODEC_HW12P) ? ((g.w_px * 3U) / 2U) : (g.w_px * 2U);
        g.row_stride = align_up_u32(rb, 64U);
        g.pair_lsize = g.row_stride * 2U;
    }
#endif

    uint32_t height = g.h_half * 2U;
    res.width_px     = g.w_px;
    res.height_lines = height;

    /* Partition LANTERN_FRAME_POOL dynamically:
     * [0 .. stage_slots*stage_cap)    : 2..8 x 4 MiB async SD staging ring (up to 32 MiB in STREAM!)
     * [+0 .. +scratch_cap)            : single-frame encode scratch
     * [ring_off .. tail - aud_cap)    : N full DMA Bayer frame banks (2 for STREAM, up to 64 for BURST)
     * [tail - aud_cap .. tail)        : synced 48 kHz 16-bit stereo PCM audio ring */
    size_t stage_cap = (g_raw_pool_cap >= 20U * 1048576U) ? (4U * 1048576U) : 16384U;
    size_t enc_bound = s5rv_codec_bound((s5rv_codec_t)cfg->codec_id, g.w_px, height);
    {
        /* Band/slice encoding lays rows out at row_bound strides (and 64-row slice slots for S5R2). */
        size_t rb = s5rv_codec_row_bound((s5rv_codec_t)cfg->codec_id, g.w_px);
        size_t band_bound = (size_t)height * rb;
        if (s5r2_codec_is_s5r2((s5rv_codec_t)cfg->codec_id)) {
            size_t nslices = ((size_t)height + S5R2_SLICE_ROWS - 1U) / S5R2_SLICE_ROWS;
            size_t slice_bound = nslices * (size_t)S5R2_SLICE_ROWS * rb;
            if (slice_bound > band_bound) band_bound = slice_bound;
        }
        if (band_bound > enc_bound) enc_bound = band_bound;
    }
    size_t scratch_cap = align_up_sz(enc_bound + 4096U, 4096U);
    size_t bank_bytes  = align_up_sz((size_t)g.pair_lsize * (size_t)g.h_half, 4096U);

    /* Audio drains into S5AU chunks every 0.25 s, so 4 MiB (~21.8 s headroom) is ample and leaves
     * up to 32 MiB (8 x 4 MiB) for the non-blocking SD write ring to absorb wear-leveling stalls! */
    size_t aud_cap = 0U;
    if (cfg->enable_audio) {
        if (g_raw_pool_cap >= 48U * 1048576U) {
            aud_cap = 4U * 1048576U;
        } else if (g_raw_pool_cap >= 64U * 1024U) {
            aud_cap = 32768U;
        }
    }

    uint32_t stage_slots = 2U;
    if (cfg->rec_mode == S5RV_REC_STREAM && g_raw_pool_cap >= 48U * 1048576U) {
        size_t need_min = scratch_cap + 2U * bank_bytes + aud_cap + 4096U;
        if (g_raw_pool_cap > need_min) {
            uint32_t fit = (uint32_t)((g_raw_pool_cap - need_min) / stage_cap);
            if (fit > AW_SLOTS_MAX) fit = AW_SLOTS_MAX;
            if (fit >= 2U) stage_slots = fit;
        }
    }

    size_t stage_total = (size_t)stage_slots * stage_cap;
    if (scratch_cap == 0U || (stage_total + scratch_cap) >= g_raw_pool_cap) {
        snprintf(res.detail, sizeof(res.detail), "Frame pool too small for %ux%u", (unsigned)g.w_px, (unsigned)height);
        if (out) *out = res;
        return -12;
    }

    uint8_t *stage_base = g_raw_pool;
    uint8_t *scratch    = g_raw_pool + stage_total;
    size_t   ring_off   = align_up_sz(stage_total + scratch_cap, 4096U);
    uint8_t *ring       = g_raw_pool + ring_off;
    size_t   pool_rem   = (ring_off < g_raw_pool_cap) ? (g_raw_pool_cap - ring_off) : 0U;
    if (aud_cap > 0U && pool_rem < (2U * bank_bytes + aud_cap)) {
        aud_cap = 0U; /* Always guarantee >= 2 video DMA banks first */
    }
    size_t   ring_cap = pool_rem - aud_cap;
    uint8_t *aud_buf  = (aud_cap > 0U) ? (g_raw_pool + g_raw_pool_cap - aud_cap) : NULL;

    uint32_t max_banks = (bank_bytes > 0U) ? (uint32_t)(ring_cap / bank_bytes) : 0U;
    if (max_banks < 2U) {
        snprintf(res.detail, sizeof(res.detail), "Need >=2 DMA banks (%u B each, have %u B)",
                 (unsigned)bank_bytes, (unsigned)ring_cap);
        if (out) *out = res;
        return -12;
    }

    /* Save SRO0 registers before touching hardware */
    sro_saved_ch_t sv0, sv1;
    uintptr_t p2m0  = S5II_IMPRO_SRO0_P2M0_BASE;
    uintptr_t pwch0 = S5II_IMPRO_SRO0_PWCH0_BASE;
    sro_save_ch(p2m0, pwch0, &sv0);
    sro_save_ch(p2m0 + 0x100UL, pwch0 + 0x100UL, &sv1);

    /* Ensure stock GR1/GR2 (AF boxes & camera OSD) stay suppressed for the entire recording */
    kern_broker_disp_keep_gr1_hidden();

    /* Auto-detect live camera V-blank rate (23.98p / 24p / 25p / 29.97p / 30p / 50p / 59.94p)
     * during 2 warmup V-blanks so S5RV header carries exact sensor rational FPS! */
    uint32_t sensor_hz_x100 = 2400U;
    uint32_t fps_num = 24U, fps_den = 1U;
    sro_configure_regs(&g, va_to_dma_pa(ring));
    {
        uint64_t tw0 = 0ULL, tw1 = 0ULL;
        sro_arm_bank(va_to_dma_pa(ring), g.row_stride);
        bool ok0 = sro_wait_pwf_sync(180U, false, NULL, NULL, NULL, NULL, &tw0);
        sro_arm_bank(va_to_dma_pa(ring), g.row_stride);
        bool ok1 = sro_wait_pwf_sync(180U, true, NULL, NULL, NULL, NULL, &tw1);
        if (ok0 && ok1 && tw1 > tw0) {
            uint64_t dt_vb = tw1 - tw0;
            if (dt_vb >= 200000ULL && dt_vb <= 4000000ULL) {
                sensor_hz_x100 = (uint32_t)(((uint64_t)S5II_CNTVCT_HZ * 100ULL + (dt_vb >> 1)) / dt_vb);
            }
        }
        snap_sensor_hz_rational(sensor_hz_x100, &fps_num, &fps_den);
    }
    res.sensor_hz_x100 = sensor_hz_x100;
    res.fps_num        = fps_num;
    res.fps_den        = fps_den;

    /* 0 = one file per take (exFAT cards, the default); otherwise roll over to the
     * next RAWnnn.BIN at this size (S5RV_DEFAULT_SPLIT_BYTES ~ 4 min for FAT32 cards). */
    uint64_t split_limit = (cfg->split_bytes == 0ULL) ? S5RV_SPLIT_NEVER
                         : (cfg->split_bytes >= 16384ULL) ? cfg->split_bytes : S5RV_DEFAULT_SPLIT_BYTES;
    uint32_t clip_idx = pick_next_clip_index();
    if (clip_idx == RAW_CLIP_INDEX_NONE) {
        sro_restore_ch(p2m0, pwch0, &sv0);
        sro_restore_ch(p2m0 + 0x100UL, pwch0 + 0x100UL, &sv1);
        res.stop_reason = 3U;
        snprintf(res.detail, sizeof(res.detail), "Card full of clips: RAW000-RAW999 exist");
        lantern_log_printf("RAWREC: refused, no free RAWnnn.BIN index\n");
        if (out) *out = res;
        return -28;
    }
    char bin_req[32], txt_req[32], actual_bin[64];
    snprintf(bin_req, sizeof(bin_req), "\\DATA\\RAW%03u.BIN", (unsigned)clip_idx);
    snprintf(txt_req, sizeof(txt_req), "\\DATA\\RAW%03u.TXT", (unsigned)clip_idx);
    actual_bin[0] = '\0';

    /* Start synced 48 kHz 16-bit stereo audio capture right before recording (graceful fallback on error!) */
    bool audio_started = false;
    g_aud_pcm_buf       = aud_buf;
    g_aud_pcm_cap       = aud_cap;
    g_aud_cb_seen_epoch = 0U;
    __atomic_store_n(&g_aud_w,         0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g_aud_r,         0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g_aud_gap_at,    0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g_aud_gap_bytes, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g_aud_block_bytes, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&g_aud_last_ticks, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g_aud_peak_hold_r, 0U, __ATOMIC_RELEASE);
    g_txt_audio_chunks = 0U;
    g_txt_audio_4ch    = 0U;
    g_txt_auto_q       = 0U;
    memset(g_txt_q_frames, 0, sizeof(g_txt_q_frames));
    g_txt_s5r2_k_min   = 0U;
    g_txt_s5r2_k_max   = 0U;
    g_txt_hud_draws    = 0U;
    g_txt_hud_skips    = 0U;
    g_txt_hud_max_us   = 0U;
    g_txt_loop_max_us  = 0U;
    g_txt_late_frames  = 0U;
    g_txt_timeouts     = 0U;
    memset(g_txt_pred_frames, 0, sizeof(g_txt_pred_frames));
    g_txt_ll_frames    = 0U;
    g_txt_wake_max_us  = 0U;
    g_txt_append_max_us = 0U;
    g_txt_late_wake_us = 0ULL;
    g_txt_late_enc_us  = 0ULL;
    g_txt_late_app_us  = 0ULL;
    __atomic_store_n(&g_aud_cb_hits,   0U, __ATOMIC_RELEASE);
    __atomic_store_n(&g_aud_overflow,  0U, __ATOMIC_RELEASE);
    __atomic_store_n(&g_aud_first_ticks, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g_aud_peak_hold, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&g_aud_hud_epoch, 0U, __ATOMIC_RELEASE);
    if (cfg->enable_audio && aud_buf && aud_cap >= 4096U) {
        int arc = kern_broker_audrec_start(raw_audrec_cb);
        if (arc == 0) {
            audio_started = true;
            res.audio_enabled = 1U;
        } else {
            lantern_log_printf("RAWREC: audio capture skipped rc=%d (video-only)\n", arc);
        }
    }

    int fd = kern_broker_file_open(bin_req, LANTERN_FMODE_WRITE, actual_bin, sizeof(actual_bin));
    if (fd < 1) {
        if (audio_started) kern_broker_audrec_stop();
        sro_restore_ch(p2m0, pwch0, &sv0);
        sro_restore_ch(p2m0 + 0x100UL, pwch0 + 0x100UL, &sv1);
        res.stop_reason = 3U;
        snprintf(res.detail, sizeof(res.detail), "SD open %s FAILED rc=%d", bin_req, fd);
        if (out) *out = res;
        return fd ? fd : -5;
    }
    strncpy(res.clip_path, actual_bin[0] ? actual_bin : bin_req, sizeof(res.clip_path) - 1);

    async_writer_t aw;
    aw_init(&aw, fd, stage_base, stage_slots, stage_cap, 0ULL);

    uint64_t t_rec_start = lantern_cntvct();
    uint64_t t_seg_start = t_rec_start;
    uint8_t  seg_idx     = 0U;

    s5rv_file_hdr_t fhdr;
    memset(&fhdr, 0, sizeof(fhdr));
    fhdr.magic        = S5RV_FILE_MAGIC;
    fhdr.version      = S5RV_VERSION;
    fhdr.header_bytes = (uint16_t)sizeof(s5rv_file_hdr_t);
    fhdr.width        = g.w_px;
    fhdr.height       = height;
    fhdr.bits_in      = (cfg->codec_id == S5RV_CODEC_HW12P) ? 12U : 16U;
    fhdr.black_level  = (uint16_t)(g.p2m_ofs & 0x7FFFU);
    fhdr.cfa_phase    = 0U; /* RGGB proven in Gate G2 */
    fhdr.codec_id     = cfg->codec_id;
    fhdr.rec_mode     = cfg->rec_mode;
    fhdr.crop_id      = cfg->crop_id;
    fhdr.cntvct_hz    = (uint32_t)S5II_CNTVCT_HZ;
    fhdr.p2m_ctl      = g.p2m_ctl;
    fhdr.p2m_ofs      = g.p2m_ofs;
    const uint32_t codec_flags = s5rv_codec_is_dpcm((s5rv_codec_t)cfg->codec_id) ? S5RV_FLAG_DPCM_XBLK : 0U;
    fhdr.flags        = (cfg->enable_payload_crc ? S5RV_FLAG_PAYLOAD_CRC : 0U) |
                        (audio_started ? S5RV_FLAG_AUDIO_CHUNKS : 0U) | codec_flags;
    fhdr.start_ticks  = t_rec_start;
    fhdr.fps_num      = fps_num;
    fhdr.fps_den      = fps_den;
    fhdr.sensor_meta  = (sensor_hz_x100 & 0x00FFFFFFU);
    fhdr.header_crc32 = s5rv_crc32(&fhdr, offsetof(s5rv_file_hdr_t, header_crc32));

    if (aw_append(&aw, &fhdr, sizeof(fhdr)) != 0) {
        if (audio_started) kern_broker_audrec_stop();
        (void)kern_broker_file_close(fd);
        sro_restore_ch(p2m0, pwch0, &sv0);
        sro_restore_ch(p2m0 + 0x100UL, pwch0 + 0x100UL, &sv1);
        res.stop_reason = 3U;
        snprintf(res.detail, sizeof(res.detail), "SD header write FAILED");
        if (out) *out = res;
        return aw.io_err;
    }

    uint64_t sum_enc_us = 0;
    uint32_t max_enc_us = 0;
    uint32_t frames     = 0;
    uint32_t seg_frames = 0;
    uint32_t dropped    = 0;   /* sensor frames missing from the clip, from the frame times */
    uint32_t overruns   = 0;
    const uint64_t period_ticks = sensor_hz_x100 ? (S5II_CNTVCT_HZ * 100ULL) / sensor_hz_x100
                                                 : S5II_CNTVCT_HZ / 24ULL;
    uint64_t first_frame_ticks = 0;
    uint64_t seg_first_ticks   = 0;
    uint64_t seg_first_bytes   = 0;
    uint64_t last_frame_ticks  = 0;
    uint64_t logical_bytes     = sizeof(fhdr);
    uint64_t total_all_bytes   = 0;
    uint16_t last_clip_pct_x10 = 0;
    uint8_t  hud_vu_pct        = 0;
    uint8_t  hud_vu_pct_r      = 0;
    uint32_t hud_vu_epoch      = 0;
    aud_drain_t ad;
    memset(&ad, 0, sizeof(ad));
    uint32_t seg_audio_chunks0 = 0; /* ad.chunks when the current segment started */
    uint8_t  last_hist16[16];
    memset(last_hist16, 0, sizeof(last_hist16));
    const uint32_t enc_cores = enc_pool_start();

    /* AUTO quality:
     *  - Legacy LOG codecs: step down LOG9 -> LOG8 -> LOG7 -> LOG6.
     *  - S5RAW 2 lossy codecs: smooth continuous-k rate control along s5r2_k_ladder[0..15]
     *    (±0.15 sigma steps with deadband so routine SD stalls never visibly pump quality).
     *  - 12-bit lossless (LL12): lossless while the card keeps up; behind, S5R2 HQ from 1.0 sigma
     *    (smaller than lossless in the bright scenes that overflow a card) and on up the ladder,
     *    back to lossless when the card has caught up. s5r2_k_idx -1 is lossless then. */
    static const uint8_t k_ladder[4] = { S5RV_CODEC_LOG9_DPCM, S5RV_CODEC_LOG8_DPCM,
                                         S5RV_CODEC_LOG7_DPCM, S5RV_CODEC_LOG6_DPCM };
    int32_t q_top = -1;
    int32_t s5r2_k_top = -1, s5r2_k_idx = -1;
    bool    s5r2_auto = false, ll_auto = false;
    const int32_t ll_first = 4;   /* s5r2_k_ladder[4] = 1.00 sigma, S5R2 HQ */
    if (cfg->auto_quality) {
        for (int32_t i = 0; i < 4; i++) if (k_ladder[i] == cfg->codec_id) q_top = i;
        if (cfg->codec_id == S5RV_CODEC_S5R2_LL12) {
            ll_auto = s5r2_auto = true;
            s5r2_k_top = s5r2_k_idx = -1;
        }
        if (q_top < 0 && s5r2_codec_is_s5r2((s5rv_codec_t)cfg->codec_id) &&
            s5r2_default_k_x1000((s5rv_codec_t)cfg->codec_id) > 0U) {
            uint16_t def_k = s5r2_default_k_x1000((s5rv_codec_t)cfg->codec_id);
            s5r2_k_top = 4; /* 1.00 sigma if the default is not on the ladder */
            for (int32_t i = 0; i < (int32_t)S5R2_K_STEPS; i++) {
                if (s5r2_k_ladder[i] == def_k) { s5r2_k_top = i; break; }
            }
            s5r2_k_idx = s5r2_k_top;
            s5r2_auto = true;
        }
    }
    int32_t  q_lvl = q_top;
    uint32_t q_hold = 0U, q_calm = 0U, q_downs = 0U;
    uint32_t q_frames[4] = { 0U, 0U, 0U, 0U };
    uint64_t q_wait_prev = 0ULL, q_wait_ema = 0ULL;
    uint32_t q_overruns_prev = 0U;
    uint64_t q_ring_hist[24];  /* bytes waiting in the write ring, last 24 frames */
    uint32_t q_ring_pos = 0U;
    memset(q_ring_hist, 0, sizeof(q_ring_hist));

    if (cfg->rec_mode == S5RV_REC_BURST) {
        /* ==================== BURST MODE (DDR Max-FPS) ==================== */
        uint32_t target = (cfg->max_frames > 0U && cfg->max_frames < max_banks)
                              ? cfg->max_frames : max_banks;
        if (target > 64U) target = 64U;
        uint64_t bank_ticks[64];

        for (uint32_t i = 0; i < target; i++) {
            uint8_t *bptr = ring + (size_t)i * bank_bytes;
            uint64_t bpa  = va_to_dma_pa(bptr);
            sro_arm_bank(bpa, g.row_stride);

            uint32_t f0 = 0, f1 = 0, br = 0;
            uint64_t t_done = 0;
            bool ok = sro_wait_pwf_sync(220U, true, &overruns, &f0, &f1, &br, &t_done);
            if (br != 0U) {
                res.stop_reason = 2U;
                break;
            }
            if (!ok) {
                g_txt_timeouts++;
                res.stop_reason = 1U;
                break;
            }
#ifdef LANTERN_HOST_TEST
            synth_host_bayer(bptr, g.w_px, height, g.row_stride, i, cfg->codec_id == S5RV_CODEC_HW12P);
#endif
            if (frames > 0U) dropped += frames_skipped(last_frame_ticks, t_done, period_ticks);
            bank_ticks[frames] = t_done;
            if (frames == 0U) { first_frame_ticks = t_done; seg_first_ticks = t_done; }
            last_frame_ticks = t_done;
            frames++;
            seg_frames++;
            if (poll_user_stop_btn()) break;
        }

        /* Immediately restore SRO0 before encoding/writing to SD! */
        sro_restore_ch(p2m0, pwch0, &sv0);
        sro_restore_ch(p2m0 + 0x100UL, pwch0 + 0x100UL, &sv1);

        /* Encode & flush captured DDR burst to SD in 4 MiB async chunks. No frame deadline
         * here: the best BRICE2 predictor. */
        s5r2_set_encode_pred(S5R2_PRED_MED);
        if (s5r2_codec_is_s5r2((s5rv_codec_t)cfg->codec_id)) g_txt_pred_frames[S5R2_PRED_MED] = frames;
        for (uint32_t i = 0; i < frames; i++) {
            uint8_t *bptr = ring + (size_t)i * bank_bytes;
#ifndef LANTERN_HOST_TEST
            lantern_dc_ivac_range((uintptr_t)bptr, bank_bytes);
#endif
            s5rv_exposure_stats_t exp_st;
            uint64_t e0 = lantern_cntvct();
            size_t plen = enc_frame((s5rv_codec_t)cfg->codec_id, codec_flags,
                                    (const uint16_t *)bptr, g.w_px, height,
                                    g.row_stride, scratch, scratch_cap, &exp_st);
            uint64_t e1 = lantern_cntvct();
            uint32_t enc_us = (uint32_t)((e1 > e0 ? (e1 - e0) : 0ULL) / S5II_TICKS_PER_US);
            sum_enc_us += enc_us;
            if (enc_us > max_enc_us) max_enc_us = enc_us;
            if (plen == 0U) { res.stop_reason = 3U; break; }
            last_clip_pct_x10 = exp_st.clip_pct_x10;
            normalize_hist16(&exp_st, last_hist16);

            s5rv_frame_hdr_t fr;
            memset(&fr, 0, sizeof(fr));
            fr.magic         = S5RV_FRAME_MAGIC;
            fr.seq           = i;
            fr.ticks         = bank_ticks[i];
            fr.payload_bytes = (uint32_t)plen;
            fr.payload_crc32 = cfg->enable_payload_crc ? s5rv_crc32(scratch, plen) : 0U;
            fr.encode_us     = (enc_us > 65535U) ? 65535U : (uint16_t)enc_us;
            fr.flags         = cfg->enable_payload_crc ? 1U : 0U;
            fr.header_crc32  = s5rv_crc32(&fr, offsetof(s5rv_frame_hdr_t, header_crc32));

            if (aw_append(&aw, &fr, sizeof(fr)) != 0 || aw_append(&aw, scratch, plen) != 0) {
                res.stop_reason = 3U;
                break;
            }
            logical_bytes += sizeof(fr) + plen;

            uint32_t el_ms = (uint32_t)((lantern_cntvct() - t_rec_start) / S5II_TICKS_PER_MS);
            if (cb && ((i & 3U) == 0U || i + 1U == frames)) {
                lantern_raw_rec_progress_t prog;
                memset(&prog, 0, sizeof(prog));
                prog.frames         = i + 1U;
                prog.dropped        = dropped;
                prog.elapsed_ms     = el_ms;
                prog.last_enc_us    = enc_us;
                prog.bytes_written  = logical_bytes;
                prog.sensor_hz_x100 = sensor_hz_x100;
                prog.clip_pct_x10   = last_clip_pct_x10;
                prog.rem_sec        = 0xFFFFU;
                prog.phase          = 1U; /* FLUSHING */
                memcpy(prog.hist16, last_hist16, sizeof(prog.hist16));
                (void)cb(&prog, cb_ctx);
            }
        }
    } else {
        /* ==================== STREAM MODE (Zero-Tear V-Blank Locked + 3.5 GiB Split) ==================== */
        uint8_t *banks[2] = { ring, ring + bank_bytes };
        uint64_t bpas[2]  = { va_to_dma_pa(banks[0]), va_to_dma_pa(banks[1]) };
        uint32_t cur = 0U;
        uint32_t max_f = cfg->max_frames; /* 0 = unlimited until user stops */
        uint32_t timeouts_in_row = 0U;    /* a long take may see a few; only a stalled sensor stops it */
        /* The loop must be back waiting before the next frame lands (two DMA banks): a HUD
         * redraw that would not fit is put off to a later frame, at most ~3 s. */
        const uint64_t frame_ticks = sensor_hz_x100 ? (S5II_CNTVCT_HZ * 100ULL) / sensor_hz_x100
                                                    : S5II_CNTVCT_HZ / 24ULL;
        uint64_t hud_cost = 4ULL * S5II_TICKS_PER_MS; /* estimate, follows what redraws take */
        bool     hud_owed = false;
        uint32_t hud_put_off = 0U;
        /* BRICE2 predictor of the S5RAW 2 codecs: a take starts on LEFT, as fast as the rows
         * before BRICE2. While a frame's work leaves room it steps up to AVG, then MED (each
         * about 1.25x the encode time of the one before, 1-4% smaller); a late loop steps
         * back at once, and the take stays there. */
        const bool br2_on = s5r2_codec_is_s5r2((s5rv_codec_t)cfg->codec_id);
        uint32_t br2_pred = S5R2_PRED_LEFT, br2_best = S5R2_PRED_MED, br2_calm = 0U;
        uint64_t br2_work_ema = 0ULL, br2_enc_ema = 0ULL;
        s5r2_set_encode_pred(S5R2_PRED_LEFT);

        sro_arm_bank(bpas[0], g.row_stride);

        while (max_f == 0U || frames < max_f) {
            uint32_t f0 = 0, f1 = 0, br = 0;
            uint64_t t_done = 0;
            bool ok = sro_wait_pwf_sync(220U, true, &overruns, &f0, &f1, &br, &t_done);
            if (br != 0U) {
                res.stop_reason = 2U;
                break;
            }
            if (!ok) {
                g_txt_timeouts++;
                if (++timeouts_in_row >= 5U) {
                    res.stop_reason = 1U;
                    break;
                }
                lantern_log_printf("RAWREC: no frame in 220 ms (F%u, %u in a row)\n",
                                   (unsigned)frames, (unsigned)timeouts_in_row);
                sro_arm_bank(bpas[cur], g.row_stride);
                continue;
            }
            timeouts_in_row = 0U;
            const uint64_t t_awake = lantern_cntvct();
            const uint32_t wake_us = (uint32_t)((t_awake > t_done ? t_awake - t_done : 0ULL) / S5II_TICKS_PER_US);
            if (wake_us > g_txt_wake_max_us) g_txt_wake_max_us = wake_us;

            /* Check stop button / USB stop before re-arming next bank */
            bool user_stop = poll_user_stop_btn();
            bool will_cont = !user_stop && (max_f == 0U || (frames + 1U) < max_f);

            /* Immediately switch DMA to OTHER bank (or stop cleanly if finishing!)
             * at exact V-blank (< 5 us!) so banks[cur] is 100% frozen & tear-free! */
            uint32_t next = cur ^ 1U;
            if (will_cont) {
                sro_arm_bank(bpas[next], g.row_stride);
            } else {
                sro_stop_pair();
            }

#ifndef LANTERN_HOST_TEST
            kern_raw_keepalive_tick();
            /* Cache invalidation now happens in parallel per-slice/per-band inside enc_frame_ex()! */
#else
            synth_host_bayer(banks[cur], g.w_px, height, g.row_stride, frames, cfg->codec_id == S5RV_CODEC_HW12P);
            if (audio_started) {
                int16_t spcm[2048];
                for (uint32_t k = 0; k < 1024U; k++) {
                    int16_t s = (int16_t)(((k * 64U) & 0x3FFFU) - 8192);
                    spcm[k * 2U + 0U] = s;
                    spcm[k * 2U + 1U] = s;
                }
                raw_audrec_cb(spcm, 1024U, 48000U);
            }
#endif
            s5rv_exposure_stats_t exp_st;
            uint8_t codec_now = (q_lvl >= 0) ? k_ladder[q_lvl]
                              : (ll_auto && s5r2_k_idx >= 0) ? (uint8_t)S5RV_CODEC_S5R2_HQ : cfg->codec_id;
            if (ll_auto && s5r2_k_idx < 0) g_txt_ll_frames++;
            uint32_t frame_enc_flags = codec_flags;
            if (s5r2_k_idx >= 0) {
                uint16_t k_cur = s5r2_k_ladder[s5r2_k_idx];
                frame_enc_flags |= ((uint32_t)k_cur << S5RV_FLAG_S5R2_K_SHIFT);
                if (g_txt_s5r2_k_min == 0U || k_cur < g_txt_s5r2_k_min) g_txt_s5r2_k_min = k_cur;
                if (k_cur > g_txt_s5r2_k_max) g_txt_s5r2_k_max = k_cur;
            }
            const bool need_pack = (cfg->enable_payload_crc != 0U);
            uint64_t e0 = lantern_cntvct();
            size_t plen = enc_frame_ex((s5rv_codec_t)codec_now, frame_enc_flags,
                                       (const uint16_t *)banks[cur], g.w_px, height,
                                       g.row_stride, scratch, scratch_cap, &exp_st,
                                       /*do_ivac=*/true, /*pack_output=*/need_pack);
            uint64_t e1 = lantern_cntvct();
            uint32_t enc_us = (uint32_t)((e1 > e0 ? (e1 - e0) : 0ULL) / S5II_TICKS_PER_US);
            sum_enc_us += enc_us;
            if (enc_us > max_enc_us) max_enc_us = enc_us;
            if (plen == 0U) {
                res.stop_reason = 3U;
                break;
            }
            last_clip_pct_x10 = exp_st.clip_pct_x10;
            normalize_hist16(&exp_st, last_hist16);

            s5rv_frame_hdr_t fr;
            memset(&fr, 0, sizeof(fr));
            fr.magic         = S5RV_FRAME_MAGIC;
            fr.seq           = seg_frames;
            fr.ticks         = t_done;
            fr.payload_bytes = (uint32_t)plen;
            fr.payload_crc32 = cfg->enable_payload_crc ? s5rv_crc32(scratch, plen) : 0U;
            fr.encode_us     = (enc_us > 65535U) ? 65535U : (uint16_t)enc_us;
            fr.flags         = (uint16_t)((cfg->enable_payload_crc ? S5RV_FRAME_FLAG_CRC : 0U) |
                                          ((q_lvl >= 0 || ll_auto) ? ((uint32_t)codec_now + 1U) << S5RV_FRAME_CODEC_SHIFT : 0U));
            fr.header_crc32  = s5rv_crc32(&fr, offsetof(s5rv_frame_hdr_t, header_crc32));

            int app_rc = aw_append(&aw, &fr, sizeof(fr));
            if (app_rc == 0) {
                if (g_enc_job.packed) {
                    app_rc = aw_append(&aw, scratch, plen);
                } else if (g_enc_job.slice_mode) {
                    for (uint32_t s = 0; s < g_enc_job.nslices && app_rc == 0; s++) {
                        app_rc = aw_append(&aw, g_enc_job.out_base + (size_t)s * g_enc_job.slice_cap,
                                           g_enc_job.slice_len[s]);
                    }
                } else {
                    for (uint32_t b = 0; b < g_enc_job.nbands && app_rc == 0; b++) {
                        app_rc = aw_append(&aw, g_enc_job.out[b], g_enc_job.len[b]);
                    }
                }
            }
            if (app_rc != 0) {
                res.stop_reason = 3U;
                break;
            }
            logical_bytes += sizeof(fr) + plen;
            if (audio_started) logical_bytes += aud_drain(&aw, &ad, false);
            aw_pump(&aw);
            const uint64_t t_app = lantern_cntvct();
            const uint32_t app_us = (uint32_t)((t_app > e1 ? t_app - e1 : 0ULL) / S5II_TICKS_PER_US);
            if (app_us > g_txt_append_max_us) g_txt_append_max_us = app_us;

            if (q_lvl >= 0 || s5r2_auto) {
                /* Time this frame spent waiting for the card, smoothed over ~8 frames (writes
                 * complete in 4 MiB chunks, so single frames are bursty). With a multi-slot
                 * async ring, also watch ring fill past ~60% deadband so routine SD wear-leveling
                 * stalls never pump quality while sustained card deficits step down smoothly
                 * BEFORE the ring ever blocks! */
                uint64_t period = sensor_hz_x100 ? (S5II_CNTVCT_HZ * 100ULL) / sensor_hz_x100 : S5II_CNTVCT_HZ / 24ULL;
                uint64_t wd = aw.sd_wait_ticks - q_wait_prev;
                q_wait_prev = aw.sd_wait_ticks;
                q_wait_ema = (q_wait_ema * 7ULL + wd) / 8ULL;
                bool missed = overruns != q_overruns_prev;
                q_overruns_prev = overruns;
                bool ring_high = (aw.nslots >= 4U) && (aw.queued * 5U >= aw.nslots * 3U);
                bool ring_low  = (aw.queued <= 1U);
                /* A high ring that is already draining needs no more steps: stepping on it
                 * overshot (RAW115 went on to k=3.6 after frames had fallen to ~60% of the
                 * card). Writes finish in 4 MiB slots, so compare with ~1 s ago. */
                uint64_t ring_bytes = (uint64_t)aw.queued * aw.slot_cap + aw.wr_len;
                bool ring_filling = ring_bytes > q_ring_hist[q_ring_pos];
                q_ring_hist[q_ring_pos] = ring_bytes;
                q_ring_pos = (q_ring_pos + 1U) % 24U;
                bool ring_push = ring_high && ring_filling;
                if (q_lvl >= 0) {
                    q_frames[q_lvl]++;
                    if (q_hold > 0U) {
                        q_hold--;
                    } else if (q_lvl < 3 && (ring_push || q_wait_ema > period / 8ULL || (missed && wd > 0ULL))) {
                        q_lvl++;
                        q_downs++;
                        q_hold = 12U;
                        q_calm = 0U;
                        lantern_log_printf("RAWREC: card behind (q=%u/%u wait %u ms/frame) -> %s from F%u\n",
                                           (unsigned)aw.queued, (unsigned)aw.nslots,
                                           (unsigned)(q_wait_ema / S5II_TICKS_PER_MS),
                                           s5rv_codec_name((s5rv_codec_t)k_ladder[q_lvl]), (unsigned)frames);
                    } else if (q_lvl > q_top && ring_low && q_wait_ema < period / 64ULL) {
                        if (++q_calm >= 96U) {
                            q_lvl--;
                            q_calm = 0U;
                            q_hold = 24U;
                            lantern_log_printf("RAWREC: card caught up -> %s from F%u\n",
                                               s5rv_codec_name((s5rv_codec_t)k_ladder[q_lvl]), (unsigned)frames);
                        }
                    } else {
                        q_calm = 0U;
                    }
                } else {
                    /* S5RAW 2 smooth continuous-k rate control (±1 ladder step ~ 0.15s, with ~60% ring deadband) */
                    if (q_hold > 0U) {
                        q_hold--;
                    } else if (s5r2_k_idx < (int32_t)(S5R2_K_STEPS - 1U) &&
                               (ring_push || q_wait_ema > period / 8ULL || (missed && wd > 0ULL))) {
                        s5r2_k_idx = (s5r2_k_idx < 0) ? ll_first : s5r2_k_idx + 1;
                        q_downs++;
                        q_hold = 8U;
                        q_calm = 0U;
                        lantern_log_printf("RAWREC: S5R2 smooth step (q=%u/%u) -> k=%u.%02us from F%u\n",
                                           (unsigned)aw.queued, (unsigned)aw.nslots,
                                           (unsigned)(s5r2_k_ladder[s5r2_k_idx] / 1000U),
                                           (unsigned)((s5r2_k_ladder[s5r2_k_idx] % 1000U) / 10U),
                                           (unsigned)frames);
                    } else if (s5r2_k_idx > s5r2_k_top && ring_low && q_wait_ema < period / 64ULL) {
                        if (++q_calm >= 64U) {
                            s5r2_k_idx = (ll_auto && s5r2_k_idx == ll_first) ? -1 : s5r2_k_idx - 1;
                            q_calm = 0U;
                            q_hold = 16U;
                            if (s5r2_k_idx < 0)
                                lantern_log_printf("RAWREC: S5R2 caught up -> lossless from F%u\n", (unsigned)frames);
                            else
                                lantern_log_printf("RAWREC: S5R2 caught up -> k=%u.%02us from F%u\n",
                                                   (unsigned)(s5r2_k_ladder[s5r2_k_idx] / 1000U),
                                                   (unsigned)((s5r2_k_ladder[s5r2_k_idx] % 1000U) / 10U),
                                                   (unsigned)frames);
                        }
                    } else {
                        q_calm = 0U;
                    }
                }
            }
            if (frames == 0U) first_frame_ticks = t_done;
            else dropped += frames_skipped(last_frame_ticks, t_done, period_ticks);
            if (seg_frames == 0U) {
                seg_first_ticks = t_done;
                seg_first_bytes = logical_bytes;
            }
            last_frame_ticks = t_done;
            frames++;
            seg_frames++;
            cur = next;

            uint64_t now = lantern_cntvct();
            uint64_t dt  = (now > t_rec_start) ? (now - t_rec_start) : 1ULL;
            uint64_t seg_dt = (now > t_seg_start) ? (now - t_seg_start) : 1ULL;
            uint32_t el_ms   = (uint32_t)(dt / S5II_TICKS_PER_MS);
            uint32_t fps10   = (frames >= 2U && last_frame_ticks > first_frame_ticks)
                ? (uint32_t)(((uint64_t)(frames - 1U) * S5II_CNTVCT_HZ * 10ULL) / (last_frame_ticks - first_frame_ticks))
                : (uint32_t)(((uint64_t)frames * S5II_CNTVCT_HZ * 10ULL) / dt);
            uint64_t grand_bytes = total_all_bytes + logical_bytes;
            uint64_t seg_iv_ticks = (seg_frames >= 2U && last_frame_ticks > seg_first_ticks)
                                        ? (last_frame_ticks - seg_first_ticks) : 0ULL;
            uint64_t seg_iv_bytes = (seg_frames >= 2U && logical_bytes > seg_first_bytes)
                                        ? (logical_bytes - seg_first_bytes) : 0ULL;
            uint32_t mbps10  = (seg_iv_ticks > 0ULL && seg_iv_bytes > 0ULL)
                ? (uint32_t)((seg_iv_bytes * 240ULL) / seg_iv_ticks)
                : (uint32_t)((grand_bytes * 240ULL) / dt);

            /* Remaining time to 3.5 GiB seamless segment split:
             * 0xFFFFU while calibrating (first 3 frames) so HUD shows "--:--" instead of startup noise. */
            uint16_t rem_sec = 0xFFFFU;
            if (seg_frames >= 4U && seg_iv_ticks > 0ULL && seg_iv_bytes > 0ULL) {
                uint64_t bps = (seg_iv_bytes * S5II_CNTVCT_HZ) / seg_iv_ticks;
                if (split_limit == S5RV_SPLIT_NEVER) {
                    rem_sec = 0xFFFFU;
                } else if (bps > 0ULL && split_limit > logical_bytes) {
                    uint64_t rsec = (split_limit - logical_bytes) / bps;
                    rem_sec = (rsec >= 6000ULL) ? 6000U : (uint16_t)rsec;
                } else {
                    rem_sec = 0U;
                }
            }

            /* Optional seamless split (FAT32 cards or ~4 min files). */
            if (will_cont && split_limit != S5RV_SPLIT_NEVER &&
                (logical_bytes + (uint64_t)plen + 128ULL) >= split_limit && seg_idx < 99U) {
                s5rv_end_hdr_t seg_end;
                memset(&seg_end, 0, sizeof(seg_end));
                seg_end.magic        = S5RV_END_MAGIC;
                seg_end.frame_count  = seg_frames;
                seg_end.total_bytes  = logical_bytes;
                seg_end.end_ticks    = now;
                seg_end.dropped      = dropped;
                seg_end.footer_crc32 = s5rv_crc32(&seg_end, offsetof(s5rv_end_hdr_t, footer_crc32));
                (void)aw_append(&aw, &seg_end, sizeof(seg_end));
                logical_bytes += sizeof(seg_end);

                int s_frc = aw_finish(&aw);
                int s_crc = kern_broker_file_close(fd);
                total_all_bytes += aw.total_written;

                uint32_t seg_ms = (uint32_t)(seg_dt / S5II_TICKS_PER_MS);
                uint32_t seg_fps10 = (seg_frames >= 2U && last_frame_ticks > seg_first_ticks)
                    ? (uint32_t)(((uint64_t)(seg_frames - 1U) * S5II_CNTVCT_HZ * 10ULL) / (last_frame_ticks - seg_first_ticks))
                    : fps10;
                uint32_t seg_mbps10 = (uint32_t)((aw.total_written * 240ULL) / seg_dt);
                g_txt_audio_chunks = ad.chunks - seg_audio_chunks0;
                g_txt_audio_4ch    = ad.four_ch ? 1U : 0U;
                g_txt_enc_cores    = (uint8_t)enc_cores;
                g_txt_auto_q       = q_top >= 0 ? 1U : 0U;
                memcpy(g_txt_q_frames, q_frames, sizeof(q_frames));
                seg_audio_chunks0  = ad.chunks;
                write_clip_sidecar_txt(txt_req, res.clip_path, cfg,
                                       res.width_px, res.height_lines,
                                       seg_frames, dropped, seg_ms, seg_fps10,
                                       sensor_hz_x100, fps_num, fps_den,
                                       frames ? (uint32_t)(sum_enc_us / frames) : 0U, max_enc_us,
                                       aw.total_written, seg_mbps10,
                                       (uint32_t)(aw.sd_wait_ticks / S5II_TICKS_PER_MS), overruns,
                                       last_clip_pct_x10, seg_idx,
                                       t_seg_start, seg_first_ticks, now, 0U,
                                       NULL, 0U, 0U,
                                       res.txt_path, sizeof(res.txt_path));

                if (s_frc != 0 || s_crc != 0) {
                    res.stop_reason = 3U;
                    fd = -1;
                    break;
                }

                seg_idx++;
                clip_idx = pick_next_clip_index();
                if (clip_idx == RAW_CLIP_INDEX_NONE) {
                    lantern_log_printf("RAWREC: split stopped, no free RAWnnn.BIN index\n");
                    res.stop_reason = 3U;
                    fd = -1;
                    break;
                }
                snprintf(bin_req, sizeof(bin_req), "\\DATA\\RAW%03u.BIN", (unsigned)clip_idx);
                snprintf(txt_req, sizeof(txt_req), "\\DATA\\RAW%03u.TXT", (unsigned)clip_idx);
                actual_bin[0] = '\0';
                fd = kern_broker_file_open(bin_req, LANTERN_FMODE_WRITE, actual_bin, sizeof(actual_bin));
                if (fd < 1) {
                    res.stop_reason = 3U;
                    break;
                }
                strncpy(res.clip_path, actual_bin[0] ? actual_bin : bin_req, sizeof(res.clip_path) - 1);

                uint64_t prev_wait = aw.sd_wait_ticks;
                aw_init(&aw, fd, stage_base, stage_slots, stage_cap, prev_wait);

                t_seg_start = lantern_cntvct();
                seg_frames  = 0U;
                seg_first_ticks = 0ULL;
                seg_first_bytes = 0ULL;
                fhdr.flags        = (cfg->enable_payload_crc ? S5RV_FLAG_PAYLOAD_CRC : 0U) | S5RV_FLAG_SPLIT_CONT |
                                    (audio_started ? S5RV_FLAG_AUDIO_CHUNKS : 0U) | codec_flags;
                fhdr.start_ticks  = t_seg_start;
                fhdr.sensor_meta  = (sensor_hz_x100 & 0x00FFFFFFU) | ((uint32_t)seg_idx << 24);
                fhdr.header_crc32 = s5rv_crc32(&fhdr, offsetof(s5rv_file_hdr_t, header_crc32));
                if (aw_append(&aw, &fhdr, sizeof(fhdr)) != 0) {
                    res.stop_reason = 3U;
                    break;
                }
                logical_bytes = sizeof(fhdr);
                lantern_log_printf("RAWREC: auto-split -> seg %u (%s)\n", (unsigned)seg_idx, res.clip_path);
            }

            bool hud_now = false;
            if (cb && (hud_owed || (frames <= 2U) || (frames % 3U) == 0U || !will_cont)) {
                uint64_t t_h = lantern_cntvct();
                uint64_t spent = (t_h > t_done) ? (t_h - t_done) : 0ULL;
                if (!will_cont || hud_put_off >= 72U ||
                    spent + hud_cost + 2ULL * S5II_TICKS_PER_MS < frame_ticks) {
                    hud_now = true;
                } else {
                    hud_owed = true;
                    hud_put_off++;
                    g_txt_hud_skips++;
                }
            }
            if (hud_now) {
                const uint64_t t_hud0 = lantern_cntvct();
                if (audio_started) {
                    uint8_t blk_peak   = __atomic_load_n(&g_aud_peak_hold, __ATOMIC_ACQUIRE);
                    uint8_t blk_peak_r = __atomic_load_n(&g_aud_peak_hold_r, __ATOMIC_ACQUIRE);
                    hud_vu_epoch++;
                    __atomic_store_n(&g_aud_hud_epoch, hud_vu_epoch, __ATOMIC_RELEASE);
                    /* Instant attack, 8%/update release, per channel. */
                    hud_vu_pct   = (blk_peak >= hud_vu_pct) ? blk_peak
                                 : ((hud_vu_pct > 8U && (uint8_t)(hud_vu_pct - 8U) > blk_peak)
                                        ? (uint8_t)(hud_vu_pct - 8U) : blk_peak);
                    hud_vu_pct_r = (blk_peak_r >= hud_vu_pct_r) ? blk_peak_r
                                 : ((hud_vu_pct_r > 8U && (uint8_t)(hud_vu_pct_r - 8U) > blk_peak_r)
                                        ? (uint8_t)(hud_vu_pct_r - 8U) : blk_peak_r);
                } else {
                    hud_vu_pct = 0U;
                    hud_vu_pct_r = 0U;
                }
                lantern_raw_rec_progress_t prog;
                memset(&prog, 0, sizeof(prog));
                prog.frames         = frames;
                prog.dropped        = dropped;
                prog.elapsed_ms     = el_ms;
                prog.fps_x10        = fps10;
                prog.last_enc_us    = enc_us;
                prog.sd_mbps_x10    = mbps10;
                prog.bytes_written  = grand_bytes;
                prog.sensor_hz_x100 = sensor_hz_x100;
                prog.clip_pct_x10   = last_clip_pct_x10;
                prog.rem_sec        = rem_sec;
                prog.segment_idx    = seg_idx;
                prog.phase          = 0U;
                prog.audio_active   = audio_started ? 1U : 0U;
                prog.audio_peak_pct = hud_vu_pct;
                prog.overruns       = overruns;
                prog.codec_now      = codec_now;
                prog.audio_rem_sec  = 0xFFFFU;
                prog.audio_peak_r_pct = hud_vu_pct_r;
                prog.clip_idx       = (uint16_t)clip_idx;
                prog.split_on       = (split_limit != S5RV_SPLIT_NEVER) ? 1U : 0U;
                if (audio_started) {
                    /* audio_full now means "some audio was lost" (the ring ran over because
                     * the card stalled); audio_rem_sec is the ring headroom left. */
                    uint64_t aw_bytes = __atomic_load_n(&g_aud_w, __ATOMIC_ACQUIRE);
                    uint64_t fill = aw_bytes - __atomic_load_n(&g_aud_r, __ATOMIC_ACQUIRE);
                    prog.audio_full = __atomic_load_n(&g_aud_overflow, __ATOMIC_ACQUIRE) != 0U ? 1U : 0U;
                    if (el_ms >= 2000U && aw_bytes > 0U) {
                        uint64_t bps = (aw_bytes * 1000ULL) / el_ms;
                        uint64_t rs = (bps > 0ULL && aud_cap > fill) ? (uint64_t)(aud_cap - fill) / bps : 0ULL;
                        prog.audio_rem_sec = (rs >= 6000ULL) ? 6000U : (uint16_t)rs;
                    }
                }
                memcpy(prog.hist16, last_hist16, sizeof(prog.hist16));
                const bool go_on = cb(&prog, cb_ctx);
                const uint64_t t_hud1 = lantern_cntvct();
                const uint64_t c = (t_hud1 > t_hud0) ? (t_hud1 - t_hud0) : 0ULL;
                hud_cost = (c > hud_cost) ? c : (hud_cost * 7ULL + c) / 8ULL;
                const uint32_t c_us = (uint32_t)(c / S5II_TICKS_PER_US);
                if (c_us > g_txt_hud_max_us) g_txt_hud_max_us = c_us;
                g_txt_hud_draws++;
                hud_owed = false;
                hud_put_off = 0U;
                if (!go_on) break;
            }
            kern_raw_keepalive_tick();
            {
                const uint64_t t_l = lantern_cntvct();
                const uint64_t loop = (t_l > t_done) ? (t_l - t_done) : 0ULL;
                const uint32_t l_us = (uint32_t)(loop / S5II_TICKS_PER_US);
                if (l_us > g_txt_loop_max_us) g_txt_loop_max_us = l_us;
                if (loop > frame_ticks) {
                    g_txt_late_frames++;
                    g_txt_late_wake_us += wake_us;
                    g_txt_late_enc_us  += enc_us;
                    g_txt_late_app_us  += app_us;
                }
                if (br2_on) {
                    static const char *const k_pred_name[3] = { "MED", "AVG", "LEFT" };
                    const uint64_t work  = (uint64_t)(wake_us + enc_us + app_us) * S5II_TICKS_PER_US;
                    const uint64_t enc_t = (uint64_t)enc_us * S5II_TICKS_PER_US;
                    br2_work_ema = br2_work_ema ? (br2_work_ema * 7ULL + work) / 8ULL : work;
                    br2_enc_ema  = br2_enc_ema ? (br2_enc_ema * 7ULL + enc_t) / 8ULL : enc_t;
                    g_txt_pred_frames[br2_pred]++;
                    if (loop > frame_ticks * 9ULL / 10ULL && br2_pred < S5R2_PRED_LEFT) {
                        br2_pred++;
                        br2_best = br2_pred;
                        br2_calm = 0U;
                        s5r2_set_encode_pred((uint8_t)br2_pred);
                        lantern_log_printf("RAWREC: frame loop %u us of %u: predictor %s from F%u\n",
                                           (unsigned)l_us, (unsigned)(frame_ticks / S5II_TICKS_PER_US),
                                           k_pred_name[br2_pred], (unsigned)frames);
                    } else if (br2_pred > br2_best &&
                               br2_work_ema + br2_enc_ema / 3ULL + hud_cost < frame_ticks * 7ULL / 10ULL) {
                        if (++br2_calm >= 48U) {
                            br2_pred--;
                            br2_calm = 0U;
                            s5r2_set_encode_pred((uint8_t)br2_pred);
                            lantern_log_printf("RAWREC: encode %u us of %u: predictor %s from F%u\n",
                                               (unsigned)(br2_enc_ema / S5II_TICKS_PER_US),
                                               (unsigned)(frame_ticks / S5II_TICKS_PER_US),
                                               k_pred_name[br2_pred], (unsigned)frames);
                        }
                    } else {
                        br2_calm = 0U;
                    }
                }
            }
            if (!will_cont) break;
        }

        /* Unconditionally stop & restore SRO0 registers! */
        sro_restore_ch(p2m0, pwch0, &sv0);
        sro_restore_ch(p2m0 + 0x100UL, pwch0 + 0x100UL, &sv1);
    }

    enc_pool_stop();
    if (g_enc_frames_mt > 0U) {
        uint32_t nb = enc_cores > ENC_BANDS_MAX ? ENC_BANDS_MAX : enc_cores;
        char bt[48];
        size_t bp = 0;
        for (uint32_t b = 0; b < nb && bp < sizeof(bt); b++)
            bp += (size_t)snprintf(bt + bp, sizeof(bt) - bp, "%s%u", b ? "/" : "",
                                   (unsigned)(g_enc_band_ticks[b] / g_enc_frames_mt / S5II_TICKS_PER_US / 100U));
        lantern_log_printf("RAWENC: %u frames on %u cores (cpu 0x%x/0x%x/0x%x), band time %s (x0.1 ms)\n",
                           (unsigned)g_enc_frames_mt, (unsigned)nb,
                           (unsigned)g_enc_band_cpu[0], (unsigned)g_enc_band_cpu[1], (unsigned)g_enc_band_cpu[2],
                           bt);
    }
    if (q_top >= 0) {
        lantern_log_printf("RAWREC: AUTO quality frames LOG9 %u, LOG8 %u, LOG7 %u, LOG6 %u (%u step%s down)\n",
                           (unsigned)q_frames[0], (unsigned)q_frames[1], (unsigned)q_frames[2], (unsigned)q_frames[3],
                           (unsigned)q_downs, q_downs == 1U ? "" : "s");
    }
    g_txt_enc_cores = (uint8_t)enc_cores;
    g_txt_auto_q    = q_top >= 0 ? 1U : 0U;
    memcpy(g_txt_q_frames, q_frames, sizeof(q_frames));

    /* Unconditionally stop audio capture BEFORE writing WAV sidecar! */
    if (audio_started) {
        kern_broker_audrec_stop();
    }

    /* Append S5EN end-of-clip footer and flush remaining bytes */
    uint64_t t_rec_end = lantern_cntvct();
    int frc = 0;
    if (fd >= 1 && audio_started) {
        /* Everything still in the ring goes into the last segment. */
        for (int i = 0; i < 4096 && aw.io_err == 0; i++) {
            uint64_t r_before = __atomic_load_n(&g_aud_r, __ATOMIC_ACQUIRE);
            uint64_t n = aud_drain(&aw, &ad, true);
            logical_bytes += n;
            if (n == 0ULL && __atomic_load_n(&g_aud_r, __ATOMIC_ACQUIRE) == r_before &&
                __atomic_load_n(&g_aud_gap_bytes, __ATOMIC_ACQUIRE) == 0ULL)
                break;
        }
    }
    if (fd >= 1) {
        s5rv_end_hdr_t ehdr;
        memset(&ehdr, 0, sizeof(ehdr));
        ehdr.magic        = S5RV_END_MAGIC;
        ehdr.frame_count  = seg_frames;
        ehdr.total_bytes  = logical_bytes;
        ehdr.end_ticks    = t_rec_end;
        ehdr.dropped      = dropped;
        ehdr.footer_crc32 = s5rv_crc32(&ehdr, offsetof(s5rv_end_hdr_t, footer_crc32));

        if (aw.io_err == 0) {
            (void)aw_append(&aw, &ehdr, sizeof(ehdr));
            logical_bytes += sizeof(ehdr);
        }
        frc = aw_finish(&aw);
        int crc = kern_broker_file_close(fd);
        if (frc == 0 && crc != 0) frc = crc;
        total_all_bytes += aw.total_written;
    }
    if (frc != 0 && res.stop_reason == 0U) res.stop_reason = 3U;
    /* exFAT has no 4 GiB file limit; FAT32 (cards up to 32 GB) does. */
    bool fat32_stop = res.stop_reason == 3U && split_limit == S5RV_SPLIT_NEVER &&
                      logical_bytes + 8ULL * 1048576ULL >= 0x100000000ULL;
    if (fat32_stop)
        lantern_log_printf("RAWREC: write failed at %llu B, the 4 GiB FAT32 limit: turn SPLIT on for this card\n",
                           (unsigned long long)logical_bytes);

    /* Audio went into S5AU chunks in the clip as it was captured. */
    uint32_t ahits   = __atomic_load_n(&g_aud_cb_hits, __ATOMIC_ACQUIRE);
    uint32_t aover   = __atomic_load_n(&g_aud_overflow, __ATOMIC_ACQUIRE);
    if (audio_started && aover > 0U) {
        lantern_log_printf("RAWREC: audio ring ran over (%u B): %u blocks lost, gaps are marked in the clip\n",
                           (unsigned)aud_cap, (unsigned)aover);
    }
    g_aud_pcm_buf    = NULL;
    g_aud_pcm_cap    = 0U;
    res.audio_cb_hits = ahits;
    res.audio_bytes   = (ad.payload_bytes > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)ad.payload_bytes;
    g_txt_audio_chunks = ad.chunks - seg_audio_chunks0;
    g_txt_audio_4ch    = ad.four_ch ? 1U : 0U;
    if (audio_started) {
        lantern_log_printf("RAWREC: audio %u chunks, %u B PCM (%u.%03u s) in the clip, %u blocks\n",
                           (unsigned)ad.chunks, (unsigned)res.audio_bytes,
                           (unsigned)(ad.next_sample / 48000ULL),
                           (unsigned)((ad.next_sample % 48000ULL) / 48ULL), (unsigned)ahits);
    }

    uint64_t total_ticks = (t_rec_end > t_rec_start) ? (t_rec_end - t_rec_start) : 1ULL;
    uint64_t cap_ticks   = (frames >= 2U && last_frame_ticks > first_frame_ticks)
                               ? (last_frame_ticks - first_frame_ticks) : total_ticks;
    res.frames_recorded = frames;
    res.frames_dropped  = dropped;
    res.duration_ms     = (uint32_t)(total_ticks / S5II_TICKS_PER_MS);
    res.fps_x10         = (frames >= 2U)
                              ? (uint32_t)(((uint64_t)(frames - 1U) * S5II_CNTVCT_HZ * 10ULL) / cap_ticks)
                              : (uint32_t)(((uint64_t)frames * S5II_CNTVCT_HZ * 10ULL) / total_ticks);
    res.avg_enc_us       = frames ? (uint32_t)(sum_enc_us / frames) : 0U;
    res.max_enc_us       = max_enc_us;
    res.sd_mbps_x10      = (uint32_t)((total_all_bytes * 240ULL) / total_ticks);
    res.sd_wait_ms       = (uint32_t)(aw.sd_wait_ticks / S5II_TICKS_PER_MS);
    res.total_bytes      = total_all_bytes;
    res.clip_pct_x10     = last_clip_pct_x10;
    res.segments_written = (uint8_t)(seg_idx + 1U);

    uint64_t seg_ticks = (t_rec_end > t_seg_start) ? (t_rec_end - t_seg_start) : 1ULL;
    write_clip_sidecar_txt(txt_req, res.clip_path, cfg,
                           res.width_px, res.height_lines,
                           seg_frames, dropped,
                           (uint32_t)(seg_ticks / S5II_TICKS_PER_MS), res.fps_x10,
                           sensor_hz_x100, fps_num, fps_den,
                           res.avg_enc_us, res.max_enc_us,
                           aw.total_written, (uint32_t)((aw.total_written * 240ULL) / seg_ticks),
                           res.sd_wait_ms, overruns,
                           last_clip_pct_x10, seg_idx,
                           t_seg_start, seg_first_ticks, t_rec_end, res.stop_reason,
                           res.wav_path, res.audio_bytes, res.audio_cb_hits,
                           res.txt_path, sizeof(res.txt_path));

    snprintf(res.detail, sizeof(res.detail), "%s %uF %u.%ufps %u.%uMB/s S%u -> RAW%03u",
             s5rv_codec_name((s5rv_codec_t)cfg->codec_id),
             (unsigned)res.frames_recorded,
             (unsigned)(res.fps_x10 / 10U), (unsigned)(res.fps_x10 % 10U),
             (unsigned)(res.sd_mbps_x10 / 10U), (unsigned)(res.sd_mbps_x10 % 10U),
             (unsigned)res.segments_written,
             (unsigned)clip_idx);
    if (fat32_stop)
        snprintf(res.detail, sizeof(res.detail), "Stopped at 4 GB (FAT32 card): turn SPLIT on");
    lantern_log_printf("RAWREC: %s (sensor=%u.%02uHz clip=%u.%u%%)\n",
                       res.detail, (unsigned)(sensor_hz_x100 / 100U), (unsigned)(sensor_hz_x100 % 100U),
                       (unsigned)(last_clip_pct_x10 / 10U), (unsigned)(last_clip_pct_x10 % 10U));
    write_take_log(clip_idx);
    kern_log_flush_sd(true);
    if (out) *out = res;
    return frc;
}

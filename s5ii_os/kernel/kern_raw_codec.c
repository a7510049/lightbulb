/*
 * Lumix Lightbulb OS — Pure-Integer ARM64 Bayer RAW Codec & S5RV v1 Helpers
 * (kernel/kern_raw_codec.c)
 *
 * Strictly freestanding, 0 FP/NEON, 0 LSE, -mstrict-align safe.
 * Implements 5 codecs over 16-bit LE SRO0 Bayer input:
 *   0: RAW16      — exact 16-bit LE, row-stride padding stripped
 *   1: RAW12P     — 12-bit tightly packed (px >> 4, 2 px / 3 B)
 *   2: LOSSLESS12 — bit-exact 12-bit (px >> 4) + Block-16 same-color DPCM
 *   3: LOG8_DPCM  — 12->8-bit PWL shot-noise Log-RAW + Block-16 DPCM (V30 24p)
 *   4: LOG9_DPCM  — 12->9-bit PWL shot-noise Log-RAW + Block-16 DPCM (1:1 shadows)
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include "lantern_raw.h"
#include "s5raw2_codec.h"
#ifndef LANTERN_HOST_TEST
extern void kern_raw_keepalive_tick(void);
#endif

/* 4 KiB L1-resident LUTs initialized once by s5rv_codec_init() */
static uint8_t  g_lut_12to8[4096];
static uint16_t g_lut_8to12[256];
static uint8_t  g_lut_12to7[4096];
static uint16_t g_lut_7to12[128];
static uint8_t  g_lut_12to6[4096];
static uint16_t g_lut_6to12[64];
static uint16_t g_lut_12to9[4096];
static uint16_t g_lut_9to12[512];
static uint32_t g_crc_tbl[256];
static bool     g_codec_inited = false;

typedef struct {
    uint16_t end_excl;
    uint8_t  shift;
} pwl_seg_t;

static const pwl_seg_t k_pwl8_segs[5] = {
    {   64U, 1U }, /* 32 codes, step 2  (<= 1 sigma dark noise) */
    {  192U, 2U }, /* 32 codes, step 4  */
    {  448U, 3U }, /* 32 codes, step 8  */
    { 1472U, 4U }, /* 64 codes, step 16 */
    { 4096U, 5U }, /* 82 codes, step 32 -> 242 codes total */
};

static const pwl_seg_t k_pwl7_segs[5] = {
    {   64U, 2U }, /* 16 codes, step 4   (5:1 Cinema Lossy HQ) */
    {  256U, 3U }, /* 24 codes, step 8   */
    {  512U, 4U }, /* 16 codes, step 16  */
    { 1536U, 5U }, /* 32 codes, step 32  */
    { 4096U, 6U }, /* 40 codes, step 64  -> 128 codes exact */
};

static const pwl_seg_t k_pwl6_segs[5] = {
    {   64U, 3U }, /*  8 codes, step 8   (6:1 Compact Lossy) */
    {  256U, 4U }, /* 12 codes, step 16  */
    {  512U, 5U }, /*  8 codes, step 32  */
    { 1536U, 6U }, /* 16 codes, step 64  */
    { 4096U, 7U }, /* 20 codes, step 128 -> 64 codes exact */
};

static const pwl_seg_t k_pwl9_segs[5] = {
    {   64U, 0U }, /*  64 codes, step 1  (1:1 bit-exact shadows!) */
    {  192U, 1U }, /*  64 codes, step 2  */
    {  448U, 2U }, /*  64 codes, step 4  */
    {  960U, 3U }, /*  64 codes, step 8  */
    { 4096U, 4U }, /* 196 codes, step 16 -> 452 codes total */
};

static void build_pwl_u8(const pwl_seg_t segs[5], uint8_t *enc, uint16_t *dec, uint32_t dec_cap)
{
    uint32_t code = 0, pos = 0;
    memset(dec, 0, dec_cap * sizeof(uint16_t));
    for (size_t s = 0; s < 5U; s++) {
        uint32_t end  = segs[s].end_excl;
        uint32_t sh   = segs[s].shift;
        uint32_t step = 1U << sh;
        for (uint32_t v = pos; v < end; v++) {
            enc[v] = (uint8_t)(code + ((v - pos) >> sh));
        }
        uint32_t n = (end - pos) >> sh;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t rec = pos + i * step + (step > 1U ? (step >> 1) : 0U);
            if (rec > 4095U) rec = 4095U;
            dec[code + i] = (uint16_t)rec;
        }
        code += n;
        pos = end;
    }
    for (uint32_t i = code; i < dec_cap; i++) dec[i] = 4095U;
}

void s5rv_codec_init(void)
{
    if (g_codec_inited) return;

    /* Standard CRC-32/ISO-HDLC lookup table (256 entries = 1 KiB) */
    for (uint32_t i = 0; i < 256U; i++) {
        uint32_t c = i;
        for (int b = 0; b < 8; b++) {
            uint32_t mask = -(c & 1U);
            c = (c >> 1) ^ (0xEDB88320U & mask);
        }
        g_crc_tbl[i] = c;
    }

    build_pwl_u8(k_pwl8_segs, g_lut_12to8, g_lut_8to12, 256U);
    build_pwl_u8(k_pwl7_segs, g_lut_12to7, g_lut_7to12, 128U);
    build_pwl_u8(k_pwl6_segs, g_lut_12to6, g_lut_6to12,  64U);

    /* Build 12->9 and 9->12 PWL tables */
    uint32_t code = 0;
    uint32_t pos  = 0;
    memset(g_lut_9to12, 0, sizeof(g_lut_9to12));
    for (size_t s = 0; s < 5U; s++) {
        uint32_t end = k_pwl9_segs[s].end_excl;
        uint32_t sh  = k_pwl9_segs[s].shift;
        uint32_t step = 1U << sh;
        for (uint32_t v = pos; v < end; v++) {
            g_lut_12to9[v] = (uint16_t)(code + ((v - pos) >> sh));
        }
        uint32_t n = (end - pos) >> sh;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t rec = pos + i * step + (step > 1U ? (step >> 1) : 0U);
            if (rec > 4095U) rec = 4095U;
            g_lut_9to12[code + i] = (uint16_t)rec;
        }
        code += n;
        pos = end;
    }
    for (uint32_t i = code; i < 512U; i++) g_lut_9to12[i] = 4095U;

    s5r2_codec_init();
    g_codec_inited = true;
}

uint32_t s5rv_crc32(const void *data, size_t len)
{
    if (!g_codec_inited) s5rv_codec_init();
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc = g_crc_tbl[(crc ^ p[i]) & 0xFFU] ^ (crc >> 8);
    }
    return ~crc;
}

const char *s5rv_codec_name(s5rv_codec_t codec)
{
    switch (codec) {
        case S5RV_CODEC_RAW16:      return "RAW16";
        case S5RV_CODEC_RAW12P:     return "RAW12P";
        case S5RV_CODEC_LOSSLESS12: return "LOSSLESS12";
        case S5RV_CODEC_LOG8_DPCM:  return "LOG8_DPCM";
        case S5RV_CODEC_LOG9_DPCM:  return "LOG9_DPCM";
        case S5RV_CODEC_LOG8_RAW:   return "LOG8_RAW";
        case S5RV_CODEC_HW12P:      return "HW12P";
        case S5RV_CODEC_LOG7_DPCM:  return "LOG7_DPCM";
        case S5RV_CODEC_LOG6_DPCM:  return "LOG6_DPCM";
        case S5RV_CODEC_LOSSLESS10: return "LOSSLESS10";
        case S5RV_CODEC_S5R2_LL12:  return "S5R2_LL12";
        case S5RV_CODEC_S5R2_HQ:    return "S5R2_HQ";
        case S5RV_CODEC_S5R2_STD:   return "S5R2_STD";
        case S5RV_CODEC_S5R2_CMP:   return "S5R2_CMP";
        case S5RV_CODEC_S5R2_V30:   return "S5R2_V30";
        default:                    return "UNKNOWN";
    }
}

const char *s5rv_crop_name(s5rv_crop_t crop)
{
    switch (crop) {
        case S5RV_CROP_FULL:  return "FULL";
        case S5RV_CROP_16_9:  return "16:9";
        case S5RV_CROP_239:   return "2.39:1";
        case S5RV_CROP_1080P: return "1080P";
        default:              return "FULL";
    }
}

const char *s5rv_rec_mode_name(s5rv_rec_mode_t mode)
{
    switch (mode) {
        case S5RV_REC_STREAM: return "STREAM";
        case S5RV_REC_BURST:  return "BURST";
        default:              return "STREAM";
    }
}

static bool valid_dims(uint32_t width, uint32_t height)
{
    return (width >= 16U && height >= 2U && (width & 1U) == 0U && (height & 1U) == 0U &&
            width <= 8192U && height <= 8192U);
}

size_t s5rv_codec_bound(s5rv_codec_t codec, uint32_t width, uint32_t height)
{
    if (!valid_dims(width, height)) return 0;
    size_t w = width, h = height;
    size_t nb = (w + 15U) / 16U;
    size_t hb = (nb + 1U) / 2U;
    switch (codec) {
        case S5RV_CODEC_RAW16:
            return w * h * 2U;
        case S5RV_CODEC_RAW12P:
        case S5RV_CODEC_HW12P:
            return (w * h * 3U) / 2U;
        case S5RV_CODEC_LOSSLESS12:
            return h * (hb + ((w * 12U + 7U) / 8U) + 4U);
        case S5RV_CODEC_LOG8_DPCM:
            return h * (hb + w + 4U);
        case S5RV_CODEC_LOG7_DPCM:
            return h * (hb + ((w * 7U + 7U) / 8U) + 4U);
        case S5RV_CODEC_LOG6_DPCM:
            return h * (hb + ((w * 6U + 7U) / 8U) + 4U);
        case S5RV_CODEC_LOG9_DPCM:
            return h * (hb + ((w * 9U + 7U) / 8U) + 4U);
        case S5RV_CODEC_LOG8_RAW:
            return w * h;
        case S5RV_CODEC_LOSSLESS10:
        case S5RV_CODEC_S5R2_LL12:
        case S5RV_CODEC_S5R2_HQ:
        case S5RV_CODEC_S5R2_STD:
        case S5RV_CODEC_S5R2_CMP:
        case S5RV_CODEC_S5R2_V30:
            return s5r2_codec_bound(codec, width, height);
        default:
            return 0;
    }
}

/* ---------- Byte-safe 64-bit accumulator bit writer (-mstrict-align safe) ---------- */
typedef struct {
    uint8_t *dst;
    size_t   pos;
    size_t   cap;
    uint64_t acc;
    uint32_t nbits;
    bool     overflow;
} bw_t;

static inline void bw_put(bw_t *b, uint32_t val, uint32_t k)
{
    b->acc |= ((uint64_t)val << b->nbits);
    b->nbits += k;
    if (b->nbits >= 32U) {
        if (b->pos + 4U > b->cap) {
            b->overflow = true;
            b->nbits -= 32U;
            b->acc >>= 32;
            return;
        }
        uint32_t w = (uint32_t)b->acc;
        uint8_t *p = b->dst + b->pos;
        p[0] = (uint8_t)(w);
        p[1] = (uint8_t)(w >> 8);
        p[2] = (uint8_t)(w >> 16);
        p[3] = (uint8_t)(w >> 24);
        b->pos   += 4U;
        b->acc  >>= 32;
        b->nbits -= 32U;
    }
}

static inline void bw_flush_row(bw_t *b)
{
    while (b->nbits >= 8U) {
        if (b->pos >= b->cap) { b->overflow = true; b->nbits = 0; b->acc = 0; return; }
        b->dst[b->pos++] = (uint8_t)(b->acc & 0xFFU);
        b->acc >>= 8;
        b->nbits -= 8U;
    }
    if (b->nbits > 0U) {
        if (b->pos >= b->cap) { b->overflow = true; b->nbits = 0; b->acc = 0; return; }
        b->dst[b->pos++] = (uint8_t)(b->acc & 0xFFU);
        b->acc   = 0;
        b->nbits = 0;
    }
}

/* ---------- Byte-safe 64-bit accumulator bit reader ---------- */
typedef struct {
    const uint8_t *src;
    size_t         pos;
    size_t         len;
    uint64_t       acc;
    uint32_t       nbits;
} br_t;

static inline bool br_get(br_t *r, uint32_t k, uint32_t *out)
{
    if (k == 0U) { *out = 0U; return true; }
    while (r->nbits < k) {
        if (r->pos >= r->len) return false;
        r->acc |= ((uint64_t)r->src[r->pos++] << r->nbits);
        r->nbits += 8U;
    }
    *out = (uint32_t)(r->acc & ((1ULL << k) - 1ULL));
    r->acc   >>= k;
    r->nbits -= k;
    return true;
}

static inline void br_align_row(br_t *r)
{
    uint32_t drop = r->nbits & 7U;
    r->acc   >>= drop;
    r->nbits -= drop;
    /* Rewind any whole prefetched bytes not consumed by this row */
    size_t back = r->nbits >> 3;
    r->pos  -= back;
    r->acc   = 0;
    r->nbits = 0;
}

#define BW_PUT_FAST(val, k) do { \
    acc |= ((uint64_t)(val) << nbits); \
    nbits += (k); \
    if (nbits >= 32U) { \
        uint32_t _w = (uint32_t)acc; \
        dst[0] = (uint8_t)(_w); \
        dst[1] = (uint8_t)(_w >> 8); \
        dst[2] = (uint8_t)(_w >> 16); \
        dst[3] = (uint8_t)(_w >> 24); \
        dst += 4; \
        acc >>= 32; \
        nbits -= 32U; \
    } \
} while (0)

static uint32_t dpcm_bits_for_codec(s5rv_codec_t codec)
{
    switch (codec) {
        case S5RV_CODEC_LOG6_DPCM: return 6U;
        case S5RV_CODEC_LOG7_DPCM: return 7U;
        case S5RV_CODEC_LOG8_DPCM: return 8U;
        case S5RV_CODEC_LOG9_DPCM: return 9U;
        default:                   return 12U;
    }
}

/* Rows [y0, y1) of a frame. Every row is self-contained (byte-aligned, own block header),
 * so bands encoded separately and concatenated in row order equal a one-pass encode.
 * xblk (S5RV_FLAG_DPCM_XBLK): the first two pixels of a block are predicted from the last two
 * of the previous block instead of being stored as literals (~25% smaller). keepalive: only the
 * recorder's own task may tick the display keepalive (worker cores must not). */
static size_t encode_block16(s5rv_codec_t codec, bool xblk,
                             const uint16_t *src_u16, uint32_t width, uint32_t y0, uint32_t y1,
                             uint32_t row_stride_bytes,
                             uint8_t *out, size_t out_cap,
                             s5rv_exposure_stats_t *stats_out, bool keepalive)
{
    uint32_t bits = dpcm_bits_for_codec(codec);
    uint32_t nb = (width + 15U) / 16U;
    uint32_t hb = (nb + 1U) / 2U;
    size_t row_max = hb + ((size_t)width * bits + 7U) / 8U + 8U;
    size_t pos = 0;
    const uint8_t *lut8 = (codec == S5RV_CODEC_LOG8_DPCM) ? g_lut_12to8 :
                          ((codec == S5RV_CODEC_LOG7_DPCM) ? g_lut_12to7 :
                          ((codec == S5RV_CODEC_LOG6_DPCM) ? g_lut_12to6 : NULL));
    const uint16_t *lut9 = g_lut_12to9;
    const uint8_t  *hlut = g_lut_12to6; /* perceptual 6-bit -> 16-bin (>>2) exposure histogram */

    uint32_t s_hist[16];
    uint32_t s_samples = 0U, s_clipped = 0U, s_peak = 0U;
    if (stats_out) memset(s_hist, 0, sizeof(s_hist));

    (void)keepalive;
    const uint32_t mid = 1U << (bits - 1U);
    for (uint32_t y = y0; y < y1; y++) {
#ifndef LANTERN_HOST_TEST
        if (keepalive && (y & 127U) == 127U) kern_raw_keepalive_tick();
#endif
        if (pos + row_max > out_cap) return 0;
        uint32_t pv0 = mid, pv1 = mid;  /* xblk: last two codes of the previous block */
        uint8_t *hdr = out + pos;
        uint8_t *dst = hdr + hb;
        uint64_t acc = 0ULL;
        uint32_t nbits = 0U;
        uint8_t  hpair = 0U;

        const uint16_t *row = (const uint16_t *)((const uint8_t *)src_u16 + (size_t)y * row_stride_bytes);
        bool row_aligned8 = (((uintptr_t)row & 7U) == 0U);
        /* Rows 4n and 4n+1: the brighter of the block's first two pixels, so all four CFA
         * colours are seen (R/G on even rows, G/B on odd rows). */
        bool do_sample = (stats_out != NULL) && ((y & 3U) <= 1U);
        uint32_t full_b = width >> 4;

        /* Ultra-fast specialized loop for full 16-pixel blocks:
         * 4x 64-bit DDR loads, fused LUT+DPCM, zero-memset paired hdr store,
         * in-register true-RAW histogram sampling, and branch-free 2-group pack! */
        for (uint32_t b = 0; b < full_b; b++) {
            const uint16_t *rp = row + (b << 4);
            __builtin_prefetch(rp + 64, 0, 0);

            uint32_t v[16];
            uint32_t sp12 = 0U;
            if (lut8) {
                if (row_aligned8) {
                    const uint64_t *rp64 = (const uint64_t *)rp;
                    uint64_t w0 = rp64[0], w1 = rp64[1], w2 = rp64[2], w3 = rp64[3];
                    sp12  = (uint32_t)((w0 >> 4) & 0xFFFU);
                    v[0]  = lut8[sp12];
                    v[1]  = lut8[(w0 >> 20) & 0xFFFU];
                    v[2]  = lut8[(w0 >> 36) & 0xFFFU];
                    v[3]  = lut8[(w0 >> 52) & 0xFFFU];
                    v[4]  = lut8[(w1 >>  4) & 0xFFFU];
                    v[5]  = lut8[(w1 >> 20) & 0xFFFU];
                    v[6]  = lut8[(w1 >> 36) & 0xFFFU];
                    v[7]  = lut8[(w1 >> 52) & 0xFFFU];
                    v[8]  = lut8[(w2 >>  4) & 0xFFFU];
                    v[9]  = lut8[(w2 >> 20) & 0xFFFU];
                    v[10] = lut8[(w2 >> 36) & 0xFFFU];
                    v[11] = lut8[(w2 >> 52) & 0xFFFU];
                    v[12] = lut8[(w3 >>  4) & 0xFFFU];
                    v[13] = lut8[(w3 >> 20) & 0xFFFU];
                    v[14] = lut8[(w3 >> 36) & 0xFFFU];
                    v[15] = lut8[(w3 >> 52) & 0xFFFU];
                } else {
                    sp12 = (uint32_t)(rp[0] >> 4);
                    for (uint32_t i = 0; i < 16U; i += 4U) {
                        v[i + 0U] = lut8[rp[i + 0U] >> 4];
                        v[i + 1U] = lut8[rp[i + 1U] >> 4];
                        v[i + 2U] = lut8[rp[i + 2U] >> 4];
                        v[i + 3U] = lut8[rp[i + 3U] >> 4];
                    }
                }
            } else if (codec == S5RV_CODEC_LOG9_DPCM) {
                sp12 = (uint32_t)(rp[0] >> 4);
                for (uint32_t i = 0; i < 16U; i += 4U) {
                    v[i + 0U] = lut9[rp[i + 0U] >> 4];
                    v[i + 1U] = lut9[rp[i + 1U] >> 4];
                    v[i + 2U] = lut9[rp[i + 2U] >> 4];
                    v[i + 3U] = lut9[rp[i + 3U] >> 4];
                }
            } else {
                sp12 = (uint32_t)(rp[0] >> 4);
                for (uint32_t i = 0; i < 16U; i += 4U) {
                    v[i + 0U] = (uint32_t)(rp[i + 0U] >> 4);
                    v[i + 1U] = (uint32_t)(rp[i + 1U] >> 4);
                    v[i + 2U] = (uint32_t)(rp[i + 2U] >> 4);
                    v[i + 3U] = (uint32_t)(rp[i + 3U] >> 4);
                }
            }

            if (do_sample) {
                uint32_t sp2 = (uint32_t)(rp[1] >> 4);
                if (sp2 > sp12) sp12 = sp2;
                s_hist[hlut[sp12] >> 2]++;
                s_samples++;
                if (sp12 >= S5RV_CLIP_12B) s_clipped++;
                if (sp12 > s_peak) s_peak = sp12;
            }

            uint32_t zz[16];
            uint32_t mask = 0U;
            uint8_t nib;
            if (xblk) {
                int32_t d0 = (int32_t)v[0] - (int32_t)pv0;
                int32_t d1 = (int32_t)v[1] - (int32_t)pv1;
                zz[0] = (((uint32_t)d0 << 1) ^ (uint32_t)(d0 >> 31));
                zz[1] = (((uint32_t)d1 << 1) ^ (uint32_t)(d1 >> 31));
                mask = zz[0] | zz[1];
            }
            for (uint32_t i = 2U; i < 16U; i++) {
                int32_t d = (int32_t)v[i] - (int32_t)v[i - 2U];
                uint32_t u = (((uint32_t)d << 1) ^ (uint32_t)(d >> 31));
                zz[i] = u;
                mask |= u;
            }

            uint32_t k = mask ? (32U - (uint32_t)__builtin_clz(mask)) : 0U;
            if (xblk) {
                pv0 = v[14];
                pv1 = v[15];
                if (k < bits && k < 15U) {
                    nib = (uint8_t)k;
                    if (k == 0U) {
                        /* flat block: header only */
                    } else if (k <= 4U) {
                        /* 2 groups of 8: 8*k <= 32 bits; nbits <= 31 -> <= 63 bits */
                        uint32_t k2 = k + k, k3 = k2 + k, k4 = k2 + k2, k5 = k4 + k, k6 = k3 + k3, k7 = k6 + k;
                        uint64_t lo = (uint64_t)zz[0]
                                    | ((uint64_t)zz[1] << k)
                                    | ((uint64_t)zz[2] << k2)
                                    | ((uint64_t)zz[3] << k3)
                                    | ((uint64_t)zz[4] << k4)
                                    | ((uint64_t)zz[5] << k5)
                                    | ((uint64_t)zz[6] << k6)
                                    | ((uint64_t)zz[7] << k7);
                        BW_PUT_FAST(lo, k7 + k);
                        uint64_t hi = (uint64_t)zz[8]
                                    | ((uint64_t)zz[9] << k)
                                    | ((uint64_t)zz[10] << k2)
                                    | ((uint64_t)zz[11] << k3)
                                    | ((uint64_t)zz[12] << k4)
                                    | ((uint64_t)zz[13] << k5)
                                    | ((uint64_t)zz[14] << k6)
                                    | ((uint64_t)zz[15] << k7);
                        BW_PUT_FAST(hi, k7 + k);
                    } else {
                        for (uint32_t i = 0U; i < 16U; i++) BW_PUT_FAST(zz[i], k);
                    }
                } else {
                    nib = 0x0FU;
                    for (uint32_t i = 0; i < 16U; i += 2U) {
                        BW_PUT_FAST((uint64_t)v[i] | ((uint64_t)v[i + 1U] << bits), 2U * bits);
                    }
                }
            } else if (k < bits && k < 15U) {
                nib = (uint8_t)k;
                /* Emit both literals in one shot (2*bits <= 24, nbits <= 31 -> <= 55 < 64) */
                BW_PUT_FAST((uint64_t)v[0] | ((uint64_t)v[1] << bits), 2U * bits);
                if (k == 0U) {
                    /* nothing to emit */
                } else if (k <= 4U) {
                    /* Branch-free 2-group pack (94-99% of blocks in LOG6/7/8!):
                     * 7*k <= 28 bits; nbits <= 31 -> max 59 bits (< 64) guaranteed! */
                    uint32_t k2 = k + k, k3 = k2 + k, k4 = k2 + k2, k5 = k4 + k, k6 = k3 + k3;
                    uint64_t lo = (uint64_t)zz[2]
                                | ((uint64_t)zz[3] << k)
                                | ((uint64_t)zz[4] << k2)
                                | ((uint64_t)zz[5] << k3)
                                | ((uint64_t)zz[6] << k4)
                                | ((uint64_t)zz[7] << k5)
                                | ((uint64_t)zz[8] << k6);
                    BW_PUT_FAST(lo, k6 + k);
                    uint64_t hi = (uint64_t)zz[9]
                                | ((uint64_t)zz[10] << k)
                                | ((uint64_t)zz[11] << k2)
                                | ((uint64_t)zz[12] << k3)
                                | ((uint64_t)zz[13] << k4)
                                | ((uint64_t)zz[14] << k5)
                                | ((uint64_t)zz[15] << k6);
                    BW_PUT_FAST(hi, k6 + k);
                } else {
                    for (uint32_t i = 2U; i < 16U; i++) {
                        BW_PUT_FAST(zz[i], k);
                    }
                }
            } else {
                nib = 0x0FU;
                for (uint32_t i = 0; i < 16U; i += 2U) {
                    BW_PUT_FAST((uint64_t)v[i] | ((uint64_t)v[i + 1U] << bits), 2U * bits);
                }
            }
            if ((b & 1U) == 0U) {
                hpair = nib;
            } else {
                hdr[b >> 1] = (uint8_t)(hpair | (uint8_t)(nib << 4));
            }
        }

        /* Optional tail block (< 16 pixels, even width) */
        if (nb > full_b) {
            uint32_t b  = full_b;
            uint32_t x0 = b << 4;
            uint32_t z  = width - x0;
            uint32_t v[16], zz[16];
            if (lut8) {
                for (uint32_t i = 0; i < z; i++) v[i] = lut8[row[x0 + i] >> 4];
            } else if (codec == S5RV_CODEC_LOG9_DPCM) {
                for (uint32_t i = 0; i < z; i++) v[i] = lut9[row[x0 + i] >> 4];
            } else {
                for (uint32_t i = 0; i < z; i++) v[i] = (uint32_t)(row[x0 + i] >> 4);
            }
            uint32_t mask = 0U;
            uint32_t r0 = 2U;
            if (xblk) {
                int32_t d0 = (int32_t)v[0] - (int32_t)pv0;
                int32_t d1 = (int32_t)v[1] - (int32_t)pv1;
                zz[0] = (((uint32_t)d0 << 1) ^ (uint32_t)(d0 >> 31));
                zz[1] = (((uint32_t)d1 << 1) ^ (uint32_t)(d1 >> 31));
                mask = zz[0] | zz[1];
                r0 = 0U;
            }
            for (uint32_t i = 2U; i < z; i++) {
                int32_t d = (int32_t)v[i] - (int32_t)v[i - 2U];
                uint32_t u = (((uint32_t)d << 1) ^ (uint32_t)(d >> 31));
                zz[i] = u;
                mask |= u;
            }
            uint32_t k = mask ? (32U - (uint32_t)__builtin_clz(mask)) : 0U;
            uint32_t cb_bits = (xblk ? 0U : 2U * bits) + (z - r0) * k;
            uint32_t rb_bits = z * bits;
            uint8_t nib;
            if (k < 15U && cb_bits < rb_bits) {
                nib = (uint8_t)k;
                if (!xblk) {
                    BW_PUT_FAST(v[0], bits);
                    BW_PUT_FAST(v[1], bits);
                }
                if (k > 0U) {
                    for (uint32_t i = r0; i < z; i++) BW_PUT_FAST(zz[i], k);
                }
            } else {
                nib = 0x0FU;
                for (uint32_t i = 0; i < z; i++) BW_PUT_FAST(v[i], bits);
            }
            if ((b & 1U) == 0U) {
                hdr[b >> 1] = nib;
            } else {
                hdr[b >> 1] = (uint8_t)(hpair | (uint8_t)(nib << 4));
            }
        } else if ((full_b & 1U) != 0U) {
            hdr[full_b >> 1] = hpair;
        }

        while (nbits >= 8U) {
            *dst++ = (uint8_t)(acc & 0xFFU);
            acc >>= 8;
            nbits -= 8U;
        }
        if (nbits > 0U) {
            *dst++ = (uint8_t)(acc & 0xFFU);
        }
        pos = (size_t)(dst - out);
    }

    if (stats_out) {
        memcpy(stats_out->hist16, s_hist, sizeof(s_hist));
        stats_out->sample_count  = s_samples;
        stats_out->clipped_count = s_clipped;
        stats_out->peak_12b      = (uint16_t)s_peak;
        stats_out->clip_pct_x10  = s_samples ? (uint16_t)(((uint64_t)s_clipped * 1000ULL) / s_samples) : 0U;
    }
    return pos;
}
#undef BW_PUT_FAST

static int decode_block16(s5rv_codec_t codec, bool xblk,
                          const uint8_t *in, size_t in_len,
                          uint16_t *dst_u16, uint32_t width, uint32_t height)
{
    uint32_t bits = dpcm_bits_for_codec(codec);
    uint32_t max_code = (1U << bits) - 1U;
    uint32_t nb = (width + 15U) / 16U;
    uint32_t hb = (nb + 1U) / 2U;
    size_t pos = 0;

    for (uint32_t y = 0; y < height; y++) {
        if (pos + hb > in_len) return -2;
        const uint8_t *hdr = in + pos;
        pos += hb;

        br_t br = { in, pos, in_len, 0ULL, 0U };
        uint16_t *row = dst_u16 + (size_t)y * width;
        uint32_t pv0 = 1U << (bits - 1U), pv1 = pv0;

        for (uint32_t b = 0; b < nb; b++) {
            uint32_t x0 = b * 16U;
            uint32_t z  = width - x0;
            if (z > 16U) z = 16U;

            uint32_t h = (b & 1U) ? ((uint32_t)hdr[b >> 1] >> 4) : ((uint32_t)hdr[b >> 1] & 0x0FU);
            uint32_t v[16];

            if (h == 15U) {
                for (uint32_t i = 0; i < z; i++) {
                    if (!br_get(&br, bits, &v[i])) return -3;
                }
            } else {
                if (h > bits + 1U) return -4;
                uint32_t i0 = 0U;
                if (!xblk) {
                    if (!br_get(&br, bits, &v[0])) return -3;
                    if (!br_get(&br, bits, &v[1])) return -3;
                    i0 = 2U;
                }
                for (uint32_t i = i0; i < z; i++) {
                    uint32_t u = 0;
                    if (!br_get(&br, h, &u)) return -3;
                    int32_t d = (int32_t)((u >> 1) ^ (uint32_t)(-(int32_t)(u & 1U)));
                    int32_t pred = (i >= 2U) ? (int32_t)v[i - 2U] : (int32_t)(i == 0U ? pv0 : pv1);
                    int32_t s = pred + d;
                    if (s < 0 || (uint32_t)s > max_code) return -5;
                    v[i] = (uint32_t)s;
                }
            }
            if (z >= 2U) {
                pv0 = v[z - 2U];
                pv1 = v[z - 1U];
            }

            if (codec == S5RV_CODEC_LOG8_DPCM) {
                for (uint32_t i = 0; i < z; i++) row[x0 + i] = (uint16_t)(g_lut_8to12[v[i] & 0xFFU] << 4);
            } else if (codec == S5RV_CODEC_LOG7_DPCM) {
                for (uint32_t i = 0; i < z; i++) row[x0 + i] = (uint16_t)(g_lut_7to12[v[i] & 0x7FU] << 4);
            } else if (codec == S5RV_CODEC_LOG6_DPCM) {
                for (uint32_t i = 0; i < z; i++) row[x0 + i] = (uint16_t)(g_lut_6to12[v[i] & 0x3FU] << 4);
            } else if (codec == S5RV_CODEC_LOG9_DPCM) {
                for (uint32_t i = 0; i < z; i++) row[x0 + i] = (uint16_t)(g_lut_9to12[v[i] & 0x1FFU] << 4);
            } else {
                for (uint32_t i = 0; i < z; i++) row[x0 + i] = (uint16_t)(v[i] << 4);
            }
        }
        br_align_row(&br);
        pos = br.pos;
    }
    return (pos == in_len) ? 0 : -6;
}

static void sample_stats_u16(const uint16_t *src_u16, uint32_t width, uint32_t height,
                             uint32_t row_stride_bytes, s5rv_exposure_stats_t *st)
{
    memset(st, 0, sizeof(*st));
    const uint8_t *hlut = g_lut_12to6;
    uint32_t samples = 0U, clipped = 0U, peak = 0U;
    for (uint32_t y = 0; y < height; y += 4U) {
        const uint16_t *row = (const uint16_t *)((const uint8_t *)src_u16 + (size_t)y * row_stride_bytes);
        for (uint32_t x = 0; x < width; x += 16U) {
            uint32_t p12 = (uint32_t)(row[x] >> 4);
            st->hist16[hlut[p12] >> 2]++;
            samples++;
            if (p12 >= S5RV_CLIP_12B) clipped++;
            if (p12 > peak) peak = p12;
        }
    }
    st->sample_count  = samples;
    st->clipped_count = clipped;
    st->peak_12b      = (uint16_t)peak;
    st->clip_pct_x10  = samples ? (uint16_t)(((uint64_t)clipped * 1000ULL) / samples) : 0U;
}

static void sample_stats_hw12p(const uint8_t *src, uint32_t width, uint32_t height,
                               uint32_t row_stride_bytes, s5rv_exposure_stats_t *st)
{
    memset(st, 0, sizeof(*st));
    const uint8_t *hlut = g_lut_12to6;
    uint32_t samples = 0U, clipped = 0U, peak = 0U;
    for (uint32_t y = 0; y < height; y += 4U) {
        const uint8_t *row = src + (size_t)y * row_stride_bytes;
        for (uint32_t x = 0; x < width; x += 16U) {
            const uint8_t *p = row + (x >> 1) * 3U;
            uint32_t p12 = (uint32_t)p[0] | (((uint32_t)p[1] & 0x0FU) << 8);
            st->hist16[hlut[p12] >> 2]++;
            samples++;
            if (p12 >= S5RV_CLIP_12B) clipped++;
            if (p12 > peak) peak = p12;
        }
    }
    st->sample_count  = samples;
    st->clipped_count = clipped;
    st->peak_12b      = (uint16_t)peak;
    st->clip_pct_x10  = samples ? (uint16_t)(((uint64_t)clipped * 1000ULL) / samples) : 0U;
}

size_t s5rv_codec_encode_ex(s5rv_codec_t codec,
                            const uint16_t *src_u16, uint32_t width, uint32_t height,
                            uint32_t row_stride_bytes,
                            uint8_t *out, size_t out_cap,
                            s5rv_exposure_stats_t *stats_out)
{
    if (!g_codec_inited) s5rv_codec_init();
    if (!src_u16 || !out || !valid_dims(width, height)) return 0;

    if (codec == S5RV_CODEC_HW12P) {
        /* Source is ALREADY hardware 12-bit packed from SRO0_P2M (P2MCTL=0x200, PBSFT=4)!
         * Only strip 64-byte alignment padding at end of each row (~0.5 ms CPU!). */
        size_t row_bytes = ((size_t)width * 3U) / 2U;
        if (row_stride_bytes < row_bytes) return 0;
        size_t need = row_bytes * (size_t)height;
        if (out_cap < need) return 0;
        if (stats_out) sample_stats_hw12p((const uint8_t *)src_u16, width, height, row_stride_bytes, stats_out);
        if (row_stride_bytes == row_bytes) {
            memcpy(out, src_u16, need);
        } else {
            for (uint32_t y = 0; y < height; y++) {
                const uint8_t *srow = (const uint8_t *)src_u16 + (size_t)y * row_stride_bytes;
                memcpy(out + (size_t)y * row_bytes, srow, row_bytes);
            }
        }
        return need;
    }

    if (row_stride_bytes < width * 2U) return 0;

    if (codec == S5RV_CODEC_LOG8_RAW) {
        /* Ultra-fast 12->8-bit PWL Log-RAW (NO DPCM, 4 pixels per 64-bit load!) */
        size_t need = (size_t)width * (size_t)height;
        if (out_cap < need) return 0;
        if (stats_out) sample_stats_u16(src_u16, width, height, row_stride_bytes, stats_out);
        const uint8_t *lut = g_lut_12to8;
        uint8_t *dst = out;
        for (uint32_t y = 0; y < height; y++) {
            const uint16_t *row = (const uint16_t *)((const uint8_t *)src_u16 + (size_t)y * row_stride_bytes);
            uint32_t x = 0;
            if (((uintptr_t)row & 7U) == 0U) {
                for (; x + 4U <= width; x += 4U) {
                    __builtin_prefetch(row + x + 64, 0, 0);
                    uint64_t w = *(const uint64_t *)(row + x);
                    dst[0] = lut[(w >>  4) & 0xFFFU];
                    dst[1] = lut[(w >> 20) & 0xFFFU];
                    dst[2] = lut[(w >> 36) & 0xFFFU];
                    dst[3] = lut[(w >> 52) & 0xFFFU];
                    dst += 4U;
                }
            } else {
                for (; x + 4U <= width; x += 4U) {
                    dst[0] = lut[row[x + 0U] >> 4];
                    dst[1] = lut[row[x + 1U] >> 4];
                    dst[2] = lut[row[x + 2U] >> 4];
                    dst[3] = lut[row[x + 3U] >> 4];
                    dst += 4U;
                }
            }
            for (; x < width; x++) {
                *dst++ = lut[row[x] >> 4];
            }
        }
        return need;
    }

    if (codec == S5RV_CODEC_RAW16) {
        size_t row_bytes = (size_t)width * 2U;
        size_t need = row_bytes * (size_t)height;
        if (out_cap < need) return 0;
        if (stats_out) sample_stats_u16(src_u16, width, height, row_stride_bytes, stats_out);
        for (uint32_t y = 0; y < height; y++) {
            const uint8_t *srow = (const uint8_t *)src_u16 + (size_t)y * row_stride_bytes;
            memcpy(out + (size_t)y * row_bytes, srow, row_bytes);
        }
        return need;
    }

    if (codec == S5RV_CODEC_RAW12P) {
        size_t need = ((size_t)width * (size_t)height * 3U) / 2U;
        if (out_cap < need) return 0;
        if (stats_out) sample_stats_u16(src_u16, width, height, row_stride_bytes, stats_out);
        uint8_t *dst = out;
        for (uint32_t y = 0; y < height; y++) {
            const uint16_t *row = (const uint16_t *)((const uint8_t *)src_u16 + (size_t)y * row_stride_bytes);
            for (uint32_t x = 0; x < width; x += 2U) {
                uint32_t a = (uint32_t)(row[x] >> 4);
                uint32_t c = (uint32_t)(row[x + 1U] >> 4);
                dst[0] = (uint8_t)(a & 0xFFU);
                dst[1] = (uint8_t)(((a >> 8) & 0x0FU) | ((c & 0x0FU) << 4));
                dst[2] = (uint8_t)((c >> 4) & 0xFFU);
                dst += 3U;
            }
        }
        return need;
    }

    if (codec == S5RV_CODEC_LOSSLESS12 ||
        codec == S5RV_CODEC_LOG8_DPCM ||
        codec == S5RV_CODEC_LOG9_DPCM ||
        codec == S5RV_CODEC_LOG7_DPCM ||
        codec == S5RV_CODEC_LOG6_DPCM) {
        return encode_block16(codec, false, src_u16, width, 0U, height, row_stride_bytes, out, out_cap, stats_out, true);
    }

    if (s5r2_codec_is_s5r2(codec)) {
        return s5r2_encode_rows(codec, 0U, src_u16, width, 0U, height,
                                row_stride_bytes, out, out_cap, stats_out, true);
    }

    return 0;
}

bool s5rv_codec_is_dpcm(s5rv_codec_t codec)
{
    return codec == S5RV_CODEC_LOSSLESS12 || codec == S5RV_CODEC_LOG8_DPCM || codec == S5RV_CODEC_LOG9_DPCM ||
           codec == S5RV_CODEC_LOG7_DPCM || codec == S5RV_CODEC_LOG6_DPCM;
}

size_t s5rv_codec_row_bound(s5rv_codec_t codec, uint32_t width)
{
    if (s5r2_codec_is_s5r2(codec)) return s5r2_codec_row_bound(codec, width);
    if (!s5rv_codec_is_dpcm(codec) || width < 16U || (width & 1U)) return 0;
    size_t nb = (width + 15U) / 16U;
    size_t hb = (nb + 1U) / 2U;
    /* +8: the encoder checks room for a worst-case row before starting it */
    return hb + ((size_t)width * dpcm_bits_for_codec(codec) + 7U) / 8U + 8U;
}

size_t s5rv_codec_encode_rows(s5rv_codec_t codec, uint32_t flags,
                              const uint16_t *src_u16, uint32_t width, uint32_t y0, uint32_t y1,
                              uint32_t row_stride_bytes,
                              uint8_t *out, size_t out_cap,
                              s5rv_exposure_stats_t *stats_out, bool keepalive)
{
    if (!g_codec_inited) s5rv_codec_init();
    if (s5r2_codec_is_s5r2(codec)) {
        uint16_t k_ov = (uint16_t)((flags & S5RV_FLAG_S5R2_K_MASK) >> S5RV_FLAG_S5R2_K_SHIFT);
        return s5r2_encode_rows(codec, k_ov, src_u16, width, y0, y1,
                                row_stride_bytes, out, out_cap, stats_out, keepalive);
    }
    if (!src_u16 || !out || !s5rv_codec_is_dpcm(codec) || y1 <= y0 || width < 16U || (width & 1U)) return 0;
    if (row_stride_bytes < width * 2U) return 0;
    return encode_block16(codec, (flags & S5RV_FLAG_DPCM_XBLK) != 0U, src_u16, width, y0, y1,
                          row_stride_bytes, out, out_cap, stats_out, keepalive);
}

size_t s5rv_codec_encode(s5rv_codec_t codec,
                         const uint16_t *src_u16, uint32_t width, uint32_t height,
                         uint32_t row_stride_bytes,
                         uint8_t *out, size_t out_cap)
{
    return s5rv_codec_encode_ex(codec, src_u16, width, height, row_stride_bytes, out, out_cap, NULL);
}

int s5rv_codec_decode(s5rv_codec_t codec,
                      const uint8_t *in, size_t in_len,
                      uint16_t *dst_u16, uint32_t width, uint32_t height)
{
    return s5rv_codec_decode_ex(codec, 0U, in, in_len, dst_u16, width, height);
}

int s5rv_codec_decode_ex(s5rv_codec_t codec, uint32_t flags,
                         const uint8_t *in, size_t in_len,
                         uint16_t *dst_u16, uint32_t width, uint32_t height)
{
    if (!g_codec_inited) s5rv_codec_init();
    if (!in || !dst_u16 || !valid_dims(width, height)) return -1;

    if (codec == S5RV_CODEC_RAW16) {
        size_t need = (size_t)width * (size_t)height * 2U;
        if (in_len != need) return -2;
        memcpy(dst_u16, in, need);
        return 0;
    }

    if (codec == S5RV_CODEC_RAW12P || codec == S5RV_CODEC_HW12P) {
        size_t need = ((size_t)width * (size_t)height * 3U) / 2U;
        if (in_len != need) return -2;
        const uint8_t *p = in;
        size_t n = (size_t)width * (size_t)height;
        for (size_t i = 0; i < n; i += 2U) {
            uint32_t b0 = p[0], b1 = p[1], b2 = p[2];
            p += 3U;
            uint32_t a = b0 | ((b1 & 0x0FU) << 8);
            uint32_t c = (b1 >> 4) | (b2 << 4);
            dst_u16[i]      = (uint16_t)(a << 4);
            dst_u16[i + 1U] = (uint16_t)(c << 4);
        }
        return 0;
    }

    if (codec == S5RV_CODEC_LOG8_RAW) {
        size_t need = (size_t)width * (size_t)height;
        if (in_len != need) return -2;
        for (size_t i = 0; i < need; i++) {
            dst_u16[i] = (uint16_t)(g_lut_8to12[in[i]] << 4);
        }
        return 0;
    }

    if (codec == S5RV_CODEC_LOSSLESS12 ||
        codec == S5RV_CODEC_LOG8_DPCM ||
        codec == S5RV_CODEC_LOG9_DPCM ||
        codec == S5RV_CODEC_LOG7_DPCM ||
        codec == S5RV_CODEC_LOG6_DPCM) {
        return decode_block16(codec, (flags & S5RV_FLAG_DPCM_XBLK) != 0U, in, in_len, dst_u16, width, height);
    }

    if (s5r2_codec_is_s5r2(codec)) {
        return s5r2_decode_frame(in, in_len, dst_u16, width, height);
    }

    return -1;
}

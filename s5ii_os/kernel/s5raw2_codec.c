/*
 * Lumix Lightbulb OS & Studio — Portable C99 S5RAW 2 Bayer Codec (s5raw2_codec.c)
 *
 * Strictly freestanding C99, 0 FP/NEON, 0 malloc, 0 LSE, -mstrict-align safe.
 * Implements:
 *   - S5RV_CODEC_LOSSLESS10 (9)  : 10-bit linear (px >> 6), lossless after the cut
 *   - S5RV_CODEC_S5R2_LL12  (10) : 12-bit linear (px >> 4), lossless after the cut
 *   - S5RV_CODEC_S5R2_HQ    (11) : noise-matched, step 1.00 sigma (V90 at 3K open gate)
 *   - S5RV_CODEC_S5R2_STD   (12) : noise-matched, step 1.25 sigma (V60 at 3K open gate)
 *   - S5RV_CODEC_S5R2_CMP   (13) : noise-matched, step 1.50 sigma
 *   - S5RV_CODEC_S5R2_V30   (14) : noise-matched, step 2.00 sigma (V30)
 * Sigma is the real sensor noise (model v3, measured on the 16-bit tap 2026-12-08).
 *
 * BRICE row layout (S5R2 slices until 2026-12-09; BRICE2, written today, is described
 * at brice2_row_core and differs in the mode coding and the prediction):
 *   +0  u32  seeds: code of sample 0 | code of sample 1 << 12
 *   +4  u32  payload bytes of this row (a multiple of 4)
 *   +8  one nibble per 16-sample block (low nibble first), padded to 4 bytes:
 *         0..13 Rice parameter k, 14 raw (code_bits per sample), 15 all residuals zero
 *   then the payload, LSB-first 32-bit words.
 * Prediction: the previous sample of the same colour in the row (x - 2); the residual
 * d = code - prediction is zigzagged to u = 2d or -2d - 1 (u < 2^(code_bits + 1)).
 * A Rice block (k = 0..13) holds first the quotients of all its samples in unary
 * (q = u >> k as q zeros then a one; at most 64 bits in all), then their k low bits each.
 * A raw block holds each u in code_bits + 1 bits.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include "s5raw2_codec.h"

#if !defined(LANTERN_HOST_TEST) && !defined(LB_STUDIO_BUILD)
extern void kern_raw_keepalive_tick(void);
#endif

/* 16-step k ladder (milli-sigma of the real noise) for AUTO rate control. Each step up
 * saves about 0.1-0.25 bits per pixel. */
const uint16_t s5r2_k_ladder[S5R2_K_STEPS] = {
    500U,  600U,  750U,  850U,
    1000U, 1100U, 1250U, 1400U,
    1500U, 1700U, 2000U, 2250U,
    2500U, 2800U, 3200U, 3600U
};

const uint32_t s5r2_iso_steps[S5R2_ISO_STEPS] = {
    50U, 64U, 80U, 100U, 125U, 160U, 200U, 250U, 320U, 400U, 500U, 640U, 800U,
    1000U, 1250U, 1600U, 2000U, 2500U, 3200U, 4000U, 5000U, 6400U, 8000U, 10000U,
    12800U, 16000U, 20000U, 25600U, 32000U, 40000U, 51200U, 64000U, 80000U,
    102400U, 128000U, 160000U, 204800U
};

/* Noise-matched tables of the encoder's noise model (g_tab_model), one per ladder step:
 * 32 KiB encode + 8 KiB decode each. */
static uint16_t g_v3_enc[S5R2_K_STEPS][S5R2_V3_LUT_SIZE];
static uint16_t g_v3_dec[S5R2_K_STEPS][S5R2_V3_MAX_CODES];
static uint16_t g_v3_ncodes[S5R2_K_STEPS];
static uint8_t  g_v3_bits[S5R2_K_STEPS];
static uint8_t  g_tab_model = 0U;

/* Precomputed encode/decode LUTs for each k step (true S5 II noise model v2: 1.13 + 0.194*sig).
 * V2 produces 185..715 codes (8..10 bits -> uint16_t LUT, 8 KiB per active k step in L1). */
static uint16_t g_s5r2_dec[S5R2_K_STEPS][1024];
static uint16_t g_s5r2_ncodes[S5R2_K_STEPS];
static uint8_t  g_s5r2_bits[S5R2_K_STEPS];
static uint8_t  g_s5r2_hlut[4096]; /* 16-bin perceptual exposure histogram LUT */
static bool     g_s5r2_inited = false;

static uint32_t isqrt_u64(uint64_t x)
{
    if (x == 0ULL) return 0U;
    uint64_t r = 0ULL;
    uint64_t bit = 1ULL << 62;
    while (bit > x) bit >>= 2;
    while (bit != 0ULL) {
        if (x >= r + bit) {
            x -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)r;
}

static uint8_t bits_needed_u32(uint32_t max_val)
{
    uint8_t b = 1U;
    while (b < 12U && ((1U << b) - 1U) < max_val) b++;
    return b;
}

/* S5 II measured 12-bit noise model v2 (S5RAW2_SPECS.md §3.4):
 *   sigma^2(v) = 1.13 + 0.194 * max(0, v - 32)   (12-bit DN)
 * Returns sigma * 64 in pure integer math. */
static uint32_t s5m2_sigma_x64(uint32_t v12)
{
    uint32_t sig = (v12 > 32U) ? (v12 - 32U) : 0U;
    /* (1.13 + 0.194 * sig) * 4096 = (1130 * 4096 + 194 * 4096 * sig + 500) / 1000 */
    uint64_t var_x4096 = (1130ULL * 4096ULL + 194ULL * 4096ULL * (uint64_t)sig + 500ULL) / 1000ULL;
    uint32_t s = isqrt_u64(var_x4096);
    return (s < 64U) ? 64U : s;
}

/* Legacy v1 noise model (10x shot variance) kept ONLY for decoding earlier v1 clips cleanly. */
static uint32_t s5m2_sigma_v1_x64(uint32_t v12)
{
    uint32_t sig = (v12 > 32U) ? (v12 - 32U) : 0U;
    uint64_t var_x4096 = (113ULL * 4096ULL + 194ULL * 4096ULL * (uint64_t)sig + 50ULL) / 100ULL;
    uint32_t s = isqrt_u64(var_x4096);
    return (s < 64U) ? 64U : s;
}

static uint32_t build_noise_lut_ex(uint16_t k_x1000, bool legacy_v1,
                                   uint16_t *enc_out,
                                   uint16_t *dec_out,
                                   uint8_t  *code_bits_out)
{
    if (k_x1000 < 250U) k_x1000 = 250U;
    if (k_x1000 > 4000U) k_x1000 = 4000U;

    uint32_t code = 0U;
    uint32_t pos  = 0U;
    while (pos < 4096U && code < 1023U) {
        uint32_t sig_x64 = legacy_v1 ? s5m2_sigma_v1_x64(pos) : s5m2_sigma_x64(pos);
        /* step = round(k * sigma) = (k_x1000 * sig_x64 + 32000) / 64000 */
        uint32_t step = (uint32_t)(((uint64_t)k_x1000 * (uint64_t)sig_x64 + 32000ULL) / 64000ULL);
        if (step < 1U) step = 1U;
        uint32_t end = pos + step;
        if (end > 4096U) end = 4096U;
        if (enc_out) {
            for (uint32_t v = pos; v < end; v++) enc_out[v] = (uint16_t)code;
        }
        if (dec_out) {
            uint32_t rec = pos + ((end - pos) >> 1);
            if (rec > 4095U) rec = 4095U;
            dec_out[code] = (uint16_t)rec;
        }
        code++;
        pos = end;
    }
    if (pos < 4096U) {
        /* Tail clamp if k < 0.35s ever hits 1023 codes */
        if (enc_out) {
            for (uint32_t v = pos; v < 4096U; v++) enc_out[v] = (uint16_t)code;
        }
        if (dec_out) {
            uint32_t rec = pos + ((4096U - pos) >> 1);
            dec_out[code] = (uint16_t)(rec > 4095U ? 4095U : rec);
        }
        code++;
    }
    if (dec_out) {
        for (uint32_t c = code; c < 1024U; c++) dec_out[c] = 4095U;
    }
    uint8_t cb = bits_needed_u32(code > 0U ? (code - 1U) : 1U);
    if (cb < 6U) cb = 6U;
    if (code_bits_out) *code_bits_out = cb;
    return code;
}

uint32_t s5r2_build_noise_lut(uint16_t k_x1000,
                              uint16_t *enc_out,
                              uint16_t *dec_out,
                              uint8_t  *code_bits_out)
{
    return build_noise_lut_ex(k_x1000, false, enc_out, dec_out, code_bits_out);
}

uint8_t s5r2_iso_model_of(uint32_t iso)
{
    if (iso == 0U) return 0U;
    /* Nearest in stops: below the geometric midpoint of two neighbours means the lower one. */
    for (uint32_t i = 0; i + 1U < S5R2_ISO_STEPS; i++) {
        if ((uint64_t)iso * iso < (uint64_t)s5r2_iso_steps[i] * s5r2_iso_steps[i + 1U])
            return (uint8_t)(i + 1U);
    }
    return (uint8_t)S5R2_ISO_STEPS;
}

uint32_t s5r2_iso_of_model(uint8_t model)
{
    return (model >= 1U && model <= S5R2_ISO_STEPS) ? s5r2_iso_steps[model - 1U] : 0U;
}

uint32_t s5r2_model_sigma_x64(uint8_t model, uint32_t v16)
{
    uint64_t x = (v16 > S5R2_V3_BLACK) ? (uint64_t)(v16 - S5R2_V3_BLACK) : 0ULL;
    uint32_t iso = s5r2_iso_of_model(model);
    uint64_t var_x4096;
    if (iso) /* A + x * ISO / 4000, times 4096 */
        var_x4096 = ((uint64_t)S5R2_ISO_A_X1000 * 4096ULL + x * iso * 1024ULL + 500ULL) / 1000ULL;
    else
        var_x4096 = (((uint64_t)S5R2_V3_A_X1000 + (uint64_t)S5R2_V3_B_X1000 * x) * 4096ULL + 500ULL) / 1000ULL;
    return isqrt_u64(var_x4096);
}

/* Bins of k x sigma(bottom of the bin) for step k_x1000 (unclamped). Returns the code count,
 * or 0 when they would not fit in S5R2_V3_MAX_CODES (only counted then: no table written). */
static uint32_t model_bins(uint8_t model, uint32_t k_x1000, uint16_t *enc_out, uint16_t *dec_out,
                           uint16_t *lo_out, bool count_only)
{
    /* Ideal edge in 1/64 units: each bin is k x sigma(bottom of the bin) wide. */
    uint64_t ideal_x64 = 0ULL;
    uint32_t code = 0U, pos = 0U;
    while (pos < 65536U && code < S5R2_V3_MAX_CODES - 1U) {
        ideal_x64 += ((uint64_t)k_x1000 * s5r2_model_sigma_x64(model, (uint32_t)(ideal_x64 >> 6)) + 500ULL) / 1000ULL;
        uint32_t end = (uint32_t)(((ideal_x64 >> 6) + 2U) & ~(uint64_t)3U);   /* nearest multiple of 4 */
        if (end < pos + 4U) end = pos + 4U;
        if (end > 65536U) end = 65536U;
        if (!count_only) {
            if (enc_out)
                for (uint32_t i = pos >> 2; i < (end >> 2); i++) enc_out[i] = (uint16_t)code;
            if (dec_out) dec_out[code] = (uint16_t)((pos + end - 1U) >> 1);
            if (lo_out) lo_out[code] = (uint16_t)pos;
        }
        code++;
        pos = end;
    }
    if (count_only) return (pos < 65536U) ? 0U : code;
    if (pos < 65536U) {  /* never reached: s5r2_build_model_lut widens k until the bins fit */
        if (enc_out)
            for (uint32_t i = pos >> 2; i < S5R2_V3_LUT_SIZE; i++) enc_out[i] = (uint16_t)code;
        if (dec_out) dec_out[code] = (uint16_t)((pos + 65535U) >> 1);
        if (lo_out) lo_out[code] = (uint16_t)pos;
        code++;
    }
    if (dec_out)
        for (uint32_t c = code; c < S5R2_V3_MAX_CODES; c++) dec_out[c] = 65535U;
    if (lo_out)
        for (uint32_t c = code; c < S5R2_V3_MAX_CODES; c++) lo_out[c] = 65535U;
    return code;
}

uint32_t s5r2_build_model_lut(uint8_t model, uint16_t k_x1000, uint16_t *enc_out, uint16_t *dec_out,
                              uint16_t *lo_out, uint8_t *code_bits_out)
{
    uint32_t k = k_x1000;
    if (k < 250U) k = 250U;
    if (k > 6000U) k = 6000U;
    if (model > S5R2_ISO_STEPS) model = 0U;
    while (model_bins(model, k, NULL, NULL, NULL, true) == 0U) k += (k >> 3);
    uint32_t code = model_bins(model, k, enc_out, dec_out, lo_out, false);
    uint8_t cb = bits_needed_u32(code - 1U);
    if (cb < 6U) cb = 6U;
    if (code_bits_out) *code_bits_out = cb;
    return code;
}

uint32_t s5r2_build_v3_lut(uint16_t k_x1000, uint16_t *enc_out, uint16_t *dec_out,
                           uint16_t *lo_out, uint8_t *code_bits_out)
{
    return s5r2_build_model_lut(0U, k_x1000, enc_out, dec_out, lo_out, code_bits_out);
}

static int find_k_step(uint16_t k_x1000)
{
    int best = 0;
    uint32_t best_d = 0xFFFFFFFFU;
    for (int i = 0; i < (int)S5R2_K_STEPS; i++) {
        uint32_t d = (k_x1000 > s5r2_k_ladder[i])
                         ? (uint32_t)(k_x1000 - s5r2_k_ladder[i])
                         : (uint32_t)(s5r2_k_ladder[i] - k_x1000);
        if (d < best_d) { best_d = d; best = i; }
    }
    return best;
}

void s5r2_codec_init(void)
{
    if (g_s5r2_inited) return;
    for (uint32_t i = 0; i < S5R2_K_STEPS; i++) {
        uint8_t cb = 9U;
        uint32_t nc = build_noise_lut_ex(s5r2_k_ladder[i], false, NULL, g_s5r2_dec[i], &cb);
        g_s5r2_ncodes[i] = (uint16_t)nc;
        g_s5r2_bits[i]   = cb;
        g_v3_ncodes[i] = (uint16_t)s5r2_build_model_lut(g_tab_model, s5r2_k_ladder[i], g_v3_enc[i], g_v3_dec[i],
                                                        NULL, &g_v3_bits[i]);
    }
    /* Perceptual 16-bin histogram mapping (matches LOG6 >> 2 bins) */
    static const uint16_t k_ends[5] = { 64U, 256U, 512U, 1536U, 4096U };
    static const uint8_t  k_sh[5]   = {  3U,   4U,   5U,    6U,    7U };
    uint32_t code = 0U, pos = 0U;
    for (size_t s = 0; s < 5U; s++) {
        for (uint32_t v = pos; v < k_ends[s]; v++) {
            uint32_t c6 = code + ((v - pos) >> k_sh[s]);
            if (c6 > 63U) c6 = 63U;
            g_s5r2_hlut[v] = (uint8_t)(c6 >> 2);
        }
        code += (k_ends[s] - pos) >> k_sh[s];
        pos = k_ends[s];
    }
    g_s5r2_inited = true;
}

void s5r2_set_encode_noise_model(uint8_t model)
{
    if (model > S5R2_ISO_STEPS) model = 0U;
    if (!g_s5r2_inited) s5r2_codec_init();
    if (model == g_tab_model) return;
    g_tab_model = model;
    for (uint32_t i = 0; i < S5R2_K_STEPS; i++)
        g_v3_ncodes[i] = (uint16_t)s5r2_build_model_lut(model, s5r2_k_ladder[i], g_v3_enc[i], g_v3_dec[i],
                                                        NULL, &g_v3_bits[i]);
}

uint8_t s5r2_encode_noise_model(void)
{
    return g_tab_model;
}

bool s5r2_codec_is_s5r2(s5rv_codec_t codec)
{
    return codec == S5RV_CODEC_LOSSLESS10 ||
           codec == S5RV_CODEC_S5R2_LL12  ||
           codec == S5RV_CODEC_S5R2_HQ    ||
           codec == S5RV_CODEC_S5R2_STD   ||
           codec == S5RV_CODEC_S5R2_CMP   ||
           codec == S5RV_CODEC_S5R2_V30;
}

uint16_t s5r2_default_k_x1000(s5rv_codec_t codec)
{
    switch (codec) {
        case S5RV_CODEC_S5R2_HQ:  return 1000U;
        case S5RV_CODEC_S5R2_STD: return 1250U;
        case S5RV_CODEC_S5R2_CMP: return 1500U;
        case S5RV_CODEC_S5R2_V30: return 2000U;
        default:                  return 0U; /* lossless */
    }
}

uint16_t s5r2_v2_default_k_x1000(s5rv_codec_t codec)
{
    switch (codec) {
        case S5RV_CODEC_S5R2_HQ:  return 750U;
        case S5RV_CODEC_S5R2_STD: return 1000U;
        case S5RV_CODEC_S5R2_CMP: return 1500U;
        case S5RV_CODEC_S5R2_V30: return 2000U;
        default:                  return 0U;
    }
}

static uint8_t worst_bits_for_codec(s5rv_codec_t codec)
{
    switch (codec) {
        case S5RV_CODEC_LOSSLESS10: return 10U;
        case S5RV_CODEC_S5R2_LL12:  return 12U;
        case S5RV_CODEC_S5R2_HQ:                /* model v3: <= 1700 codes at k 0.50 (11b) */
        case S5RV_CODEC_S5R2_STD:
        case S5RV_CODEC_S5R2_CMP:
        case S5RV_CODEC_S5R2_V30:   return 11U;
        default:                    return 12U;
    }
}

/* Worst-case bytes of one BRICE row: raw blocks hold code_bits + 1 bits per sample. */
static size_t blk16_row_max_bytes(uint32_t width, uint8_t bits)
{
    size_t nb = ((size_t)width + 15U) / 16U;
    size_t hb = (nb + 1U) / 2U;
    size_t hdr_total = (8U + hb + 3U) & ~((size_t)3U);   /* seeds + length + nibbles */
    size_t max_words = ((size_t)width * ((size_t)bits + 1U) + 31U) >> 5;
    /* BRICE2 codes each block's mode inline (up to 6 bits): nb bytes cover it. */
    return hdr_total + nb + max_words * 4U;
}

size_t s5r2_codec_row_bound(s5rv_codec_t codec, uint32_t width)
{
    if (!s5r2_codec_is_s5r2(codec) || width < 16U || (width & 1U)) return 0U;
    /* Worst case per row (BLK16): row_hdr + 4B-aligned payload + amortized 16 B slice hdr,
     * rounded up to a 16-byte boundary so multi-core band buffers are always 16-byte aligned. */
    size_t rb = blk16_row_max_bytes(width, worst_bits_for_codec(codec)) + 16U;
    return (rb + 15U) & ~((size_t)15U);
}

size_t s5r2_codec_bound(s5rv_codec_t codec, uint32_t width, uint32_t height)
{
    if (!s5r2_codec_is_s5r2(codec) || width < 16U || height < 2U || (width & 1U) || (height & 1U))
        return 0U;
    size_t nslices = ((size_t)height + S5R2_SLICE_ROWS - 1U) / S5R2_SLICE_ROWS;
    size_t row_max = blk16_row_max_bytes(width, worst_bits_for_codec(codec));
    return nslices * (sizeof(s5r2_slice_hdr_t) + S5R2_SLICE_EXT_BYTES) + (size_t)height * row_max + 64U;
}

/* ---------- Little-endian header helpers (-mstrict-align safe) ---------- */
static inline void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}
static inline void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}
static inline uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}
static inline uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void write_slice_hdr(uint8_t *dst, const s5r2_slice_hdr_t *h)
{
    wr_le32(dst + 0,  h->magic);
    wr_le16(dst + 4,  h->rows);
    wr_le16(dst + 6,  h->k_x1000);
    dst[8] = h->code_bits;
    dst[9] = h->flags;
    wr_le16(dst + 10, h->max_code);
    wr_le32(dst + 12, h->payload_bytes);
}

static void read_slice_hdr(const uint8_t *src, s5r2_slice_hdr_t *h)
{
    h->magic         = rd_le32(src + 0);
    h->rows          = rd_le16(src + 4);
    h->k_x1000       = rd_le16(src + 6);
    h->code_bits     = src[8];
    h->flags         = src[9];
    h->max_code      = rd_le16(src + 10);
    h->payload_bytes = rd_le32(src + 12);
}

/* ---------- Context-Adaptive Golomb-Rice Engine ---------- */
#define S5R2_Q_LIMIT  12U   /* bounded escape: 12 zeros + 1 + code_bits <= 25 bits */
#define S5R2_N_CTX    4U    /* 4 gradient contexts per CFA plane */
#define S5R2_MAX_W    4096U

typedef struct {
    uint32_t A;
    uint32_t N;
} s5r2_ctx_t;

static inline uint32_t rice_k_from_ctx(const s5r2_ctx_t *c, uint32_t max_k)
{
    /* Optimal Golomb-Rice k for zigzagged residual u (mean ~2*E[|e|]):
     * target 2^k ~ 0.75 * (A / N) -> smallest k where (N << k) >= (3*A)/4. */
    uint32_t thr = (c->A * 3U) >> 2;
    if (thr <= c->N) return 0U;
    int32_t sh = __builtin_clz(c->N) - __builtin_clz(thr);
    uint32_t k = (sh > 0) ? (uint32_t)sh : 0U;
    if ((c->N << k) < thr) k++;
    return (k > max_k) ? max_k : k;
}

static inline void ctx_update(s5r2_ctx_t *c, uint32_t u)
{
    c->A += u;
    c->N += 1U;
    if (c->N >= 64U) {
        c->A = (c->A >> 1) + 1U;
        c->N >>= 1;
    }
}

static inline uint32_t grad_to_ctx(int32_t g)
{
    /* 4 fast branchless thresholds separating smooth / mild / textured / edge */
    if (g <= 2)  return 0U;
    if (g <= 8)  return 1U;
    if (g <= 28) return 2U;
    return 3U;
}

static inline int32_t med_predict(int32_t a, int32_t b, int32_t c)
{
    int32_t mn = (a < b) ? a : b;
    int32_t mx = (a > b) ? a : b;
    if (c >= mx) return mn;
    if (c <= mn) return mx;
    return a + b - c;
}

static inline int32_t iabs32(int32_t x)
{
    return (x < 0) ? -x : x;
}

/* ---------- Ultra-fast Branchless BLK16 Cross-Block Modulo DPCM ----------
 * Every 16-pixel block (8 Bayer pairs) carries same-CFA predictors (p0, p1)
 * seamlessly across the row, computes branchless modulo residuals in [-mod/2, mod/2-1]
 * (mathematically guaranteed bw <= code_bits, ZERO escapes, ZERO overflow checks!),
 * and packs 16 residuals with a single CLZ + aligned 32-bit stores.
 * Runs ~10-15x faster than per-pixel Rice on Cortex-A53 (~18 ms on 3 cores for 3K OG!). */

#define BLK16_FLUSH32_A(wp, acc, nbits) do { \
    *(uint32_t *)(void *)(wp) = (uint32_t)(acc); \
    (wp) += 4U; \
    (acc) >>= 32; \
    (nbits) -= 32U; \
} while (0)

#define BLK16_FLUSH32_U(wp, acc, nbits) do { \
    uint32_t _w = (uint32_t)(acc); \
    (wp)[0] = (uint8_t)(_w); \
    (wp)[1] = (uint8_t)(_w >> 8); \
    (wp)[2] = (uint8_t)(_w >> 16); \
    (wp)[3] = (uint8_t)(_w >> 24); \
    (wp) += 4U; \
    (acc) >>= 32; \
    (nbits) -= 32U; \
} while (0)

#define BLK16_PACK16_ALIGNED(bw, u, wp, acc, nbits) do { \
    if ((bw) == 0U) { \
    } else if ((bw) == 1U) { \
        uint32_t _v = ((u)[0])        | ((u)[1]  <<  1) | ((u)[2]  <<  2) | ((u)[3]  <<  3) | \
                      ((u)[4]  <<  4) | ((u)[5]  <<  5) | ((u)[6]  <<  6) | ((u)[7]  <<  7) | \
                      ((u)[8]  <<  8) | ((u)[9]  <<  9) | ((u)[10] << 10) | ((u)[11] << 11) | \
                      ((u)[12] << 12) | ((u)[13] << 13) | ((u)[14] << 14) | ((u)[15] << 15); \
        (acc) |= ((uint64_t)_v << (nbits)); \
        (nbits) += 16U; \
        if ((nbits) >= 32U) BLK16_FLUSH32_A((wp), (acc), (nbits)); \
    } else if ((bw) == 2U) { \
        uint32_t _v = ((u)[0])        | ((u)[1]  <<  2) | ((u)[2]  <<  4) | ((u)[3]  <<  6) | \
                      ((u)[4]  <<  8) | ((u)[5]  << 10) | ((u)[6]  << 12) | ((u)[7]  << 14) | \
                      ((u)[8]  << 16) | ((u)[9]  << 18) | ((u)[10] << 20) | ((u)[11] << 22) | \
                      ((u)[12] << 24) | ((u)[13] << 26) | ((u)[14] << 28) | ((u)[15] << 30); \
        (acc) |= ((uint64_t)_v << (nbits)); \
        (nbits) += 32U; \
        BLK16_FLUSH32_A((wp), (acc), (nbits)); \
    } else if ((bw) == 3U) { \
        uint32_t _lo = ((u)[0])       | ((u)[1]  <<  3) | ((u)[2]  <<  6) | ((u)[3]  <<  9) | \
                       ((u)[4] << 12) | ((u)[5]  << 15) | ((u)[6]  << 18) | ((u)[7]  << 21); \
        uint32_t _hi = ((u)[8])       | ((u)[9]  <<  3) | ((u)[10] <<  6) | ((u)[11] <<  9) | \
                       ((u)[12]<< 12) | ((u)[13] << 15) | ((u)[14] << 18) | ((u)[15] << 21); \
        (acc) |= ((uint64_t)_lo << (nbits)); (nbits) += 24U; \
        if ((nbits) >= 32U) BLK16_FLUSH32_A((wp), (acc), (nbits)); \
        (acc) |= ((uint64_t)_hi << (nbits)); (nbits) += 24U; \
        if ((nbits) >= 32U) BLK16_FLUSH32_A((wp), (acc), (nbits)); \
    } else if ((bw) == 4U) { \
        uint32_t _lo = ((u)[0])       | ((u)[1]  <<  4) | ((u)[2]  <<  8) | ((u)[3]  << 12) | \
                       ((u)[4] << 16) | ((u)[5]  << 20) | ((u)[6]  << 24) | ((u)[7]  << 28); \
        uint32_t _hi = ((u)[8])       | ((u)[9]  <<  4) | ((u)[10] <<  8) | ((u)[11] << 12) | \
                       ((u)[12]<< 16) | ((u)[13] << 20) | ((u)[14] << 24) | ((u)[15] << 28); \
        (acc) |= ((uint64_t)_lo << (nbits)); (nbits) += 32U; \
        BLK16_FLUSH32_A((wp), (acc), (nbits)); \
        (acc) |= ((uint64_t)_hi << (nbits)); (nbits) += 32U; \
        BLK16_FLUSH32_A((wp), (acc), (nbits)); \
    } else if ((bw) == 5U) { \
        uint32_t _a = ((u)[0]) | ((u)[1] << 5) | ((u)[2] << 10) | ((u)[3] << 15) | ((u)[4] << 20) | ((u)[5] << 25); \
        uint32_t _b = ((u)[6]) | ((u)[7] << 5) | ((u)[8] << 10) | ((u)[9] << 15) | ((u)[10]<< 20) | ((u)[11]<< 25); \
        uint32_t _c = ((u)[12])| ((u)[13]<< 5) | ((u)[14]<< 10) | ((u)[15]<< 15); \
        (acc) |= ((uint64_t)_a << (nbits)); (nbits) += 30U; \
        if ((nbits) >= 32U) BLK16_FLUSH32_A((wp), (acc), (nbits)); \
        (acc) |= ((uint64_t)_b << (nbits)); (nbits) += 30U; \
        if ((nbits) >= 32U) BLK16_FLUSH32_A((wp), (acc), (nbits)); \
        (acc) |= ((uint64_t)_c << (nbits)); (nbits) += 20U; \
        if ((nbits) >= 32U) BLK16_FLUSH32_A((wp), (acc), (nbits)); \
    } else if ((bw) == 6U) { \
        uint32_t _a = ((u)[0]) | ((u)[1] << 6) | ((u)[2] << 12) | ((u)[3] << 18) | ((u)[4] << 24); \
        uint32_t _b = ((u)[5]) | ((u)[6] << 6) | ((u)[7] << 12) | ((u)[8] << 18) | ((u)[9] << 24); \
        uint32_t _c = ((u)[10])| ((u)[11]<< 6) | ((u)[12]<< 12) | ((u)[13]<< 18) | ((u)[14]<< 24); \
        (acc) |= ((uint64_t)_a << (nbits)); (nbits) += 30U; \
        if ((nbits) >= 32U) BLK16_FLUSH32_A((wp), (acc), (nbits)); \
        (acc) |= ((uint64_t)_b << (nbits)); (nbits) += 30U; \
        if ((nbits) >= 32U) BLK16_FLUSH32_A((wp), (acc), (nbits)); \
        (acc) |= ((uint64_t)_c << (nbits)); (nbits) += 30U; \
        if ((nbits) >= 32U) BLK16_FLUSH32_A((wp), (acc), (nbits)); \
        (acc) |= ((uint64_t)(u)[15] << (nbits)); (nbits) += 6U; \
        if ((nbits) >= 32U) BLK16_FLUSH32_A((wp), (acc), (nbits)); \
    } else { \
        for (uint32_t _i = 0; _i < 16U; _i += 2U) { \
            (acc) |= ((uint64_t)(u)[_i] << (nbits)); \
            (nbits) += (bw); \
            (acc) |= ((uint64_t)(u)[_i + 1U] << (nbits)); \
            (nbits) += (bw); \
            if ((nbits) >= 32U) BLK16_FLUSH32_A((wp), (acc), (nbits)); \
        } \
    } \
} while (0)


static inline void sample_row_stats(const uint16_t *row, uint32_t width,
                                    uint32_t s_hist[16], uint32_t *s_samples,
                                    uint32_t *s_clipped, uint32_t *s_peak)
{
    for (uint32_t x = 0U; x + 2U <= width; x += 32U) {
        uint32_t sp12 = row[x] >> 4;
        uint32_t sp2  = row[x + 1U] >> 4;
        if (sp2 > sp12) sp12 = sp2;
        s_hist[g_s5r2_hlut[sp12]]++;
        (*s_samples)++;
        if (sp12 >= S5RV_CLIP_12B) (*s_clipped)++;
        if (sp12 > *s_peak) *s_peak = sp12;
    }
}




/* ---------- BRICE: block-adaptive Rice rows (layout at the top of this file; decode only,
 * BRICE2 below writes today) ---------- */
#define BR_MODE_RAW  14U
#define BR_MODE_ZERO 15U

#define BR_FLUSH() do { \
    if (nbits >= 32U) { \
        if (dst_aligned) *(uint32_t *)(void *)wp = (uint32_t)acc; \
        else             wr_le32(wp, (uint32_t)acc); \
        wp += 4U; acc >>= 32; nbits -= 32U; \
    } \
} while (0)
/* Append len <= 32 bits (nbits < 32 on entry). */
#define BR_PUT(val, len) do { acc |= ((uint64_t)(val) << nbits); nbits += (len); BR_FLUSH(); } while (0)

/* Decode a BRICE slice. out16 maps a code to 16-bit linear (NULL: code << out_shift). */
static int brice_decode_slice(const uint8_t *pay, size_t plen, uint32_t srows, uint32_t y0,
                              uint16_t *dst_u16, uint32_t width, uint32_t code_bits, uint16_t max_code,
                              const uint16_t *out16, uint32_t out_shift)
{
    const uint32_t ub   = code_bits + 1U;
    const uint32_t ubm  = (1U << ub) - 1U;
    const uint32_t nb   = (width + 15U) / 16U;
    const uint32_t hb   = (nb + 1U) / 2U;
    const size_t   hdr_total = (8U + (size_t)hb + 3U) & ~((size_t)3U);
    size_t rpos = 0U;
#define BR_OUT(c) (out16 ? out16[(c)] : (uint16_t)((c) << out_shift))
    for (uint32_t ry = 0; ry < srows; ry++) {
        if (rpos + hdr_total > plen) return -20;
        const uint8_t *rhdr = pay + rpos;
        uint32_t prefix = rd_le32(rhdr);
        uint32_t rbytes = rd_le32(rhdr + 4U);
        if ((rbytes & 3U) || rpos + hdr_total + rbytes > plen) return -21;
        uint32_t p0 = prefix & 0xFFFU, p1 = (prefix >> 12) & 0xFFFU;
        if (p0 > max_code || p1 > max_code) return -22;
        const uint8_t *nib  = rhdr + 8U;
        const uint8_t *rpay = rhdr + hdr_total;
        size_t   wpos = 0U;
        uint64_t acc  = 0ULL;
        uint32_t nbits = 0U;
        uint16_t *drow = dst_u16 + (size_t)(y0 + ry) * (size_t)width;
        uint32_t uu[16];
#define BRD_REFILL() do { \
            while (nbits <= 32U && wpos + 4U <= rbytes) { \
                acc |= (uint64_t)rd_le32(rpay + wpos) << nbits; \
                wpos += 4U; nbits += 32U; \
            } \
        } while (0)

        for (uint32_t b = 0; b < nb; b++) {
            uint32_t mode = (b & 1U) ? ((uint32_t)nib[b >> 1] >> 4) : ((uint32_t)nib[b >> 1] & 0x0FU);
            uint32_t x = b * 16U;
            uint32_t cnt = (x + 16U <= width) ? 16U : (width - x);
            if (mode == BR_MODE_ZERO) {
                for (uint32_t i = 0; i < cnt; i++) uu[i] = 0U;
            } else if (mode == BR_MODE_RAW) {
                for (uint32_t i = 0; i < cnt; i++) {
                    BRD_REFILL();
                    if (nbits < ub) return -23;
                    uu[i] = (uint32_t)acc & ubm;
                    acc >>= ub; nbits -= ub;
                }
            } else if (mode <= 13U) {
                uint32_t used = 0U;
                for (uint32_t i = 0; i < cnt; i++) {
                    /* A block's unary part is up to ~49 bits and one code may hold most of it,
                     * more than a refill guarantees (> 32 bits): count zeros across refills.
                     * Bits above nbits in acc are always 0. */
                    uint32_t q = 0U;
                    for (;;) {
                        BRD_REFILL();
                        if (nbits == 0U) return -24;
                        if (acc != 0ULL) break;
                        q += nbits;
                        nbits = 0U;
                        if (used + q > 64U) return -25;
                    }
                    uint32_t t = (uint32_t)__builtin_ctzll(acc);
                    q += t;
                    used += q + 1U;
                    if (used > 64U) return -25;
                    acc = (t >= 63U) ? 0ULL : (acc >> (t + 1U)); nbits -= t + 1U;
                    uu[i] = q << mode;
                }
                if (mode) {
                    const uint32_t km = (1U << mode) - 1U;
                    for (uint32_t i = 0; i < cnt; i++) {
                        BRD_REFILL();
                        if (nbits < mode) return -27;
                        uu[i] |= (uint32_t)acc & km;
                        acc >>= mode; nbits -= mode;
                    }
                }
            } else {
                return -28;
            }
            for (uint32_t i = 0; i < cnt; i += 2U) {
                /* Codes stay in 0..max_code on valid input; the clamp only guards bad data. */
                int32_t d0 = (int32_t)((uu[i] >> 1) ^ (0U - (uu[i] & 1U)));
                int32_t c0 = (int32_t)p0 + d0;
                p0 = (c0 < 0) ? 0U : ((uint32_t)c0 > max_code ? max_code : (uint32_t)c0);
                int32_t d1 = (int32_t)((uu[i + 1U] >> 1) ^ (0U - (uu[i + 1U] & 1U)));
                int32_t c1 = (int32_t)p1 + d1;
                p1 = (c1 < 0) ? 0U : ((uint32_t)c1 > max_code ? max_code : (uint32_t)c1);
                drow[x + i]      = BR_OUT(p0);
                drow[x + i + 1U] = BR_OUT(p1);
            }
        }
        rpos += hdr_total + rbytes;
#undef BRD_REFILL
    }
#undef BR_OUT
    return (rpos == plen) ? 0 : -26;
}

/* ---------- BRICE2: 2-D prediction, block modes coded inline ----------
 * Row: +0 u32 seeds (as BRICE) and in bits 24..25 the predictor of the row, +4 u32 payload
 * bytes (a multiple of 4), then the payload,
 * LSB-first 32-bit words. Each block of 16 samples (fewer at the row end) starts with its
 * mode, coded against the mode of the previous block in the row (2 before the first block):
 *   1        the same mode
 *   0 1 s    one more (s = 0) or one less (s = 1)
 *   0 0 mmmm any mode (4 bits)
 * followed by the block as in BRICE (modes 0..13 Rice k, 14 raw, 15 all residuals zero).
 * Prediction of a sample (same colour), from a = x - 2, b = 2 rows up, c = 2 rows up at x - 2:
 * in the first two rows of a slice a; below them by the row's predictor S5R2_PRED_MED
 * (a + b - c clamped to [min(a, b), max(a, b)]), S5R2_PRED_AVG ((a + b + 1) / 2) or
 * S5R2_PRED_LEFT (a). Samples 0 and 1 are predicted from the seeds (residual 0).
 * Measured on RAW139 (12-bit linear, ISO 640) against BRICE: MED 8.5% smaller and 1.6x the
 * encode time, AVG 7.5% and 1.33x, LEFT 4.5% and about the same time. */

/* The row predictor (pred a constant in the encoder copies). MED without branches. */
static inline __attribute__((always_inline)) uint32_t br2_pred(uint32_t pred, uint32_t a, uint32_t b, uint32_t c)
{
    if (pred == S5R2_PRED_LEFT) return a;
    if (pred == S5R2_PRED_AVG)  return (a + b + 1U) >> 1;
    int32_t mn = (int32_t)((a < b) ? a : b), mx = (int32_t)((a > b) ? a : b);
    int32_t p = (int32_t)a + (int32_t)b - (int32_t)c;
    p = (p < mn) ? mn : p;
    return (uint32_t)((p > mx) ? mx : p);
}

static uint8_t g_br2_pred = S5R2_PRED_MED;

void s5r2_set_encode_pred(uint8_t pred)
{
    g_br2_pred = (pred <= S5R2_PRED_LEFT) ? pred : S5R2_PRED_MED;
}

uint8_t s5r2_encode_pred(void)
{
    return g_br2_pred;
}

/* Residuals of 4 samples (a 64-bit load) against MED, or the left sample without a row above. */
#define BR2_RES4(q, qa, j) do { \
    uint32_t v0_ = BR2_CODE((uint32_t)(q) & 0xFFFFU), v1_ = BR2_CODE((uint32_t)((q) >> 16) & 0xFFFFU); \
    uint32_t v2_ = BR2_CODE((uint32_t)((q) >> 32) & 0xFFFFU), v3_ = BR2_CODE((uint32_t)((q) >> 48)); \
    uint32_t e0_ = p0, e1_ = p1, e2_ = v0_, e3_ = v1_; \
    if (HAS_ABOVE) { \
        uint32_t b0_ = BR2_CODE((uint32_t)(qa) & 0xFFFFU), b1_ = BR2_CODE((uint32_t)((qa) >> 16) & 0xFFFFU); \
        uint32_t b2_ = BR2_CODE((uint32_t)((qa) >> 32) & 0xFFFFU), b3_ = BR2_CODE((uint32_t)((qa) >> 48)); \
        e0_ = br2_pred(PRED, p0, b0_, c0); e1_ = br2_pred(PRED, p1, b1_, c1); \
        e2_ = br2_pred(PRED, v0_, b2_, b0_); e3_ = br2_pred(PRED, v1_, b3_, b1_); \
        c0 = b2_; c1 = b3_; \
    } \
    int32_t d0_ = (int32_t)v0_ - (int32_t)e0_, d1_ = (int32_t)v1_ - (int32_t)e1_; \
    int32_t d2_ = (int32_t)v2_ - (int32_t)e2_, d3_ = (int32_t)v3_ - (int32_t)e3_; \
    u[(j)]      = ((uint32_t)d0_ << 1) ^ (uint32_t)(d0_ >> 31); \
    u[(j) + 1U] = ((uint32_t)d1_ << 1) ^ (uint32_t)(d1_ >> 31); \
    u[(j) + 2U] = ((uint32_t)d2_ << 1) ^ (uint32_t)(d2_ >> 31); \
    u[(j) + 3U] = ((uint32_t)d3_ << 1) ^ (uint32_t)(d3_ >> 31); \
    sum += u[(j)] + u[(j) + 1U] + u[(j) + 2U] + u[(j) + 3U]; \
    p0 = v2_; p1 = v3_; \
} while (0)

/* Code one block u[0..cnt): the mode (against pk), then the block as in BRICE. The Rice k is the
 * JPEG-LS choice, the smallest k with n * 2^k >= sum|e| (sum(u) / 2 standing in for sum|e|),
 * which keeps sum(u >> k) <= 2n: the unary part of a block stays within 48 bits. */
#define BR2_BLOCK(cnt, FULL16) do { \
    uint32_t mode_ = BR_MODE_ZERO; \
    uint64_t un_ = 0ULL; uint32_t ul_ = 0U; \
    if (sum != 0U) { \
        uint32_t a_ = sum >> 1, k_ = 0U; \
        if (a_ > (cnt)) k_ = 32U - (uint32_t)__builtin_clz((a_ - 1U) / (cnt)); \
        mode_ = (k_ + 1U >= ub) ? BR_MODE_RAW : k_; \
        if (mode_ < BR_MODE_RAW) { \
            for (uint32_t i_ = 0; i_ < (cnt); i_++) { ul_ += u[i_] >> mode_; un_ |= 1ULL << ul_; ul_++; } \
            if (ul_ + (cnt) * mode_ >= (cnt) * ub) mode_ = BR_MODE_RAW; \
        } \
    } \
    if (mode_ == pk)                                BR_PUT(1U, 1U); \
    else if (mode_ == pk + 1U || mode_ + 1U == pk)  BR_PUT(2U | ((mode_ < pk) ? 4U : 0U), 3U); \
    else                                            BR_PUT(mode_ << 2, 6U); \
    pk = mode_; \
    if (mode_ == BR_MODE_RAW) { \
        if (FULL16 && dst_aligned) { BLK16_PACK16_ALIGNED(ub, u, wp, acc, nbits); } \
        else { for (uint32_t i_ = 0; i_ < (cnt); i_++) BR_PUT(u[i_], ub); } \
    } else if (mode_ != BR_MODE_ZERO) { \
        if (ul_ > 32U) { BR_PUT((uint32_t)un_, 32U); BR_PUT((uint32_t)(un_ >> 32), ul_ - 32U); } \
        else           { BR_PUT((uint32_t)un_, ul_); } \
        if (mode_) { \
            const uint32_t km_ = (1U << mode_) - 1U; \
            uint32_t r_[16]; \
            for (uint32_t i_ = 0; i_ < (cnt); i_++) r_[i_] = u[i_] & km_; \
            if (FULL16 && dst_aligned) { BLK16_PACK16_ALIGNED(mode_, r_, wp, acc, nbits); } \
            else { for (uint32_t i_ = 0; i_ < (cnt); i_++) BR_PUT(r_[i_], mode_); } \
        } \
    } \
} while (0)

static inline __attribute__((always_inline)) size_t brice2_row_core(
    const uint16_t *row, const uint16_t *above, uint32_t width, const uint16_t *lut, bool use_lut,
    uint32_t shift, uint32_t code_bits, uint8_t *dst, bool dst_aligned, bool src_aligned, uint32_t PRED)
{
    const uint32_t ub = code_bits + 1U;
    if (PRED == S5R2_PRED_LEFT) above = NULL;   /* the same as no row above */
    const bool HAS_ABOVE = (above != NULL);
#define BR2_CODE(v) (use_lut ? (uint32_t)lut[s5r2_v3_index(v)] : ((uint32_t)(v) >> shift))
    uint32_t p0 = BR2_CODE(row[0]);
    uint32_t p1 = BR2_CODE(row[1]);
    uint32_t c0 = 0U, c1 = 0U;
    if (HAS_ABOVE) { c0 = BR2_CODE(above[0]); c1 = BR2_CODE(above[1]); }
    wr_le32(dst, (p0 & 0xFFFU) | ((p1 & 0xFFFU) << 12) | (PRED << 24));

    uint8_t *const pay = dst + 8U;
    uint8_t *wp      = pay;
    uint64_t acc     = 0ULL;
    uint32_t nbits   = 0U;
    uint32_t pk      = 2U;
    uint32_t u[16];

    uint32_t x = 0U;
    for (; x + 16U <= width; x += 16U) {
        uint32_t sum = 0U;
        if ((x & 63U) == 0U) {
            __builtin_prefetch(row + x + 64U, 0, 0);
            if (HAS_ABOVE) __builtin_prefetch(above + x + 64U, 0, 0);
        }
        if (src_aligned) {
            const uint64_t *r64 = (const uint64_t *)(const void *)(row + x);
            const uint64_t *a64 = HAS_ABOVE ? (const uint64_t *)(const void *)(above + x) : NULL;
            for (uint32_t j = 0; j < 4U; j++) BR2_RES4(r64[j], HAS_ABOVE ? a64[j] : 0ULL, j * 4U);
        } else {
            for (uint32_t j = 0; j < 16U; j += 4U) {
                const uint16_t *rp = row + x + j;
                uint64_t q = (uint64_t)rp[0] | ((uint64_t)rp[1] << 16) | ((uint64_t)rp[2] << 32) | ((uint64_t)rp[3] << 48);
                uint64_t qa = 0ULL;
                if (HAS_ABOVE) {
                    const uint16_t *ap = above + x + j;
                    qa = (uint64_t)ap[0] | ((uint64_t)ap[1] << 16) | ((uint64_t)ap[2] << 32) | ((uint64_t)ap[3] << 48);
                }
                BR2_RES4(q, qa, j);
            }
        }
        BR2_BLOCK(16U, true);
    }
    if (x < width) {   /* the last block, width % 16 samples (even) */
        const uint32_t cnt = width - x;
        uint32_t sum = 0U;
        for (uint32_t i = 0; i < cnt; i += 2U) {
            uint32_t v0 = BR2_CODE(row[x + i]), v1 = BR2_CODE(row[x + i + 1U]);
            uint32_t e0 = p0, e1 = p1;
            if (HAS_ABOVE) {
                uint32_t b0 = BR2_CODE(above[x + i]), b1 = BR2_CODE(above[x + i + 1U]);
                e0 = br2_pred(PRED, p0, b0, c0); e1 = br2_pred(PRED, p1, b1, c1);
                c0 = b0; c1 = b1;
            }
            int32_t d0 = (int32_t)v0 - (int32_t)e0, d1 = (int32_t)v1 - (int32_t)e1;
            u[i]      = ((uint32_t)d0 << 1) ^ (uint32_t)(d0 >> 31);
            u[i + 1U] = ((uint32_t)d1 << 1) ^ (uint32_t)(d1 >> 31);
            sum += u[i] + u[i + 1U];
            p0 = v0; p1 = v1;
        }
        BR2_BLOCK(cnt, false);
    }
    if (nbits > 0U) {
        if (dst_aligned) *(uint32_t *)(void *)wp = (uint32_t)acc;
        else             wr_le32(wp, (uint32_t)acc);
        wp += 4U;
    }
    wr_le32(dst + 4U, (uint32_t)(wp - pay));
    return (size_t)(wp - dst);
#undef BR2_CODE
}

/* One copy per case, so the per-sample loop has no tests of them. */
#define BR2_ROW_CASES(LUT, USE_LUT, SHIFT) do { \
    if (!dst_aligned || !src_aligned) \
        return brice2_row_core(row, above, width, LUT, USE_LUT, SHIFT, code_bits, dst, dst_aligned, false, pred); \
    if (!above || pred == S5R2_PRED_LEFT) \
        return brice2_row_core(row, NULL, width, LUT, USE_LUT, SHIFT, code_bits, dst, true, true, S5R2_PRED_LEFT); \
    if (pred == S5R2_PRED_AVG) \
        return brice2_row_core(row, above, width, LUT, USE_LUT, SHIFT, code_bits, dst, true, true, S5R2_PRED_AVG); \
    return brice2_row_core(row, above, width, LUT, USE_LUT, SHIFT, code_bits, dst, true, true, S5R2_PRED_MED); \
} while (0)

static __attribute__((noinline)) size_t brice2_row_lut(const uint16_t *row, const uint16_t *above, uint32_t width,
                                                       const uint16_t *lut, uint32_t code_bits, uint8_t *dst,
                                                       bool dst_aligned, bool src_aligned, uint32_t pred)
{
    BR2_ROW_CASES(lut, true, 0U);
}

static __attribute__((noinline)) size_t brice2_row_lin(const uint16_t *row, const uint16_t *above, uint32_t width,
                                                       uint32_t shift, uint32_t code_bits, uint8_t *dst,
                                                       bool dst_aligned, bool src_aligned, uint32_t pred)
{
    BR2_ROW_CASES(NULL, false, shift);
}

/* Decode a BRICE2 slice: the codes go to dst first (MED reads the codes two rows up), then
 * each row becomes 16-bit linear (out16[code], or code << out_shift with out16 NULL). */
static int brice2_decode_slice(const uint8_t *pay, size_t plen, uint32_t srows, uint32_t y0,
                               uint16_t *dst_u16, uint32_t width, uint32_t code_bits, uint16_t max_code,
                               const uint16_t *out16, uint32_t out_shift)
{
    const uint32_t ub  = code_bits + 1U;
    const uint32_t ubm = (1U << ub) - 1U;
    size_t rpos = 0U;
    for (uint32_t ry = 0; ry < srows; ry++) {
        if (rpos + 8U > plen) return -20;
        const uint8_t *rhdr = pay + rpos;
        uint32_t prefix = rd_le32(rhdr);
        uint32_t rbytes = rd_le32(rhdr + 4U);
        if ((rbytes & 3U) || rpos + 8U + rbytes > plen) return -21;
        uint32_t p0 = prefix & 0xFFFU, p1 = (prefix >> 12) & 0xFFFU;
        const uint32_t pred = (prefix >> 24) & 0xFFU;
        if (p0 > max_code || p1 > max_code) return -22;
        if (pred > S5R2_PRED_LEFT) return -29;
        const uint8_t *rpay = rhdr + 8U;
        uint16_t *drow = dst_u16 + (size_t)(y0 + ry) * (size_t)width;
        const uint16_t *arow = (ry >= 2U && pred != S5R2_PRED_LEFT) ? drow - 2U * (size_t)width : NULL;
        uint32_t c0 = arow ? arow[0] : 0U, c1 = arow ? arow[1] : 0U;
        size_t   wpos = 0U;
        uint64_t acc  = 0ULL;
        uint32_t nbits = 0U;
        uint32_t pk = 2U;
        uint32_t uu[16];
#define BR2D_REFILL() do { \
            while (nbits <= 32U && wpos + 4U <= rbytes) { \
                acc |= (uint64_t)rd_le32(rpay + wpos) << nbits; \
                wpos += 4U; nbits += 32U; \
            } \
        } while (0)

        for (uint32_t x = 0U; x < width; x += 16U) {
            const uint32_t cnt = (x + 16U <= width) ? 16U : (width - x);
            BR2D_REFILL();
            if (nbits == 0U) return -23;
            uint32_t mode;
            if (acc & 1U) {
                mode = pk; acc >>= 1; nbits -= 1U;
            } else if (acc & 2U) {
                if (nbits < 3U) return -23;
                mode = (acc & 4U) ? pk - 1U : pk + 1U; acc >>= 3; nbits -= 3U;
            } else {
                if (nbits < 6U) return -23;
                mode = (uint32_t)(acc >> 2) & 15U; acc >>= 6; nbits -= 6U;
            }
            if (mode > 15U) return -28;
            pk = mode;
            if (mode == BR_MODE_ZERO) {
                for (uint32_t i = 0; i < cnt; i++) uu[i] = 0U;
            } else if (mode == BR_MODE_RAW) {
                for (uint32_t i = 0; i < cnt; i++) {
                    BR2D_REFILL();
                    if (nbits < ub) return -23;
                    uu[i] = (uint32_t)acc & ubm;
                    acc >>= ub; nbits -= ub;
                }
            } else {
                uint32_t used = 0U;
                for (uint32_t i = 0; i < cnt; i++) {
                    uint32_t q = 0U;
                    for (;;) {
                        BR2D_REFILL();
                        if (nbits == 0U) return -24;
                        if (acc != 0ULL) break;
                        q += nbits;
                        nbits = 0U;
                        if (used + q > 64U) return -25;
                    }
                    uint32_t t = (uint32_t)__builtin_ctzll(acc);
                    q += t;
                    used += q + 1U;
                    if (used > 64U) return -25;
                    acc = (t >= 63U) ? 0ULL : (acc >> (t + 1U)); nbits -= t + 1U;
                    uu[i] = q << mode;
                }
                if (mode) {
                    const uint32_t km = (1U << mode) - 1U;
                    for (uint32_t i = 0; i < cnt; i++) {
                        BR2D_REFILL();
                        if (nbits < mode) return -27;
                        uu[i] |= (uint32_t)acc & km;
                        acc >>= mode; nbits -= mode;
                    }
                }
            }
            for (uint32_t i = 0; i < cnt; i += 2U) {
                uint32_t q0 = p0, q1 = p1;
                if (arow) {
                    uint32_t b0 = arow[x + i], b1 = arow[x + i + 1U];
                    q0 = br2_pred(pred, p0, b0, c0);
                    q1 = br2_pred(pred, p1, b1, c1);
                    c0 = b0; c1 = b1;
                }
                /* Codes stay in 0..max_code on valid input; the clamp only guards bad data. */
                int32_t v0 = (int32_t)q0 + (int32_t)((uu[i] >> 1) ^ (0U - (uu[i] & 1U)));
                int32_t v1 = (int32_t)q1 + (int32_t)((uu[i + 1U] >> 1) ^ (0U - (uu[i + 1U] & 1U)));
                p0 = (v0 < 0) ? 0U : ((uint32_t)v0 > max_code ? max_code : (uint32_t)v0);
                p1 = (v1 < 0) ? 0U : ((uint32_t)v1 > max_code ? max_code : (uint32_t)v1);
                drow[x + i]      = (uint16_t)p0;
                drow[x + i + 1U] = (uint16_t)p1;
            }
        }
#undef BR2D_REFILL
        rpos += 8U + rbytes;
    }
    if (rpos != plen) return -26;
    for (uint32_t ry = 0; ry < srows; ry++) {
        uint16_t *drow = dst_u16 + (size_t)(y0 + ry) * (size_t)width;
        if (out16) { for (uint32_t x = 0; x < width; x++) drow[x] = out16[drow[x]]; }
        else       { for (uint32_t x = 0; x < width; x++) drow[x] = (uint16_t)(drow[x] << out_shift); }
    }
    return 0;
}

size_t s5r2_encode_rows(s5rv_codec_t codec,
                        uint16_t k_override_x1000,
                        const uint16_t *src_u16, uint32_t width,
                        uint32_t y0, uint32_t y1,
                        uint32_t row_stride_bytes,
                        uint8_t *out, size_t out_cap,
                        s5rv_exposure_stats_t *stats_out,
                        bool keepalive)
{
    if (!g_s5r2_inited) s5r2_codec_init();
    if (!src_u16 || !out || !s5r2_codec_is_s5r2(codec)) return 0U;
    if (width < 16U || width > S5R2_MAX_W || (width & 1U) || y1 <= y0 || (y0 & 1U) || (y1 & 1U)) return 0U;
    if (row_stride_bytes < width * 2U) return 0U;

    const uint16_t *lut = NULL;
    uint8_t  shift_in   = 4U;
    uint8_t  code_bits  = 12U;
    uint16_t max_code   = 4095U;
    uint16_t k_x1000    = 0U;
    uint8_t  base_flags = S5R2_SLICE_FLAG_BLK16;

    if (codec == S5RV_CODEC_LOSSLESS10) {
        shift_in   = 6U;
        code_bits  = 10U;
        max_code   = 1023U;
        k_x1000    = 0U;
        base_flags = (uint8_t)(S5R2_SLICE_FLAG_10B_LIN | S5R2_SLICE_FLAGS_BRICE2);
    } else if (codec == S5RV_CODEC_S5R2_LL12) {
        shift_in   = 4U;
        code_bits  = 12U;
        max_code   = 4095U;
        k_x1000    = 0U;
        base_flags = S5R2_SLICE_FLAGS_BRICE2;
    } else {
        uint16_t req_k = (k_override_x1000 > 0U) ? k_override_x1000 : s5r2_default_k_x1000(codec);
        int idx = find_k_step(req_k);
        k_x1000    = s5r2_k_ladder[idx];
        lut        = g_v3_enc[idx];
        code_bits  = g_v3_bits[idx];
        max_code   = (uint16_t)(g_v3_ncodes[idx] - 1U);
        base_flags = (uint8_t)((g_tab_model ? S5R2_SLICE_FLAG_NOISE_ISO : S5R2_SLICE_FLAG_NOISE_V3) |
                               S5R2_SLICE_FLAGS_BRICE2);
    }
    const size_t ext_bytes = (base_flags & S5R2_SLICE_FLAG_NOISE_ISO) ? S5R2_SLICE_EXT_BYTES : 0U;

    uint32_t s_hist[16];
    uint32_t s_samples = 0U, s_clipped = 0U, s_peak = 0U;
    if (stats_out) memset(s_hist, 0, sizeof(s_hist));

    const bool out_aligned = (((uintptr_t)out & 3U) == 0U);
    const bool src_aligned = (((uintptr_t)src_u16 & 7U) == 0U) && ((row_stride_bytes & 7U) == 0U);
    const size_t row_max   = blk16_row_max_bytes(width, code_bits);
    const uint32_t pred    = g_br2_pred;
    (void)keepalive;
    size_t out_pos = 0U;

    for (uint32_t sy = y0; sy < y1; sy += S5R2_SLICE_ROWS) {
        uint32_t srows = y1 - sy;
        if (srows > S5R2_SLICE_ROWS) srows = S5R2_SLICE_ROWS;

        if (out_pos + sizeof(s5r2_slice_hdr_t) + ext_bytes + (size_t)srows * row_max > out_cap) return 0U;

        uint8_t *hdr_dst = out + out_pos;
        uint8_t *pay_dst = hdr_dst + sizeof(s5r2_slice_hdr_t);
        uint8_t *p       = pay_dst;
        if (ext_bytes) {  /* 4 bytes keep the rows 4-byte aligned */
            p[0] = g_tab_model;
            p[1] = 0U; p[2] = 0U; p[3] = 0U;
            p += ext_bytes;
        }

        for (uint32_t ry = 0; ry < srows; ry++) {
            uint32_t y = sy + ry;
#if !defined(LANTERN_HOST_TEST) && !defined(LB_STUDIO_BUILD)
            if (keepalive && (y & 63U) == 63U) kern_raw_keepalive_tick();
#endif
            const uint16_t *row = (const uint16_t *)((const uint8_t *)src_u16 + (size_t)y * row_stride_bytes);
            if (stats_out && (y & 7U) <= 1U) {
                sample_row_stats(row, width, s_hist, &s_samples, &s_clipped, &s_peak);
            }
            const uint16_t *above = (ry >= 2U)
                ? (const uint16_t *)((const uint8_t *)row - 2U * (size_t)row_stride_bytes) : NULL;
            p += lut ? brice2_row_lut(row, above, width, lut, code_bits, p, out_aligned, src_aligned, pred)
                     : brice2_row_lin(row, above, width, shift_in, code_bits, p, out_aligned, src_aligned, pred);
        }

        s5r2_slice_hdr_t sh;
        sh.magic         = S5R2_SLICE_MAGIC;
        sh.rows          = (uint16_t)srows;
        sh.k_x1000       = k_x1000;
        sh.code_bits     = code_bits;
        sh.flags         = base_flags;
        sh.max_code      = max_code;
        sh.payload_bytes = (uint32_t)(p - pay_dst);
        write_slice_hdr(hdr_dst, &sh);
        out_pos += sizeof(s5r2_slice_hdr_t) + sh.payload_bytes;
    }

    if (stats_out) {
        memcpy(stats_out->hist16, s_hist, sizeof(s_hist));
        stats_out->sample_count  = s_samples;
        stats_out->clipped_count = s_clipped;
        stats_out->clip_pct_x10  = s_samples ? (uint16_t)(((uint64_t)s_clipped * 1000ULL) / s_samples) : 0U;
        stats_out->peak_12b      = (uint16_t)s_peak;
    }

    return out_pos;
}

/* ---------- Decoder (Slice Indexing + Parallel-Safe Slice Decode) ---------- */

int s5r2_index_slices(const uint8_t *in, size_t in_len,
                      uint32_t height,
                      s5r2_slice_info_t *slices_out, size_t slices_cap)
{
    if (!in || height < 2U || (height & 1U)) return -1;
    size_t pos = 0U;
    uint32_t y = 0U;
    int count = 0;

    while (y < height) {
        if (pos + sizeof(s5r2_slice_hdr_t) > in_len) return -2;
        s5r2_slice_hdr_t sh;
        read_slice_hdr(in + pos, &sh);
        if (sh.magic != S5R2_SLICE_MAGIC) return -3;
        if (sh.rows < 2U || (sh.rows & 1U) || sh.rows > S5R2_SLICE_ROWS || y + sh.rows > height) return -4;
        if (sh.code_bits < 6U || sh.code_bits > 12U) return -5;
        if (pos + sizeof(s5r2_slice_hdr_t) + sh.payload_bytes > in_len) return -6;
        uint8_t model = 0U;
        if (sh.flags & S5R2_SLICE_FLAG_NOISE_ISO) {
            if (sh.payload_bytes < S5R2_SLICE_EXT_BYTES) return -8;
            model = in[pos + sizeof(s5r2_slice_hdr_t)];
            if (model == 0U || model > S5R2_ISO_STEPS || !sh.k_x1000) return -8;
        }
        if (slices_out && (size_t)count < slices_cap) {
            slices_out[count].offset      = pos;
            slices_out[count].y0          = y;
            slices_out[count].hdr         = sh;
            slices_out[count].noise_model = model;
        }
        pos += sizeof(s5r2_slice_hdr_t) + sh.payload_bytes;
        y += sh.rows;
        count++;
    }
    if (slices_out && (size_t)count > slices_cap) return -7;
    return count;
}

typedef struct {
    const uint8_t *src;
    size_t         pos;
    size_t         len;
    uint64_t       acc;
    uint32_t       nbits;
} s5r2_br_t;

static inline void s5r2_br_refill(s5r2_br_t *r)
{
    while (r->nbits <= 56U && r->pos < r->len) {
        r->acc |= ((uint64_t)r->src[r->pos++] << r->nbits);
        r->nbits += 8U;
    }
}

static inline bool s5r2_br_get(s5r2_br_t *r, uint32_t k, uint32_t *out)
{
    if (k == 0U) { *out = 0U; return true; }
    if (r->nbits < k) {
        s5r2_br_refill(r);
        if (r->nbits < k) return false;
    }
    *out = (uint32_t)(r->acc & ((1ULL << k) - 1ULL));
    r->acc   >>= k;
    r->nbits -= k;
    return true;
}

static inline bool s5r2_decode_sym(s5r2_br_t *r, uint32_t k, uint32_t code_bits,
                                   int32_t pred, uint16_t max_code,
                                   int32_t *val_out, uint32_t *u_out)
{
    if (r->nbits < 32U) s5r2_br_refill(r);
    if (r->nbits == 0U) return false;

    /* Count trailing zeros (LSB-first unary prefix) */
    uint32_t avail = r->nbits;
    uint64_t low   = r->acc;
    uint32_t q;
    if (low == 0ULL) {
        q = avail;
    } else {
        q = (uint32_t)__builtin_ctzll(low);
    }

    if (q < S5R2_Q_LIMIT) {
        uint32_t need = q + 1U + k;
        if (r->nbits < need) {
            s5r2_br_refill(r);
            if (r->nbits < need) return false;
        }
        r->acc   >>= (q + 1U);
        r->nbits -= (q + 1U);
        uint32_t rem = (k > 0U) ? (uint32_t)(r->acc & ((1ULL << k) - 1ULL)) : 0U;
        r->acc   >>= k;
        r->nbits -= k;
        uint32_t u = (q << k) | rem;
        int32_t err = (int32_t)((u >> 1) ^ (0U - (u & 1U)));
        int32_t v = pred + err;
        if (v < 0 || v > (int32_t)max_code) return false;
        *val_out = v;
        *u_out   = u;
        return true;
    }

    if (q == S5R2_Q_LIMIT) {
        uint32_t need = (S5R2_Q_LIMIT + 1U) + code_bits;
        if (r->nbits < need) {
            s5r2_br_refill(r);
            if (r->nbits < need) return false;
        }
        r->acc   >>= (S5R2_Q_LIMIT + 1U);
        r->nbits -= (S5R2_Q_LIMIT + 1U);
        uint32_t v = (uint32_t)(r->acc & ((1ULL << code_bits) - 1ULL));
        r->acc   >>= code_bits;
        r->nbits -= code_bits;
        if (v > (uint32_t)max_code) return false;
        int32_t err = (int32_t)v - pred;
        *val_out = (int32_t)v;
        *u_out   = (((uint32_t)err << 1) ^ (uint32_t)(err >> 31));
        return true;
    }

    return false;
}

int s5r2_decode_slice(const uint8_t *frame_in, size_t frame_len,
                      const s5r2_slice_info_t *sl,
                      uint16_t *dst_u16, uint32_t width)
{
    if (!g_s5r2_inited) s5r2_codec_init();
    if (!frame_in || !sl || !dst_u16 || width < 16U || width > S5R2_MAX_W || (width & 1U)) return -1;
    const s5r2_slice_hdr_t *sh = &sl->hdr;
    if (sl->offset + sizeof(s5r2_slice_hdr_t) + sh->payload_bytes > frame_len) return -2;

    const uint8_t *pay = frame_in + sl->offset + sizeof(s5r2_slice_hdr_t);
    size_t         plen = sh->payload_bytes;
    uint8_t        model = 0U;
    if (sh->flags & S5R2_SLICE_FLAG_NOISE_ISO) {
        if (plen < S5R2_SLICE_EXT_BYTES || !(sh->flags & S5R2_SLICE_FLAG_BRICE)) return -10;
        model = pay[0];
        if (model == 0U || model > S5R2_ISO_STEPS || !sh->k_x1000) return -10;
        pay  += S5R2_SLICE_EXT_BYTES;
        plen -= S5R2_SLICE_EXT_BYTES;
    }
    const uint32_t srows = sh->rows;
    const uint32_t code_bits = sh->code_bits;
    const uint16_t max_code  = sh->max_code;
    const uint32_t max_k = (code_bits > 1U) ? (code_bits - 1U) : 1U;
    const int32_t  init_val = (int32_t)(max_code >> 2);

    if (sh->flags & S5R2_SLICE_FLAG_BRICE) {
        const bool v2 = (sh->flags & S5R2_SLICE_FLAGS_BRICE2) == S5R2_SLICE_FLAGS_BRICE2;
        if ((sh->flags & (S5R2_SLICE_FLAG_NOISE_V3 | S5R2_SLICE_FLAG_NOISE_ISO)) && sh->k_x1000) {
            const uint16_t *d16;
            int idx = find_k_step(sh->k_x1000);
            if (s5r2_k_ladder[idx] == sh->k_x1000 && model == g_tab_model) {
                d16 = g_v3_dec[idx];
            } else {
#if defined(LB_STUDIO_BUILD) || defined(LANTERN_HOST_TEST)
                /* Studio decodes clips of any model on many threads: one table per thread,
                 * kept while the model and k stay the same (AUTO changes k now and then). */
                static _Thread_local uint16_t tl_dec[S5R2_V3_MAX_CODES];
                static _Thread_local uint32_t tl_key = 0U;
                uint32_t key = 0x80000000U | ((uint32_t)model << 16) | sh->k_x1000;
                if (tl_key != key) {
                    (void)s5r2_build_model_lut(model, sh->k_x1000, NULL, tl_dec, NULL, NULL);
                    tl_key = key;
                }
                d16 = tl_dec;
#else
                uint16_t custom16[S5R2_V3_MAX_CODES];
                (void)s5r2_build_model_lut(model, sh->k_x1000, NULL, custom16, NULL, NULL);
                d16 = custom16;
#endif
            }
            return v2 ? brice2_decode_slice(pay, plen, srows, sl->y0, dst_u16, width, code_bits, max_code, d16, 0U)
                      : brice_decode_slice(pay, plen, srows, sl->y0, dst_u16, width, code_bits, max_code, d16, 0U);
        }
        /* Linear: 12-bit (LL12) or 10-bit (LOSSLESS10). */
        const uint32_t lin_shift = (sh->flags & S5R2_SLICE_FLAG_10B_LIN) ? 6U : 4U;
        return v2 ? brice2_decode_slice(pay, plen, srows, sl->y0, dst_u16, width, code_bits, max_code, NULL, lin_shift)
                  : brice_decode_slice(pay, plen, srows, sl->y0, dst_u16, width, code_bits, max_code, NULL, lin_shift);
    }

    /* Determine reconstruction map */
    const uint16_t *dec_lut = NULL;
    uint16_t custom_dec[1024];
    uint8_t  out_shift = 4U;

    if (sh->k_x1000 == 0U) {
        out_shift = (sh->flags & S5R2_SLICE_FLAG_10B_LIN) ? 6U : 4U;
    } else if ((sh->flags & S5R2_SLICE_FLAG_NOISE_V2) == 0U && (sh->flags & S5R2_SLICE_FLAG_NOISE_V1) != 0U) {
        /* Backward-compatibility path for earlier v1 clips (RAW031/032/035/044/045) */
        (void)build_noise_lut_ex(sh->k_x1000, true, NULL, custom_dec, NULL);
        dec_lut = custom_dec;
        out_shift = 4U;
    } else {
        int idx = find_k_step(sh->k_x1000);
        if (s5r2_k_ladder[idx] == sh->k_x1000) {
            dec_lut = g_s5r2_dec[idx];
        } else {
            (void)build_noise_lut_ex(sh->k_x1000, false, NULL, custom_dec, NULL);
            dec_lut = custom_dec;
        }
        out_shift = 4U;
    }

    s5r2_br_t br;
    br.src   = pay;
    br.pos   = 0U;
    br.len   = plen;
    br.acc   = 0ULL;
    br.nbits = 0U;

    if (sh->flags & S5R2_SLICE_FLAG_BLK16) {
        const uint32_t mask = (1U << code_bits) - 1U;
        const uint32_t nb   = (width + 15U) / 16U;
        const uint32_t hb   = (nb + 1U) / 2U;
        const size_t   hdr_total = (4U + (size_t)hb + 3U) & ~((size_t)3U);
        size_t rpos = 0U;

        for (uint32_t ry = 0; ry < srows; ry++) {
            if (rpos + hdr_total > plen) return -6;
            const uint8_t *rhdr = pay + rpos;
            uint32_t prefix = rd_le32(rhdr);
            uint32_t p0 = prefix & 0xFFFU;
            uint32_t p1 = (prefix >> 12) & 0xFFFU;
            if (p0 > max_code || p1 > max_code) return -7;
            const uint8_t *nib = rhdr + 4U;

            /* Validate block widths and compute exact 32-bit word count for this row */
            size_t row_bits = 0U;
            for (uint32_t b = 0; b < nb; b++) {
                uint32_t bw = (b & 1U) ? ((uint32_t)nib[b >> 1] >> 4) : ((uint32_t)nib[b >> 1] & 0x0FU);
                if (bw > code_bits) return -8;
                uint32_t x = b * 16U;
                uint32_t cnt = (x + 16U <= width) ? 16U : (width - x);
                row_bits += (size_t)cnt * (size_t)bw;
            }
            size_t row_words = (row_bits + 31U) >> 5;
            size_t row_bytes = hdr_total + row_words * 4U;
            if (rpos + row_bytes > plen) return -9;

            const uint8_t *rpay = rhdr + hdr_total;
            size_t   wpos  = 0U;
            size_t   wlen  = row_words * 4U;
            uint64_t acc   = 0ULL;
            uint32_t nbits = 0U;

            uint16_t *drow = dst_u16 + (size_t)(sl->y0 + ry) * (size_t)width;
            for (uint32_t b = 0; b < nb; b++) {
                uint32_t bw = (b & 1U) ? ((uint32_t)nib[b >> 1] >> 4) : ((uint32_t)nib[b >> 1] & 0x0FU);
                uint32_t x  = b * 16U;
                uint32_t cnt = (x + 16U <= width) ? 16U : (width - x);
                uint32_t bw_mask = (bw > 0U) ? ((1U << bw) - 1U) : 0U;

                if (bw == 0U) {
                    for (uint32_t i = 0; i < cnt; i += 2U) {
                        drow[x + i + 0U] = dec_lut ? (uint16_t)(dec_lut[p0] << 4) : (uint16_t)(p0 << out_shift);
                        drow[x + i + 1U] = dec_lut ? (uint16_t)(dec_lut[p1] << 4) : (uint16_t)(p1 << out_shift);
                    }
                    continue;
                }
                for (uint32_t i = 0; i < cnt; i += 2U) {
                    if (nbits < bw * 2U && wpos + 4U <= wlen) {
                        acc |= ((uint64_t)rd_le32(rpay + wpos) << nbits);
                        wpos += 4U;
                        nbits += 32U;
                    }
                    uint32_t u0 = (uint32_t)(acc & bw_mask);
                    acc >>= bw;
                    nbits -= bw;
                    int32_t d0 = (int32_t)((u0 >> 1) ^ (0U - (u0 & 1U)));
                    p0 = ((uint32_t)((int32_t)p0 + d0)) & mask;
                    if (p0 > max_code) p0 = max_code;

                    uint32_t u1 = (uint32_t)(acc & bw_mask);
                    acc >>= bw;
                    nbits -= bw;
                    int32_t d1 = (int32_t)((u1 >> 1) ^ (0U - (u1 & 1U)));
                    p1 = ((uint32_t)((int32_t)p1 + d1)) & mask;
                    if (p1 > max_code) p1 = max_code;

                    drow[x + i + 0U] = dec_lut ? (uint16_t)(dec_lut[p0] << 4) : (uint16_t)(p0 << out_shift);
                    drow[x + i + 1U] = dec_lut ? (uint16_t)(dec_lut[p1] << 4) : (uint16_t)(p1 << out_shift);
                }
            }
            rpos += row_bytes;
        }
        return 0;
    }

    if (sh->flags & S5R2_SLICE_FLAG_RAW) {
        for (uint32_t ry = 0; ry < srows; ry++) {
            uint16_t *drow = dst_u16 + (size_t)(sl->y0 + ry) * (size_t)width;
            for (uint32_t x = 0; x < width; x++) {
                uint32_t sym = 0U;
                if (!s5r2_br_get(&br, code_bits, &sym)) return -3;
                if (sym > max_code) sym = max_code;
                drow[x] = dec_lut ? (uint16_t)(dec_lut[sym] << 4) : (uint16_t)(sym << out_shift);
            }
        }
        return 0;
    }

    /* Decode quantized codes directly into dst_u16 first (zero heap, zero huge stack buffer!),
     * so row (ry - 2) is immediately available as raw codes for MED prediction, then expand
     * all symbols in-place to 16-bit linear at the end of the slice! */
    s5r2_ctx_t ctx[4][S5R2_N_CTX];
    uint32_t init_A = (code_bits >= 11U) ? 64U : (code_bits >= 9U) ? 24U : 12U;
    for (uint32_t ch = 0; ch < 4U; ch++) {
        for (uint32_t g = 0; g < S5R2_N_CTX; g++) {
            ctx[ch][g].A = init_A;
            ctx[ch][g].N = 4U;
        }
    }

    for (uint32_t ry = 0; ry < srows; ry++) {
        uint16_t *drow = dst_u16 + (size_t)(sl->y0 + ry) * (size_t)width;
        const uint16_t *prow = (ry >= 2U)
            ? (dst_u16 + (size_t)(sl->y0 + ry - 2U) * (size_t)width)
            : NULL;
        const uint32_t rpar = ry & 1U;
        s5r2_ctx_t *ctx0 = ctx[rpar * 2U + 0U];
        s5r2_ctx_t *ctx1 = ctx[rpar * 2U + 1U];

        int32_t a0 = init_val, a1 = init_val;
        int32_t c0 = init_val, c1 = init_val;

        for (uint32_t x = 0; x < width; x += 2U) {
            int32_t b0 = prow ? (int32_t)prow[x + 0U] : a0;
            int32_t b1 = prow ? (int32_t)prow[x + 1U] : a1;

            /* Even column */
            {
                int32_t pred = (x == 0U) ? (prow ? b0 : init_val)
                             : (prow ? med_predict(a0, b0, c0) : a0);
                int32_t gval = prow ? (iabs32(b0 - c0) + iabs32(a0 - c0)) : iabs32(a0 - c0);
                s5r2_ctx_t *st = &ctx0[grad_to_ctx(gval)];
                uint32_t k = rice_k_from_ctx(st, max_k);
                int32_t v0 = 0;
                uint32_t u0 = 0U;
                if (!s5r2_decode_sym(&br, k, code_bits, pred, max_code, &v0, &u0)) return -4;
                ctx_update(st, u0);
                drow[x + 0U] = (uint16_t)v0;
                c0 = b0;
                a0 = v0;
            }
            /* Odd column */
            {
                int32_t pred = (x == 0U) ? (prow ? b1 : init_val)
                             : (prow ? med_predict(a1, b1, c1) : a1);
                int32_t gval = prow ? (iabs32(b1 - c1) + iabs32(a1 - c1)) : iabs32(a1 - c1);
                s5r2_ctx_t *st = &ctx1[grad_to_ctx(gval)];
                uint32_t k = rice_k_from_ctx(st, max_k);
                int32_t v1 = 0;
                uint32_t u1 = 0U;
                if (!s5r2_decode_sym(&br, k, code_bits, pred, max_code, &v1, &u1)) return -5;
                ctx_update(st, u1);
                drow[x + 1U] = (uint16_t)v1;
                c1 = b1;
                a1 = v1;
            }
        }
    }

    /* Expand codes in-place to 16-bit linear */
    uint16_t *base = dst_u16 + (size_t)sl->y0 * (size_t)width;
    size_t n = (size_t)srows * (size_t)width;
    if (dec_lut) {
        for (size_t i = 0; i < n; i++) base[i] = (uint16_t)(dec_lut[base[i]] << 4);
    } else {
        for (size_t i = 0; i < n; i++) base[i] = (uint16_t)(base[i] << out_shift);
    }
    return 0;
}

int s5r2_decode_frame(const uint8_t *in, size_t in_len,
                      uint16_t *dst_u16, uint32_t width, uint32_t height)
{
    if (!g_s5r2_inited) s5r2_codec_init();
    s5r2_slice_info_t slices[128];
    int n = s5r2_index_slices(in, in_len, height, slices, 128U);
    if (n <= 0) return n ? n : -1;
    for (int i = 0; i < n; i++) {
        int rc = s5r2_decode_slice(in, in_len, &slices[i], dst_u16, width);
        if (rc != 0) return rc;
    }
    return 0;
}

bool s5r2_frame_params(const uint8_t *in, size_t in_len, uint16_t *k_x1000_out, uint8_t *flags_out)
{
    if (!in || in_len < sizeof(s5r2_slice_hdr_t)) return false;
    s5r2_slice_hdr_t sh;
    read_slice_hdr(in, &sh);
    if (sh.magic != S5R2_SLICE_MAGIC) return false;
    if (k_x1000_out) *k_x1000_out = sh.k_x1000;
    if (flags_out) *flags_out = sh.flags;
    return true;
}

uint16_t s5r2_white_level_v3(uint16_t k_x1000)
{
    return s5r2_white_level_model(0U, k_x1000);
}

uint16_t s5r2_white_level_model(uint8_t model, uint16_t k_x1000)
{
    if (!g_s5r2_inited) s5r2_codec_init();
    const uint32_t clip16 = 3999U << 4;
    int idx = find_k_step(k_x1000);
    if (s5r2_k_ladder[idx] == k_x1000 && model == g_tab_model)
        return g_v3_dec[idx][g_v3_enc[idx][s5r2_v3_index(clip16)]];
    uint16_t dec[S5R2_V3_MAX_CODES], lo[S5R2_V3_MAX_CODES];
    uint32_t n = s5r2_build_model_lut(model, k_x1000, NULL, dec, lo, NULL);
    uint32_t c = 0U;
    while (c + 1U < n && lo[c + 1U] <= clip16) c++;
    return dec[c];
}

uint16_t s5r2_white_level(s5rv_codec_t codec, uint16_t k_x1000)
{
    if (!g_s5r2_inited) s5r2_codec_init();
    if (codec == S5RV_CODEC_LOSSLESS10) {
        /* 3999 >> 2 = 999 in 10-bit -> 999 << 6 = 63936 */
        return (uint16_t)((3999U >> 2) << 6);
    }
    if (codec == S5RV_CODEC_S5R2_LL12 || k_x1000 == 0U) {
        return (uint16_t)(3999U << 4);
    }
    uint16_t enc[4096], dec[1024];
    (void)s5r2_build_noise_lut(k_x1000, enc, dec, NULL);
    return (uint16_t)(dec[enc[3999U]] << 4);
}

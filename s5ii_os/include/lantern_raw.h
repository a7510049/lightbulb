#ifndef LANTERN_RAW_H
#define LANTERN_RAW_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ============================================================================
 * Lumix Lightbulb OS — Direct Internal Bayer RAW Video Container (S5RV v1)
 * & Pure-Integer ARM64 Codec (0 FP/NEON, 0 LSE)
 *
 * Append-only, self-describing, crash-recoverable container saved as .BIN
 * (guaranteed Panasonic DFS visibility). Every file/frame/end header carries
 * a CRC-32/ISO-HDLC checksum so truncated or overwritten files parse cleanly.
 * ============================================================================ */

#define S5RV_FILE_MAGIC   0x56523553U  /* "S5RV" */
#define S5RV_FRAME_MAGIC  0x52463553U  /* "S5FR" */
#define S5RV_END_MAGIC    0x4E453553U  /* "S5EN" */
#define S5RV_AUDIO_MAGIC  0x55413553U  /* "S5AU" */
#define S5RV_VERSION      1U

typedef enum {
    S5RV_CODEC_RAW16      = 0,  /* Uncompressed 16-bit LE (exact SRO0 output, stride-stripped) */
    S5RV_CODEC_RAW12P     = 1,  /* Uncompressed 12-bit packed (px >> 4, 2 px / 3 B) */
    S5RV_CODEC_LOSSLESS12 = 2,  /* Bit-exact 12-bit linear (px >> 4) + Block-16 same-color DPCM */
    S5RV_CODEC_LOG8_DPCM  = 3,  /* 12->8-bit PWL shot-noise Log-RAW + Block-16 DPCM (4:1 HQ) */
    S5RV_CODEC_LOG9_DPCM  = 4,  /* 12->9-bit PWL shot-noise Log-RAW + Block-16 DPCM (1:1 shadows) */
    S5RV_CODEC_LOG8_RAW   = 5,  /* Ultra-fast 12->8-bit PWL Log-RAW (NO DPCM, ~5-8 ms CPU!) */
    S5RV_CODEC_HW12P      = 6,  /* Hardware 12-bit packed directly from SRO0_P2M (0 ms CPU!) */
    S5RV_CODEC_LOG7_DPCM  = 7,  /* 12->7-bit PWL Lossy RAW + Block-16 DPCM (5:1 Cinema HQ, V30!) */
    S5RV_CODEC_LOG6_DPCM  = 8,  /* 12->6-bit PWL Lossy RAW + Block-16 DPCM (6:1 Compact, V30!) */
    S5RV_CODEC_LOSSLESS10 = 9,  /* S5RAW2 10-bit linear (px >> 6), lossless after the cut; bands in the shadows */
    S5RV_CODEC_S5R2_LL12  = 10, /* S5RAW2 12-bit linear (px >> 4), lossless after the cut */
    S5RV_CODEC_S5R2_HQ    = 11, /* S5RAW2 noise-matched 1.00 sigma (noise model v3; 0.75 before) */
    S5RV_CODEC_S5R2_STD   = 12, /* S5RAW2 noise-matched 1.25 sigma (V60 at 3K open gate; 1.00 before) */
    S5RV_CODEC_S5R2_CMP   = 13, /* S5RAW2 noise-matched 1.50 sigma */
    S5RV_CODEC_S5R2_V30   = 14, /* S5RAW2 noise-matched 2.00 sigma */
    S5RV_CODEC_COUNT      = 15,
} s5rv_codec_t;

typedef enum {
    S5RV_CROP_FULL  = 0,  /* Native live-view sensor size (e.g. 2008x1344 or 2984x1992) */
    S5RV_CROP_16_9  = 1,  /* Centered 16:9 hardware crop on SRO0_P2M */
    S5RV_CROP_239   = 2,  /* Centered 2.39:1 CinemaScope hardware crop on SRO0_P2M */
    S5RV_CROP_1080P = 3,  /* Centered 1920x1080 (clamped to active sensor) */
    S5RV_CROP_COUNT = 4,
} s5rv_crop_t;

typedef enum {
    S5RV_REC_STREAM = 0,  /* Continuous ping-pong DMA + async 4 MiB SD streaming (V30!) */
    S5RV_REC_BURST  = 1,  /* Max-FPS DDR burst into 64 MiB ring, then encode + flush to SD */
    S5RV_REC_COUNT  = 2,
} s5rv_rec_mode_t;

#define S5RV_FLAG_PAYLOAD_CRC     (1U << 0)
#define S5RV_FLAG_SPLIT_CONT      (1U << 1)
#define S5RV_FLAG_AUDIO_CHUNKS    (1U << 2) /* S5AU audio chunks are interleaved with frames */
#define S5RV_FLAG_DPCM_XBLK       (1U << 3) /* DPCM blocks predict their first pixels from the previous block */
/* Upper 16 bits of flags passed to s5rv_codec_encode_rows(): optional S5R2 k_x1000 override */
#define S5RV_FLAG_S5R2_K_SHIFT    16U
#define S5RV_FLAG_S5R2_K_MASK     0xFFFF0000U
/* The S5II sensor saturates at ~63995 (16-bit), 3999 in the codecs' 12-bit domain. */
#define S5RV_CLIP_12B               3984U
/* Frame header flags (s5rv_frame_hdr_t.flags) */
#define S5RV_FRAME_FLAG_CRC         (1U << 0)
#define S5RV_FRAME_CODEC_SHIFT      8U     /* bits 8..11: this frame's codec + 1 (0 = the file's codec) */
#define S5RV_FRAME_CODEC_MASK       (0xFU << S5RV_FRAME_CODEC_SHIFT)
#define S5RV_DEFAULT_SPLIT_BYTES  3758096384ULL /* 3.5 GiB safe FAT32 rollover threshold */
#define S5RV_SPLIT_NEVER          0xFFFFFFFFFFFFFFFFULL /* one file per take (exFAT) */
#define S5RV_AUDIO_RATE_HZ        48000U

/* Audio chunk flags */
#define S5RV_AUDIO_FLAG_GAP_BEFORE  (1U << 0) /* blocks were lost just before this chunk */
#define S5RV_AUDIO_FLAG_4CH_PAGES   (1U << 1) /* compacted from 4-channel split pages (CH1/2 kept) */

typedef struct {
    uint32_t magic;         /* +0x00: S5RV_FILE_MAGIC */
    uint16_t version;       /* +0x04: 1 */
    uint16_t header_bytes;  /* +0x06: 64 */
    uint32_t width;         /* +0x08: active Bayer width (even) */
    uint32_t height;        /* +0x0C: active Bayer height (even) */
    uint16_t bits_in;       /* +0x10: source bits (16 for SRO0 P2MCTL=0x300) */
    uint16_t black_level;   /* +0x12: black level in source units (512 for SRO0 16-bit) */
    uint8_t  cfa_phase;     /* +0x14: 0=RGGB, 1=GRBG, 2=GBRG, 3=BGGR */
    uint8_t  codec_id;      /* +0x15: s5rv_codec_t */
    uint8_t  rec_mode;      /* +0x16: s5rv_rec_mode_t */
    uint8_t  crop_id;       /* +0x17: s5rv_crop_t */
    uint32_t cntvct_hz;     /* +0x18: 24000000 */
    uint32_t p2m_ctl;       /* +0x1C: SRO0 P2MCTL */
    uint32_t p2m_ofs;       /* +0x20: SRO0 P2MOFS */
    uint32_t flags;         /* +0x24: S5RV_FLAG_* */
    uint64_t start_ticks;   /* +0x28: CNTVCT at recording start */
    uint32_t fps_num;       /* +0x30: detected sensor rational FPS num (0=legacy) */
    uint32_t fps_den;       /* +0x34: detected sensor rational FPS den (0=legacy) */
    uint32_t sensor_meta;   /* +0x38: [23:0]=sensor_hz*100, [31:24]=split segment idx */
    uint32_t header_crc32;  /* +0x3C: CRC-32/ISO-HDLC over bytes 0..59 */
} s5rv_file_hdr_t;

typedef struct {
    uint32_t hist16[16];     /* 16-bin true-RAW monochrome histogram (0..4095) */
    uint32_t sample_count;   /* total sampled Bayer pixels */
    uint32_t clipped_count;  /* sampled pixels with 12-bit >= S5RV_CLIP_12B */
    uint16_t clip_pct_x10;   /* 0..1000 = 0.0% .. 100.0% highlight clip */
    uint16_t peak_12b;       /* peak 12-bit sensor value observed */
} s5rv_exposure_stats_t;

typedef struct {
    uint32_t magic;         /* +0x00: S5RV_FRAME_MAGIC */
    uint32_t seq;           /* +0x04: 0-based frame sequence */
    uint64_t ticks;         /* +0x08: 24 MHz CNTVCT at PWF completion */
    uint32_t payload_bytes; /* +0x10: compressed payload byte length */
    uint32_t payload_crc32; /* +0x14: CRC32 of payload (0 if S5RV_FLAG_PAYLOAD_CRC unset) */
    uint16_t encode_us;     /* +0x18: CPU encode duration in us (clamped to 65535) */
    uint16_t flags;         /* +0x1A: bit 0 = payload_crc_valid */
    uint32_t header_crc32;  /* +0x1C: CRC-32/ISO-HDLC over bytes 0..27 */
} s5rv_frame_hdr_t;

/* Audio chunk, interleaved between frames when S5RV_FLAG_AUDIO_CHUNKS is set.
 * Payload: 16-bit LE stereo PCM at S5RV_AUDIO_RATE_HZ. Sample n of the take
 * (first_sample + i) was captured at about
 *   start_ticks - block_frames * cntvct_hz / rate + n * cntvct_hz / rate
 * since start_ticks is when the first block of block_frames arrived. */
typedef struct {
    uint32_t magic;         /* +0x00: S5RV_AUDIO_MAGIC */
    uint32_t seq;           /* +0x04: 0-based chunk sequence in the take */
    uint64_t start_ticks;   /* +0x08: CNTVCT of the take's first audio block (same in every chunk) */
    uint32_t payload_bytes; /* +0x10: PCM bytes (multiple of 4) */
    uint32_t first_sample;  /* +0x14: stereo sample index of the first sample, from the take start */
    uint16_t block_frames;  /* +0x18: stereo samples per capture block */
    uint16_t flags;         /* +0x1A: S5RV_AUDIO_FLAG_* */
    uint32_t header_crc32;  /* +0x1C: CRC-32/ISO-HDLC over bytes 0..27 */
} s5rv_audio_hdr_t;

typedef struct {
    uint32_t magic;         /* +0x00: S5RV_END_MAGIC */
    uint32_t frame_count;   /* +0x04: total frames written */
    uint64_t total_bytes;   /* +0x08: file bytes prior to footer */
    uint64_t end_ticks;     /* +0x10: 24 MHz CNTVCT at stop */
    uint32_t dropped;       /* +0x18: dropped / timeout frames */
    uint32_t footer_crc32;  /* +0x1C: CRC-32/ISO-HDLC over bytes 0..27 */
} s5rv_end_hdr_t;

#ifndef __cplusplus
_Static_assert(sizeof(s5rv_file_hdr_t)  == 64, "s5rv_file_hdr_t must be 64 B");
_Static_assert(sizeof(s5rv_frame_hdr_t) == 32, "s5rv_frame_hdr_t must be 32 B");
_Static_assert(sizeof(s5rv_end_hdr_t)   == 32, "s5rv_end_hdr_t must be 32 B");
_Static_assert(sizeof(s5rv_audio_hdr_t) == 32, "s5rv_audio_hdr_t must be 32 B");
#else
static_assert(sizeof(s5rv_file_hdr_t)  == 64, "s5rv_file_hdr_t must be 64 B");
static_assert(sizeof(s5rv_frame_hdr_t) == 32, "s5rv_frame_hdr_t must be 32 B");
static_assert(sizeof(s5rv_end_hdr_t)   == 32, "s5rv_end_hdr_t must be 32 B");
static_assert(sizeof(s5rv_audio_hdr_t) == 32, "s5rv_audio_hdr_t must be 32 B");
#endif

/* Pure-integer CRC-32/ISO-HDLC (zlib polynomial 0xEDB88320) */
uint32_t s5rv_crc32(const void *data, size_t len);

/* Initialize static 12->8 and 12->9 PWL lookup tables (idempotent, ~0.05 ms) */
void     s5rv_codec_init(void);

/* Worst-case encoded byte bound for a single frame (returns 0 if invalid args) */
size_t   s5rv_codec_bound(s5rv_codec_t codec, uint32_t width, uint32_t height);

/* Encode a 16-bit LE Bayer frame (row_stride_bytes >= width*2) into out[0..cap),
 * optionally computing true-RAW 16-bin histogram & highlight clip % in the same pass!
 * Returns encoded byte length (>0) on success, 0 on error/overflow. */
size_t   s5rv_codec_encode_ex(s5rv_codec_t codec,
                              const uint16_t *src_u16, uint32_t width, uint32_t height,
                              uint32_t row_stride_bytes,
                              uint8_t *out, size_t out_cap,
                              s5rv_exposure_stats_t *stats_out);

size_t   s5rv_codec_encode(s5rv_codec_t codec,
                           const uint16_t *src_u16, uint32_t width, uint32_t height,
                           uint32_t row_stride_bytes,
                           uint8_t *out, size_t out_cap);

/* Decode a compressed payload back to 16-bit LE Bayer pixels (tightly packed width*height u16).
 * For 12-bit / Log8 / Log9 codecs, output is reconstructed to 12-bit (0..4095) shifted << 4
 * into 16-bit LE so all codecs share the exact same 16-bit linear black=512 / white=65535 scale!
 * Returns 0 on success, <0 on malformed input. */
int      s5rv_codec_decode(s5rv_codec_t codec,
                           const uint8_t *in, size_t in_len,
                           uint16_t *dst_u16, uint32_t width, uint32_t height);

int      s5rv_codec_decode_ex(s5rv_codec_t codec, uint32_t flags,
                              const uint8_t *in, size_t in_len,
                              uint16_t *dst_u16, uint32_t width, uint32_t height);

/* Block-16 DPCM codecs (LOSSLESS12, LOG6/7/8/9) can be encoded in row bands, e.g. one band per
 * CPU core: each row is self-contained, so bands concatenated in row order equal a whole-frame
 * encode. row_bound is the room one row may need (band buffers are sized rows * row_bound). */
bool     s5rv_codec_is_dpcm(s5rv_codec_t codec);
size_t   s5rv_codec_row_bound(s5rv_codec_t codec, uint32_t width);
size_t   s5rv_codec_encode_rows(s5rv_codec_t codec, uint32_t flags,
                                const uint16_t *src_u16, uint32_t width, uint32_t y0, uint32_t y1,
                                uint32_t row_stride_bytes,
                                uint8_t *out, size_t out_cap,
                                s5rv_exposure_stats_t *stats_out, bool keepalive);

const char *s5rv_codec_name(s5rv_codec_t codec);
const char *s5rv_crop_name(s5rv_crop_t crop);
const char *s5rv_rec_mode_name(s5rv_rec_mode_t mode);

#endif /* LANTERN_RAW_H */

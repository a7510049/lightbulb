// Direct Internal Bayer RAW (S5RV v1) decoder, DaVinci Resolve CinemaDNG 1.4
// exporter, fast Bayer preview demosaicker, and SD card speed/endurance parser.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/result.h"
#include "core/sd_card.h"

namespace lb {

// ---------------------------------------------------------------------------
// SD Card Write Speed & 64 MiB Endurance Benchmark (DATA/SDBENCH.TXT)
// ---------------------------------------------------------------------------
enum class SdCardGrade {
  Unknown = 0,
  TooSlow,     // < 20 MB/s: burst only / upgrade card
  FairBasic,   // 20..31.9 MB/s: 1080p/2K Scope Lossy continuous + DDR burst
  GoodV30,     // 32..49.9 MB/s: 3K 2.39:1 / 2K OG Lossy continuous + 3K burst
  GreatV60,    // 50..104.9 MB/s: 3K OG Lossy & 2K OG Lossless continuous
  ExcellentV90 // >= 105 MB/s: 3K & 2K Lossless continuous RAW ready
};

struct SdBenchSweep {
  std::string label;        // "64K", "256K", "1M", "4M"
  uint32_t chunk_bytes = 0;
  double mbps = 0.0;
  uint32_t min_ms = 0, avg_ms = 0, max_ms = 0;
  int rc = 0;
};

struct SdModeCompat {
  std::string label;
  double needed_mbps = 0.0;
  bool continuous_ok = false;  // true = streams continuously; false = DDR Burst only
};

struct SdBenchReport {
  bool exists = false;
  std::filesystem::path path;
  std::string schema;
  double best_mbps = 0.0;
  uint32_t best_chunk_kib = 0;
  uint32_t max_stall_ms = 0;
  bool stalls_ok = true;
  // Pass 5: 64 MiB Sustained Endurance Stress Test (post-SLC cache verification)
  bool has_64m_endurance = false;
  double sustained_64m_mbps = 0.0;
  double sustained_tail_mbps = 0.0;
  double sustained_min_chunk_mbps = 0.0;
  uint32_t sustained_max_ms = 0;
  bool slc_drop_detected = false;
  std::vector<SdBenchSweep> sweeps;
  SdCardGrade grade = SdCardGrade::Unknown;
  std::string grade_badge;     // e.g. "Good (V30 OK)"
  std::string headline;        // plain-English summary
  std::string advice;          // actionable guidance for the user
  std::vector<SdModeCompat> modes;
};

SdBenchReport parse_sdbench_text(const std::string& text);
std::optional<SdBenchReport> read_sd_bench(const std::filesystem::path& sd_root);

// ---------------------------------------------------------------------------
// S5RV v1 Direct Bayer RAW Clip Inspector, Player & CinemaDNG 1.4 Exporter
// ---------------------------------------------------------------------------
// Random access to a clip file: a normal path, or (Android) a card file opened
// through the system's document API (/saf/... paths). One reader per thread.
class RawFileReader {
 public:
  static Result<std::unique_ptr<RawFileReader>> open(const std::filesystem::path& p);
  virtual ~RawFileReader() = default;
  virtual uint64_t size() const = 0;
  virtual bool read_at(uint64_t off, void* dst, size_t n) = 0;
};

constexpr uint32_t kRawAudioRate = 48000;  // S5AU chunks: 16-bit stereo at 48 kHz

// One S5AU audio chunk inside a clip.
struct RawAudioChunk {
  uint64_t payload_offset = 0;
  uint32_t payload_bytes = 0;
  uint32_t first_sample = 0;  // stereo sample index from the take's audio start
  uint16_t flags = 0;         // bit 0: audio was lost just before this chunk
};

struct RawClipInfo {
  std::filesystem::path path;
  std::string name;            // e.g. "RAW002.BIN"
  std::string stem;            // e.g. "RAW002"
  uint64_t file_bytes = 0;
  uint32_t width = 0, height = 0;
  uint16_t bits_in = 16;
  uint16_t black_level = 512;
  uint8_t cfa_phase = 0;       // 0=RGGB, 1=GRBG, 2=GBRG, 3=BGGR
  uint8_t codec_id = 0;        // 0..8 (AUTO quality clips: the top codec; frames say their own)
  uint8_t rec_mode = 0;        // 0=STREAM, 1=BURST
  uint32_t file_flags = 0;     // S5RV_FLAG_* (bit 3: cross-block DPCM)
  bool auto_quality = false;   // frames carry their own codec (bits 8..11 of the frame flags)
  uint8_t crop_id = 0;
  uint32_t cntvct_hz = 24000000;
  uint32_t frame_count = 0;
  uint32_t dropped = 0;
  double fps_measured = 0.0;
  double sensor_hz = 0.0;
  int32_t fps_num = 24, fps_den = 1;
  uint8_t segment_idx = 0;
  bool has_footer = false;
  bool truncated = false;
  std::filesystem::path audio_wav_path;  // matching RAWnnn.WAV sidecar if present (older clips)
  // Audio recorded into the clip itself (S5AU chunks, Lightbulb OS 1.8+).
  bool audio_in_clip = false;
  uint32_t audio_chunks = 0;
  uint32_t audio_gaps = 0;           // chunks that follow lost audio
  uint64_t audio_start_ticks = 0;    // CNTVCT when the first audio block arrived
  uint16_t audio_block_frames = 0;   // samples in that block (captured before start_ticks)
  uint64_t audio_first_sample = 0;   // range of samples present in this file
  uint64_t audio_end_sample = 0;
  std::string codec_name;
  std::string cfa_name;
  std::string mode_name;
};

struct RawFrameEntry {
  uint32_t seq = 0;
  uint64_t ticks = 0;
  uint64_t payload_offset = 0;  // byte offset of compressed payload in .BIN
  uint32_t payload_bytes = 0;
  uint32_t payload_crc32 = 0;
  uint16_t encode_us = 0;
  uint16_t flags = 0;
  float dt_ms = 0.0f;           // interval from previous frame (ms)
};

struct RawClipDetail {
  RawClipInfo info;
  std::vector<RawFrameEntry> frames;
  double avg_encode_ms = 0.0;
  double max_encode_ms = 0.0;
  double avg_mbps = 0.0;
  double compression_ratio = 1.0;  // vs 16-bit uncompressed
  std::string sidecar_txt;
  std::vector<RawAudioChunk> audio;  // sorted by first_sample
  // ISO set in Lightbulb when recording (the S5RAW 2 ISO noise model of the first frame);
  // 0 = not recorded (older clips, ISO not set, other codecs).
  uint32_t iso = 0;
};

struct RawPreviewImage {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> rgba;       // width * height * 4 (RGBA8 sRGB)
  std::array<uint32_t, 64> hist_luma{};
  float clipped_pct = 0.0f;
  float wb_gain_r = 1.0f, wb_gain_b = 1.0f;  // the white balance used (G = 1), for the export
};

struct RawExportOptions {
  int32_t fps_num = 0;          // 0 = use auto-snapped clip FPS
  int32_t fps_den = 1;
  uint32_t start_frame = 0;     // inclusive
  uint32_t end_frame = 0;       // 0 = export through last frame (exclusive if > 0)
  std::filesystem::path audio_wav_path;  // optional explicit WAV override
  float wb_gain_r = 0, wb_gain_b = 0;    // white balance written as AsShotNeutral; 0 = daylight
  bool fill_gaps = true;                 // repeat the last frame over dropped frames (keeps real time)
  bool write_audio = true;               // write <STEM>.wav (from the clip's audio or its WAV sidecar)
  // DNG sample depth (12 and 10: noise-matched curve + LinearizationTable, see DngFrameParams):
  //   12 + dng_lj92=true  : Blackmagic CinemaDNG Lossless JPEG (TIFF Compression=7, ~50-65% smaller)
  //   10 + dng_lj92=true  : 10-bit Lossless JPEG (smallest; exact for LOSSLESS10 unless debanded)
  //   16 + dng_lj92=false : Uncompressed 16-bit linear (baseline, opens everywhere)
  //   12 + dng_lj92=false : 12-bit packed (25% smaller)
  //   8  + dng_lj92=false : 8-bit LOG codes + LinearizationTable (half size, exact for LOG8/7/6)
  uint8_t dng_bits = 16;
  bool dng_lj92 = false;                 // true = Lossless JPEG (LJ92, TIFF Compression = 7)
  bool deband = true;                    // smooth steps coarser than the noise (not for 8-bit)
  uint8_t antialias = 0;                 // s5rv_antialias strength (not for 8-bit)
  bool timecode = true;                  // write SMPTE TimeCodes and ReelName (Resolve's audio sync)
  uint32_t iso = 0;                      // ISO as shot (EXIF ISOSpeedRatings); 0 = not written
  // Name of the sequence folder; "{clip}" is replaced by the clip name (RAW028). Empty = "{clip}_CinemaDNG".
  std::string folder_name;
  // When that folder already exists, use "<name>_2", "<name>_3", ... instead of writing into it.
  bool new_folder_if_exists = true;
};

// The sequence folder name for a clip: the template with {clip} filled in, characters that
// Windows, macOS or Linux refuse in a file name replaced by "_".
std::string cinemadng_folder_name(const std::string& tmpl, const std::string& clip_stem);
// `parent / name`, or the first of `parent / name_2`, `name_3`, ... that does not exist yet.
std::filesystem::path unused_folder(const std::filesystem::path& parent, const std::string& name);

struct RawExportReport {
  std::filesystem::path out_dir;
  uint32_t frames_exported = 0;
  uint32_t frames_repeated = 0;  // extra DNGs that fill dropped-frame gaps
  uint64_t bytes_written = 0;
  uint32_t width = 0, height = 0;
  int32_t fps_num = 24, fps_den = 1;
  bool audio_copied = false;
  uint64_t audio_samples = 0;    // WAV length written from the clip's own audio
  std::string codec_name;
};

std::pair<int32_t, int32_t> snap_cinema_fps(double fps);
Result<RawClipInfo> inspect_s5rv_clip(const std::filesystem::path& clip_path);
Result<RawClipDetail> inspect_s5rv_clip_detailed(const std::filesystem::path& clip_path);
// A file name fit to show: Android document ids and content:// tails arrive URI-encoded with
// their volume and folders ("82DF-5E33%3ADATA%2FRAW006.BIN"). Decodes %XX and keeps only the
// part after the last '/' or ':' ("RAW006.BIN"). Plain names pass through unchanged.
std::string display_file_name(const std::string& raw);

std::vector<RawClipInfo> scan_sd_raw_clips(const std::filesystem::path& sd_root);
void forget_raw_clip_cache();

inline constexpr uint32_t kS5rvFlagDpcmXblk = 1U << 3;  // file header: DPCM continues across blocks

// A frame's quantisation curve ("curve key"): the codec id in bits 0..7, for S5RAW2 noise-matched
// frames the frame's k in milli-sigma in bits 8..23 (AUTO changes it from frame to frame),
// kS5rvCurveV3 for frames with noise model v3 or an ISO model, and in bits 25..31 the ISO noise
// model id (s5r2_iso_model_of; 0 = model v3). A bare codec id means that codec's default curve.
inline constexpr uint32_t kS5rvCurveV3 = 1U << 24;
inline constexpr uint32_t kS5rvCurveModelShift = 25;
inline uint8_t s5rv_curve_codec(uint32_t curve) { return static_cast<uint8_t>(curve & 0xFFU); }
inline uint8_t s5rv_curve_noise_model(uint32_t curve) {
  return static_cast<uint8_t>((curve >> kS5rvCurveModelShift) & 0x7FU);
}

// Decode a single S5RV compressed frame payload into 16-bit LE Bayer pixels.
// file_flags: the clip's header flags (cross-block DPCM changes the DPCM codecs' layout).
// curve_out (optional): the frame's curve key, for s5rv_deband, s5rv_white_level and the DNG writer.
Result<std::vector<uint16_t>> decode_s5rv_payload(uint8_t codec_id,
                                                  const uint8_t* payload, size_t len,
                                                  uint32_t width, uint32_t height,
                                                  uint32_t file_flags = 0,
                                                  uint32_t* curve_out = nullptr);

// The codec of one frame: frame flags bits 8..11 hold codec + 1 in AUTO quality clips.
inline uint8_t s5rv_frame_codec(const RawClipInfo& info, uint16_t frame_flags) {
  uint32_t c = (frame_flags >> 8) & 0xFU;
  return c ? static_cast<uint8_t>(c - 1U) : info.codec_id;
}

// Fast random-access decode of one frame from an inspected S5RV clip. Pass a reader
// to reuse an open file (decode threads keep one each).
Result<std::vector<uint16_t>> decode_s5rv_frame_at(const RawClipDetail& clip, size_t frame_idx,
                                                   RawFileReader* reader = nullptr,
                                                   uint32_t* curve_out = nullptr);

// The audio sample (stereo index from the take's audio start) captured at CNTVCT `ticks`.
// Sample 0 arrived in the first block at audio_start_ticks, so it was captured
// audio_block_frames samples earlier.
double raw_audio_sample_at_ticks(const RawClipInfo& info, uint64_t ticks);

// Fills n stereo samples (L,R interleaved) starting at absolute sample `first`,
// with silence where the clip holds no audio (before, after, or in a gap).
void read_clip_audio(const RawClipDetail& clip, RawFileReader& reader, int64_t first, size_t n, int16_t* out_lr);

// 16-bit PCM WAV file.
Status write_wav_s16(const std::filesystem::path& path, const int16_t* samples, size_t frames,
                     uint16_t channels, uint32_t rate);

// Fast 2x2 Bayer superpixel demosaic -> RGBA8 preview + 64-bin luma histogram.
// wb_preset: 0=Daylight (D65), 1=Tungsten (3200K), 2=Auto Gray-World.
// view_mode: 0=Rec.709 LUT (filmic sRGB), 1=Panasonic V-Log (flat wide-gamut log).
// white_level: the decoded clip point (s5rv_white_level), 0 = the sensor's.
// full_res: one RGB pixel per sensor pixel (bilinear from the 3x3 Bayer neighbourhood) for
// inspecting focus and noise; same colour, slower (several threads).
RawPreviewImage demosaic_bayer_preview(const uint16_t* pixels_u16le,
                                       uint32_t width, uint32_t height,
                                       uint16_t black_level,
                                       uint8_t cfa_phase,
                                       float exposure_ev = 0.0f,
                                       int wb_preset = 0,
                                       int view_mode = 0,
                                       uint16_t white_level = 0,
                                       bool full_res = false);

// The decoded value of a sensor-clipped pixel for this curve key or codec id (the DNG WhiteLevel).
// The sensor saturates at ~63995; LOG codecs decode it to the middle of the top bin it falls in.
uint16_t s5rv_white_level(uint32_t curve);

// Camera R and B gains (G = 1) for a white surface in daylight (D65) and tungsten (2856 K),
// from the DC-S5M2 colour matrix.
std::pair<float, float> s5m2_daylight_gains();
std::pair<float, float> s5m2_tungsten_gains();

// LOG and noise-matched codecs (and 10-bit linear): replaces each pixel by a local mean of its
// colour held inside its code's bin, so smooth gradients lose their steps while every pixel still
// agrees with the recorded code. Bins the sensor noise already hides are left alone.
// curve: the frame's curve key (decode_s5rv_payload's curve_out) or a codec id.
// threads: the four CFA colours can run in parallel (about 25 MB each for a 3K frame).
void s5rv_deband(uint16_t* pixels, uint32_t curve, uint32_t width, uint32_t height, int threads = 1);

// Anti-alias (an export option). The S5 II has no optical low-pass filter and its 2x2 binned
// readout keeps detail up to the Bayer limit: finer detail folds back as stair-stepped
// diagonals, false lines and false colour that crawl when anything moves (RAW100's crane).
// This demosaics the frame, softens the luma just below the Bayer limit (where the folded detail
// lands), smooths the colour ratios (false colour) and writes it back as the same Bayer mosaic,
// so any debayer gets cleaner input. It acts only where there is detail above the sensor noise:
// flat areas and grain stay as recorded (no banding at 10-bit). Pixels near clipped ones stay
// untouched. strength: kAntiAliasOff / Light / Strong. curve: the frame's curve key (noise model).
inline constexpr uint8_t kAntiAliasOff = 0, kAntiAliasLight = 1, kAntiAliasStrong = 2;
void s5rv_antialias(uint16_t* pixels, uint32_t curve, uint32_t width, uint32_t height,
                    uint16_t black_level, uint8_t cfa_phase, uint8_t strength, int threads = 1);
const char* antialias_name(uint8_t strength);  // "off", "light", "strong"

// Build a single CinemaDNG 1.4 frame in memory (used by both disk export and Virtual DNG).
// 16-bit linear; 12-bit and 10-bit as a noise-matched curve plus LinearizationTable (12-bit steps
// are 0.2 sigma of the sensor noise, 10-bit 0.8 sigma; LOSSLESS10 clips stay linear and exact at
// 10-bit unless debanded); uncompressed or LJ92 (Compression=7); 8-bit LOG codes for LOG clips.
struct DngFrameParams {
  uint32_t width = 0, height = 0;
  uint16_t black_level = 512;
  uint16_t white_level = 0;
  uint8_t  cfa_phase = 0;
  uint32_t codec_id = 0;       // the frame's curve key (or a bare codec id)
  bool     debanded = false;   // pixels went through s5rv_deband or s5rv_antialias (no longer the
                               // recorded codes: 10-bit then never cuts to linear)
  int32_t  fps_num = 24, fps_den = 1;
  float    wb_gain_r = 0, wb_gain_b = 0;
  uint8_t  dng_bits = 16;
  bool     dng_lj92 = false;
  int64_t  timecode_frame = -1;
  std::string reel;
  uint32_t iso = 0;            // ISO as shot, 0 = none
};

// Exact byte size of an uncompressed CinemaDNG frame without decoding pixels (for O(1) Virtual DNG stat).
uint64_t cinemadng_uncompressed_size(const DngFrameParams& p);

// Materialize a complete CinemaDNG file (uncompressed or LJ92 lossless compressed) in memory.
Result<std::vector<uint8_t>> build_cinemadng_frame(const DngFrameParams& p,
                                                   const uint16_t* pixels_u16le,
                                                   uint8_t* bits_used_out = nullptr);

// Build a Broadcast WAV (RIFF WAVE + EBU Tech 3285 bext + fmt + data) from clip S5AU audio.
std::vector<uint8_t> build_bwf_wav_header(uint64_t stereo_frames,
                                          uint32_t sample_rate,
                                          uint64_t time_reference_samples,
                                          const std::string& description);

// Write a single DaVinci Resolve-ready Adobe CinemaDNG 1.1 / DNG 1.4 16-bit CFA file.
Status write_cinemadng_16bit(const std::filesystem::path& path,
                             const uint16_t* pixels_u16le,
                             uint32_t width, uint32_t height,
                             uint16_t black_level,
                             uint8_t cfa_phase,
                             int32_t fps_num, int32_t fps_den,
                             float wb_gain_r = 0, float wb_gain_b = 0,
                             uint16_t white_level = 0);

// Write a single Lossless JPEG (LJ92, TIFF Compression = 7) CinemaDNG file (Blackmagic format).
Status write_cinemadng_lj92(const std::filesystem::path& path,
                            const uint16_t* pixels_u16le,
                            uint32_t width, uint32_t height,
                            uint16_t black_level,
                            uint8_t cfa_phase,
                            int32_t fps_num, int32_t fps_den,
                            uint8_t precision = 12,
                            float wb_gain_r = 0, float wb_gain_b = 0,
                            uint16_t white_level = 0);

// Export an S5RV .BIN clip into <out_dir>/<STEM>_CinemaDNG/<STEM>_000000.dng ... + manifest.json
Result<RawExportReport> export_s5rv_to_cinemadng(const std::filesystem::path& clip_path,
                                                 const std::filesystem::path& out_parent_dir,
                                                 const Progress& progress = nullptr,
                                                 const RawExportOptions& opt = {});

}  // namespace lb

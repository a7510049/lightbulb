// Cross-platform Virtual CinemaDNG filesystem engine (zero OS dependencies).
// Exposes a folder of S5RV / S5RAW2 .BIN masters (or a single .BIN file) as
// virtual DaVinci Resolve-ready CinemaDNG directories with on-demand DNG
// synthesis (16-bit, 12-bit packed, 8-bit LOG+LUT, or Blackmagic LJ92),
// Broadcast WAV (bext) audio, and thread-safe LRU caching.
//
// Mounted on Linux (libfuse3), macOS (macFUSE), and Windows (WinFsp) via
// the companion lightbulb-vdng binary.
#pragma once

#include <cstdint>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/raw_dng.h"
#include "core/result.h"

namespace lb {

struct VirtualDngOptions {
  uint8_t dng_bits = 12;      // 16, 12, 10, or 8
  bool    dng_lj92 = false;   // false = O(1) instant stat (12b/16b/8b); true = LJ92 compressed (Blackmagic)
  bool    deband = true;
  uint8_t antialias = 0;      // s5rv_antialias strength (not for 8-bit)
  bool    fill_gaps = true;
  bool    timecode = true;
  float   wb_gain_r = 0.0f;   // 0 = daylight D65
  float   wb_gain_b = 0.0f;
  uint32_t iso = 0;           // ISO as shot (EXIF), 0 = none
  size_t  cache_frames = 24;  // LRU materialized DNG frames kept in RAM
};

struct VirtualStat {
  bool     exists = false;
  bool     is_dir = false;
  uint64_t size = 0;
  int64_t  mtime_sec = 0;
};

class VirtualDngFs {
 public:
  VirtualDngFs() = default;
  ~VirtualDngFs() = default;

  // Scan source (a single .BIN clip, a DATA folder, or an SD card root containing DATA/).
  Status open(const std::filesystem::path& source, VirtualDngOptions opt = {});

  VirtualStat stat(const std::string& vpath) const;
  std::vector<std::string> readdir(const std::string& vpath) const;
  // Returns bytes copied (>= 0), or < 0 if path does not exist / read failed.
  int read(const std::string& vpath, uint64_t offset, uint8_t* dst, size_t count) const;

  size_t clip_count() const { return clips_.size(); }
  std::vector<std::string> clip_names() const;
  const VirtualDngOptions& options() const { return opt_; }

 private:
  struct VirtualFrame {
    uint32_t src_idx = 0;     // index in RawClipDetail::frames
    uint32_t out_idx = 0;     // output sequence index (000000..)
    uint64_t uncomp_size = 0; // exact byte size when dng_lj92 == false
    std::string filename;     // e.g. "RAW026_000000.dng"
  };

  struct VirtualClip {
    std::string stem;
    RawClipDetail detail;
    int64_t mtime_sec = 0;
    std::vector<VirtualFrame> timeline;
    std::unordered_map<std::string, size_t> frame_by_name;
    std::string wav_name;
    uint64_t wav_size = 0;
    int64_t  wav_first_sample = 0;
    uint64_t wav_num_samples = 0;
    std::vector<uint8_t> wav_header;     // BWF header for in-clip S5AU audio
    std::filesystem::path wav_sidecar;   // non-empty if legacy external .WAV
    std::string manifest_json;
  };

  struct CacheKey {
    size_t clip_idx = 0;
    uint32_t out_idx = 0;
    bool operator==(const CacheKey& o) const { return clip_idx == o.clip_idx && out_idx == o.out_idx; }
  };
  struct CacheKeyHash {
    size_t operator()(const CacheKey& k) const {
      return std::hash<uint64_t>{}((static_cast<uint64_t>(k.clip_idx) << 32) | k.out_idx);
    }
  };
  struct CacheEntry {
    CacheKey key;
    std::shared_ptr<std::vector<uint8_t>> bytes;
  };

  std::shared_ptr<std::vector<uint8_t>> materialize_dng(size_t clip_idx, uint32_t out_idx) const;
  bool parse_path(const std::string& vpath, size_t& clip_idx, std::string& leaf) const;

  VirtualDngOptions opt_;
  std::vector<VirtualClip> clips_;
  std::unordered_map<std::string, size_t> clip_by_stem_;

  mutable std::mutex cache_mu_;
  mutable std::list<CacheEntry> lru_;
  mutable std::unordered_map<CacheKey, std::list<CacheEntry>::iterator, CacheKeyHash> lru_map_;
  mutable std::mutex io_mu_;
};

}  // namespace lb

// Cross-platform Virtual CinemaDNG filesystem engine implementation.
#include "core/virtual_dng.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <thread>

#include "nlohmann/json.hpp"

namespace lb {

namespace fs = std::filesystem;

namespace {

int64_t file_mtime_sec(const fs::path& p) {
  std::error_code ec;
  auto ft = fs::last_write_time(p, ec);
  if (ec) return 1700000000LL;
  auto sys = std::chrono::time_point_cast<std::chrono::seconds>(
      ft - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
  return sys.time_since_epoch().count();
}

std::string to_upper(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

}  // namespace

Status VirtualDngFs::open(const fs::path& source, VirtualDngOptions opt) {
  opt_ = opt;
  if (opt_.cache_frames < 2) opt_.cache_frames = 2;
  clips_.clear();
  clip_by_stem_.clear();
  {
    std::lock_guard lk(cache_mu_);
    lru_.clear();
    lru_map_.clear();
  }

  std::error_code ec;
  std::vector<fs::path> bin_files;
  if (fs::is_regular_file(source, ec)) {
    bin_files.push_back(source);
  } else if (fs::is_directory(source, ec)) {
    fs::path scan_dir = source;
    if (fs::is_directory(source / "DATA", ec)) {
      bool has_bins_here = false;
      for (auto& e : fs::directory_iterator(source, ec)) {
        if (e.is_regular_file(ec) && to_upper(e.path().extension().string()) == ".BIN") {
          has_bins_here = true;
          break;
        }
      }
      if (!has_bins_here) scan_dir = source / "DATA";
    }
    for (auto& e : fs::directory_iterator(scan_dir, ec)) {
      if (!e.is_regular_file(ec)) continue;
      std::string up = to_upper(e.path().filename().string());
      if (up.size() >= 5 && up.substr(up.size() - 4) == ".BIN") {
        bin_files.push_back(e.path());
      }
    }
    std::sort(bin_files.begin(), bin_files.end());
  } else {
    return err("Virtual DNG source does not exist: " + source.string());
  }

  for (const auto& bp : bin_files) {
    auto det = inspect_s5rv_clip_detailed(bp);
    if (!det || det->frames.empty()) continue;

    VirtualClip vc;
    vc.stem = det->info.stem;
    vc.mtime_sec = file_mtime_sec(bp);
    vc.detail = std::move(*det);
    const auto& info = vc.detail.info;
    const auto& frames = vc.detail.frames;

    const double period_ticks = (info.fps_num > 0 && info.fps_den > 0 && info.cntvct_hz > 0)
                                    ? static_cast<double>(info.cntvct_hz) * info.fps_den / info.fps_num
                                    : 0.0;
    constexpr int64_t kMaxRepeat = 240;
    uint64_t prev_ticks = 0;
    uint32_t out_idx = 0;
    bool have_prev = false;

    auto add_frame = [&](uint32_t src_idx) {
      VirtualFrame vf;
      vf.src_idx = src_idx;
      vf.out_idx = out_idx;
      char fname[64];
      std::snprintf(fname, sizeof fname, "%s_%06u.dng", vc.stem.c_str(), static_cast<unsigned>(out_idx));
      vf.filename = fname;
      if (!opt_.dng_lj92) {
        DngFrameParams fp;
        fp.width = info.width; fp.height = info.height;
        fp.black_level = info.black_level; fp.cfa_phase = info.cfa_phase;
        fp.codec_id = s5rv_frame_codec(info, frames[src_idx].flags);
        fp.fps_num = info.fps_num; fp.fps_den = info.fps_den;
        fp.wb_gain_r = opt_.wb_gain_r; fp.wb_gain_b = opt_.wb_gain_b;
        fp.dng_bits = opt_.dng_bits; fp.dng_lj92 = false;
        fp.debanded = (opt_.deband || opt_.antialias != kAntiAliasOff) && opt_.dng_bits != 8;
        fp.white_level = s5rv_white_level(fp.codec_id);
        fp.iso = opt_.iso ? opt_.iso : vc.detail.iso;  // the setting, else what Lightbulb recorded
        if (opt_.timecode) {
          fp.timecode_frame = static_cast<int64_t>(out_idx);
          fp.reel = vc.stem;
        }
        vf.uncomp_size = cinemadng_uncompressed_size(fp);
      }
      vc.frame_by_name[vf.filename] = vc.timeline.size();
      vc.timeline.push_back(std::move(vf));
      ++out_idx;
    };

    for (uint32_t i = 0; i < static_cast<uint32_t>(frames.size()); ++i) {
      if (opt_.fill_gaps && have_prev && period_ticks > 0.0 && frames[i].ticks > prev_ticks) {
        int64_t missing = std::llround(static_cast<double>(frames[i].ticks - prev_ticks) / period_ticks) - 1;
        missing = std::clamp<int64_t>(missing, 0, kMaxRepeat);
        for (int64_t k = 0; k < missing; ++k) add_frame(i - 1U);
      }
      add_frame(i);
      prev_ticks = frames[i].ticks;
      have_prev = true;
    }

    // Audio: in-clip S5AU -> virtual Broadcast WAV (bext); else legacy external sidecar .WAV
    if (info.audio_in_clip && !vc.detail.audio.empty()) {
      vc.wav_name = vc.stem + ".wav";
      const double first_s = raw_audio_sample_at_ticks(info, frames.front().ticks);
      double len_sec = 0.0;
      if (opt_.fill_gaps && info.fps_num > 0) {
        len_sec = static_cast<double>(vc.timeline.size()) * info.fps_den / info.fps_num;
      } else {
        uint64_t span = frames.back().ticks - frames.front().ticks;
        len_sec = static_cast<double>(span) / info.cntvct_hz + (period_ticks > 0 ? period_ticks / info.cntvct_hz : 0.0);
      }
      vc.wav_first_sample = std::llround(first_s);
      vc.wav_num_samples  = static_cast<uint64_t>(std::max(0.0, std::round(len_sec * kRawAudioRate)));
      vc.wav_header       = build_bwf_wav_header(vc.wav_num_samples, kRawAudioRate, 0ULL,
                                                 vc.stem + " (" + info.codec_name + ")");
      vc.wav_size         = vc.wav_header.size() + vc.wav_num_samples * 4ULL;
    } else if (!info.audio_wav_path.empty() && fs::is_regular_file(info.audio_wav_path, ec)) {
      vc.wav_name    = vc.stem + ".wav";
      vc.wav_sidecar = info.audio_wav_path;
      vc.wav_size    = fs::file_size(info.audio_wav_path, ec);
    }

    nlohmann::json man = {
        {"virtual", true},
        {"source", bp.filename().string()},
        {"camera", "Panasonic DC-S5M2"},
        {"width", info.width},
        {"height", info.height},
        {"cfa", info.cfa_name},
        {"codec", info.codec_name},
        {"fps_num", info.fps_num},
        {"fps_den", info.fps_den},
        {"dng_bits", opt_.dng_bits},
        {"dng_lj92", opt_.dng_lj92},
        {"frame_count", vc.timeline.size()},
        {"audio_wav", vc.wav_name},
    };
    vc.manifest_json = man.dump(2) + "\n";

    std::string key = vc.stem;
    int suffix = 2;
    while (clip_by_stem_.count(key)) key = vc.stem + "_" + std::to_string(suffix++);
    vc.stem = key;
    clip_by_stem_[vc.stem] = clips_.size();
    clips_.push_back(std::move(vc));
  }

  return {};
}

std::vector<std::string> VirtualDngFs::clip_names() const {
  std::vector<std::string> out;
  out.reserve(clips_.size());
  for (const auto& c : clips_) out.push_back(c.stem);
  return out;
}

bool VirtualDngFs::parse_path(const std::string& vpath, size_t& clip_idx, std::string& leaf) const {
  leaf.clear();
  if (vpath.empty() || vpath == "/") return false;
  size_t s = 0;
  while (s < vpath.size() && vpath[s] == '/') ++s;
  if (s >= vpath.size()) return false;
  size_t slash = vpath.find('/', s);
  std::string dir = (slash == std::string::npos) ? vpath.substr(s) : vpath.substr(s, slash - s);
  auto it = clip_by_stem_.find(dir);
  if (it == clip_by_stem_.end()) return false;
  clip_idx = it->second;
  if (slash != std::string::npos) {
    size_t ls = slash + 1;
    while (ls < vpath.size() && vpath[ls] == '/') ++ls;
    if (ls < vpath.size()) {
      leaf = vpath.substr(ls);
      if (leaf.find('/') != std::string::npos) return false;
    }
  }
  return true;
}

std::shared_ptr<std::vector<uint8_t>> VirtualDngFs::materialize_dng(size_t clip_idx, uint32_t out_idx) const {
  CacheKey key{clip_idx, out_idx};
  {
    std::lock_guard lk(cache_mu_);
    auto it = lru_map_.find(key);
    if (it != lru_map_.end()) {
      lru_.splice(lru_.begin(), lru_, it->second);
      return it->second->bytes;
    }
  }

  const auto& vc = clips_[clip_idx];
  if (out_idx >= vc.timeline.size()) return nullptr;
  const auto& vf = vc.timeline[out_idx];
  const auto& info = vc.detail.info;
  const auto& fe = vc.detail.frames[vf.src_idx];

  std::vector<uint16_t> pix;
  uint32_t fcurve = s5rv_frame_codec(info, fe.flags);
  {
    // Serialize file reads to avoid seeking contention across FUSE worker threads
    std::lock_guard lk(io_mu_);
    auto dec = decode_s5rv_frame_at(vc.detail, vf.src_idx, nullptr, &fcurve);
    if (!dec) return nullptr;
    pix = std::move(*dec);
  }

  const int threads = static_cast<int>(std::clamp(std::thread::hardware_concurrency(), 1U, 4U));
  const bool deband = opt_.deband && opt_.dng_bits != 8;
  const bool aa = opt_.antialias != kAntiAliasOff && opt_.antialias <= kAntiAliasStrong && opt_.dng_bits != 8;
  if (deband) s5rv_deband(pix.data(), fcurve, info.width, info.height, threads);
  if (aa) s5rv_antialias(pix.data(), fcurve, info.width, info.height, info.black_level, info.cfa_phase,
                         opt_.antialias, threads);
  const bool debanded = deband || aa;  // no longer the recorded codes

  DngFrameParams fp;
  fp.width = info.width; fp.height = info.height;
  fp.black_level = info.black_level; fp.cfa_phase = info.cfa_phase;
  fp.codec_id = fcurve;
  fp.debanded = debanded;
  fp.fps_num = info.fps_num; fp.fps_den = info.fps_den;
  fp.wb_gain_r = opt_.wb_gain_r; fp.wb_gain_b = opt_.wb_gain_b;
  fp.dng_bits = opt_.dng_bits; fp.dng_lj92 = opt_.dng_lj92;
  fp.white_level = s5rv_white_level(fcurve);
  fp.iso = opt_.iso ? opt_.iso : vc.detail.iso;
  if (opt_.timecode) {
    fp.timecode_frame = static_cast<int64_t>(vf.out_idx);
    fp.reel = vc.stem;
  }
  auto dng = build_cinemadng_frame(fp, pix.data());
  if (!dng) return nullptr;
  auto sp = std::make_shared<std::vector<uint8_t>>(std::move(*dng));

  {
    std::lock_guard lk(cache_mu_);
    auto it = lru_map_.find(key);
    if (it == lru_map_.end()) {
      lru_.push_front(CacheEntry{key, sp});
      lru_map_[key] = lru_.begin();
      while (lru_.size() > opt_.cache_frames) {
        lru_map_.erase(lru_.back().key);
        lru_.pop_back();
      }
    }
  }
  return sp;
}

VirtualStat VirtualDngFs::stat(const std::string& vpath) const {
  VirtualStat st;
  if (vpath == "/" || vpath.empty()) {
    st.exists = true;
    st.is_dir = true;
    st.mtime_sec = clips_.empty() ? 1700000000LL : clips_.front().mtime_sec;
    return st;
  }
  size_t ci = 0;
  std::string leaf;
  if (!parse_path(vpath, ci, leaf)) return st;
  const auto& vc = clips_[ci];
  st.mtime_sec = vc.mtime_sec;
  if (leaf.empty()) {
    st.exists = true;
    st.is_dir = true;
    return st;
  }
  if (leaf == "manifest.json") {
    st.exists = true;
    st.size = vc.manifest_json.size();
    return st;
  }
  if (!vc.wav_name.empty() && leaf == vc.wav_name) {
    st.exists = true;
    st.size = vc.wav_size;
    return st;
  }
  auto fit = vc.frame_by_name.find(leaf);
  if (fit == vc.frame_by_name.end()) return st;
  const auto& vf = vc.timeline[fit->second];
  st.exists = true;
  if (!opt_.dng_lj92) {
    st.size = vf.uncomp_size;
  } else {
    auto bytes = materialize_dng(ci, vf.out_idx);
    if (!bytes) { st.exists = false; return st; }
    st.size = bytes->size();
  }
  return st;
}

std::vector<std::string> VirtualDngFs::readdir(const std::string& vpath) const {
  std::vector<std::string> out;
  if (vpath == "/" || vpath.empty()) {
    out.reserve(clips_.size());
    for (const auto& c : clips_) out.push_back(c.stem);
    return out;
  }
  size_t ci = 0;
  std::string leaf;
  if (!parse_path(vpath, ci, leaf) || !leaf.empty()) return out;
  const auto& vc = clips_[ci];
  out.reserve(vc.timeline.size() + 2);
  for (const auto& vf : vc.timeline) out.push_back(vf.filename);
  if (!vc.wav_name.empty()) out.push_back(vc.wav_name);
  out.push_back("manifest.json");
  return out;
}

int VirtualDngFs::read(const std::string& vpath, uint64_t offset, uint8_t* dst, size_t count) const {
  if (!dst) return -1;
  if (count == 0) return 0;
  size_t ci = 0;
  std::string leaf;
  if (!parse_path(vpath, ci, leaf) || leaf.empty()) return -1;
  const auto& vc = clips_[ci];

  if (leaf == "manifest.json") {
    if (offset >= vc.manifest_json.size()) return 0;
    size_t n = std::min<size_t>(count, vc.manifest_json.size() - static_cast<size_t>(offset));
    std::memcpy(dst, vc.manifest_json.data() + offset, n);
    return static_cast<int>(n);
  }

  if (!vc.wav_name.empty() && leaf == vc.wav_name) {
    if (offset >= vc.wav_size) return 0;
    size_t want = static_cast<size_t>(std::min<uint64_t>(count, vc.wav_size - offset));
    if (!vc.wav_sidecar.empty()) {
      std::ifstream f(vc.wav_sidecar, std::ios::binary);
      if (!f) return -1;
      f.seekg(static_cast<std::streamoff>(offset));
      f.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(want));
      return static_cast<int>(f.gcount());
    }
    size_t done = 0;
    const size_t hlen = vc.wav_header.size();
    if (offset < hlen) {
      size_t hn = std::min<size_t>(want, hlen - static_cast<size_t>(offset));
      std::memcpy(dst, vc.wav_header.data() + offset, hn);
      done += hn;
      offset += hn;
    }
    if (done < want) {
      uint64_t pcm_off = offset - hlen;
      size_t pcm_want = want - done;
      // Align to 4-byte stereo S16 sample boundaries
      uint64_t s_start = pcm_off / 4ULL;
      size_t lead = static_cast<size_t>(pcm_off % 4ULL);
      size_t s_count = (lead + pcm_want + 3U) / 4U;
      std::vector<int16_t> lr(s_count * 2U);
      {
        std::lock_guard lk(io_mu_);
        auto rd = RawFileReader::open(vc.detail.info.path);
        if (!rd) return -1;
        read_clip_audio(vc.detail, **rd, vc.wav_first_sample + static_cast<int64_t>(s_start), s_count, lr.data());
      }
      // Copy little-endian PCM bytes
      std::vector<uint8_t> tmp(s_count * 4U);
      for (size_t i = 0; i < s_count * 2U; ++i) {
        uint16_t v = static_cast<uint16_t>(lr[i]);
        tmp[i * 2 + 0] = static_cast<uint8_t>(v & 0xFFU);
        tmp[i * 2 + 1] = static_cast<uint8_t>(v >> 8);
      }
      std::memcpy(dst + done, tmp.data() + lead, pcm_want);
      done += pcm_want;
    }
    return static_cast<int>(done);
  }

  auto fit = vc.frame_by_name.find(leaf);
  if (fit == vc.frame_by_name.end()) return -1;
  auto bytes = materialize_dng(ci, vc.timeline[fit->second].out_idx);
  if (!bytes) return -1;
  if (offset >= bytes->size()) return 0;
  size_t n = std::min<size_t>(count, bytes->size() - static_cast<size_t>(offset));
  std::memcpy(dst, bytes->data() + offset, n);
  return static_cast<int>(n);
}

}  // namespace lb

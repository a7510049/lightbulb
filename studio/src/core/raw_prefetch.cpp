#include "core/raw_prefetch.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace lb {

RawFramePrefetch::RawFramePrefetch(int workers, std::function<void()> on_ready) : on_ready_(std::move(on_ready)) {
  workers = std::clamp(workers, 1, 6);
  for (int i = 0; i < workers; ++i) threads_.emplace_back([this] { run(); });
  warm_thread_ = std::thread([this] { warm(); });
}

RawFramePrefetch::~RawFramePrefetch() {
  {
    std::lock_guard lk(mu_);
    stop_ = true;
  }
  cv_.notify_all();
  for (auto& t : threads_) t.join();
  warm_thread_.join();
}

void RawFramePrefetch::set_clip(std::shared_ptr<const RawClipDetail> clip) {
  std::lock_guard lk(mu_);
  clip_ = std::move(clip);
  ++gen_;
  warm_from_ = 0;
  cv_.notify_all();  // an idle worker closes the old clip's file
  queue_.clear();
  done_.clear();
  error_.clear();
}

void RawFramePrefetch::close_files() {
  std::unique_lock lk(mu_);
  clip_.reset();
  ++gen_;
  queue_.clear();
  done_.clear();
  cv_.notify_all();
  cv_.wait_for(lk, std::chrono::seconds(3), [&] { return open_files_ == 0; });
}

void RawFramePrefetch::want(const std::vector<int>& frames, const RawLook& look) {
  {
    std::lock_guard lk(mu_);
    if (!(look == look_)) {
      look_ = look;
      ++gen_;
      done_.clear();
    }
    std::set<int> keep(frames.begin(), frames.end());
    std::erase_if(done_, [&](const auto& kv) { return !keep.count(kv.first); });
    queue_.clear();
    for (int f : frames)
      if (!done_.count(f) && !busy_.count({gen_, f})) queue_.push_back(f);
    if (!frames.empty()) warm_from_ = *std::min_element(frames.begin(), frames.end());
  }
  cv_.notify_all();
}

std::optional<std::pair<int, RawPreviewImage>> RawFramePrefetch::newest_ready(int lo, int hi, const RawLook& look) {
  std::lock_guard lk(mu_);
  if (!(look == look_)) return std::nullopt;
  auto it = done_.upper_bound(hi);
  if (it == done_.begin()) return std::nullopt;
  --it;
  if (it->first < lo) return std::nullopt;
  return std::make_pair(it->first, it->second);
}

std::string RawFramePrefetch::take_error() {
  std::lock_guard lk(mu_);
  return std::exchange(error_, {});
}

void RawFramePrefetch::run() {
  std::unique_ptr<RawFileReader> reader;  // one open file per worker
  std::filesystem::path reader_path;
  std::unique_lock lk(mu_);
  auto has_work = [&] { return stop_ || (!queue_.empty() && clip_); };
  auto other_clip = [&] { return !clip_ || clip_->info.path != reader_path; };
  for (;;) {
    // Never keep the clip open while idle: an open file pins the card, so it cannot be
    // ejected, and a card pulled while open leaves a stale mount that hides the reinserted one.
    if (reader) {
      bool woke = cv_.wait_for(lk, std::chrono::seconds(1), [&] { return has_work() || other_clip(); });
      if (!woke || other_clip()) {
        reader.reset();
        reader_path.clear();
        --open_files_;
        cv_.notify_all();  // close_files() may be waiting
      }
    }
    cv_.wait(lk, has_work);
    if (stop_) return;
    int f = queue_.front();
    queue_.erase(queue_.begin());
    if (done_.count(f) || busy_.count({gen_, f})) continue;
    auto clip = clip_;
    auto look = look_;
    uint64_t gen = gen_;
    busy_.insert({gen, f});
    const bool had_file = reader != nullptr;
    lk.unlock();

    std::string fail;
    std::optional<RawPreviewImage> img;
    if (f >= 0 && static_cast<size_t>(f) < clip->frames.size()) {
      if (!reader || reader_path != clip->info.path) {
        reader.reset();
        auto r = RawFileReader::open(clip->info.path);
        if (r) {
          reader = std::move(*r);
          reader_path = clip->info.path;
        } else {
          fail = r.error();
        }
      }
      if (reader) {
        uint32_t curve = 0;
        auto pix = decode_s5rv_frame_at(*clip, static_cast<size_t>(f), reader.get(), &curve);
        if (pix) {
          if (look.deband) s5rv_deband(pix->data(), curve, clip->info.width, clip->info.height);
          if (look.antialias)
            s5rv_antialias(pix->data(), curve, clip->info.width, clip->info.height, clip->info.black_level,
                           clip->info.cfa_phase, look.antialias, 2);
          img = demosaic_bayer_preview(pix->data(), clip->info.width, clip->info.height, clip->info.black_level,
                                       clip->info.cfa_phase, look.ev, look.wb, look.view,
                                       s5rv_white_level(curve), look.full);
        } else {
          fail = "Frame " + std::to_string(f) + ": " + pix.error();
          reader.reset();  // reopen next time (card may have been reinserted)
        }
      }
    }

    lk.lock();
    open_files_ += int(reader != nullptr) - int(had_file);
    busy_.erase({gen, f});
    if (gen == gen_) {
      if (img) done_[f] = std::move(*img);
      else if (!fail.empty()) error_ = fail;
    }
    if (on_ready_) {
      lk.unlock();
      on_ready_();
      lk.lock();
    }
  }
}

void RawFramePrefetch::warm() {
  constexpr size_t kChunk = 4U << 20;
  std::vector<uint8_t> buf(kChunk);
  std::unique_lock lk(mu_);
  uint64_t seen_gen = ~0ULL;
  for (;;) {
    cv_.wait(lk, [&] { return stop_ || (clip_ && gen_ != seen_gen); });
    if (stop_) return;
    seen_gen = gen_;
    auto clip = clip_;
    if (clip->frames.empty()) continue;
    const auto& last = clip->frames.back();
    const uint64_t end = last.payload_offset + last.payload_bytes;
    uint64_t pos = 0;
    ++open_files_;
    lk.unlock();
    auto opened = RawFileReader::open(clip->info.path);
    std::unique_ptr<RawFileReader> rd = opened ? std::move(*opened) : nullptr;
    lk.lock();
    while (rd && !stop_ && clip_ == clip) {
      // Read from the play head on: what lies behind it is not needed again soon.
      const int from = std::clamp(warm_from_, 0, static_cast<int>(clip->frames.size()) - 1);
      pos = std::max<uint64_t>(pos, clip->frames[static_cast<size_t>(from)].payload_offset);
      if (pos >= end) {
        // Done (or ahead of everything): wait for the play head to move back or a new clip.
        cv_.wait_for(lk, std::chrono::seconds(1));
        if (warm_from_ == from) break;
        continue;
      }
      const size_t n = static_cast<size_t>(std::min<uint64_t>(kChunk, end - pos));
      lk.unlock();
      const bool ok = rd->read_at(pos, buf.data(), n);
      lk.lock();
      if (!ok) break;
      pos += n;
    }
    lk.unlock();
    rd.reset();  // closed before it counts as closed
    lk.lock();
    --open_files_;
    cv_.notify_all();  // close_files() may be waiting
  }
}

}  // namespace lb

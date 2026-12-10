// Decodes and demosaics RAW frames on worker threads, ahead of the play head, so the
// player never waits on the card or the CPU on the UI thread. A further thread reads the clip
// ahead of the play head into the system's file cache: a card reader on a USB 2 link
// (~30 MB/s) cannot feed 3K open gate in real time, but a clip opened a moment before play
// then plays from memory for longer.
#pragma once

#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "core/raw_dng.h"

namespace lb {

struct RawLook {
  float ev = 0.0f;
  int wb = 0;
  int view = 0;
  bool deband = false;
  uint8_t antialias = 0;  // s5rv_antialias strength
  bool full = false;  // one RGB pixel per sensor pixel (zoomed in), else half resolution
  bool operator==(const RawLook&) const = default;
};

class RawFramePrefetch {
 public:
  // on_ready runs on a worker thread whenever a frame finishes (use it to wake the UI).
  RawFramePrefetch(int workers, std::function<void()> on_ready);
  ~RawFramePrefetch();
  RawFramePrefetch(const RawFramePrefetch&) = delete;
  RawFramePrefetch& operator=(const RawFramePrefetch&) = delete;

  void set_clip(std::shared_ptr<const RawClipDetail> clip);  // null stops all work
  // Stops all work and waits (up to 3 s) until no file of the clip is open, e.g. before an eject.
  void close_files();
  // Frames wanted next, most urgent first; replaces the previous list and drops
  // finished frames that are no longer wanted.
  void want(const std::vector<int>& frames, const RawLook& look);
  // The newest finished frame in [lo, hi] for this look (a copy), or nothing.
  std::optional<std::pair<int, RawPreviewImage>> newest_ready(int lo, int hi, const RawLook& look);
  std::string take_error();

 private:
  void run();
  void warm();

  std::mutex mu_;
  std::condition_variable cv_;
  std::vector<std::thread> threads_;
  std::function<void()> on_ready_;
  bool stop_ = false;
  std::shared_ptr<const RawClipDetail> clip_;
  uint64_t gen_ = 0;  // bumps on clip or look change
  RawLook look_;
  std::vector<int> queue_;
  std::set<std::pair<uint64_t, int>> busy_;
  std::map<int, RawPreviewImage> done_;
  std::string error_;
  int open_files_ = 0;  // clip files the workers hold open
  int warm_from_ = 0;   // the earliest frame wanted: read-ahead starts there
  std::thread warm_thread_;
};

}  // namespace lb

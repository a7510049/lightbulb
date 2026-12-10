#pragma once

#include <condition_variable>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/result.h"

namespace lb {

// The camera OS folder inside a checkout (s5ii_os, or s5ii_lantern in older ones).
std::filesystem::path os_dir(const std::filesystem::path& repo);

struct Settings {
  // Where the Lightbulb checkout lives (contains s5ii_os/). Needed for live USB.
  std::string repo_root;
  // Optional explicit BULB.TXT; default is <repo_root>/s5ii_os/build/BULB.TXT.
  std::string bulb_override;
  std::string python;
  bool demo_mode = false;
  bool warm_boot = false;
  bool python_usb = false;  // use helper/lb_usb_helper.py instead of native libusb
  std::vector<std::string> manual_sd_paths;
  std::string last_sd;
  std::vector<std::string> modes;              // remembered recording modes
  std::map<std::string, int> patch_selection;  // remembered patch picks
  float accent_kelvin = 6500.f;                // accent color, as a light temperature (6500 K = monochrome white)
  bool auto_update = true;                     // ask GitHub for new versions
  float ui_scale = 0.f;                        // 0 => follow the display
  bool raw_export_audio = true;                // write <STEM>.wav next to exported DNGs
  bool raw_export_fill_gaps = true;            // repeat previous frame over dropped-frame gaps
  int raw_export_dng_bits = 12;                // 16, 12, 10 (LJ92) or 8 (LOG codes + table)
  int raw_export_iso = 0;                      // ISO as shot for the DNGs (EXIF); 0 = not written
  int raw_export_antialias = 0;                // s5rv_antialias: 0 off, 1 light, 2 strong
  std::string raw_export_folder = "{clip}_CinemaDNG";  // export folder name; {clip} = clip name
  bool raw_export_dng_lj92 = true;             // Lossless JPEG (LJ92, Blackmagic CinemaDNG)
  bool raw_deband = true;                      // smooth LOG7/LOG6 steps in preview and export
  bool show_stability_testing = false;         // opt-in Stability testing tab (off by default)

#ifdef _WIN32
  std::string language = "zh-TW";
#else
  std::string language = "en";
#endif

  std::filesystem::path bulb_path() const;
  std::filesystem::path lantern_dir() const;

  static std::filesystem::path file();
  static Settings load();  // never fails: falls back to defaults and logs why
  Status save() const;     // atomic
};

// Saves settings on its own thread so a slow disk never blocks the UI. Only the
// newest pending save is written; the destructor waits until it is on disk.
class SettingsWriter {
 public:
  SettingsWriter();
  ~SettingsWriter();
  void save(Settings s);

 private:
  void loop();
  std::mutex mu_;
  std::condition_variable cv_;
  std::optional<Settings> pending_;
  bool stop_ = false;
  std::thread thread_;
};

}  // namespace lb

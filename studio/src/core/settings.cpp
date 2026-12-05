#include "core/settings.h"

#include <fstream>

#include "core/log.h"
#include "core/updates.h"
#include "nlohmann/json.hpp"
#include "platform/platform.h"

namespace lb {

namespace fs = std::filesystem;
using nlohmann::json;

fs::path os_dir(const fs::path& repo) {
  std::error_code ec;
  fs::path old = repo / "s5ii_lantern";  // the folder's name in older checkouts
  return !fs::is_directory(repo / "s5ii_os", ec) && fs::is_directory(old, ec) ? old : repo / "s5ii_os";
}

fs::path Settings::lantern_dir() const { return repo_root.empty() ? fs::path{} : os_dir(repo_root); }

fs::path Settings::bulb_path() const {
  if (!bulb_override.empty()) return bulb_override;
  std::error_code ec;
  fs::path built = repo_root.empty() ? fs::path{} : lantern_dir() / "build" / "BULB.TXT";
  if (!built.empty() && fs::exists(built, ec)) return built;
  return fs::exists(downloaded_os_file(), ec) ? downloaded_os_file() : built;
}

fs::path Settings::file() { return platform::config_dir() / "settings.json"; }

Settings Settings::load() {
  Settings s;
  s.python = platform::default_python();
  std::ifstream f(file());
  if (!f) return s;
  try {
    json j = json::parse(f);
    s.repo_root = j.value("repo_root", "");
    s.bulb_override = j.value("bulb_override", "");
    s.python = j.value("python", s.python);
    s.demo_mode = j.value("demo", false);  // "demo_mode" was saved as true by default before 2.3
    s.modes = j.value("modes", std::vector<std::string>{});
    s.warm_boot = j.value("warm_boot", false);
    s.python_usb = j.value("python_usb", false);
    s.manual_sd_paths = j.value("manual_sd_paths", std::vector<std::string>{});
    s.last_sd = j.value("last_sd", "");
    s.patch_selection = j.value("patch_selection", std::map<std::string, int>{});
    s.auto_update = j.value("auto_update", true);
    s.ui_scale = j.value("ui_scale", 0.f);
    s.accent_kelvin = j.value("accent_kelvin", 2400.f);
    s.language = j.value("language", s.language);
  } catch (const std::exception& e) {
    log_warn(std::string("Settings file was unreadable and has been reset: ") + e.what());
  }
  return s;
}

Status Settings::save() const {
  json j{{"repo_root", repo_root},       {"bulb_override", bulb_override}, {"python", python},
         {"demo", demo_mode}, {"modes", modes},       {"warm_boot", warm_boot}, {"python_usb", python_usb},         {"manual_sd_paths", manual_sd_paths},
         {"last_sd", last_sd},           {"patch_selection", patch_selection}, {"ui_scale", ui_scale}, {"auto_update", auto_update}, {"accent_kelvin", accent_kelvin},
         {"language", language}};
  std::error_code ec;
  fs::create_directories(file().parent_path(), ec);
  fs::path tmp = file();
  tmp += ".tmp";
  {
    std::ofstream f(tmp, std::ios::trunc);
    if (!f) return err("Cannot write " + tmp.string());
    f << j.dump(2);
    if (!f.flush()) return err("Cannot write " + tmp.string());
  }
  return platform::atomic_replace(tmp, file());
}

SettingsWriter::SettingsWriter() : thread_([this] { loop(); }) {}

SettingsWriter::~SettingsWriter() {
  {
    std::lock_guard lk(mu_);
    stop_ = true;
  }
  cv_.notify_all();
  thread_.join();
}

void SettingsWriter::save(Settings s) {
  {
    std::lock_guard lk(mu_);
    pending_ = std::move(s);
  }
  cv_.notify_one();
}

void SettingsWriter::loop() {
  std::unique_lock lk(mu_);
  for (;;) {
    cv_.wait(lk, [&] { return stop_ || pending_; });
    if (!pending_) return;  // stopping, and nothing left to write
    Settings s = std::move(*pending_);
    pending_.reset();
    lk.unlock();
    try {
      if (auto st = s.save(); !st) log_warn("Could not save settings: " + st.error());
    } catch (const std::exception& e) {
      log_warn(std::string("Could not save settings: ") + e.what());
    }
    lk.lock();
  }
}

}  // namespace lb

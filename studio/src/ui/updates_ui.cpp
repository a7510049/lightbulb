// New versions from GitHub: Lightbulb OS is downloaded by itself, the app asks first.
#include "ui/i18n.h"
#include <SDL3/SDL.h>

#include "core/log.h"
#include "imgui.h"
#include "platform/platform.h"
#include "ui/app.h"
#include "ui/theme.h"
#include "ui/widgets.h"

namespace lb::ui {

namespace fs = std::filesystem;

void App::check_updates() {
  checking_updates_ = updates_checked_ = true;
  last_update_check_ = Clock::now();
  net_.submit(tr("Checking for updates", "正在檢查更新"), [this](JobContext& ctx) -> Status {
    auto r = check_releases(platform::http_download, platform::data_dir());
    std::string have = downloaded_os_version();
    ctx.post([this, r, have]() mutable {
      checking_updates_ = false;
      os_version_ = have;
      update_error_ = r ? "" : r.error();
      if (!r) return;
      releases_ = *r;
      bool newer = releases_.studio && version_newer(releases_.studio->version, LB_VERSION);
      if (app_update_ == AppUpdate::None && newer) {
        app_update_ = AppUpdate::Available;
        log_info("Lightbulb Studio " + releases_.studio->version + " is available");
      }
      if (!settings_.demo_mode) fetch_os();
    });
    return {};  // being offline is not a failure
  }, true);
}

// Gets the newest Lightbulb OS when it is newer than the downloaded one.
void App::fetch_os() {
  if (os_busy_ || !releases_.os || (!os_version_.empty() && !version_newer(releases_.os->version, os_version_))) return;
  os_busy_ = true;
  net_.submit(tr("Downloading Lightbulb OS", "正在下載 Lightbulb OS"), [this, rel = *releases_.os](JobContext& ctx) -> Status {
    Status s = download_os(rel, platform::http_download);
    if (s) log_ok("Lightbulb OS " + rel.version + " downloaded and checked");
    else log_warn("Lightbulb OS download: " + s.error());
    ctx.post([this, s, v = rel.version] {
      os_busy_ = false;
      update_error_ = s ? "" : s.error();
      if (s) os_version_ = v;
      scan_cards(true);
    });
    return {};
  }, false);
}

// The button: prefer the release over a hand-picked file, and get it if needed.
void App::use_downloaded_os() {
  if (!settings_.bulb_override.empty()) {
    settings_.bulb_override.clear();
    bulb_buf_[0] = 0;
    save_settings();
  }
  update_error_.clear();
  if (releases_.os) fetch_os();
  else if (!checking_updates_) {
    checking_updates_ = true;
    net_.submit(tr("Checking for updates ", "正在檢查更新 "), [this](JobContext& ctx) -> Status {
      auto r = check_releases(platform::http_download, platform::data_dir());
      ctx.post([this, r]() mutable {
        checking_updates_ = false;
        update_error_ = !r ? r.error() : r->os ? "" : tr("No release on GitHub yet.", "GitHub 上尚無發行版本。");
        if (r) releases_ = *r;
        fetch_os();
      });
      return {};
    }, true);
  }
  scan_cards(true);
}

void App::update_app() {
  if (!releases_.studio || app_update_ == AppUpdate::Installing) return;
#ifdef LB_SELF_UPDATE
  app_update_ = AppUpdate::Installing;
  net_.submit(tr("Updating Lightbulb Studio", "正在更新 Lightbulb Studio"), [this, rel = *releases_.studio](JobContext& ctx) -> Status {
    fs::path file = platform::update_file();
    Status s = download_release(rel, file, platform::http_download);
    if (s) s = platform::install_update(file, rel.version);
    ctx.post([this, s] {
      update_error_ = s ? "" : s.error();
#ifdef __ANDROID__
      app_update_ = AppUpdate::Available;  // Android takes over; it may still be declined
#else
      app_update_ = s ? AppUpdate::Ready : AppUpdate::Available;
#endif
    });
    return s;
  });
#else
  SDL_OpenURL(kReleasesPage);  // your own build: never overwritten
#endif
}

void App::draw_update_bar() {
  if (app_update_ == AppUpdate::None || update_hidden_) return;
  float sc = ImGui::GetStyle().FontScaleDpi;
  ImGui::SetCursorScreenPos({col_x_, ImGui::GetCursorScreenPos().y});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {16 * sc, 8 * sc});
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 12 * sc);
  ImGui::BeginChild("##update", {col_w_, 0},
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
  std::string v = releases_.studio ? releases_.studio->version : "";
  bool installing = app_update_ == AppUpdate::Installing, ready = app_update_ == AppUpdate::Ready;
#ifdef _WIN32
  const char* ready_text = " is downloaded";  // the setup installs it after Studio closes
#else
  const char* ready_text = " is installed";
#endif
  std::string text = installing ? "Updating to " + v : ready ? "Version " + v + ready_text : "Version " + v + " is available";
  ImGui::AlignTextToFramePadding();
  if (installing) {
    Spinner(7);
    ImGui::SameLine(0, 10 * sc);
  }
  ImGui::TextUnformatted(text.c_str());
#ifdef LB_SELF_UPDATE
#ifdef _WIN32
  const char* action = ready ? "Install and restart" : tr("Update", "立即更新");
#else
  const char* action = ready ? tr("Restart now", "立即重新啟動") : tr("Update", "立即更新");
#endif
#else
  const char* action = tr("Open download page", "開啟下載頁面");
#endif
  if (!installing) {
    float w = ButtonWidth(action) + ButtonWidth(tr("Later", "稍後再說")) + ImGui::GetStyle().ItemSpacing.x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + w <= RightEdge()) {
      ImGui::SameLine();
      RightAlign(w);
    }
    if (PrimaryButton(action)) {
      if (!ready) update_app();
      else if (request_quit()) {
        platform::prepare_restart();
        quit_now_ = true;
      }
    }
    ImGui::SameLine();
    if (SecondaryButton(tr("Later", "稍後再說"))) update_hidden_ = true;
  }
  if (!update_error_.empty()) TextSmallWrappedDim("%s", update_error_.c_str());
  ImGui::EndChild();
  ImGui::PopStyleVar(2);
  VSpace(10);
}

void App::draw_update_settings() {
  SectionLabel(tr("UPDATES", "更新"));
  bool on = settings_.auto_update;
  if (SwitchRow(tr("Check GitHub for updates", "自動檢查 GitHub 更新"), &on)) {
    settings_.auto_update = on;
    if (on) updates_checked_ = false;
    save_settings();
  }
  TextSmallWrappedDim(tr("Downloads new Lightbulb OS versions by itself. App updates and SD cards wait for you.", "會自動下載新版 Lightbulb OS；程式更新與 SD 卡安裝則由您決定時機。"));
  TextSmallWrappedDim("Lightbulb Studio %s%s%s%s", LB_VERSION, nightly_build() ? " (nightly)" : "",
                      os_version_.empty() ? "" : ", Lightbulb OS ", os_version_.c_str());
  if (nightly_build()) TextSmallWrappedDim("Nightly build: Lightbulb OS also comes from nightly builds. Not for recordings that matter.");
  if (checking_updates_) TextSmallDim(tr("Checking", "正在檢查"));
  else if (!update_error_.empty()) TextSmallWrappedDim("%s", update_error_.c_str());
  else if (app_update_ == AppUpdate::Available) TextSmallDim(tr("A new version is available.", "有新版本可供更新。"));
  else if (updates_checked_) TextSmallDim(tr("Nothing newer found.", "已是最新版本。"));
  if (SecondaryButton(tr("Check now", "立即檢查"), {0, 0}, !checking_updates_, tr("Checking", "正在檢查"))) {
    update_hidden_ = false;
    check_updates();
  }
}

}  // namespace lb::ui

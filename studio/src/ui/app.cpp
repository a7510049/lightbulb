#include "ui/app.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <utility>
#include <vector>

#include "core/helper_transport.h"
#include "core/log.h"
#include "core/mock_transport.h"
#include "core/native_usb_link.h"
#include "core/sha256.h"
#include "core/support_bundle.h"
#include "imgui.h"
#include "platform/platform.h"
#include "platform/usb/usb.h"
#ifdef __ANDROID__
#include "platform/platform_android.h"
#endif
#include "ui/i18n.h"
#include "ui/theme.h"
#include "ui/widgets.h"

namespace lb::ui {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

static void copy_to(char* buf, size_t n, const std::string& s) {
  std::strncpy(buf, s.c_str(), n - 1);
  buf[n - 1] = 0;
}

App::App(SDL_Window* window, AppOptions opt) : window_(window), opt_(opt) {
  dialog_link_->app = this;
  settings_ = Settings::load();
  set_lang(lang_from_code(settings_.language));
  // Worker threads post an (empty) SDL event to wake the main loop.
  const Uint32 wake_event = SDL_RegisterEvents(1);
  auto wake = [wake_event] {
    SDL_Event ev{};
    ev.type = wake_event;
    SDL_PushEvent(&ev);
  };
  jobs_.set_wake(wake);
  net_.set_wake(wake);
  if (opt_.force_demo) settings_.demo_mode = true;
  tab_ = opt_.initial_tab;
  sel_ = settings_.patch_selection;
  for (auto& p : builtin_catalog().patches)
    if (!sel_.count(p.id)) sel_[p.id] = 0;
  sel_modes_ = {settings_.modes.begin(), settings_.modes.end()};
  std::erase_if(sel_modes_, [](auto& id) { return !builtin_modes().find(id); });
  patch_page_ = opt_.patch_page;
  if (opt_.demo_patches) {
    sel_modes_ = {"full_height_48p", "6k_xpan_60p", "2k_og_120p"};
    if (opt_.patch_page) sel_modes_ = {"3k_og_60p", "full_height_48p", "2k_og_120p"};
    sel_["tdnr_alpha"] = 1;
    sel_["r2y_edge"] = 1;
    sel_["rec_cs6k"] = 2;
    sel_["rec_59k_br"] = 1;
  }
  set_accent_kelvin(settings_.accent_kelvin);
  // Every activity line also goes to a file, so a crash or a closed window leaves a trace.
  ActivityLog::get().set_file(platform::data_dir() / "logs" / "studio.log");
  log_info(std::string("Lightbulb Studio ") + LB_VERSION + " started" + (settings_.demo_mode ? " in demo mode" : ""));
  if (auto lf = ActivityLog::get().file(); !lf.empty()) log_info("Log file: " + lf.string());
  if (settings_.demo_mode) prepare_demo_assets();
  scan_cards(true);
  poll_camera();
  if (opt_.demo_boot) boot(false);
  if (opt_.open_settings) open_settings();
  show_activity_ = opt_.show_activity;
}

App::~App() {
  {
    std::lock_guard lk(dialog_link_->mu);
    dialog_link_->app = nullptr;  // a file dialog may still be open and answer later
  }
  jobs_.cancel();
  net_.cancel();
}

// True: close now. False: something important is running, so ask first.
bool App::request_quit() {
  auto v = jobs_.view();
  if (quit_asked_ || !v.user_work) return true;
  quit_asked_ = true;
  if (show_settings_) { commit_settings_fields(); show_settings_ = false; }
  std::string task = v.title.empty() ? std::string(tr("A task", "某項工作")) : v.title;
  std::string msg = is_zh() ? (task + " 仍在執行中。現在關閉將會提前中止該工作。")
                            : (task + " is still running. Closing stops it before it is finished.");
  confirm_ = Confirm{tr("Close while working?", "工作尚未完成，確定要關閉？"), msg,
                     tr("Close anyway", "強制關閉"), [this] { quit_now_ = true; }, [this] { quit_asked_ = false; }};
  return false;
}

// Back key / gesture on a phone. True when it was used up inside the app.
bool App::go_back() {
  if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
    back_pressed_ = true;  // the open dialog handles it like Esc
    return true;
  }
  if (show_activity_) { show_activity_ = false; return true; }
  if (tab_ != TabSd) { go_to_tab(TabSd); return true; }
  return false;
}

void App::folder_picked(std::function<void(App&, std::string)> fn) {
#ifdef __ANDROID__
  platform::android_pick_card([link = dialog_link_, fn](std::string s) {
    std::lock_guard lk(link->mu);
    if (App* app = link->app) app->jobs_.post([app, fn, s] { fn(*app, s); });
  });
  return;
#endif
  show_dialog(true, std::move(fn));
}

void App::show_dialog(bool folder, std::function<void(App&, std::string)> fn) {
  struct Ud { std::shared_ptr<DialogLink> link; std::function<void(App&, std::string)> fn; };
  auto cb = [](void* p, const char* const* list, int) {
        std::unique_ptr<Ud> ud(static_cast<Ud*>(p));
        if (!list || !list[0]) return;
        std::lock_guard lk(ud->link->mu);
        if (App* app = ud->link->app) app->jobs_.post([app, fn = ud->fn, s = std::string(list[0])] { fn(*app, s); });
  };
  auto* ud = new Ud{dialog_link_, std::move(fn)};
  if (folder) SDL_ShowOpenFolderDialog(cb, ud, window_, nullptr, false);
  else SDL_ShowOpenFileDialog(cb, ud, window_, nullptr, 0, nullptr, false);
}

// Uses another BULB.TXT. Android hands out a temporary link, so keep a copy there.
void App::pick_build() {
  show_dialog(false, [](App& a, std::string picked) {
    if (picked.rfind("content://", 0) != 0) {
      a.settings_.bulb_override = picked;
      copy_to(a.bulb_buf_, sizeof a.bulb_buf_, picked);
      a.save_settings();
      a.scan_cards(true);
      return;
    }
    a.jobs_.submit(tr("Copying BULB.TXT", "正在複製 BULB.TXT"), [&a, picked](JobContext& ctx) -> Status {
      size_t n = 0;
      void* data = SDL_LoadFile(picked.c_str(), &n);
      if (!data || n == 0 || n > 64u * 1024 * 1024) {
        SDL_free(data);
        return err(data ? tr("That file does not look like a BULB.TXT.", "該檔案似乎不是有效的 BULB.TXT。")
                        : std::string(tr("Could not read the file: ", "無法讀取檔案：")) + SDL_GetError());
      }
      fs::path dst = platform::data_dir() / "build" / "BULB.TXT";
      Status s = write_file_safely(dst, {static_cast<unsigned char*>(data), n}, "BULB.OLD");
      SDL_free(data);
      if (!s) return s;
      ctx.post([&a, dst] {
        a.settings_.bulb_override = dst.string();
        copy_to(a.bulb_buf_, sizeof a.bulb_buf_, dst.string());
        a.save_settings();
        a.scan_cards(true);
      });
      return {};
    });
  });
}

bool App::idle() const { return !jobs_.busy(); }

bool App::animating() const {
  return busy() || net_.view().user_work || (tab_ == TabSd && !cards_scanned_) || (tab_ == TabStart && !cam_checked_);
}

fs::path App::helper_script() const {
  fs::path exe = platform::executable_dir();
  for (auto p : {exe / "lb_usb_helper.py", exe / ".." / "share" / "lightbulb-studio" / "lb_usb_helper.py",
                 exe / ".." / "Resources" / "lb_usb_helper.py"})
    if (std::error_code ec; fs::exists(p, ec)) return p;
  return exe / "lb_usb_helper.py";
}

fs::path App::bulb_path() const {
  if (settings_.demo_mode && settings_.repo_root.empty() && settings_.bulb_override.empty())
    return platform::data_dir() / "demo" / "build" / "BULB.TXT";
  return settings_.bulb_path();
}

const SdCard* App::selected_card() const {
  for (auto& c : cards_)
    if (c.vol.mount.string() == sel_card_) return &c;
  return nullptr;
}

void App::save_settings() {
  settings_.patch_selection = sel_;
  settings_.modes = {sel_modes_.begin(), sel_modes_.end()};
  if (opt_.force_demo) return;
  settings_writer_.save(settings_);
}

// A fake card and a fake build so demo mode exercises the real deploy code.
void App::prepare_demo_assets() {
  fs::path root = platform::data_dir() / "demo";
  fs::path sd = root / "LUMIX_SD";
  fs::path build = root / "build" / "BULB.TXT";
  std::error_code ec;
  fs::create_directories(sd / "DCIM" / "100_PANA", ec);
  fs::create_directories(sd / "DATA", ec);
  fs::create_directories(build.parent_path(), ec);
  auto make = [](const fs::path& p, int version, size_t size) {
    std::string s = "LIGHTBULB DEMO BUILD v" + std::to_string(version) + "\n";
    s.resize(size);
    for (size_t i = 64; i < size; ++i) s[i] = char((i * 2654435761u + unsigned(version)) >> 11);
    std::ofstream(p, std::ios::binary) << s;
  };
  if (!fs::exists(build, ec)) make(build, 13, 1536 * 1024 + 321);
  if (!fs::exists(sd / "BULB.TXT", ec)) make(sd / "BULB.TXT", 12, 1480 * 1024 + 77);
  if (!fs::exists(sd / "DATA" / "CRASH00.TXT", ec))
    std::ofstream(sd / "DATA" / "CRASH00.TXT") << "BG-OSAL demo crash log\nstage1 rc=0x0000 bytes=1572864\n";
  if (!fs::exists(sd / "DATA" / "BULBCFG.TXT", ec))
    std::ofstream(sd / "DATA" / "BULBCFG.TXT") << "version=9\nkeep_boot_hook=1\npatch.rec_cs6k=1\n";
  if (std::find(settings_.manual_sd_paths.begin(), settings_.manual_sd_paths.end(), sd.string()) ==
      settings_.manual_sd_paths.end())
    settings_.manual_sd_paths.insert(settings_.manual_sd_paths.begin(), sd.string());
}

// ============================================================== frame

void App::frame() {
  jobs_.pump();
  net_.pump();

  // Background refresh:
  //  - SD cards every 2 s on any tab that displays/uses SD cards (SD card, Patches -> SD, Diagnostics -> Card logs)
  //  - Camera every 4 s on Patches (so idle polling doesn't contend with patch work), 2 s on Start/Diag, 5 s when disconnected
  auto now = Clock::now();
  if (!jobs_.busy()) {
    bool need_sd = tab_ == TabSd || (tab_ == TabPatches && patch_target_ == 1) || (tab_ == TabDiag && diag_tab_ == 1);
    if (need_sd && !scanning_ && now - last_scan_ > 2s) scan_cards(true);
    auto period = !cam_connected_ ? 5s : (tab_ == TabPatches ? 4s : 2s);
    if (tab_ != TabSd && !polling_ && now - last_poll_ > period) poll_camera();
  }

  if (settings_.auto_update && !opt_.force_demo && !checking_updates_ && (!updates_checked_ || now - last_update_check_ > 6h))
    check_updates();

  if (opt_.demo_deploy && cards_scanned_ && selected_card() && build_.exists && !jobs_.busy()) {
    opt_.demo_deploy = false;
    deploy();
  }

  ImGuiViewport* vp = ImGui::GetMainViewport();
  // Responsive column: centered, max 880 px, tight margins on small windows.
  // Computed from the root window's inner area (minus room for the scrollbar),
  // so the column never shifts when the scrollbar appears or disappears.
  float s0 = ImGui::GetStyle().FontScaleDpi;
  float margin = vp->WorkSize.x < 760 * s0 ? 14 * s0 : 28 * s0;
  {
    float inner_x = vp->WorkPos.x + margin;
    float inner_w = vp->WorkSize.x - 2 * margin;
    float reserve = ImGui::GetStyle().ScrollbarSize + 6 * s0;
    col_w_ = std::max(200 * s0, std::min(inner_w - reserve, 880 * s0));
    col_x_ = inner_x + std::max(0.f, (inner_w - reserve - col_w_) * 0.5f);
    narrow_ = col_w_ < 640 * s0;
    compact_ = col_w_ < 470 * s0;
  }
  ImGui::SetNextWindowPos(vp->WorkPos);
  ImGui::SetNextWindowSize(vp->WorkSize);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {margin, 16 * s0});
  ImGui::Begin("##root", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar);
  ImGui::PopStyleVar();
  float sc = ImGui::GetStyle().FontScaleDpi;

  // Ctrl+1..4 switches tabs, Ctrl+, opens Settings.
  if (ImGui::GetIO().KeyCtrl && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) {
    for (int i = 0; i < 4; ++i)
      if (ImGui::IsKeyPressed(ImGuiKey(ImGuiKey_1 + i), false)) go_to_tab(i);
    if (ImGui::IsKeyPressed(ImGuiKey_Comma, false)) open_settings();
  }

  draw_header();
  if (settings_.demo_mode) draw_demo_banner();
  draw_update_bar();

  // Scrollable content column (max 880 px wide, centered); footer stays pinned.
  float drawer_h = std::min(190 * sc, vp->WorkSize.y * 0.3f);
  float footer_h = 58 * sc + (show_activity_ ? drawer_h : 0);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
  ImGui::PushID(tab_);  // each tab keeps its own scroll position
  ImGui::BeginChild("##content", {0, -footer_h}, ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
  ImGui::PopStyleVar();
  float colw = col_w_;
  // Absolute x so the column never shifts when the scrollbar appears.
  ImGui::SetCursorScreenPos({col_x_, ImGui::GetCursorScreenPos().y});
  ImGui::BeginGroup();
  ImGui::PushItemWidth(colw);
  ImGui::BeginChild("##column", {colw, 0}, ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_NoBackground);
  switch (tab_) {
    case TabSd: tab_sd(); break;
    case TabStart: tab_start(); break;
    case TabPatches: tab_patches(); break;
    case TabDiag: tab_diagnostics(); break;
  }
  VSpace(24);
  ImGui::EndChild();
  ImGui::PopItemWidth();
  ImGui::EndGroup();
  ImGui::EndChild();
  ImGui::PopID();

  draw_footer();
  draw_settings();
  draw_preview_popup();
  draw_confirm();
  back_pressed_ = false;
  ImGui::End();
}

void App::draw_header() {
  float sc = ImGui::GetStyle().FontScaleDpi;
  auto* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  float W = ImGui::GetContentRegionAvail().x;
  float h = 40 * sc;
  std::vector<const char*> tabs{tr("SD card", "SD 記憶卡"), tr("Camera", "相機"), tr("Patches", "修補項目"),
                                compact_ ? tr("Debug", "診斷") : tr("Diagnostics", "系統診斷")};

  // Measure everything first, then pick a layout that fits:
  //   wide   : [bulb Lightbulb] [tabs] .......... [dot status] [Settings]
  //   medium : same, status shrinks to a dot (text in tooltip)
  //   narrow : [bulb Lightbulb] ...... [dot] [Settings]   /   [tabs] on a second row
  ImGui::PushFont(fonts().bold, size::Title);
  float th = ImGui::GetTextLineHeight();
  float wordmark_w = 34 * sc + ImGui::CalcTextSize("Lightbulb").x;
  ImGui::PopFont();
  float tabs_w = 0;
  for (size_t i = 0; i < tabs.size(); ++i) tabs_w += TextWidth(tabs[i], size::Body + 1) + (i ? 28 * sc : 0);

  std::string pill;
  ImU32 pill_col;
  if (!cam_checked_) { pill = tr("Checking camera", "正在偵測相機"); pill_col = col::TextDim; }
  else if (!cam_connected_) { pill = tr("No camera", "未連接相機"); pill_col = col::TextFaint; }
  else if (!cam_.pre.ok) { pill = tr("Camera not supported", "不支援此相機"); pill_col = col::Bad; }
  else if (cam_.os_running) { pill = tr("Lightbulb running", "Lightbulb 執行中"); pill_col = col::Ok; }
  else { pill = tr("Camera ready", "相機已就緒"); pill_col = col::Ok; }
  const char* settings_label = tr("Settings", "設定");
  float btn_w = ButtonWidth(settings_label);
  float dot_w = 9 * sc;
  float pill_text_w = 8 * sc + ImGui::CalcTextSize(pill.c_str()).x;

  // Systems that draw no title bar (tiling Wayland desktops) need a close button here.
  float close_w = 0;
#if defined(__linux__) && !defined(__ANDROID__)
  close_w = ImGui::GetFrameHeight() + 8 * sc;
#endif
  float gap = 40 * sc;
  bool show_pill_text = wordmark_w + gap + tabs_w + gap + dot_w + pill_text_w + 20 * sc + btn_w + close_w <= W;
  bool one_row = wordmark_w + gap + tabs_w + gap + dot_w + 20 * sc + btn_w + close_w <= W;
  if (!one_row) show_pill_text = wordmark_w + gap + dot_w + pill_text_w + 20 * sc + btn_w + close_w <= W;

  // Wordmark
  ImVec2 c{p.x + 11 * sc, p.y + h * 0.5f};
  dl->AddCircleFilled(c, 13 * sc, accent_alpha(40));
  dl->AddCircleFilled(c, 6.5f * sc, col::Accent);
  ImGui::PushFont(fonts().bold, size::Title);
  dl->AddText({p.x + 34 * sc, p.y + (h - th) * 0.5f}, col::Text, "Lightbulb");
  ImGui::PopFont();

  // Status + settings, right-aligned on the first row
  float fh = ImGui::GetFrameHeight();
  float right = p.x + W - close_w;
  float y = p.y + (h - fh) * 0.5f;
  float status_w = dot_w + (show_pill_text ? pill_text_w : 0);
  ImGui::SetCursorScreenPos({right - btn_w - 20 * sc - status_w, y});
  Dot(pill_col, 4.5f);
  if (ImGui::IsItemClicked()) go_to_tab(TabStart);
  if (ImGui::IsItemHovered()) Tooltip("%s%s%s", pill.c_str(), cam_error_.empty() ? "" : "\n", cam_error_.c_str());
  if (show_pill_text) {
    ImGui::SameLine(0, 8 * sc);
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, cam_connected_ ? col::Text : col::TextDim);
    ImGui::TextUnformatted(pill.c_str());
    ImGui::PopStyleColor();
    if (ImGui::IsItemClicked()) go_to_tab(TabStart);
    if (ImGui::IsItemHovered() && !cam_error_.empty()) Tooltip("%s", cam_error_.c_str());
  }
  ImGui::SetCursorScreenPos({right - btn_w, y});
  if (SecondaryButton(settings_label)) open_settings();
  if (close_w > 0) {
    ImVec2 cp{p.x + W - fh, y};
    ImGui::SetCursorScreenPos(cp);
    if (ImGui::InvisibleButton("##close", {fh, fh})) close_clicked_ = true;
    bool hov = ImGui::IsItemHovered();
    if (hov || ImGui::IsItemFocused()) dl->AddRectFilled(cp, {cp.x + fh, cp.y + fh}, hov ? IM_COL32(190, 45, 45, 255) : col::SurfaceHi, 10 * sc);
    ImVec2 m{cp.x + fh * 0.5f, cp.y + fh * 0.5f};
    float r = 5.5f * sc;
    dl->AddLine({m.x - r, m.y - r}, {m.x + r, m.y + r}, hov ? IM_COL32_WHITE : col::TextDim, 1.8f * sc);
    dl->AddLine({m.x - r, m.y + r}, {m.x + r, m.y - r}, hov ? IM_COL32_WHITE : col::TextDim, 1.8f * sc);
    if (hov) Tooltip("%s", tr("Close (Ctrl+Q)", "關閉 (Ctrl+Q)"));
  }

  // Tabs: inline when they fit, otherwise on their own row
  float row2 = one_row ? 0 : h + 6 * sc;
  ImGui::SetCursorScreenPos({one_row ? p.x + wordmark_w + gap : p.x, p.y + row2});
  int t = tab_;
  if (SegmentedTabs("tabs", tabs, &t, h)) {
    go_to_tab(t);
  }

  ImGui::SetCursorScreenPos({p.x, p.y + row2 + h + 12 * sc});
  float ly = ImGui::GetCursorScreenPos().y;
  ImVec2 wp = ImGui::GetWindowPos();
  dl->AddLine({wp.x, ly}, {wp.x + ImGui::GetWindowWidth(), ly}, col::Line);
  VSpace(narrow_ ? 12 : 18);
}

void App::draw_demo_banner() {
  float sc = ImGui::GetStyle().FontScaleDpi;
  float w = col_w_;
  ImGui::SetCursorScreenPos({col_x_, ImGui::GetCursorScreenPos().y});
  ImGui::PushStyleColor(ImGuiCol_ChildBg, accent_alpha(16));
  ImGui::PushStyleColor(ImGuiCol_Border, accent_alpha(55));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {16 * sc, 8 * sc});
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 12 * sc);
  ImGui::BeginChild("##demo", {w, 0},
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
  ImGui::AlignTextToFramePadding();
  ImGui::PushStyleColor(ImGuiCol_Text, col::Accent);
  ImGui::PushFont(fonts().bold, 0);
  ImGui::TextUnformatted(tr("Demo mode", "展示模式"));
  ImGui::PopFont();
  ImGui::PopStyleColor();
  const char* msg = narrow_ ? tr("Simulated camera and card.", "模擬相機與記憶卡。")
                            : tr("Simulated camera and SD card. Nothing real is touched.", "模擬相機與 SD 記憶卡，不會更動任何實際裝置。");
  if (!compact_) {
    Flow(ImGui::CalcTextSize(msg).x);
    ImGui::AlignTextToFramePadding();
    TextDim("%s", msg);
  }
  const char* leave_lbl = tr("Leave demo mode", "離開展示模式");
  float bw = ButtonWidth(leave_lbl);
  float right_edge = RightEdge();
  if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + bw <= right_edge) {
    ImGui::SameLine();
    RightAlign(bw);
  }
  if (SecondaryButton(leave_lbl)) {
    set_demo_mode(false);
  }
  ImGui::EndChild();
  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor(2);
  VSpace(10);
}

void App::draw_footer() {
  float sc = ImGui::GetStyle().FontScaleDpi;
  auto* dl = ImGui::GetWindowDrawList();
  ImVec2 wp = ImGui::GetWindowPos();
  float y = ImGui::GetCursorScreenPos().y;
  dl->AddLine({wp.x, y}, {wp.x + ImGui::GetWindowWidth(), y}, col::Line);
  VSpace(12);

  auto v = jobs_.view();
  auto oc = jobs_.last_outcome();
  if (oc && oc->seq != outcome_seen_seq_) { outcome_seen_seq_ = oc->seq; outcome_seen_ = Clock::now(); }

  // Right side first (measured), so the status text on the left can be clipped to what's left.
  const char* lbl = show_activity_ ? (compact_ ? tr("Hide log", "隱藏日誌") : tr("Hide activity", "隱藏活動紀錄"))
                                   : (compact_ ? tr("Log", "日誌") : tr("Activity", "活動紀錄"));
  float act_w = ButtonWidth(lbl);
  std::string quick;
  if (tab_ == TabPatches && !busy() && !top_action_visible_) {  // only once the big button scrolled away
    if (patch_target_ == 0 && cam_connected_ && cam_.pre.ok) {
      size_t n = pending_changes().size() + size_t(pending_modes());
      if (n) {
        if (is_zh()) quick = compact_ ? "套用 " + std::to_string(n) : "套用 " + std::to_string(n) + " 項變更";
        else quick = compact_ ? "Apply " + std::to_string(n) : "Apply " + std::to_string(n) + (n == 1 ? " change" : " changes");
      }
    } else if (patch_target_ == 1 && selected_card()) {
      quick = compact_ ? tr("Save", "儲存") : tr("Save to SD card", "儲存至 SD 記憶卡");
    }
  }
  float quick_w = quick.empty() ? 0 : ButtonWidth(quick.c_str()) + 12 * sc;
  float row_x = ImGui::GetCursorPosX();
  float row_sx = ImGui::GetCursorScreenPos().x;
  float avail = ImGui::GetContentRegionAvail().x;
  float left_max = avail - act_w - quick_w - 16 * sc;  // room for the status area
  float row_y = ImGui::GetCursorScreenPos().y;
  float fh = ImGui::GetFrameHeight();
  ImGui::PushClipRect({row_sx, row_y}, {row_sx + std::max(0.f, left_max), row_y + fh}, true);

  auto clipped_text = [&](const std::string& t, ImU32 color) {
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(t.c_str());
    ImGui::PopStyleColor();
  };

  if (v.busy && !v.quiet) {
    Spinner(7);
    ImGui::SameLine(0, 10 * sc);
    std::string t = v.title + (v.stage.empty() || compact_ ? "" : "  -  " + v.stage);
    if (v.fraction >= 0) t += "  " + std::to_string(int(v.fraction * 100)) + "%";
    if (std::string tm = busy_timing(v, false); !tm.empty()) t += "  " + tm;
    clipped_text(t, col::Text);
    if (ImGui::IsItemHovered()) Tooltip("%s\n%s\n%s", v.title.c_str(), v.stage.c_str(), busy_timing(v, true).c_str());
    const char* cancel_lbl = tr("Cancel", "取消");
    if (v.fraction >= 0 && !narrow_) {
      float bar = 160 * sc;
      if (ImGui::GetItemRectMax().x + 16 * sc + bar < row_sx + left_max - (v.cancellable ? ButtonWidth(cancel_lbl) + 16 * sc : 0)) {
        ImGui::SameLine(0, 16 * sc);
        float cy = ImGui::GetCursorPosY();
        ImGui::SetCursorPosY(cy + fh * 0.5f - 3 * sc);
        Progress(v.fraction, {bar, 6 * sc});
        ImGui::SetCursorPosY(cy);
      }
    }
    if (v.cancellable) {
      ImGui::SameLine(0, 16 * sc);
      if (SecondaryButton(cancel_lbl)) jobs_.cancel();
    }
  } else if (oc && oc->seq != dismissed_outcome_ && (!oc->ok || Clock::now() - outcome_seen_ < 8s)) {
    Dot(oc->ok ? col::Ok : col::Bad, 5);
    ImGui::SameLine(0, 10 * sc);
    std::string first = oc->message.substr(0, oc->message.find('\n'));
    std::string t;
    if (is_zh()) t = oc->ok ? oc->title + " - 完成" : oc->title + " 失敗：" + first;
    else t = oc->ok ? oc->title + " - done" : oc->title + " failed: " + first;
    clipped_text(t, oc->ok ? col::Text : col::Bad);
    bool just_copied = Clock::now() - copied_at_ < 2s && copied_what_ == "error";
    if (ImGui::IsItemHovered())
      Tooltip("%s\n\n%s", oc->details().c_str(),
              oc->ok ? tr("(click to dismiss)", "（點擊關閉提示）") : tr("(click to copy these details)", "（點擊複製詳細資訊）"));
    if (ImGui::IsItemClicked()) {
      if (oc->ok) dismissed_outcome_ = oc->seq;
      else copy_text(oc->details(), "error");
    }
    // Room permitting: Copy (failures only) and Dismiss. Measure both before drawing either.
    const char* copy_lbl = just_copied ? tr("Copied", "已複製") : tr("Copy", "複製");
    const char* dismiss_lbl = tr("Dismiss", "關閉");
    float cw = oc->ok ? 0.f : ImGui::CalcTextSize(copy_lbl).x + 14 * sc;
    float dw = ImGui::CalcTextSize(dismiss_lbl).x;
    if (!oc->ok && ImGui::GetItemRectMax().x + cw <= row_sx + left_max) {
      ImGui::SameLine(0, 14 * sc);
      ImGui::AlignTextToFramePadding();
      if (LinkButton(copy_lbl)) copy_text(oc->details(), "error");
    }
    if (ImGui::GetItemRectMax().x + 14 * sc + dw <= row_sx + left_max) {
      ImGui::SameLine(0, 14 * sc);
      ImGui::AlignTextToFramePadding();
      if (LinkButton(dismiss_lbl)) dismissed_outcome_ = oc->seq;
    }
  } else {
    Dot(col::TextFaint, 4);
    ImGui::SameLine(0, 10 * sc);
    clipped_text(tr("Ready", "就緒"), col::TextDim);
  }
  ImGui::PopClipRect();

  ImGui::SameLine();
  ImGui::SetCursorPosX(row_x + avail - act_w - quick_w);
  if (!quick.empty()) {
    if (PrimaryButton(quick.c_str())) {
      if (patch_target_ == 0) apply_patches(false);
      else save_patches_to_sd();
    }
    ImGui::SameLine(0, 12 * sc);
  }
  if (SecondaryButton(lbl)) show_activity_ = !show_activity_;

  if (show_activity_) draw_activity();
}

void App::draw_activity() {
  float sc = ImGui::GetStyle().FontScaleDpi;
  VSpace(4);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {14 * sc, 10 * sc});
  // Actions above the list: copy everything, or open the folder with the log file.
  {
    bool copied_all = Clock::now() - copied_at_ < 2s && copied_what_ == "log";
    if (LinkButton(copied_all ? tr("Copied", "已複製") : tr("Copy log", "複製日誌"))) copy_text(ActivityLog::get().text(), "log");
    if (ImGui::IsItemHovered()) Tooltip("%s", tr("Copy every line below, with date and level", "複製下方所有日誌（含日期與等級）"));
#ifndef __ANDROID__  // no file manager to show it in
    auto lf = ActivityLog::get().file();
    if (!lf.empty()) {
      ImGui::SameLine(0, 16 * sc);
      if (LinkButton(compact_ ? tr("Log file", "日誌檔") : tr("Show log file", "開啟日誌檔位置"))) platform::reveal_in_file_manager(lf);
      if (ImGui::IsItemHovered()) Tooltip("%s", lf.string().c_str());
    }
#endif
  }
  ImGui::BeginChild("##activity", {0, 0}, ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
  ImGui::PushFont(fonts().mono, size::Small);
  uint64_t ver = ActivityLog::get().version();
  bool log_changed = ver != activity_ver_;
  if (log_changed) {
    activity_ = ActivityLog::get().snapshot();
    activity_times_.clear();
    for (auto& e : activity_) activity_times_.push_back(format_time(e.when, false, true));
    activity_ver_ = ver;
  }
  for (size_t i = 0; i < activity_.size(); ++i) {
    auto& e = activity_[i];
    ImU32 c = e.level == Level::Error ? col::Bad : e.level == Level::Warn ? col::Warn : e.level == Level::Ok ? col::Ok : col::TextDim;
    ImGui::BeginGroup();
    ImGui::PushStyleColor(ImGuiCol_Text, col::TextFaint);
    ImGui::TextUnformatted(activity_times_[i].c_str());
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, c);
    ImGui::TextWrapped("%s", e.text.c_str());
    ImGui::PopStyleColor();
    ImGui::EndGroup();
    // A click copies the line (with date and level), so errors can be pasted into a report.
    if (ImGui::IsItemHovered()) {
      ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), IM_COL32(255, 255, 255, 14));
      bool copied = Clock::now() - copied_at_ < 2s && copied_what_ == "line" + std::to_string(i);
      Tooltip("%s", copied ? tr("Copied", "已複製") : tr("Click to copy this line", "點擊複製此行"));
    }
    if (ImGui::IsItemClicked()) copy_text(format_entry(e), "line" + std::to_string(i));
  }
  if (log_changed) ImGui::SetScrollHereY(1.0f);
  ImGui::PopFont();
  ImGui::EndChild();
  ImGui::PopStyleVar();
}

void App::draw_settings() {
  if (show_settings_ && !confirm_ && !ImGui::IsPopupOpen("Settings")) ImGui::OpenPopup("Settings");
  float sc = ImGui::GetStyle().FontScaleDpi;
  ImVec2 vps = ImGui::GetMainViewport()->WorkSize;
  float mw = std::min(600 * sc, vps.x - 24 * sc);
  ImGui::SetNextWindowSize({mw, 0});
  ImGui::SetNextWindowSizeConstraints({mw, 0}, {mw, vps.y - 24 * sc});
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetWorkCenter(), ImGuiCond_Always, {0.5f, 0.5f});
  bool tight = mw < 480 * sc;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, tight ? ImVec2{16 * sc, 16 * sc} : ImVec2{28 * sc, 24 * sc});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 18 * sc);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.f);
  if (ImGui::BeginPopupModal("Settings", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar)) {
    Title(tr("Settings", "設定"));
    VSpace(8);
    // Form scrolls inside a child so Close/Save stay pinned on short windows.
    const ImGuiStyle& st = ImGui::GetStyle();
    float footer_h = ImGui::GetFrameHeight() + (tight ? 10 : 18) * sc + st.ItemSpacing.y;
    float max_form = vps.y - 24 * sc - st.WindowPadding.y * 2 - ImGui::GetCursorPosY() - footer_h;
    float form_h = settings_form_h_ > 0 ? std::min(settings_form_h_, std::max(120 * sc, max_form)) : std::max(120 * sc, max_form);
    ImGui::BeginChild("##settings_form", {0, form_h}, ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);

    SectionLabel(tr("CAMERA AND BUILD", "相機與建置"));
    bool demo = settings_.demo_mode;
    if (Check(tr("Demo mode", "展示模式"), &demo)) set_demo_mode(demo);
    TextSmallWrappedDim("%s", tr("Simulates the camera and an SD card so you can try everything safely.",
                                 "模擬相機與 SD 記憶卡，讓您可以安全地試用所有功能。"));
    VSpace(8);
#ifndef __ANDROID__
    ImGui::TextUnformatted(tr("Lightbulb folder", "Lightbulb 專案資料夾"));
    TextSmallWrappedDim("%s", tr("Your checkout containing s5ii_os/. Optional: needed to build BULB.TXT and to use your own rig.py.",
                                 "包含 s5ii_os/ 的本機程式碼資料夾（選填：僅在自行編譯 BULB.TXT 或使用自訂 rig.py 時需要）。"));
    float bw = 110 * sc;
    bool stack = ImGui::GetContentRegionAvail().x < 380 * sc;
    ImGui::SetNextItemWidth(stack ? -1 : -bw - ImGui::GetStyle().ItemSpacing.x);
    ImGui::InputTextWithHint("##repo", "/home/you/lightbulb", repo_buf_, sizeof repo_buf_);
    if (ImGui::IsItemDeactivatedAfterEdit()) commit_settings_fields();
    if (!stack) ImGui::SameLine();
    if (SecondaryButton(tr("Browse", "瀏覽"), {bw, 0})) {
      folder_picked([](App& a, std::string picked) {
        copy_to(a.repo_buf_, sizeof a.repo_buf_, picked);
        a.commit_settings_fields();
      });
    }
    if (repo_buf_[0]) {
      // Looks at the disk, so only when the text changes or every 2 s.
      std::string key = std::string(repo_buf_) + '\n' + python_buf_;
      if (key != live_check_key_ || Clock::now() - live_check_at_ > 2s) {
        auto s = check_live_config(LiveConfig{repo_buf_, helper_script(), python_buf_});
        live_check_error_ = s ? "" : s.error();
        live_check_key_ = key;
        live_check_at_ = Clock::now();
      }
      if (live_check_error_.empty()) TextColored(col::Ok, "%s", tr("Found s5ii_os/tools", "已找到 s5ii_os/tools"));
      else TextColored(col::Warn, "%s", live_check_error_.c_str());
    }
    VSpace(10);
#endif

    SectionLabel(tr("APPEARANCE", "外觀"));
    bool any_combo_open = false;
    ImGui::TextUnformatted(tr("Interface language", "介面語言"));
    ImGui::SetNextItemWidth(-1);
    bool lang_open = ImGui::BeginCombo("##lang", is_zh() ? "繁體中文" : "English");
    any_combo_open |= lang_open;
    if (lang_open) {
      if (ImGui::Selectable("繁體中文", is_zh())) {
        set_lang(Lang::ZhTw);
        settings_.language = lang_code(Lang::ZhTw);
        save_settings();
        relayout_ = true;
      }
      if (ImGui::Selectable("English", !is_zh())) {
        set_lang(Lang::En);
        settings_.language = lang_code(Lang::En);
        save_settings();
        relayout_ = true;
      }
      ImGui::EndCombo();
    }
    VSpace(6);

    char kb[64];
    if (is_zh()) std::snprintf(kb, sizeof kb, "強調色溫   %.0f K", settings_.accent_kelvin);
    else std::snprintf(kb, sizeof kb, "Accent color   %.0f K", settings_.accent_kelvin);
    ImGui::TextUnformatted(kb);
    if (std::fabs(settings_.accent_kelvin - kKelvinDefault) > 1.f) {
      const char* reset_lbl = tr("Reset", "重設");
      ImGui::SameLine();
      RightAlign(ImGui::CalcTextSize(reset_lbl).x);
      if (LinkButton(reset_lbl)) {
        settings_.accent_kelvin = kKelvinDefault;
        set_accent_kelvin(kKelvinDefault);
        save_settings();
      }
    }
    if (KelvinSlider("##kelvin", &settings_.accent_kelvin)) set_accent_kelvin(settings_.accent_kelvin);
    if (ImGui::IsItemDeactivatedAfterEdit()) save_settings();
    TextSmallDim("%s", tr("Warm", "暖色"));
    ImGui::SameLine();
    const char* cool_lbl = tr("Cool", "冷色");
    ImGui::PushFont(fonts().body, size::Small);
    RightAlign(ImGui::CalcTextSize(cool_lbl).x);
    ImGui::PopFont();
    TextSmallDim("%s", cool_lbl);
    VSpace(4);
    ImGui::TextUnformatted(tr("Interface size", "介面縮放比例"));
    char cur[48];
    if (settings_.ui_scale <= 0) std::snprintf(cur, sizeof cur, "%s", tr("Follow display", "跟隨系統顯示"));
    else std::snprintf(cur, sizeof cur, "%.0f%%", settings_.ui_scale * 100);
    ImGui::SetNextItemWidth(-1);
    bool scale_open = ImGui::BeginCombo("##scale", cur);
    any_combo_open |= scale_open;
    if (scale_open) {
#ifdef __ANDROID__
      for (float v : {0.f, 0.8f, 0.9f, 1.1f, 1.25f}) {  // more does not fit a phone
#else
      for (float v : {0.f, 0.75f, 0.9f, 1.f, 1.1f, 1.25f, 1.5f, 1.75f, 2.f, 2.5f}) {
#endif
        char l[48];
        if (v <= 0) std::snprintf(l, sizeof l, "%s", tr("Follow display", "跟隨系統顯示"));
        else std::snprintf(l, sizeof l, "%.0f%%", v * 100);
        if (ImGui::Selectable(l, std::fabs(settings_.ui_scale - v) < 0.01f)) {
          settings_.ui_scale = v;
          request_scale(v);
          save_settings();
        }
      }
      ImGui::EndCombo();
    }
    bool combo_was_open = std::exchange(settings_combo_open_, any_combo_open);  // Esc closes only the list
    VSpace(10);

    draw_update_settings();
    VSpace(10);

    if (ImGui::CollapsingHeader(tr("Developer###developer", "開發者選項###developer"))) {
      VSpace(4);
      ImGui::TextUnformatted(tr("BULB.TXT override", "自訂 BULB.TXT 路徑"));
      TextSmallWrappedDim("%s", tr("Leave empty to use your own build in s5ii_os/build, or else the newest release from GitHub.",
                                   "留空則優先使用 s5ii_os/build 中的建置檔，否則自動使用 GitHub 最新發行版。"));
      ImGui::SetNextItemWidth(-1);
      ImGui::InputTextWithHint("##bulb", "path/to/BULB.TXT", bulb_buf_, sizeof bulb_buf_);
      if (ImGui::IsItemDeactivatedAfterEdit()) commit_settings_fields();
#ifndef __ANDROID__
      VSpace(6);
      ImGui::TextUnformatted("Python");
      if (platform::native_usb_available())
        TextSmallWrappedDim("%s", tr("USB is built in. With a Lightbulb folder set, Python runs its rig.py for starting and the ISP audit; without one, the built-in versions are used.",
                                     "已內建原生 USB 支援。若已設定 Lightbulb 資料夾，將透過 Python 執行 rig.py 進行啟動與 ISP 檢測；未設定則使用內建版本。"));
      else
        TextSmallWrappedDim("%s", tr("This build has no native USB, so Python runs the USB helper (needs pyusb) and rig.py.",
                                     "此版本未包含原生 USB，將透過 Python 執行 USB 輔助工具（需要 pyusb）與 rig.py。"));
      ImGui::SetNextItemWidth(-1);
      ImGui::InputText("##py", python_buf_, sizeof python_buf_);
      if (ImGui::IsItemDeactivatedAfterEdit()) commit_settings_fields();
      if (platform::native_usb_available()) {
        VSpace(4);
        bool py = settings_.python_usb;
        if (Check(tr("Use the Python USB helper instead", "改用 Python USB 輔助工具"), &py)) {
          settings_.python_usb = py;
          save_settings();
          reset_camera();
        }
      }
#endif
    }
    float form_now = ImGui::GetCursorPosY() - st.ItemSpacing.y;
    if (std::fabs(form_now - settings_form_h_) > 0.5f) relayout_ = true;
    settings_form_h_ = form_now;
    ImGui::EndChild();

    VSpace(tight ? 10 : 18);
    float w = std::min(130 * sc, (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
    TextSmallDim("%s", tr("Changes apply right away.", "變更會立即生效。"));
    ImGui::SameLine();
    RightAlign(w);
    bool esc = ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ImGui::IsAnyItemActive() && !combo_was_open &&
               ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_NoPopupHierarchy);
    if (PrimaryButton(tr("Done", "完成"), {w, 0}) || esc || (back_pressed_ && !any_combo_open)) {
      commit_settings_fields();
      show_settings_ = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar(3);
}

void App::open_settings() {
  copy_to(repo_buf_, sizeof repo_buf_, settings_.repo_root);
  copy_to(bulb_buf_, sizeof bulb_buf_, settings_.bulb_override);
  copy_to(python_buf_, sizeof python_buf_, settings_.python);
  show_settings_ = true;
}

void App::set_demo_mode(bool on) {
  settings_.demo_mode = on;
  if (on) prepare_demo_assets();
  sel_card_.clear();
  save_settings();
  reset_camera();
  scan_cards(true);
  if (!on) fetch_os();
}

void App::commit_settings_fields() {
  bool link_changed = settings_.repo_root != repo_buf_ || settings_.python != python_buf_;
  bool bulb_changed = settings_.bulb_override != bulb_buf_;
  if (!link_changed && !bulb_changed) return;
  settings_.repo_root = repo_buf_;
  settings_.bulb_override = bulb_buf_;
  settings_.python = python_buf_;
  save_settings();
  if (link_changed) reset_camera();
  scan_cards(true);
}

void App::go_to_tab(int t) {
  tab_ = t;
  if (t != TabSd) last_poll_ = {};  // refresh right away
  if (t == TabSd || (t == TabPatches && patch_target_ == 1) || (t == TabDiag && diag_tab_ == 1))
    last_scan_ = {};
}

void App::draw_confirm() {
  if (!confirm_) return;
  if (!ImGui::IsPopupOpen("##confirm")) ImGui::OpenPopup("##confirm");
  float sc = ImGui::GetStyle().FontScaleDpi;
  float mw = std::min(440 * sc, ImGui::GetMainViewport()->WorkSize.x - 24 * sc);
  ImGui::SetNextWindowSize({mw, 0});
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetWorkCenter(), ImGuiCond_Always, {0.5f, 0.5f});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {24 * sc, 20 * sc});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 18 * sc);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.f);
  if (ImGui::BeginPopupModal("##confirm", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize)) {
    Title(confirm_->title.c_str());
    TextWrappedDim("%s", confirm_->text.c_str());
    VSpace(6);
    float gap = ImGui::GetStyle().ItemSpacing.x;
    const char* cancel_lbl = tr("Cancel", "取消");
    float yes = ButtonWidth(confirm_->button.c_str(), 110 * sc), no = ButtonWidth(cancel_lbl, 110 * sc);
    RightAlign(yes + gap + no);
    if (SecondaryButton(cancel_lbl, {no, 0}) || ImGui::IsKeyPressed(ImGuiKey_Escape, false) || back_pressed_) {
      if (confirm_->cancel) confirm_->cancel();
      confirm_.reset();
      ImGui::CloseCurrentPopup();
    } else {
      ImGui::SameLine();
      if (DangerButton(confirm_->button.c_str(), {yes, 0})) {
        auto fn = confirm_->action;
        confirm_.reset();
        ImGui::CloseCurrentPopup();
        fn();
      }
    }
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar(3);
}

// Result of the last command, shown on the tab it was started from.
void App::draw_tool_out() {
  if (!tool_out_ || tool_out_->tab != tab_) return;
  VSpace(8);
  BeginCard("##toolout");
  Dot(tool_out_->ok ? col::Ok : col::Bad, 5, false);
  ImGui::SameLine();
  ImGui::PushFont(fonts().bold, 0);
  ImGui::TextUnformatted(tool_out_->title.c_str());
  ImGui::PopFont();
  ImGui::SameLine();
  bool copied = Clock::now() - copied_at_ < 2s && copied_what_ == "toolout";
  const char* copy_lbl = copied ? tr("Copied", "已複製") : tr("Copy", "複製");
  const char* clear_lbl = tr("Clear", "清除");
  float sc = ImGui::GetStyle().FontScaleDpi;
  bool can_copy = !tool_out_->text.empty();
  RightAlign(ImGui::CalcTextSize(clear_lbl).x + (can_copy ? ImGui::CalcTextSize(copy_lbl).x + 16 * sc : 0.f));
  if (can_copy) {
    if (LinkButton(copy_lbl)) copy_text(tool_out_->title + "\n" + tool_out_->text + "\n", "toolout");
    ImGui::SameLine(0, 16 * sc);
  }
  bool clear = LinkButton(clear_lbl);
  if (!tool_out_->text.empty()) {
    ImGui::PushFont(fonts().mono, size::Small);
    ImGui::PushStyleColor(ImGuiCol_Text, col::TextDim);
    ImGui::TextWrapped("%s", tool_out_->text.c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();
  }
  EndCard();
  if (clear) tool_out_.reset();
}

void App::draw_busy_card() {
  auto v = jobs_.view();
  if (!v.busy || v.quiet) return;
  float sc = ImGui::GetStyle().FontScaleDpi;
  VSpace(8);
  BeginCard("##busycard", {0, 0}, true);
  Spinner(7);
  ImGui::SameLine(0, 10 * sc);
  ImGui::PushFont(fonts().bold, 0);
  std::string head = v.title;
  if (v.fraction >= 0) head += "  (" + std::to_string(int(v.fraction * 100.f)) + "%)";
  ImGui::TextUnformatted(head.c_str());
  ImGui::PopFont();
  if (!v.stage.empty()) {
    TextSmallWrappedDim("%s", v.stage.c_str());
  }
  if (std::string tm = busy_timing(v, true); !tm.empty()) TextSmallWrappedDim("%s", tm.c_str());
  VSpace(4);
  float frac = v.fraction >= 0 ? v.fraction : float(0.15 + 0.70 * (0.5 + 0.5 * std::sin(ImGui::GetTime() * 3.0)));
  Progress(frac, {ImGui::GetContentRegionAvail().x, 8 * sc});
  if (v.cancellable) {
    VSpace(4);
    if (SecondaryButton(tr("Cancel", "取消"))) jobs_.cancel();
  }
  EndCard();
}

void App::copy_text(const std::string& text, const std::string& what) {
  ImGui::SetClipboardText(text.c_str());
  copied_at_ = Clock::now();
  copied_what_ = what;
}

// "12 s", or with long_form "Running for 12 s. No new step for 9 s: ...". Empty in the first second.
std::string App::busy_timing(const JobRunner::View& v, bool long_form) const {
  using namespace std::chrono;
  auto secs = [](milliseconds d) {
    long long s = duration_cast<seconds>(d).count();
    char b[48];
    if (is_zh()) {
      if (s < 60) std::snprintf(b, sizeof b, "%lld 秒", s);
      else std::snprintf(b, sizeof b, "%lld 分 %02lld 秒", s / 60, s % 60);
    } else {
      if (s < 60) std::snprintf(b, sizeof b, "%lld s", s);
      else std::snprintf(b, sizeof b, "%lld min %02lld s", s / 60, s % 60);
    }
    return std::string(b);
  };
  auto e = v.elapsed(), st = v.stage_elapsed();
  if (e < 1s) return {};
  bool stale = st >= 8s && !v.stage.empty();
  if (!long_form) {
    if (is_zh()) return secs(e) + (stale ? "（此步驟：" + secs(st) + "）" : "");
    return secs(e) + (stale ? " (this step: " + secs(st) + ")" : "");
  }
  if (is_zh()) {
    std::string t = "已執行 " + secs(e);
    if (stale)
      t += "。此步驟已耗時 " + secs(st) + "：USB 與相機傳輸可能較慢。" +
           (v.cancellable ? "此時取消是安全的。" : "請保持相機開機並維持連線。");
    if (v.queued) t += "  另有 " + std::to_string(v.queued) + " 項工作等待中。";
    return t;
  }
  std::string t = "Running for " + secs(e);
  if (stale)
    t += ". This step has taken " + secs(st) + ": USB transfers to the camera can be slow. " +
         (v.cancellable ? "Cancel is safe." : "Keep the camera on and connected.");
  if (v.queued) t += "  " + std::to_string(v.queued) + " more task" + (v.queued == 1 ? "" : "s") + " waiting.";
  return t;
}

// ============================================================== actions

namespace {

struct CameraEnv {
  Settings settings;
  fs::path helper;
};

// Runs on the worker thread only.
Status ensure_camera(std::unique_ptr<Camera>& cam, const CameraEnv& env) {
  if (cam) return {};
  std::unique_ptr<Link> link;
  if (env.settings.demo_mode) {
    link = std::make_unique<MockLink>();
  } else {
    LiveConfig cfg{env.settings.repo_root, env.helper, env.settings.python};
    if (platform::native_usb_available() && !env.settings.python_usb) {
      auto r = NativeUsbLink::open(cfg, [] { return platform::open_s5_usb(); });
      if (!r) return err(r.error());
      link = std::move(r.value());
    } else {
      auto r = HelperLink::open(cfg);
      if (!r) return err(r.error());
      link = std::move(r.value());
    }
    log_info("Connected: " + link->describe());
    // One-time import of the old app's stock-value backup.
    fs::path backup = platform::data_dir() / "live_usb_patch_backup.json";
    fs::path legacy = fs::path(env.settings.repo_root) / "lightbulb_studio" / ".live_usb_patch_backup.json";
    std::error_code ec;
    if (!fs::exists(backup, ec) && fs::exists(legacy, ec)) {
      fs::create_directories(backup.parent_path(), ec);
      fs::copy_file(legacy, backup, ec);
      if (!ec) log_info("Imported the stock-value backup from the previous Lightbulb Studio");
    }
  }
  cam = std::make_unique<Camera>(std::move(link), platform::data_dir() / "live_usb_patch_backup.json");
  return {};
}

std::string tail(const std::string& s, size_t n) { return s.size() > n ? "..." + s.substr(s.size() - n) : s; }

}  // namespace

#define CAM_ENV CameraEnv{settings_, helper_script()}

void App::scan_cards(bool quiet) {
  scanning_ = true;
  last_scan_ = Clock::now();
  std::vector<fs::path> manual;
  std::string demo_root = (platform::data_dir() / "demo").string();
  for (auto& m : settings_.manual_sd_paths) {
    bool is_demo = m.rfind(demo_root, 0) == 0;
    if (is_demo != settings_.demo_mode && is_demo) continue;  // the demo card only shows in demo mode
    manual.push_back(m);
  }
  fs::path bulb = bulb_path();
  bool demo = settings_.demo_mode;
  jobs_.submit(
      tr("Looking for SD cards", "正在搜尋 SD 記憶卡"),
      [this, manual, bulb, demo, quiet](JobContext& ctx) -> Status {
        // The Rescan button (not quiet) always reads the files again.
        auto cards = ::lb::scan_cards(manual, quiet);
        if (demo) {
          // In demo mode only the simulated card is offered, so real cards are never touched.
          std::erase_if(cards, [](const SdCard& c) { return !c.manual; });
        }
        auto build = inspect_local_build(bulb, quiet);
        std::map<std::string, BulbConfig> cfgs;
        for (auto& c : cards)
          if (auto r = read_bulbcfg(c.vol.mount)) cfgs[c.vol.mount.string()] = *r;
        ctx.post([this, cards, build, cfgs] {
          bool changed = cards.size() != cards_.size();
          if (!changed) {
            for (size_t i = 0; i < cards.size(); ++i)
              if (cards[i].vol.mount != cards_[i].vol.mount) { changed = true; break; }
          }
          if (changed && !cards.empty()) ejected_label_.clear();
          cards_ = cards;
          build_ = build;
          card_cfg_ = cfgs;
          cards_scanned_ = true;
          scanning_ = false;
          if (!selected_card()) {
            sel_card_.clear();
            for (auto& c : cards_)
              if (c.vol.mount.string() == settings_.last_sd) sel_card_ = settings_.last_sd;
            if (sel_card_.empty() && !cards_.empty() && cards_[0].looks_like_camera_card)
              sel_card_ = cards_[0].vol.mount.string();
          }
        });
        return {};
      },
      quiet);
}

void App::deploy() {
  const SdCard* c = selected_card();
  if (!c) return;
  fs::path src = build_.path, dst = c->vol.mount;
  std::string label = c->vol.label;
  ejected_label_.clear();
  last_deploy_.reset();
  settings_.last_sd = dst.string();
  save_settings();
  std::string job_title = is_zh() ? ("正在安裝 Lightbulb 至 " + label) : ("Installing Lightbulb on " + label);
  jobs_.submit(
      job_title,
      [this, src, dst](JobContext& ctx) -> Status {
        log_info("Copying " + src.string() + " to " + dst.string());
        auto r = deploy_bulb(src, dst, [&](const std::string& stage, float f) { return ctx.progress(stage, f); });
        forget_hashes();
        if (!r) return err(r.error());
        log_ok("BULB.TXT written and verified (sha256 " + r->sha256.substr(0, 12) + "...)");
        ctx.post([this, rep = *r] {
          last_deploy_ = rep;
          scan_cards(true);
        });
        return {};
      },
      false, true);
}

void App::eject() {
  const SdCard* c = selected_card();
  if (!c) return;
  auto vol = c->vol;
  bool demo = settings_.demo_mode;
  std::string job_title = is_zh() ? ("正在退出 " + vol.label) : ("Ejecting " + vol.label);
  jobs_.submit(job_title, [this, vol, demo](JobContext& ctx) -> Status {
    if (!demo) LB_TRY(platform::eject_volume(vol));
    forget_hashes();
    ctx.post([this, label = vol.label] {
      ejected_label_ = label;
      last_deploy_.reset();
      scan_cards(true);
    });
    return {};
  });
}

void App::rebuild() {
  fs::path lantern = settings_.lantern_dir();
  jobs_.submit(tr("Building BULB.TXT", "正在編譯 BULB.TXT"), [this, lantern](JobContext& ctx) -> Status {
    ctx.progress("make all", -1);
    auto r = platform::run_process({"make", "-C", lantern.string(), "all"}, {}, 180s);
    if (!r) return err(r.error());
    forget_hashes();
    bool ok = !r->timed_out && r->exit_code == 0;
    std::string text = tail(r->out, 6000) + (r->err.empty() ? "" : "\n" + tail(r->err, 3000));
    ctx.post([this, ok, text] {
      tool_out_ = ToolView{ok ? tr("Build finished", "編譯完成") : tr("Build failed", "編譯失敗"), text, ok, TabSd};
      scan_cards(true);
    });
    if (r->timed_out) return err(tr("make timed out after 180 s", "make 執行逾時（超過 180 秒）"));
    if (!ok) return err((is_zh() ? "make 結束代碼：" : "make exited with code ") + std::to_string(r->exit_code));
    return {};
  });
}

void App::poll_camera() {
  polling_ = true;
  last_poll_ = Clock::now();
  auto w = worker_;
  bool was_connected = cam_connected_;
  int streak = poll_fail_streak_;
  jobs_.submit(
      tr("Checking camera", "正在偵測相機"),
      [this, w, was_connected, streak, env = CAM_ENV](JobContext& ctx) -> Status {
        if (!w->cam)
          ctx.progress(env.settings.demo_mode ? tr("Opening the demo camera", "正在開啟模擬相機")
                                              : tr("Opening the USB connection", "正在開啟 USB 連線"),
                       -1.f);
        Status s = ensure_camera(w->cam, env);
        bool hard_gone = false;
        if (s) {
          if (!was_connected)
            ctx.progress(tr("Reading model, firmware and Lightbulb status", "正在讀取機型、韌體與 Lightbulb 狀態"), -1.f);
          auto st = w->cam->status();
          if (st) {
            ctx.post([this, st = *st] {
              bool was = cam_connected_;
              cam_ = st;
              cam_connected_ = true;
              cam_checked_ = true;
              poll_fail_streak_ = 0;
              cam_error_.clear();
              polling_ = false;
              if (!was) log_ok("Connected: " + st.link_name);
            });
            return {};
          }
          s = err(st.error());
          hard_gone = w->cam->link().gone();
          // Only drop the USB handle if the device is physically gone or we've failed twice in a row.
          if (hard_gone || !was_connected || streak >= 1) w->cam.reset();
        } else {
          hard_gone = true;
        }
        ctx.post([this, e = s.error(), hard_gone] {
          ++poll_fail_streak_;
          if (!hard_gone && cam_connected_ && poll_fail_streak_ == 1) {
            // Single transient USB timeout while already connected: stay connected and retry on next poll.
            log_warn("Camera poll hiccup (retrying): " + e);
            polling_ = false;
            return;
          }
          if (cam_connected_) log_warn("Camera disconnected: " + e);
          cam_connected_ = false;
          cam_checked_ = true;
          cam_error_ = e;
          polling_ = false;
        });
        return {};  // not being connected is a state, not a job failure
      },
      true);
}

void App::reset_camera() {
#ifdef __ANDROID__
  platform::android_usb_ask_again();
#endif
  auto w = worker_;
  jobs_.submit(tr("Reconnecting", "正在重新連線"), [this, w](JobContext& ctx) -> Status {
    w->cam.reset();
    ctx.post([this] {
      cam_checked_ = cam_connected_ = false;
      poll_fail_streak_ = 0;
      cam_error_.clear();
      ram_log_loaded_ = ram_log_tried_ = false;
      last_poll_ = {};
    });
    return {};
  }, true);
  poll_camera();
}

void App::boot(bool dry) {
  auto w = worker_;
  bool warm = settings_.warm_boot;
  jobs_.submit(dry ? tr("Checking boot", "正在檢查啟動條件") : tr("Starting Lightbulb", "正在啟動 Lightbulb"),
               [this, w, dry, warm, env = CAM_ENV](JobContext& ctx) -> Status {
    ctx.progress(tr("Connecting to camera", "正在連接相機"), 0.02f);
    LB_TRY(ensure_camera(w->cam, env));
    ctx.progress(tr("Checking camera identity", "正在驗證相機機型與韌體"), 0.05f);
    auto pre = w->cam->check_preconditions();
    if (!pre) return err(pre.error());
    if (!pre->ok) return err(pre->explain());
    auto st = w->cam->status();
    if (!st) return err(st.error());
    if (st->modes_active)
      return err(tr("Recording modes are on. Switch them off first (Patches, Restore camera to stock). "
                    "Lightbulb can switch them on itself: on the camera in Camera Patches, or save them to the SD card here.",
                    "目前已有錄影模式啟用中。請先關閉它們（「修補項目」→「將相機還原為原廠值」）。"
                    "Lightbulb 啟動後可自行開啟錄影模式，或先將設定儲存至 SD 卡。"));
    if (!st->op66_stock)
      return err(tr("USB patches are armed on this session. Switch the camera off and on (or pull battery for 5 s), "
                    "then start Lightbulb first.",
                    "本次開機已套用 USB 修補。請將相機重新開關機（或拔出電池 5 秒），再優先啟動 Lightbulb。"));
    ctx.progress(dry ? tr("Checking boot plan", "正在檢查啟動計畫") : tr("Starting BULB.TXT", "正在啟動 BULB.TXT"), 0.10f);
    auto r = w->cam->link().boot(dry, warm, [&](const std::string& stage, float frac) {
      ctx.progress(stage, frac < 0.f ? -1.f : 0.10f + 0.88f * std::clamp(frac, 0.f, 1.f));
    });
    if (!r) { w->cam.reset(); return err(r.error()); }
    std::string text = tail(r->out, 6000) + (r->err.empty() ? "" : "\n" + tail(r->err, 3000));
    ctx.post([this, ok = r->ok, text, dry] {
      tool_out_ = ToolView{dry ? tr("Boot check", "啟動檢查")
                               : (ok ? tr("Lightbulb started", "Lightbulb 已啟動") : tr("Start failed", "啟動失敗")),
                           text, ok};
      last_poll_ = {};
    });
    if (!r->ok)
      return err(r->err.empty() || r->exit_code > 1
                     ? (is_zh() ? "啟動失敗，錯誤代碼：" : "Start failed with code ") + std::to_string(r->exit_code)
                     : r->err.substr(0, r->err.find('\n')));
    return {};
  });
}

void App::unload_rec() {
  auto w = worker_;
  jobs_.submit(tr("Returning to REC", "正在返回錄影模式"), [this, w, env = CAM_ENV](JobContext& ctx) -> Status {
    LB_TRY(ensure_camera(w->cam, env));
    auto r = w->cam->unload_to_rec();
    if (!r) return err(r.error());
    ctx.post([this, seq = *r] {
      std::string msg = is_zh()
                            ? ("已保留修補設定。按 AF-ON + DISP 可從 SD 卡重新啟動 Lightbulb。（seq " + std::to_string(seq) + "）")
                            : ("Patches kept. AF-ON + DISP reboots Lightbulb from the SD card. (seq " + std::to_string(seq) + ")");
      tool_out_ = ToolView{tr("Back to REC", "已返回錄影模式"), msg, true};
      last_poll_ = {};
    });
    return {};
  });
}

void App::rig(RigAction a) {
  auto w = worker_;
  std::string title = std::string("RIG! ") + rig_action_name(a);
  jobs_.submit(title, [this, w, a, title, env = CAM_ENV](JobContext& ctx) -> Status {
    LB_TRY(ensure_camera(w->cam, env));
    auto r = w->cam->rig(a);
    if (!r) { w->cam.reset(); return err(r.error()); }
    std::string text = tail(r->out, 4000) + (r->err.empty() ? "" : "\n" + tail(r->err, 2000));
    ctx.post([this, ok = r->ok, text, title, tab = a == RigAction::Audit ? TabDiag : TabStart] { tool_out_ = ToolView{title, text, ok, tab}; last_poll_ = {}; });
    if (!r->ok) return err(r->err.empty() ? tr("command failed", "指令執行失敗") : r->err.substr(0, r->err.find('\n')));
    return {};
  });
}

Selections App::pending_changes() const {
  Selections out;
  bool live = cam_connected_ && cam_.pre.ok;
  for (auto& p : builtin_catalog().patches) {
    int want = sel_.count(p.id) ? sel_.at(p.id) : 0;
    if (live) {
      auto it = cam_.patch_states.find(p.id);
      if (it != cam_.patch_states.end() && it->second == want) continue;
    }
    out.push_back({p.id, want});
  }
  return out;
}

int App::pending_modes() const {
  if (!cam_connected_ || !cam_.pre.ok) return int(sel_modes_.size());
  int n = 0;
  for (auto& m : builtin_modes().modes) n += sel_modes_.count(m.id) != cam_.modes.count(m.id);
  if (n == 0 && cam_.modes_active && !cam_.modes_known) n = 1;
  return n;
}

// Patches that share cells with the picked modes overwrite them, so the modes are written again.
bool App::modes_to_write() const {
  if (pending_modes()) return true;
  if (sel_modes_.empty()) return false;
  for (auto& [id, c] : pending_changes())
    if (auto* p = builtin_catalog().find(id))
      for (int i = 1; i < int(p->choices.size()); ++i)
        if (patch_shares_cells(builtin_modes(), sel_modes_, *p, i)) return true;
  return false;
}

void App::apply_patches(bool dry) {
  auto changes = pending_changes();
  bool with_modes = modes_to_write();
  if (changes.empty() && !with_modes) return;
  if (auto e = selection_conflict_error(builtin_catalog(), builtin_modes(), Selections(sel_.begin(), sel_.end()), sel_modes_); !e.empty()) {
    tool_out_ = ToolView{tr("Nothing applied", "未套用任何變更"), e, false, TabPatches};  // before any patch is written
    return;
  }
  auto w = worker_;
  save_settings();
  jobs_.submit(dry ? tr("Previewing patches", "正在預覽修補變更") : tr("Applying patches", "正在套用修補項目"),
               [this, w, changes, dry, with_modes, modes = sel_modes_, all = Selections(sel_.begin(), sel_.end()), env = CAM_ENV](JobContext& ctx) -> Status {
    ctx.progress(tr("Connecting to camera", "正在連接相機"), 0.01f);
    LB_TRY(ensure_camera(w->cam, env));
    if (with_modes && !dry) {
      ctx.progress(tr("Checking recording mode state", "正在檢查錄影模式狀態"), 0.03f);
      LB_TRY(w->cam->check_modes_possible());  // before any patch is written
    }
    const bool has_changes = !changes.empty();
    const float patch_lo = 0.04f;
    const float patch_hi = with_modes ? 0.54f : 0.98f;
    const float mode_lo = has_changes ? 0.54f : 0.04f;
    const float mode_hi = 0.98f;
    Result<ApplyReport> r = ApplyReport{};
    if (has_changes) {
      ctx.progress(is_zh() ? ("正在準備 " + std::to_string(changes.size()) + " 項修補變更")
                           : ("Preparing " + std::to_string(changes.size()) + " patch changes"),
                   patch_lo);
      r = w->cam->apply(changes, dry, [&](const std::string& stage, float frac) {
        ctx.progress(stage, patch_lo + (patch_hi - patch_lo) * std::clamp(frac, 0.f, 1.f));
      });
      if (!r) return err(r.error());
    }
    r->dry_run = dry;
    int mode_writes = 0;
    if (with_modes) {
      ctx.progress(tr("Preparing recording modes", "正在準備錄影模式"), mode_lo);
      auto m = w->cam->set_modes(modes, all, dry, /*unarm_when_empty=*/true, [&](const std::string& stage, float frac) {
        ctx.progress(stage, mode_lo + (mode_hi - mode_lo) * std::clamp(frac, 0.f, 1.f));
      });
      if (!m) {
        ctx.post([this] { last_poll_ = {}; });
        return err(m.error());
      }
      mode_writes = *m;
    }
    ctx.progress(tr("Done", "完成"), 1.0f);
    ctx.post([this, rep = *r, dry, mode_writes, with_modes, any = !modes.empty()] {
      if (dry) {
        preview_ = rep;
        preview_modes_ = mode_writes;
        open_preview_ = true;
      } else {
        std::string t;
        if (is_zh()) {
          t = "已完成 " + std::to_string(rep.ops.size()) + " 筆寫入，全部驗證無誤。";
          if (with_modes) {
            t = "已完成 " + std::to_string(rep.ops.size() + size_t(mode_writes)) + " 筆寫入。";
            t += any ? "\n新模式已加入 MOV 或 ProRes 清單。請在相機切換一次「錄製檔案格式」（MOV → MP4 → MOV）讓清單重新整理。"
                     : "\n已關閉所有自訂錄影模式。";
          }
          if (!rep.skipped.empty()) t += "\n略過 " + std::to_string(rep.skipped.size()) + " 筆（詳見「預覽變更」）。";
          if (rep.has_code_writes && rep.caches_flushed)
            t += "\n請切換一次錄影模式或相片風格，讓相機套用新的影像處理設定。";
          else if (rep.has_code_writes)
            t += "\n程式碼修補需待 Lightbulb OS 清除 CPU 快取（或切換模式）後才會生效；建議儲存至 SD 卡以確保穩定套用。";
        } else {
          t = std::to_string(rep.ops.size()) + " writes, all verified.";
          if (with_modes) {
            t = std::to_string(rep.ops.size() + size_t(mode_writes)) + " writes done.";
            t += any ? "\nThe new entries are in the MOV or ProRes list. Switch Rec File Format (MOV, MP4, MOV) once so they appear."
                     : "\nAll recording modes are off.";
          }
          if (!rep.skipped.empty()) t += "\n" + std::to_string(rep.skipped.size()) + " skipped (see Preview for details).";
          if (rep.has_code_writes && rep.caches_flushed)
            t += "\nSwitch the recording mode or Photo Style once, so the camera takes over the new processing settings.";
          else if (rep.has_code_writes)
            t += "\nCode patches take effect once Lightbulb OS flushes the CPU caches (or a mode change). "
                 "For those, saving to the SD card is the most reliable.";
        }
        tool_out_ = ToolView{tr("Patches applied", "修補已套用"), t, rep.verify_failed.empty(), TabPatches};
      }
      last_poll_ = {};
    });
    if (!dry && !r->verify_failed.empty()) {
      return err(is_zh() ? (std::to_string(r->verify_failed.size()) + " 筆寫入回讀驗證失敗：" + r->verify_failed[0])
                         : (std::to_string(r->verify_failed.size()) + " writes did not read back correctly: " + r->verify_failed[0]));
    }
    return {};
  });
}

void App::restore_stock() {
  auto w = worker_;
  jobs_.submit(tr("Restoring stock values", "正在還原原廠數值"), [this, w, env = CAM_ENV](JobContext& ctx) -> Status {
    ctx.progress(tr("Connecting to camera", "正在連接相機"), 0.02f);
    LB_TRY(ensure_camera(w->cam, env));
    // Keep commit handler armed across set_modes if restore_all still has backed-up cells to restore
    // so OP66_VA isn't poisoned in the ARM64 I-cache before restore_all flushes its Code32 restores!
    bool unarm_after_modes = !w->cam->has_backup_cells();
    ctx.progress(tr("Restoring recording modes", "正在還原錄影模式"), 0.05f);
    auto m = w->cam->set_modes({}, {}, false, unarm_after_modes, [&](const std::string& stage, float frac) {
      ctx.progress(stage, 0.05f + 0.40f * std::clamp(frac, 0.f, 1.f));
    });
    if (!m) return err(m.error());
    ctx.progress(tr("Restoring processing patches", "正在還原影像處理修補"), 0.45f);
    auto r = w->cam->restore_all(false, [&](const std::string& stage, float frac) {
      ctx.progress(stage, 0.45f + 0.53f * std::clamp(frac, 0.f, 1.f));
    });
    if (!r) return err(r.error());
    ctx.progress(tr("Restored", "已還原"), 1.0f);
    ctx.post([this, n = *r + *m] {
      std::string msg = is_zh() ? ("已還原 " + std::to_string(n) + " 個記憶體位址。")
                                : (std::to_string(n) + " memory cells restored.");
      tool_out_ = ToolView{tr("Camera back to stock", "相機已還原為原廠值"), msg, true, TabPatches};
      for (auto& [k, v] : sel_) v = 0;
      sel_modes_.clear();
      save_settings();
      last_poll_ = {};
    });
    return {};
  });
}

void App::save_patches_to_sd() {
  const SdCard* c = selected_card();
  if (!c) return;
  if (auto e = selection_conflict_error(builtin_catalog(), builtin_modes(), Selections(sel_.begin(), sel_.end()), sel_modes_); !e.empty()) {
    tool_out_ = ToolView{tr("Not saved", "尚未儲存"), e, false, TabPatches};
    return;
  }
  std::map<std::string, long long> vals;
  for (auto& [k, v] : sel_) vals["patch." + k] = v;
  for (auto& m : builtin_modes().modes) vals["patch." + m.id] = sel_modes_.count(m.id);
  fs::path root = c->vol.mount;
  std::string label = c->vol.label;
  save_settings();
  std::string job_title = is_zh() ? ("正在儲存修補設定至 " + label) : ("Saving patches to " + label);
  jobs_.submit(job_title, [this, root, vals](JobContext& ctx) -> Status {
    LB_TRY(write_bulbcfg(root, vals));
    ctx.post([this] {
      tool_out_ = ToolView{tr("Saved to SD card", "已儲存至 SD 記憶卡"),
                           tr("BULBCFG.TXT updated and verified. Lightbulb applies it on the next boot.",
                              "已更新並驗證 BULBCFG.TXT。Lightbulb 下次啟動時將會自動套用。"),
                           true, TabPatches};
      scan_cards(true);
    });
    return {};
  });
}

void App::load_patches_from_sd() {
  auto it = card_cfg_.find(sel_card_);
  if (it == card_cfg_.end()) return;
  int n = 0;
  for (auto& [k, v] : it->second.values) {
    if (k.rfind("patch.", 0) != 0) continue;
    std::string id = k.substr(6);
    if (auto* p = builtin_catalog().find(id); p && v >= 0 && v < (long long)p->choices.size()) {
      sel_[id] = int(v);
      ++n;
    } else if (builtin_modes().find(id)) {
      if (v) sel_modes_.insert(id);
      else sel_modes_.erase(id);
      ++n;
    }
  }
  log_info("Loaded " + std::to_string(n) + " patch choices from the SD card");
}

void App::read_ram_log() {
  ram_log_tried_ = true;
  auto w = worker_;
  jobs_.submit(tr("Reading camera log", "正在讀取相機日誌"), [this, w, env = CAM_ENV](JobContext& ctx) -> Status {
    ctx.progress(tr("Connecting to camera", "正在連接相機"), 0.02f);
    LB_TRY(ensure_camera(w->cam, env));
    auto r = w->cam->read_logs([&](const std::string& stage, float frac) { ctx.progress(stage, frac); });
    if (!r) return err(r.error());
    ctx.post([this, rep = *r] { ram_log_ = rep.ram_log; ram_diag_ = rep; ram_log_loaded_ = true; });
    return {};
  });
}

void App::load_sd_logs() {
  const SdCard* c = selected_card();
  if (!c) return;
  fs::path root = c->vol.mount;
  sd_logs_card_ = root.string();
  jobs_.submit(tr("Listing card logs", "正在列出記憶卡日誌"), [this, root](JobContext& ctx) -> Status {
    auto files = list_sd_logs(root);
    ctx.post([this, files] { sd_logs_ = files; });
    return {};
  }, true);
}

void App::open_sd_log(const LogFile& f) {
  std::string job_title = is_zh() ? ("正在開啟 " + f.name) : ("Opening " + f.name);
  jobs_.submit(job_title, [this, f](JobContext& ctx) -> Status {
    auto t = read_text_file(f.path, 256 * 1024);
    if (!t) return err(t.error());
    ctx.post([this, name = f.name, text = *t] { sd_log_name_ = name; sd_log_text_ = text; });
    return {};
  }, true);
}

void App::isp_audit() {
  auto w = worker_;
  jobs_.submit(tr("ISP audit", "ISP 檢測"), [this, w, env = CAM_ENV](JobContext& ctx) -> Status {
    LB_TRY(ensure_camera(w->cam, env));
    std::string raw;
    auto r = w->cam->link().isp_audit(raw);
    if (!r) { w->cam.reset(); return err(r.error()); }
    ctx.post([this, raw] { isp_raw_ = raw.empty() ? "{}" : raw; });
    if (!r->ok) return err(r->err.empty() ? tr("audit failed", "檢測失敗") : tail(r->err, 300));
    return {};
  });
}

void App::export_bundle() {
  auto w = worker_;
  std::optional<fs::path> sd;
  if (auto* c = selected_card()) sd = c->vol.mount;
  jobs_.submit(tr("Exporting support bundle", "正在匯出支援封包"), [this, w, sd, env = CAM_ENV](JobContext& ctx) -> Status {
    (void)ensure_camera(w->cam, env);  // a bundle without the camera is still useful
    auto r = export_support_bundle(w->cam.get(), env.settings, sd, platform::data_dir() / "exports");
    if (!r) return err(r.error());
    log_ok("Support bundle: " + r->string());
    ctx.post([this, p = *r] { last_bundle_ = p; });
    return {};
  });
}

void App::save_bundle_copy() {
  struct Ud { std::shared_ptr<DialogLink> link; fs::path src; };
  std::string name = last_bundle_->filename().string();
  SDL_ShowSaveFileDialog(
      [](void* p, const char* const* list, int) {
        std::unique_ptr<Ud> ud(static_cast<Ud*>(p));
        if (!list || !list[0]) return;
        std::lock_guard lk(ud->link->mu);
        if (App* app = ud->link->app)
          app->jobs_.submit(tr("Saving support bundle", "正在儲存支援封包"), [src = ud->src, to = std::string(list[0])](JobContext&) -> Status {
            auto t = read_text_file(src, 64u * 1024 * 1024);
            if (!t) return err(t.error());
            return SDL_SaveFile(to.c_str(), t->data(), t->size())
                       ? Status{}
                       : Status(err(std::string(tr("Could not save: ", "無法儲存：")) + SDL_GetError()));
          });
      },
      new Ud{dialog_link_, *last_bundle_}, window_, nullptr, 0, name.c_str());
}

void App::add_folder_dialog() {
  folder_picked([](App& a, std::string picked) {
    auto& m = a.settings_.manual_sd_paths;
    if (std::find(m.begin(), m.end(), picked) == m.end()) m.push_back(picked);
    a.sel_card_ = picked;
    a.save_settings();
    a.scan_cards(true);
  });
}

}  // namespace lb::ui

// Tab 1: put Lightbulb on the SD card (install / update), then eject.
#include "ui/i18n.h"
#include <algorithm>
#include "core/log.h"
#include "imgui.h"
#include "platform/platform.h"
#ifdef __ANDROID__
#include "platform/platform_android.h"
#endif
#include "ui/app.h"
#include "ui/theme.h"
#include "ui/widgets.h"

namespace lb::ui {

namespace fs = std::filesystem;

void App::draw_card_row(const SdCard& c) {
  float sc = ImGui::GetStyle().FontScaleDpi;
  bool sel = c.vol.mount.string() == sel_card_;
  ImGui::PushID(c.vol.mount.string().c_str());

  // status badge text first: it decides whether it fits beside the name or goes below
  const char* badge;
  ImU32 bc;
  if (c.vol.folder_only) { badge = "Clips only"; bc = col::TextDim; }
  else if (c.vol.read_only) { badge = tr("Read-only", "唯讀"); bc = col::Bad; }
  else if (!c.has_bulb) { badge = c.looks_like_camera_card ? tr("Not installed", "尚未安裝") : tr("Not a camera card?", "非相機記憶卡？"); bc = col::TextDim; }
  else if (build_.exists && c.bulb_sha256 == build_.sha256) { badge = tr("Up to date", "已是最新"); bc = col::Ok; }
  else if (build_.exists) { badge = tr("Update available", "可更新"); bc = col::Accent; }
  else { badge = tr("Lightbulb installed", "已安裝 Lightbulb"); bc = col::TextDim; }
  ImGui::PushFont(fonts().bold, size::Small);
  ImVec2 bts = ImGui::CalcTextSize(badge);
  ImGui::PopFont();

  ImVec2 p = ImGui::GetCursorScreenPos();
  float w = ImGui::GetContentRegionAvail().x;
  bool badge_below = narrow_;
  float h = (badge_below ? 92 : 66) * sc;
  if (ImGui::InvisibleButton("row", {w, h})) {
    sel_card_ = c.vol.mount.string();
    last_deploy_.reset();
    ejected_label_.clear();
  }
  bool hov = ImGui::IsItemHovered();
  if (hov && c.vol.mount.generic_string().rfind("/saf/", 0) != 0) Tooltip("%s", c.vol.mount.string().c_str());
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, {p.x + w, p.y + h}, hov ? col::SurfaceHi : col::Surface, 14 * sc);
  dl->AddRect(p, {p.x + w, p.y + h}, sel ? col::Accent : col::Line, 14 * sc, 0, sel ? 1.5f * sc : 1.f);

  ImVec2 rc{p.x + 24 * sc, p.y + 24 * sc};
  if (!badge_below) rc.y = p.y + h * 0.5f;
  dl->AddCircle(rc, 8 * sc, sel ? col::Accent : IM_COL32(80, 80, 80, 255), 0, 1.5f * sc);
  if (sel) dl->AddCircleFilled(rc, 4.5f * sc, col::Accent);

  float x = p.x + 46 * sc;
  float text_right = badge_below ? p.x + w - 16 * sc : p.x + w - bts.x - 50 * sc;
  dl->PushClipRect({x, p.y}, {text_right, p.y + h}, true);
  ImGui::PushFont(fonts().bold, size::Body);
  std::string name = c.vol.label.empty() ? c.vol.mount.string() : c.vol.label;
  dl->AddText({x, p.y + 13 * sc}, col::Text, name.c_str());
  ImGui::PopFont();
  ImGui::PushFont(fonts().body, size::Small);
  bool saf = c.vol.mount.generic_string().rfind("/saf/", 0) == 0;
  std::string sub = c.total_bytes ? human_bytes(c.free_bytes) + " free of " + human_bytes(c.total_bytes) : "";
  if (!c.vol.fs_type.empty() && c.vol.fs_type != "fuseblk" && c.vol.fs_type != "ntfs3")
    sub += "   " + c.vol.fs_type;
  if (!compact_ && !saf) sub = c.vol.mount.string() + (sub.empty() ? "" : "   " + sub);
  dl->AddText({x, p.y + 38 * sc}, col::TextDim, sub.c_str());
  ImGui::PopFont();
  dl->PopClipRect();

  ImGui::PushFont(fonts().bold, size::Small);
  float bx = badge_below ? x + 10 * sc : p.x + w - bts.x - 34 * sc;
  float by = badge_below ? p.y + 64 * sc : p.y + (h - bts.y) * 0.5f;
  if (badge_below) bx -= 10 * sc;
  else bx += 10 * sc;
  dl->AddText({bx, by}, bc, badge);  // colored text, no chip behind it
  ImGui::PopFont();
  ImGui::PopID();
}

void App::eject_button(float w) {
  ImVec2 size{w, 48 * ImGui::GetStyle().FontScaleDpi};
  if (platform::can_eject() || settings_.demo_mode) {
    if (PrimaryButton(tr("Eject card", "退出記憶卡"), size, !busy(), tr("Busy", "忙碌中"))) eject();
  } else if (PrimaryButton(tr("Open storage settings", "開啟儲存空間設定"), {ButtonWidth(tr("Open storage settings", "開啟儲存空間設定")), size.y})) {
    jobs_.submit(tr("Opening settings", "正在開啟設定"), [](JobContext&) { return platform::eject_volume({}); }, true);
  }
}

#ifdef __ANDROID__
void App::draw_save_to_downloads() {
  if (LinkButton("Save BULB.TXT to Downloads", Icon::Download)) save_bulb_to_downloads();
  if (ImGui::IsItemHovered()) Tooltip("Then copy it to the top folder of the card with a file manager");
  if (!bulb_download_note_.empty()) TextSmallWrappedDim("%s", bulb_download_note_.c_str());
}
#endif

void App::tab_sd() {
  float sc = ImGui::GetStyle().FontScaleDpi;
#ifdef __ANDROID__
  constexpr bool phone = true;
#else
  constexpr bool phone = false;
#endif
  PageTitle(tr("SD card", "SD 記憶卡"));
  if (phone || compact_) {
    TextWrappedDim("Connect the camera's SD card, choose it, then install or update Lightbulb.");
  } else {
    TextWrappedDim("Insert the camera's SD card, choose it below, then install or update Lightbulb.");
  }
  VSpace(10);

  // ---------------------------------------------------------------- card list
  // Exactly one of three states: looking (first scan), nothing found, or the list of cards.
  // The section row carries Rescan (an icon) and, only with a list, Choose: the empty state has its own.
  const char* choose = phone ? tr("Choose card", "選擇記憶卡") : compact_ ? tr("Folder", "資料夾") : tr("Choose folder", "選擇資料夾");
  bool have_list = cards_scanned_ && !cards_.empty();
  {
    float ib = TouchSize(ImGui::GetFrameHeight() / sc);
    float row_y = ImGui::GetCursorPosY();
    ImGui::SetCursorPosY(row_y + (ib - ImGui::GetTextLineHeight()) * 0.5f);
    SectionLabel(tr("CARD", "記憶卡"));
    ImGui::SameLine();
    // A labeled button, not a bare arrow: alone, the refresh arc reads as a stuck spinner.
    float choose_w = have_list ? ButtonWidth(choose) : 0;
    float bh = ImGui::GetFrameHeight();
    float rescan_w = IconTextButtonWidth(tr("Rescan", "重新掃描"));
    RightAlign(rescan_w + (have_list ? choose_w + 8 * sc : 0));
    ImGui::SetCursorPosY(row_y + (ib - bh) * 0.5f);
    if (cards_scanned_) {
      if (IconTextButton(user_scan_ ? "Looking" : tr("Rescan", "重新掃描"), Icon::Refresh, bh, !user_scan_)) scan_cards(false);
      if (ImGui::IsItemHovered()) Tooltip("Look for cards again");
    } else {
      ImGui::Dummy({rescan_w, bh});
    }
    if (have_list) {
      ImGui::SameLine(0, 8 * sc);
      ImGui::SetCursorPosY(row_y + (ib - bh) * 0.5f);
      if (SecondaryButton(choose, {choose_w, 0})) add_folder_dialog();
    }
    // Clear air between the buttons and the card below them.
    ImGui::SetCursorPosY(std::max(row_y + ib, ImGui::GetItemRectMax().y - ImGui::GetWindowPos().y + ImGui::GetScrollY()) + 12 * sc);
  }

  if (!cards_scanned_) {
    BeginCard("##scanning");
    Spinner();
    ImGui::SameLine();
    TextDim(tr("Looking for cards", "正在搜尋記憶卡..."));
    EndCard();
  } else if (cards_.empty()) {
    BeginCard("##nocard");
    Title(tr("No SD card found", "找不到 SD 記憶卡"));
    if (phone) {
#ifdef __ANDROID__
      std::string blocked_vol = platform::android_unreadable_volume();
      if (!blocked_vol.empty()) {
        TextWrappedDim("Android sees \"%s\" but keeps apps out of it. To watch clips, tap Choose card and press "
                       "\"Use this folder\" in DATA (Android will not hand out the card's top folder). To install "
                       "Lightbulb, allow all files access, or save BULB.TXT to Downloads and copy it over.",
                       blocked_vol.c_str());
        if (PrimaryButton(tr("Choose card", "選擇記憶卡"))) add_folder_dialog();
        if (platform::android_needs_card_permission()) {
          Flow(ButtonWidth("Allow all files access"));
          if (SecondaryButton("Allow all files access")) platform::android_ask_card_permission();
        }
      } else if (platform::android_needs_card_permission()) {
        TextWrappedDim("Android blocks the card's top folder, where BULB.TXT must go. Turn on \"All files access\" or choose the card folder directly.");
        if (PrimaryButton(tr("Allow card access", "允許存取記憶卡"))) platform::android_ask_card_permission();
        Flow(ButtonWidth(tr("Choose card", "選擇記憶卡")));
        if (SecondaryButton(tr("Choose card", "選擇記憶卡"))) add_folder_dialog();
      } else {
        TextWrappedDim("Insert the card (or USB card reader). If Android doesn't expose it automatically, choose the card folder below.");
        if (PrimaryButton(tr("Choose card", "選擇記憶卡"))) add_folder_dialog();
      }
#endif
    } else {
      TextWrappedDim("Insert the card (a USB card reader works too). It shows up here automatically. "
                     "If your system mounts it somewhere unusual, choose its folder.");
      VSpace(4);
      if (PrimaryButton(tr("Choose folder", "選擇資料夾"))) add_folder_dialog();
    }
    EndCard();
  } else {
    // Prioritize camera/SD cards; tuck non-camera OS partitions (fuseblk/ntfs3/system mounts) into a disclosure.
    std::vector<const SdCard*> cam_cards, other_cards;
    for (const auto& card : cards_) {
      bool os_part = (!card.looks_like_camera_card && !card.has_bulb &&
                      (card.vol.fs_type == "fuseblk" || card.vol.fs_type == "ntfs3" ||
                       card.vol.fs_type == "ext4" || card.vol.fs_type == "btrfs" ||
                       card.vol.fs_type == "xfs"));
      if (os_part && card.vol.mount.string() != sel_card_) other_cards.push_back(&card);
      else cam_cards.push_back(&card);
    }
    if (cam_cards.empty()) {
      for (const auto* oc : other_cards) draw_card_row(*oc);
    } else {
      for (const auto* cc : cam_cards) draw_card_row(*cc);
      if (!other_cards.empty()) {
        VSpace(2);
        char lbl[48];
        std::snprintf(lbl, sizeof lbl, "%s (%zu)", show_other_drives_ ? "Hide other drives" : "Show other drives", other_cards.size());
        if (LinkButton(lbl)) show_other_drives_ = !show_other_drives_;
        if (show_other_drives_) {
          VSpace(4);
          for (const auto* oc : other_cards) draw_card_row(*oc);
        }
      }
    }
  }
  VSpace(8);

  // ---------------------------------------------------------------- action
  const SdCard* c = selected_card();
  auto v = jobs_.view();
  bool deploying = v.busy && v.title.rfind("Installing Lightbulb", 0) == 0;
  bool done_here = last_deploy_ && c && last_deploy_->dst.parent_path() == c->vol.mount;

  // No card list yet (or none found): the state above says it all, so no action card.
  bool show_action = !ejected_label_.empty() || deploying || have_list;
  if (show_action) {
  BeginCard("##action", {0, 0}, c && !deploying);
  if (!ejected_label_.empty()) {
    Hero(tr("Safe to remove", "可安全移除"), col::Ok);
    TextWrappedDim("%s is ejected. Put it in the camera, connect USB and open the Camera tab.", ejected_label_.c_str());
    VSpace(4);
    if (SecondaryButton(tr("Go to Camera", "前往「相機」"))) go_to_tab(TabStart);
  } else if (deploying) {
    Title(tr("Installing Lightbulb", "正在安裝 Lightbulb"));
    TextDim("%s", v.stage.empty() ? tr("Preparing", "準備中") : v.stage.c_str());
    VSpace(4);
    Progress(v.fraction, {0, 8 * sc});
    VSpace(6);
    TextSmallDim(tr("Don't remove the card. If anything fails, the card keeps its previous BULB.TXT.", "請勿移除記憶卡。若發生錯誤，記憶卡會保留原本的 BULB.TXT。"));
    if (SecondaryButton(tr("Cancel", "取消"))) jobs_.cancel();
  } else if (done_here) {
    Hero(tr("Installed and verified", "安裝並驗證完成"), col::Ok);
    TextWrappedDim("%s written to %s and checked byte for byte.", human_bytes(last_deploy_->bytes).c_str(),
                   c->vol.label.c_str());
    if (!last_deploy_->backup.empty()) TextSmallDim(tr("The previous version is kept as BULB.BAK.", "舊版本已備份為 BULB.BAK。"));
    VSpace(4);
    TextWrappedDim("Eject the card before you take it out. Pulled without ejecting, the computer can lose its "
                "last changes to the card's folders, and the card's files can be damaged.");
    VSpace(6);
    float big = std::min(200 * sc, ImGui::GetContentRegionAvail().x);
    eject_button(big);
    Flow(ButtonWidth(tr("Go to Camera", "前往「相機」")));
    if (SecondaryButton(tr("Go to Camera", "前往「相機」"), {0, 48 * sc})) go_to_tab(TabStart);
  } else if (c && c->vol.stale_driver_pid) {
    Hero("Card driver left over", col::Warn);
    TextWrappedDim("This card was pulled out while it was in use, and the old card driver (process %d) is still "
                   "running. It could write its old copy of the card's folders onto the card and damage files, "
                   "so Lightbulb does not write to this card now.",
                   c->vol.stale_driver_pid);
    VSpace(4);
    TextSmallWrappedDim("End it in a terminal (sudo kill %d) or restart the computer, then put the card back.",
                        c->vol.stale_driver_pid);
  } else if (!c) {
    Title(tr("Pick a card", "請選擇記憶卡"));
    TextWrappedDim(tr("Select the SD card above to install or update Lightbulb.", "請先從上方選擇 SD 記憶卡，即可安裝或更新 Lightbulb。"));
  } else if (c->vol.folder_only) {
    // Android 11+ only hands out folders inside the card through its picker, never the top
    // folder where BULB.TXT must go (writing it into DATA would do nothing).
    Title("Clips only");
    TextWrappedDim("Android gave Lightbulb this folder of the card, not its top folder, where BULB.TXT must go. "
                   "Clips play in the RAW tab. To install Lightbulb, allow all files access, or save BULB.TXT "
                   "to Downloads and copy it to the top folder of the card with a file manager.");
    VSpace(6);
#ifdef __ANDROID__
    if (platform::android_needs_card_permission()) {
      if (PrimaryButton("Allow all files access", {narrow_ ? ImGui::GetContentRegionAvail().x : 0, 48 * sc}))
        platform::android_ask_card_permission();
    }
#endif
  } else {
    bool up_to_date = c->has_bulb && build_.exists && c->bulb_sha256 == build_.sha256;
    const char* action = !c->has_bulb ? tr("Install Lightbulb", "安裝 Lightbulb") : up_to_date ? tr("Reinstall", "重新安裝") : tr("Update Lightbulb", "更新 Lightbulb");
    if (!build_.exists) Title(tr("No Lightbulb build found", "找不到 Lightbulb 建置檔"));
    else if (!c->has_bulb) Title(tr("Lightbulb is not on this card yet", "此記憶卡尚未安裝 Lightbulb"));
    else if (up_to_date) Title(tr("This card is up to date", "此記憶卡已是最新版本"));
    else Title(tr("A different build is ready to install", "有不同版本可供安裝"));
    if (c->has_bulb && !up_to_date)
      TextSmallWrappedDim("On card: %s, sha256 %.12s", human_bytes(c->bulb_size).c_str(), c->bulb_sha256.c_str());
    if (up_to_date) TextWrappedDim("%s", phone ? tr("Eject it in Android's storage settings, then put it in the camera.", "請至 Android 儲存空間設定退出記憶卡，再插回相機。") : tr("Eject it and put it in the camera.", "退出記憶卡後即可插回相機使用。"));
    else TextWrappedDim(tr("Copies BULB.TXT to the card root, verifies it, and keeps the old one as BULB.BAK.", "將 BULB.TXT 複製到記憶卡根目錄並進行驗證，舊檔會備份為 BULB.BAK。"));
    VSpace(6);

    const char* why = nullptr;
    if (busy()) why = tr("Busy with another task", "正在執行其他工作");
    else if (c->vol.read_only) why = tr("The card is read-only (check the lock switch)", "記憶卡為唯讀狀態（請檢查防寫開關）");
    else if (!build_.exists) why = tr("No BULB.TXT build found", "找不到 BULB.TXT 檔案");
    else if (c->free_bytes && c->free_bytes < build_.size + 1024 * 1024) why = tr("Not enough free space on the card", "記憶卡剩餘空間不足");
    bool primary = !up_to_date;
    float avail = ImGui::GetContentRegionAvail().x;
    float gap_x = ImGui::GetStyle().ItemSpacing.x;
    if (up_to_date && !narrow_) {
      float half = (avail - gap_x) * 0.5f;
      if (SecondaryButton(action, {half, 48 * sc}, !why, why)) deploy();
      ImGui::SameLine();
      eject_button(half);
    } else {
      float bw = narrow_ ? avail : std::min((primary ? 260 : 220) * sc, avail);
      bool clicked = primary ? PrimaryButton(action, {bw, 48 * sc}, !why, why)
                             : SecondaryButton(action, {bw, 48 * sc}, !why, why);
      if (clicked) deploy();
      if (!build_.exists) {
        Flow(ButtonWidth(tr("Choose BULB.TXT", "選擇 BULB.TXT")));
        if (SecondaryButton(tr("Choose BULB.TXT", "選擇 BULB.TXT"), {0, 48 * sc})) pick_build();
        if (!phone) {
          Flow(ButtonWidth(tr("Open Settings", "開啟設定")));
          if (SecondaryButton(tr("Open Settings", "開啟設定"), {0, 48 * sc})) open_settings();
        }
      }
      if (up_to_date) {
        VSpace(4);
        eject_button(avail);
      }
    }
    if (why) TextSmallWrappedDim("%s", why);
  }
#ifdef __ANDROID__
  if (build_.exists) {
    VSpace(8);
    draw_save_to_downloads();
  }
#endif
  EndCard();
  }
#ifdef __ANDROID__
  // No card the app can open: the file can still get there by hand, so this is never hidden.
  // Only the first scan holds it back: the quiet rescans every few seconds made it blink.
  if (!show_action && build_.exists && cards_scanned_) {
    BeginCard("##downloads");
    Title("Copy it over by hand");
    TextWrappedDim("Save BULB.TXT to the phone's Download folder, then copy it to the top folder of the "
                   "camera's card with a file manager.");
    VSpace(6);
    draw_save_to_downloads();
    EndCard();
  }
#endif
  draw_tool_out();
  VSpace(8);

  // ---------------------------------------------------------------- build
  SectionLabel((phone || compact_) ? "LIGHTBULB BUILD" : tr("LIGHTBULB BUILD ON THIS COMPUTER", "本電腦上的 LIGHTBULB 建置檔"));
  BeginCard("##build");
  if (build_.exists) {
    ImGui::PushFont(fonts().bold, 0);
    ImGui::TextUnformatted("BULB.TXT");
    ImGui::PopFont();
    std::string meta = human_bytes(build_.size) + "   built " + build_.mtime.substr(0, 10);
    Flow(ImGui::CalcTextSize(meta.c_str()).x);
    TextDim("%s", meta.c_str());
    if (!os_version_.empty() && build_.path == downloaded_os_file()) TextSmallWrappedDim("Lightbulb OS %s, downloaded from GitHub", os_version_.c_str());
    else TextSmallWrappedDim("%s", build_.path.string().c_str());
    // Clean short SHA-256 with Copy button (no awkward wrapping on mobile!)
    ImGui::AlignTextToFramePadding();
    TextSmallDim("sha256 %.16s...", build_.sha256.c_str());
    bool sha_copied = Clock::now() - copied_at_ < std::chrono::seconds(2) && copied_what_ == "sha256";
    Flow(ButtonWidth("Copy full hash") + 24 * sc);
    if (LinkButton(sha_copied ? "Copied" : "Copy full hash", Icon::Copy)) copy_text(build_.sha256, "sha256");
  } else if (build_.path.empty()) {
    TextColored(col::Warn, tr("No build selected", "尚未選取建置檔"));
    if (os_busy_) TextWrappedDim(tr("Downloading it from GitHub", "正在從 GitHub 下載..."));
    else if (phone) TextWrappedDim("Download it from GitHub, or choose a BULB.TXT on this device.");
    else TextWrappedDim(tr("Download it from GitHub, choose a BULB.TXT, or set your Lightbulb folder in Settings.", "請從 GitHub 下載、手動選擇 BULB.TXT，或在「設定」中指定 Lightbulb 資料夾。"));
  } else {
    TextColored(col::Warn, tr("BULB.TXT not found", "找不到 BULB.TXT"));
    TextSmallWrappedDim("%s", build_.path.string().c_str());
  }
  if (!settings_.demo_mode) {
    VSpace(4);
    if (os_busy_) {
      Spinner();
      ImGui::SameLine();
      TextDim(tr("Downloading Lightbulb OS", "正在下載 Lightbulb OS"));
    } else {
      bool need_gh = (build_.path != downloaded_os_file() || !build_.exists);
      if (need_gh) {
        bool gh_primary = !build_.exists;
        if (gh_primary ? PrimaryButton(tr("Use newest from GitHub", "使用 GitHub 最新版本")) : SecondaryButton(tr("Use newest from GitHub", "使用 GitHub 最新版本"))) use_downloaded_os();
        if (!update_error_.empty()) TextSmallWrappedDim("%s", update_error_.c_str());
        Flow(ButtonWidth(build_.exists ? tr("Choose another BULB.TXT", "選擇其他 BULB.TXT") : tr("Choose BULB.TXT", "選擇 BULB.TXT")));
      }
      if (SecondaryButton(build_.exists ? tr("Choose another BULB.TXT", "選擇其他 BULB.TXT") : tr("Choose BULB.TXT", "選擇 BULB.TXT"), {0, 0}, !busy(), tr("Busy", "忙碌中"))) pick_build();
      if (!phone && !settings_.repo_root.empty()) {
        Flow(ButtonWidth(tr("Rebuild from source", "從原始碼重新編譯")));
        if (SecondaryButton(tr("Rebuild from source", "從原始碼重新編譯"), {0, 0}, !busy(), tr("Busy", "忙碌中"))) rebuild();
      }
    }
  }
  EndCard();

  // ---------------------------------------------------------------- Compact RAW & Speed Summary (no duplication!)
  if (c) {
    auto clip_it = card_raw_clips_.find(c->vol.mount.string());
    auto bench_it = card_sdbench_.find(c->vol.mount.string());
    bool has_clips = (clip_it != card_raw_clips_.end() && !clip_it->second.empty());
    bool has_bench = (bench_it != card_sdbench_.end() && bench_it->second.exists);
    bool exporting_raw = v.busy && v.title.rfind("Exporting CinemaDNG", 0) == 0;

    VSpace(8);
    SectionLabel("RAW VIDEO & CARD READINESS");
    BeginCard("##raw_summary");
    if (exporting_raw) {
      Title(v.title.c_str());
      TextDim("%s", v.stage.empty() ? "Decoding Bayer frames..." : v.stage.c_str());
      VSpace(4);
      Progress(v.fraction, {0, 8 * sc});
      VSpace(6);
      if (SecondaryButton(tr("Cancel", "取消"))) jobs_.cancel();
    } else {
      if (has_clips) {
        uint64_t total_b = 0;
        for (const auto& cl : clip_it->second) total_b += cl.file_bytes;
        const auto& newest = clip_it->second.front();
        ImGui::PushFont(fonts().bold, size::Body);
        ImGui::Text("%zu RAW clip%s (%s)", clip_it->second.size(),
                    clip_it->second.size() == 1 ? "" : "s", human_bytes(total_b).c_str());
        ImGui::PopFont();
        TextSmallWrappedDim("Latest: %s   %ux%u (%uf)   %s   %.1f fps",
                            newest.name.c_str(), newest.width, newest.height,
                            static_cast<unsigned>(newest.frame_count), newest.codec_name.c_str(),
                            newest.fps_measured);
      } else {
        TextDim("No Direct RAW clips on this card yet.");
      }

      VSpace(4);
      if (has_bench) {
        const auto& sb = bench_it->second;
        ImU32 gcol = (sb.grade == SdCardGrade::ExcellentV90 || sb.grade == SdCardGrade::GreatV60 ||
                      sb.grade == SdCardGrade::GoodV30) ? col::Ok
                   : (sb.grade == SdCardGrade::FairBasic ? col::Warn : col::Bad);
        TextColored(gcol, "SD Speed (64 MiB): %s — %.1f MB/s sustained",
                    sb.grade_badge.c_str(), sb.best_mbps);
      } else {
        TextSmallWrappedDim("No 64 MiB speed test on this card yet. Run SD Speed Test on camera in Lightbulb OS -> RAW VIDEO.");
      }

      VSpace(6);
      if (SecondaryButton("Open RAW", {0, 0}, !busy())) go_to_tab(TabRaw);
    }
    EndCard();

    // ---------------------------------------------------------------- config on card (full-width key table!)
    auto it = card_cfg_.find(c->vol.mount.string());
    if (it != card_cfg_.end() && it->second.exists) {
      VSpace(8);
      if (DisclosureRow(compact_ ? "Settings on this card" : "Settings stored on this card (DATA/BULBCFG.TXT)", &card_cfg_open_)) {
        if (ImGui::BeginTable("##cfg_tbl", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
          ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthStretch, 3.0f);
          ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, 90 * sc);
          ImGui::PushFont(fonts().mono, size::Small);
          for (auto& [k, val] : it->second.values) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(k.c_str());
            ImGui::TableNextColumn();
            char vbuf[32];
            std::snprintf(vbuf, sizeof vbuf, "%lld", val);
            float vw = ImGui::CalcTextSize(vbuf).x;
            float av = ImGui::GetContentRegionAvail().x;
            if (av > vw + 2.0f) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + av - vw);
            ImGui::TextUnformatted(vbuf);
          }
          ImGui::PopFont();
          ImGui::EndTable();
        }
        TextSmallDim(tr("Edit patch choices in the Patches tab with 'Save to SD card'.", "請至「修補項目」分頁修改設定，再按「儲存至 SD 卡」。"));
      }
    }
  }
}

}  // namespace lb::ui

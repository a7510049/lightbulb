// Tab 1: put Lightbulb on the SD card (install / update), then eject.
#include <algorithm>
#include "core/log.h"
#include "imgui.h"
#include "platform/platform.h"
#ifdef __ANDROID__
#include "platform/platform_android.h"
#endif
#include "ui/app.h"
#include "ui/i18n.h"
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
  if (c.vol.read_only) { badge = tr("Read-only", "唯讀"); bc = col::Bad; }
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
  std::string sub;
  if (c.total_bytes) {
    sub = is_zh() ? ("可用 " + human_bytes(c.free_bytes) + " / 共 " + human_bytes(c.total_bytes))
                  : (human_bytes(c.free_bytes) + " free of " + human_bytes(c.total_bytes));
  }
  if (!c.vol.fs_type.empty()) sub += "   " + c.vol.fs_type;
  if (!compact_ && !saf) sub = c.vol.mount.string() + "   " + sub;
  dl->AddText({x, p.y + 38 * sc}, col::TextDim, sub.c_str());
  ImGui::PopFont();
  dl->PopClipRect();

  ImGui::PushFont(fonts().bold, size::Small);
  float bx = badge_below ? x + 10 * sc : p.x + w - bts.x - 34 * sc;
  float by = badge_below ? p.y + 64 * sc : p.y + (h - bts.y) * 0.5f;
  dl->AddRectFilled({bx - 10 * sc, by - 5 * sc}, {bx + bts.x + 10 * sc, by + bts.y + 5 * sc}, (bc & 0x00FFFFFF) | (34u << 24), 100);
  dl->AddText({bx, by}, bc, badge);
  ImGui::PopFont();
  ImGui::PopID();
}

void App::eject_button(float w) {
  ImVec2 size{w, 48 * ImGui::GetStyle().FontScaleDpi};
  if (platform::can_eject() || settings_.demo_mode) {
    if (PrimaryButton(tr("Eject card", "退出記憶卡"), size, !busy(), tr("Busy", "忙碌中"))) eject();
  } else {
    const char* lbl = tr("Open storage settings", "開啟儲存空間設定");
    if (PrimaryButton(lbl, {ButtonWidth(lbl), size.y})) {
      jobs_.submit(tr("Opening settings", "正在開啟設定"), [](JobContext&) { return platform::eject_volume({}); }, true);
    }
  }
}

void App::tab_sd() {
  float sc = ImGui::GetStyle().FontScaleDpi;
  Hero(tr("SD card", "SD 記憶卡"));
#ifdef __ANDROID__
  TextWrappedDim("%s", tr("Connect the camera's SD card (a USB-C card reader works), choose it, then install or update Lightbulb.",
                          "連接相機的 SD 卡（可使用 USB-C 讀卡機），選取後即可安裝或更新 Lightbulb。"));
#else
  TextWrappedDim("%s", tr("Put the camera's SD card in this computer, pick it, then install or update Lightbulb.",
                          "將相機的 SD 記憶卡插入電腦並選取，即可安裝或更新 Lightbulb。"));
#endif
  VSpace(10);

  // ---------------------------------------------------------------- card list
#ifdef __ANDROID__
  constexpr bool phone = true;
#else
  constexpr bool phone = false;
#endif
  SectionLabel(tr("CARD", "記憶卡"));
  ImGui::SameLine();
  const char* rescan = tr("Rescan", "重新掃描");
  const char* choose = phone ? tr("Choose card", "選擇記憶卡")
                             : compact_ ? tr("Folder", "資料夾") : tr("Choose folder", "選擇資料夾");
  float lw = ImGui::CalcTextSize(rescan).x + ImGui::CalcTextSize(choose).x + 24 * sc;
  RightAlign(lw);
  if (LinkButton(rescan)) scan_cards(false);
  ImGui::SameLine(0, 24 * sc);
  if (LinkButton(choose)) add_folder_dialog();

  if (!cards_scanned_) {
    Spinner();
    ImGui::SameLine();
    TextDim("%s", tr("Looking for cards", "正在搜尋記憶卡..."));
  } else if (cards_.empty()) {
    BeginCard("##nocard");
    Title(tr("No SD card found", "找不到 SD 記憶卡"));
    if (phone) {
#ifdef __ANDROID__
      if (platform::android_needs_card_permission()) {
        TextWrappedDim("%s", tr("Android blocks the card's top folder, where BULB.TXT must go. Turn on \"All files access\" for this app; "
                                "it is only used for the camera's card.",
                                "Android 會封鎖 BULB.TXT 必須寫入的記憶卡根目錄。請為本程式開啟「所有檔案存取權」，此權限僅用於存取相機記憶卡。"));
        if (PrimaryButton(tr("Allow card access", "允許存取記憶卡"))) platform::android_ask_card_permission();
      } else {
        TextWrappedDim("%s", tr("Insert the card. It shows up here by itself.", "請插入記憶卡，系統會自動顯示於此。"));
      }
      TextSmallWrappedDim("%s", tr("Using a USB card reader and nothing shows up? Pick the card's top folder by hand.",
                                   "使用 USB 讀卡機但沒有顯示？請手動選取記憶卡的根目錄。"));
      if (SecondaryButton(tr("Choose card by hand", "手動選擇記憶卡"))) add_folder_dialog();
#endif
    } else {
      TextWrappedDim("%s", tr("Insert the card (a USB card reader works too). It shows up here automatically. "
                              "If your system mounts it somewhere unusual, use Choose folder.",
                              "請插入 SD 記憶卡（也支援 USB 讀卡機），記憶卡會自動顯示於此。若系統將其掛載於特殊路徑，請使用「選擇資料夾」。"));
    }
    EndCard();
  } else {
    for (auto& c : cards_) {
      draw_card_row(c);
    }
  }
  VSpace(8);

  // ---------------------------------------------------------------- action
  const SdCard* c = selected_card();
  auto v = jobs_.view();
  bool deploying = v.busy && (v.title.rfind("Installing Lightbulb", 0) == 0 || v.title.rfind("正在安裝 Lightbulb", 0) == 0);
  bool done_here = last_deploy_ && c && last_deploy_->dst.parent_path() == c->vol.mount;

  BeginCard("##action", {0, 0}, c && !deploying);
  if (!ejected_label_.empty()) {
    Hero(tr("Safe to remove", "可安全移除"), col::Ok);
    if (is_zh()) {
      TextWrappedDim("%s 已退出。請將記憶卡插回相機，接上 USB 並切換至「相機」分頁。", ejected_label_.c_str());
    } else {
      TextWrappedDim("%s is ejected. Put it in the camera, connect USB and open the Camera tab.", ejected_label_.c_str());
    }
    VSpace(4);
    if (SecondaryButton(tr("Go to Camera", "前往「相機」"))) go_to_tab(TabStart);
  } else if (deploying) {
    Title(tr("Installing Lightbulb", "正在安裝 Lightbulb"));
    TextDim("%s", v.stage.empty() ? tr("Preparing", "準備中") : v.stage.c_str());
    VSpace(4);
    Progress(v.fraction, {0, 8 * sc});
    VSpace(6);
    TextSmallDim("%s", tr("Don't remove the card. If anything fails, the card keeps its previous BULB.TXT.",
                          "請勿移除記憶卡。若發生錯誤，記憶卡會保留原本的 BULB.TXT。"));
    if (SecondaryButton(tr("Cancel", "取消"))) jobs_.cancel();
  } else if (done_here) {
    Hero(tr("Installed and verified", "安裝並驗證完成"), col::Ok);
    if (is_zh()) {
      TextWrappedDim("已將 %s 寫入 %s 並逐位元組驗證無誤。", human_bytes(last_deploy_->bytes).c_str(), c->vol.label.c_str());
    } else {
      TextWrappedDim("%s written to %s and checked byte for byte.", human_bytes(last_deploy_->bytes).c_str(),
                     c->vol.label.c_str());
    }
    if (!last_deploy_->backup.empty())
      TextSmallDim("%s", tr("The previous version is kept as BULB.BAK.", "舊版本已備份為 BULB.BAK。"));
    VSpace(6);
    float big = std::min(200 * sc, ImGui::GetContentRegionAvail().x);
    eject_button(big);
    const char* go_cam = tr("Go to Camera", "前往「相機」");
    Flow(ButtonWidth(go_cam));
    if (SecondaryButton(go_cam, {0, 48 * sc})) go_to_tab(TabStart);
  } else if (!c) {
    Title(tr("Pick a card", "請選擇記憶卡"));
    TextWrappedDim("%s", tr("Select the SD card above to install or update Lightbulb.",
                            "請先從上方選擇 SD 記憶卡，即可安裝或更新 Lightbulb。"));
  } else {
    bool up_to_date = c->has_bulb && build_.exists && c->bulb_sha256 == build_.sha256;
    const char* action = !c->has_bulb ? tr("Install Lightbulb", "安裝 Lightbulb")
                                      : up_to_date ? tr("Reinstall", "重新安裝")
                                                   : tr("Update Lightbulb", "更新 Lightbulb");
    if (!build_.exists) Title(tr("No Lightbulb build found", "找不到 Lightbulb 建置檔"));
    else if (!c->has_bulb) Title(tr("Lightbulb is not on this card yet", "此記憶卡尚未安裝 Lightbulb"));
    else if (up_to_date) Title(tr("This card is up to date", "此記憶卡已是最新版本"));
    else Title(tr("A different build is ready to install", "有不同版本可供安裝"));
    if (c->has_bulb && !up_to_date) {
      if (is_zh()) {
        TextSmallWrappedDim("記憶卡現有版本：%s，sha256 %.12s", human_bytes(c->bulb_size).c_str(), c->bulb_sha256.c_str());
      } else {
        TextSmallWrappedDim("On card: %s, sha256 %.12s", human_bytes(c->bulb_size).c_str(), c->bulb_sha256.c_str());
      }
    }
    if (up_to_date) {
      TextWrappedDim("%s", phone ? tr("Eject it in Android's storage settings, then put it in the camera.",
                                      "請至 Android 儲存空間設定退出記憶卡，再插回相機。")
                                 : tr("Eject it and put it in the camera.", "退出記憶卡後即可插回相機使用。"));
    } else {
      TextWrappedDim("%s", tr("Copies BULB.TXT to the card root, verifies it, and keeps the old one as BULB.BAK.",
                              "將 BULB.TXT 複製到記憶卡根目錄並進行驗證，舊檔會備份為 BULB.BAK。"));
    }
    VSpace(6);

    const char* why = nullptr;
    if (busy()) why = tr("Busy with another task", "正在執行其他工作");
    else if (c->vol.read_only) why = tr("The card is read-only (check the lock switch)", "記憶卡為唯讀狀態（請檢查防寫開關）");
    else if (!build_.exists) why = tr("No BULB.TXT build found", "找不到 BULB.TXT 檔案");
    else if (c->free_bytes && c->free_bytes < build_.size + 1024 * 1024) why = tr("Not enough free space on the card", "記憶卡剩餘空間不足");
    bool primary = !up_to_date;
    float avail = ImGui::GetContentRegionAvail().x;
    float bw = std::min((primary ? 240 : 200) * sc, avail);
    bool clicked = primary ? PrimaryButton(action, {bw, 48 * sc}, !why, why)
                           : SecondaryButton(action, {bw, 48 * sc}, !why, why);
    if (clicked) deploy();
    if (!build_.exists) {
      const char* choose_bulb = tr("Choose BULB.TXT", "選擇 BULB.TXT");
      Flow(ButtonWidth(choose_bulb));
      if (SecondaryButton(choose_bulb, {0, 48 * sc})) pick_build();
      if (!phone) {
        const char* open_set = tr("Open Settings", "開啟設定");
        Flow(ButtonWidth(open_set));
        if (SecondaryButton(open_set, {0, 48 * sc})) open_settings();
      }
    }
    if (up_to_date) {
      Flow(std::min(200 * sc, avail));
      eject_button(std::min(200 * sc, avail));
    }
    if (why) TextSmallWrappedDim("%s", why);
  }
  EndCard();
  draw_tool_out();
  VSpace(8);

  // ---------------------------------------------------------------- build
  SectionLabel(phone ? tr("LIGHTBULB BUILD ON THIS PHONE", "本機 LIGHTBULB 建置檔")
                     : tr("LIGHTBULB BUILD ON THIS COMPUTER", "本電腦上的 LIGHTBULB 建置檔"));
  BeginCard("##build");
  if (build_.exists) {
    ImGui::PushFont(fonts().bold, 0);
    ImGui::TextUnformatted("BULB.TXT");
    ImGui::PopFont();
    std::string meta = is_zh() ? (human_bytes(build_.size) + "   建置日期 " + build_.mtime.substr(0, 10))
                               : (human_bytes(build_.size) + "   built " + build_.mtime.substr(0, 10));
    Flow(ImGui::CalcTextSize(meta.c_str()).x);
    TextDim("%s", meta.c_str());
    if (!os_version_.empty() && build_.path == downloaded_os_file()) {
      if (is_zh()) TextSmallWrappedDim("Lightbulb OS %s（下載自 GitHub）", os_version_.c_str());
      else TextSmallWrappedDim("Lightbulb OS %s, downloaded from GitHub", os_version_.c_str());
    } else {
      TextSmallWrappedDim("%s", build_.path.string().c_str());
    }
    TextSmallWrappedDim("sha256 %s", build_.sha256.c_str());
  } else if (build_.path.empty()) {
    TextColored(col::Warn, "%s", tr("No build selected", "尚未選取建置檔"));
    if (os_busy_) TextWrappedDim("%s", tr("Downloading it from GitHub", "正在從 GitHub 下載..."));
    else if (phone) TextWrappedDim("%s", tr("Download it from GitHub, or choose a BULB.TXT on this phone.",
                                            "請從 GitHub 下載，或從本機選取 BULB.TXT。"));
    else TextWrappedDim("%s", tr("Download it from GitHub, choose a BULB.TXT, or set your Lightbulb folder in Settings.",
                                 "請從 GitHub 下載、手動選擇 BULB.TXT，或在「設定」中指定 Lightbulb 資料夾。"));
  } else {
    TextColored(col::Warn, "%s", tr("BULB.TXT not found", "找不到 BULB.TXT"));
    TextSmallWrappedDim("%s", build_.path.string().c_str());
  }
  if (!settings_.demo_mode) {
    VSpace(2);
    if (os_busy_) {
      Spinner();
      ImGui::SameLine();
      TextDim("%s", tr("Downloading Lightbulb OS", "正在下載 Lightbulb OS"));
    } else if (build_.path != downloaded_os_file() || !build_.exists) {
      if (SecondaryButton(tr("Use newest from GitHub", "使用 GitHub 最新版本"))) use_downloaded_os();
      if (!update_error_.empty()) TextSmallWrappedDim("%s", update_error_.c_str());
    }
    if (SecondaryButton(build_.exists ? tr("Choose another BULB.TXT", "選擇其他 BULB.TXT")
                                      : tr("Choose BULB.TXT", "選擇 BULB.TXT"),
                        {0, 0}, !busy(), tr("Busy", "忙碌中")))
      pick_build();
  }
  if (!phone && !settings_.demo_mode && !settings_.repo_root.empty()) {
    const char* rebuild_lbl = tr("Rebuild from source", "從原始碼重新編譯");
    Flow(ButtonWidth(rebuild_lbl));
    if (SecondaryButton(rebuild_lbl, {0, 0}, !busy(), tr("Busy", "忙碌中"))) rebuild();
  }
  EndCard();

  // ---------------------------------------------------------------- config on card
  if (c) {
    auto it = card_cfg_.find(c->vol.mount.string());
    if (it != card_cfg_.end() && it->second.exists) {
      VSpace(8);
      if (ImGui::CollapsingHeader(tr("Settings stored on this card (DATA/BULBCFG.TXT)###cardcfg",
                                     "記憶卡中儲存的設定 (DATA/BULBCFG.TXT)###cardcfg"))) {
        ImGui::PushFont(fonts().mono, size::Small);
        for (auto& [k, val] : it->second.values) ImGui::Text(compact_ ? "%s = %lld" : "%-28s %lld", k.c_str(), val);
        ImGui::PopFont();
        TextSmallDim("%s", tr("Edit patch choices in the Patches tab with 'Save to SD card'.",
                              "請至「修補項目」分頁修改設定，再按「儲存至 SD 卡」。"));
      }
    }
  }
}

}  // namespace lb::ui

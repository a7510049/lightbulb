// Tab 2: start Lightbulb OS on the camera and control it.
#include <algorithm>
#include <cstdio>

#include "core/camera_consts.h"
#include "core/log.h"
#include "imgui.h"
#include "nlohmann/json.hpp"
#include "platform/platform.h"
#include "platform/usb/usb.h"
#include "ui/app.h"
#include "ui/i18n.h"
#include "ui/theme.h"
#include "ui/widgets.h"

namespace lb::ui {

static std::string uptime(uint32_t ms) {
  uint32_t s = ms / 1000;
  char buf[32];
  if (is_zh()) {
    if (s < 60) std::snprintf(buf, sizeof buf, "%u 秒", s);
    else if (s < 3600) std::snprintf(buf, sizeof buf, "%u 分 %02u 秒", s / 60, s % 60);
    else std::snprintf(buf, sizeof buf, "%u 小時 %02u 分", s / 3600, (s / 60) % 60);
  } else {
    if (s < 60) std::snprintf(buf, sizeof buf, "%us", s);
    else if (s < 3600) std::snprintf(buf, sizeof buf, "%um %02us", s / 60, s % 60);
    else std::snprintf(buf, sizeof buf, "%uh %02um", s / 3600, (s / 60) % 60);
  }
  return buf;
}

static void kv(const char* k, const std::string& v, ImU32 vc = col::Text) {
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  TextDim("%s", k);
  ImGui::TableNextColumn();
  ImGui::PushStyleColor(ImGuiCol_Text, vc);
  ImGui::TextWrapped("%s", v.c_str());
  ImGui::PopStyleColor();
}

void App::tab_start() {
  float sc = ImGui::GetStyle().FontScaleDpi;
  bool b = busy();

  // ---------------------------------------------------------------- hero
  BeginCard("##hero", {0, 0}, cam_connected_ && cam_.pre.ok);
  if (!cam_checked_) {
    Spinner(10);
    ImGui::SameLine();
    Hero(tr("Looking for the camera", "正在搜尋相機"));
    // The first check can take a few seconds (USB open, then reading status): say which step.
    auto v = jobs_.view();
    if (v.busy && !v.stage.empty()) {
      std::string tm = busy_timing(v, false);
      TextSmallWrappedDim("%s%s", v.stage.c_str(), tm.empty() ? "" : ("  " + tm).c_str());
    }
  } else if (!cam_connected_) {
    Hero(tr("Connect your camera", "請連接相機"));
    TextWrappedDim("%s", tr("Plug in the Lumix S5 II with a USB cable and switch it on.",
                            "請以 USB 傳輸線連接 Lumix S5 II 並開啟相機電源。"));
    if (!cam_error_.empty()) {
      VSpace(2);
      ImGui::PushFont(fonts().mono, size::Small);
      ImGui::PushStyleColor(ImGuiCol_Text, col::TextFaint);
      ImGui::TextWrapped("%s", cam_error_.c_str());
      ImGui::PopStyleColor();
      ImGui::PopFont();
    }
    VSpace(6);
    if (SecondaryButton(tr("Try again", "重試"), {0, 0}, !b)) reset_camera();
    if (!settings_.demo_mode && !platform::native_usb_available() && settings_.repo_root.empty()) {
      ImGui::SameLine();
      if (PrimaryButton(tr("Set up USB in Settings", "在設定中配置 USB"))) open_settings();
    }
  } else if (!cam_.pre.ok) {
    Hero(tr("This camera can't run Lightbulb", "此相機無法執行 Lightbulb"), col::Bad);
    TextWrappedDim("%s", cam_.pre.explain().c_str());
  } else {
    if (cam_.os_running) {
      Hero(tr("Lightbulb is running", "Lightbulb 執行中"), col::Ok);
      if (is_zh()) {
        TextDim("已運行 %s   心跳 %u", uptime(cam_.uptime_ms).c_str(), cam_.heartbeat);
      } else {
        TextDim("Up %s   heartbeat %u", uptime(cam_.uptime_ms).c_str(), cam_.heartbeat);
      }
    } else {
      Hero(tr("Ready to start", "準備就緒"));
      TextWrappedDim("%s", tr("Lumix S5 II, firmware 3.7. Lightbulb OS v1.6.2 boots from the SD card.",
                              "Lumix S5 II，韌體 3.7。將從 SD 記憶卡啟動 Lightbulb OS v1.6.2。"));
      if (cam_.os_state == CameraStatus::OsState::Error) {
        if (is_zh()) {
          TextColored(col::Bad, "上次 Lightbulb 工作階段因錯誤而停止（已記錄 %u 筆錯誤）。請查看「診斷」→「相機日誌」。",
                      cam_.err_count);
        } else {
          TextColored(col::Bad, "The last Lightbulb session stopped with an error (%u errors logged). See Diagnostics, Camera log.",
                      cam_.err_count);
        }
      } else if (cam_.os_state == CameraStatus::OsState::CleanExit) {
        TextSmallWrappedDim("%s", tr("The last Lightbulb session exited cleanly.", "上次 Lightbulb 工作階段已正常結束。"));
      }
    }
    VSpace(8);

    if (!cam_.os_running) {
      if (PrimaryButton(tr("Start Lightbulb", "啟動 Lightbulb"),
                        {std::min(260 * sc, ImGui::GetContentRegionAvail().x), 56 * sc}, !b, tr("Busy", "忙碌中")))
        boot(false);
      Flow(200 * sc);
      ImGui::BeginGroup();
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4 * sc);
      if (Check(tr("Warm start", "熱啟動"), &settings_.warm_boot)) save_settings();
      if (ImGui::IsItemHovered())
        Tooltip("%s", tr("Skips uploading the loader when it is already in the camera",
                         "當載入程式已常駐於相機中時，略過重新上傳步驟"));
      if (LinkButton(tr("Check without starting", "僅檢查而不啟動"))) { if (!b) boot(true); }
      if (ImGui::IsItemHovered()) Tooltip("%s", tr("Dry run: checks everything, boots nothing", "模擬檢查：驗證所有條件但不實際啟動"));
      ImGui::EndGroup();
    } else {
      SectionLabel(tr("OPEN ON CAMERA", "在相機上開啟"));
      struct M { const char* name; const char* sub; RigAction a; };
      M mods[] = {{tr("Patches", "修補選單"), tr("Patch menu on camera", "相機端修補選單"), RigAction::LaunchPatches},
                  {tr("Workbench", "工作台"), tr("Tools and tests", "工具與測試項目"), RigAction::LaunchWorkbench},
                  {tr("Settings", "設定"), tr("Lightbulb settings", "Lightbulb 系統設定"), RigAction::LaunchSettings},
                  {tr("Doom", "毀滅戰士"), tr("Yes, really", "沒錯，真的能玩"), RigAction::LaunchDoom}};
      // 4 across on wide windows, 2x2 when narrow, one per row on phone-sized windows.
      int cols = compact_ ? 1 : narrow_ ? 2 : 4;
      float gap = ImGui::GetStyle().ItemSpacing.x;
      float tw = (ImGui::GetContentRegionAvail().x - gap * (cols - 1)) / cols;
      for (int i = 0; i < 4; ++i) {
        if (i % cols) ImGui::SameLine();
        ImGui::PushID(i);
        ImVec2 p = ImGui::GetCursorScreenPos();
        float th = (compact_ ? 58 : 70) * sc;
        if (ImGui::InvisibleButton("mod", {tw, th}) && !b) rig(mods[i].a);
        bool hov = ImGui::IsItemHovered();
        auto* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, {p.x + tw, p.y + th}, hov ? IM_COL32(30, 30, 30, 255) : IM_COL32(18, 18, 18, 255), 12 * sc);
        ImGui::PushFont(fonts().bold, size::Body);
        dl->AddText({p.x + 16 * sc, p.y + 14 * sc}, col::Text, mods[i].name);
        if (hov && b) Tooltip("%s", tr("Busy", "忙碌中"));
        ImGui::PopFont();
        ImGui::PushFont(fonts().body, size::Small);
        dl->AddText({p.x + 16 * sc, p.y + th - 30 * sc}, col::TextDim, mods[i].sub);
        ImGui::PopFont();
        ImGui::PopID();
      }
      VSpace(6);
      const char* rec = compact_ ? tr("Back to REC", "返回錄影模式") : tr("Back to REC, keep patches", "返回錄影模式（保留修補）");
      if (PrimaryButton(rec, {compact_ ? ImGui::GetContentRegionAvail().x : 0, 48 * sc}, !b, tr("Busy", "忙碌中"))) unload_rec();
      if (ImGui::IsItemHovered())
        Tooltip("%s", tr("Returns to recording with patches active and arms AF-ON + DISP to reboot Lightbulb from the card.",
                         "返回正常錄影畫面並保留目前修補，同時啟用 AF-ON + DISP 快捷鍵以隨時從記憶卡重新啟動 Lightbulb。"));
      const char* stop_mod = tr("Stop module", "停止模組");
      Flow(ButtonWidth(stop_mod));
      if (SecondaryButton(stop_mod, {0, 48 * sc}, !b, tr("Busy", "忙碌中"))) rig(RigAction::StopModule);
      const char* quit_lb = tr("Quit Lightbulb", "結束 Lightbulb");
      Flow(ButtonWidth(quit_lb));
      if (DangerButton(quit_lb, {0, 48 * sc}, !b, tr("Busy", "忙碌中")))
        confirm_ = Confirm{tr("Quit Lightbulb?", "確定要結束 Lightbulb？"),
                           tr("Stops Lightbulb on the camera. To keep recording with patches active, use Back to REC instead.",
                              "將會停止相機上的 Lightbulb。若想保留修補並繼續錄影，請改用「返回錄影模式」。"),
                           tr("Quit Lightbulb", "結束 Lightbulb"), [this] { rig(RigAction::Quit); }};
    }
  }
  EndCard();
  draw_busy_card();

  // ---------------------------------------------------------------- camera facts
  if (cam_connected_) {
    VSpace(8);
    BeginCard("##facts");
    if (ImGui::BeginTable("facts", narrow_ ? 2 : 4, ImGuiTableFlags_SizingStretchSame)) {
      auto cell = [](const char* k, const std::string& v, ImU32 c = col::Text) {
        ImGui::TableNextColumn();  // wraps to a new row automatically after the last column
        TextSmallDim("%s", k);
        ImGui::PushStyleColor(ImGuiCol_Text, c);
        ImGui::TextUnformatted(v.c_str());
        ImGui::PopStyleColor();
      };
      cell(tr("CAMERA", "相機機型"), cam_.pre.model == fw::MODEL_EXPECTED ? "Lumix S5 II" : hex(cam_.pre.model, 4));
      cell(tr("FIRMWARE", "韌體版本"), cam_.pre.fw16 == fw::FW_LOW16_EXPECTED ? "3.7" : hex(cam_.pre.fw16, 4),
           cam_.pre.fw16 == fw::FW_LOW16_EXPECTED ? col::Text : col::Bad);
      cell(tr("SENSOR MODE", "感光元件模式"), cam_.imx_label);
      cell(compact_ ? tr("BOOT HOOK", "啟動掛鉤") : tr("AF-ON + DISP BOOT", "AF-ON + DISP 快捷啟動"),
           cam_.boot_hook_armed ? tr("Armed", "已就緒") : tr("Not armed", "未啟用"),
           cam_.boot_hook_armed ? col::Ok : col::TextDim);
      ImGui::EndTable();
    }
    EndCard();
  }

  draw_tool_out();
}

void App::tab_diagnostics() {
  float sc = ImGui::GetStyle().FontScaleDpi;
  Hero(tr("Diagnostics", "系統診斷"));
  TextWrappedDim("%s", tr("Logs and low-level details. The support bundle collects all of it in one file.",
                          "日誌與底層詳細資訊。支援封包可將所有診斷資料整理為單一檔案。"));
  VSpace(6);
  int prev = diag_tab_;
  if (compact_)
    Segmented("diag", {tr("Camera", "相機"), tr("Card", "記憶卡"), "ISP", tr("More", "更多")}, &diag_tab_);
  else
    Segmented("diag", {tr("Camera log", "相機日誌"), tr("Card logs", "記憶卡日誌"), tr("ISP audit", "ISP 檢測"), tr("Details", "詳細資訊")}, &diag_tab_);
  if (diag_tab_ != prev && diag_tab_ == 1) last_scan_ = {};
  const char* exp = narrow_ ? tr("Export bundle", "匯出封包") : tr("Export support bundle", "匯出支援封包");
  float ew = ButtonWidth(exp);
  float right_edge = RightEdge();
  if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + ew <= right_edge) {
    ImGui::SameLine();
    RightAlign(ew);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4 * sc);
  }
  if (SecondaryButton(exp, {0, 0}, !busy(), tr("Busy", "忙碌中"))) export_bundle();
  if (last_bundle_) {
#ifdef __ANDROID__
    if (LinkButton(tr("Save the bundle to the phone", "將封包儲存至手機"))) save_bundle_copy();
    if (false) {
#else
    if (is_zh()) TextSmallWrappedDim("已儲存：%s", last_bundle_->string().c_str());
    else TextSmallWrappedDim("Saved %s", last_bundle_->string().c_str());
    if (LinkButton(tr("Show in folder", "在資料夾中顯示"))) {
#endif
      // Can wait a few seconds for the file manager, so not on the UI thread.
      jobs_.submit(tr("Opening folder", "正在開啟資料夾"), [p = *last_bundle_](JobContext&) -> Status {
        platform::reveal_in_file_manager(p);
        return {};
      }, true);
    }
  }
  draw_busy_card();
  VSpace(4);

  bool b = busy();
  switch (diag_tab_) {
    case 0: {
      if (!cam_connected_) { TextDim("%s", tr("Connect the camera to read its RAM log.", "請連接相機以讀取 RAM 日誌。")); break; }
      // Load it once by itself; after a failure, wait for Refresh instead of retrying every frame.
      if (prev != 0) ram_log_tried_ = false;
      if (!b && !ram_log_loaded_ && !ram_log_tried_) read_ram_log();
      if (SecondaryButton(tr("Refresh", "重新整理"), {0, 0}, !b)) read_ram_log();
      ImGui::SameLine();
      bool copied = Clock::now() - copied_at_ < std::chrono::seconds(2) && copied_what_ == "ramlog";
      if (SecondaryButton(copied ? tr("Copied", "已複製") : tr("Copy", "複製"),
                          {0, 0}, !ram_log_.empty(), tr("Nothing read yet", "尚未讀取內容")))
        copy_text(ram_log_, "ramlog");
      if (is_zh()) {
        TextSmallWrappedDim("啟動掛鉤魔數 %s，k19 命中 %u，stage-1 位元組 %u，main 回傳碼 %s",
                            hex(ram_diag_.btn[1]).c_str(), ram_diag_.btn[2], ram_diag_.stage1[4],
                            hex(ram_diag_.stage1[5]).c_str());
      } else {
        TextSmallWrappedDim("Boot hook magic %s, k19 hits %u, stage-1 bytes %u, main rc %s", hex(ram_diag_.btn[1]).c_str(),
                     ram_diag_.btn[2], ram_diag_.stage1[4], hex(ram_diag_.stage1[5]).c_str());
      }
      ImGui::PushFont(fonts().mono, size::Small);
      ImGui::InputTextMultiline("##ramlog", ram_log_.data(), ram_log_.size() + 1, {-1, 260 * sc}, ImGuiInputTextFlags_ReadOnly);
      ImGui::PopFont();
      break;
    }
    case 1: {
      const SdCard* c = selected_card();
      if (!c) { TextDim("%s", tr("Pick an SD card in the SD card tab to read its logs.", "請先在「SD 記憶卡」分頁選擇記憶卡以讀取日誌。")); break; }
      if (prev != 1 || sd_logs_card_ != sel_card_) load_sd_logs();
      if (SecondaryButton(tr("Refresh", "重新整理"), {0, 0}, !b)) load_sd_logs();
      ImGui::SameLine();
      bool copied = Clock::now() - copied_at_ < std::chrono::seconds(2) && copied_what_ == "sdlog";
      if (SecondaryButton(copied ? tr("Copied", "已複製") : tr("Copy", "複製"),
                          {0, 0}, !sd_log_text_.empty(), tr("Pick a log file first", "請先選擇日誌檔案")))
        copy_text(sd_log_text_, "sdlog");
      TextSmallDim("%s/DATA", c->vol.label.c_str());
      if (sd_logs_.empty()) { TextDim("%s", tr("No log files on the card.", "記憶卡上沒有日誌檔案。")); break; }
      // Side by side on wide windows, stacked when narrow.
      ImGui::BeginChild("##files", {narrow_ ? -1 : 240 * sc, narrow_ ? 140 * sc : 280 * sc}, ImGuiChildFlags_Borders);
      for (auto& f : sd_logs_) {
        if (ImGui::Selectable(f.name.c_str(), f.name == sd_log_name_)) open_sd_log(f);
        if (ImGui::IsItemHovered()) Tooltip("%s, %s", human_bytes(f.size).c_str(), f.mtime.c_str());
      }
      ImGui::EndChild();
      if (!narrow_) ImGui::SameLine();
      ImGui::PushFont(fonts().mono, size::Small);
      ImGui::InputTextMultiline("##sdlog", sd_log_text_.data(), sd_log_text_.size() + 1, {-1, 280 * sc}, ImGuiInputTextFlags_ReadOnly);
      ImGui::PopFont();
      break;
    }
    case 2: {
      if (!cam_connected_) { TextDim("%s", tr("Connect the camera to audit the image pipeline.", "請連接相機以檢測影像處理管線。")); break; }
      if (SecondaryButton(tr("Run audit", "執行檢測"), {0, 0}, !b)) isp_audit();
      if (isp_raw_.empty()) break;
      // b22_isp_pipeline_audit.py writes {"decoded": {"stages": [...]}, ...}
      if (isp_parsed_from_ != isp_raw_) {
        auto full = nlohmann::json::parse(isp_raw_, nullptr, false);
        isp_json_ = (!full.is_discarded() && full.is_object() && full.contains("decoded")) ? nlohmann::json(full["decoded"]) : full;
        isp_parsed_from_ = isp_raw_;
      }
      const auto& j = isp_json_;
      if (!j.is_discarded() && j.is_object() && j.contains("stages") && j["stages"].is_array()) {
        int active = 0;
        for (auto& s : j["stages"]) active += s.is_object() && (s.contains("active") && s["active"].is_boolean() && s["active"].get<bool>());
        if (is_zh()) TextDim("共 %d 個階段中有 %d 個啟用中", int(j["stages"].size()), active);
        else TextDim("%d of %d stages active", active, int(j["stages"].size()));
        if (ImGui::BeginTable("isp", narrow_ ? 2 : 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
          for (auto& s : j["stages"]) {
            if (!s.is_object()) continue;
            const char* dk = s.contains("detail") ? "detail" : "summary";  // demo data / real audit
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            bool known = s.contains("active") && s["active"].is_boolean();
            bool on = known && s["active"].get<bool>();
            Dot(!known ? col::TextFaint : on ? col::Warn : col::Ok, 4, false);
            ImGui::SameLine();
            ImGui::TextWrapped("%s", (s.contains("name") && s["name"].is_string() ? s["name"].get<std::string>() : std::string()).c_str());
            if (narrow_ && s.contains(dk) && s[dk].is_string()) {
              ImGui::PushFont(fonts().mono, size::Small);
              ImGui::PushStyleColor(ImGuiCol_Text, col::TextDim);
              ImGui::TextWrapped("%s", s[dk].get<std::string>().c_str());
              ImGui::PopStyleColor();
              ImGui::PopFont();
            }
            ImGui::TableNextColumn();
            TextDim("%s", !known ? tr("unknown", "未知") : on ? tr("active", "啟用") : tr("off", "關閉"));
            if (!narrow_) {
              ImGui::TableNextColumn();
              ImGui::PushFont(fonts().mono, size::Small);
              std::string d = s.contains(dk) ? (s[dk].is_string() ? s[dk].get<std::string>() : s[dk].dump()) : "";
              ImGui::TextWrapped("%s", d.c_str());
              ImGui::PopFont();
            }
          }
          ImGui::EndTable();
        }
      } else {
        std::string dump = j.is_discarded() ? isp_raw_ : j.dump(2);
        ImGui::PushFont(fonts().mono, size::Small);
        ImGui::InputTextMultiline("##isp", dump.data(), dump.size() + 1, {-1, 280 * sc}, ImGuiInputTextFlags_ReadOnly);
        ImGui::PopFont();
      }
      break;
    }
    case 3: {
      if (!cam_connected_) { TextDim("%s", tr("Not connected.", "尚未連接相機。")); break; }
      if (SecondaryButton(compact_ ? tr("RIG! audit", "RIG! 檢測") : tr("Run on-camera audit (RIG! audit)", "執行相機端檢測 (RIG! audit)"),
                          {0, 0}, !b && cam_.os_running, tr("Lightbulb must be running", "Lightbulb 必須正在執行")))
        rig(RigAction::Audit);
      if (ImGui::BeginTable("details", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        kv(tr("Link", "連線方式"), cam_.link_name);
        kv(tr("Model / FW / NR10", "機型 / 韌體 / NR10"), hex(cam_.pre.model, 4) + " / " + hex(cam_.pre.fw16, 4) + " / " + hex(cam_.pre.nr10, 4),
           cam_.pre.ok ? col::Text : col::Bad);
        kv("op66", hex(cam_.op66) + (cam_.op66_stock ? tr("  stock", "  原廠") : tr("  patched", "  已修補")));
        kv("Site A", hex(cam_.sitea) + (cam_.sitea_stock ? tr("  stock", "  原廠") : tr("  hooked", "  已掛鉤")));
        kv("Site B", hex(cam_.siteb) + (cam_.siteb_stock ? tr("  stock", "  原廠") : tr("  hooked", "  已掛鉤")));
        kv(tr("Status page", "狀態頁"), hex(cam_.status_magic) + (cam_.os_running ? tr("  running", "  執行中") : ""));
        kv(tr("Uptime / heartbeat", "運行時間 / 心跳"), std::to_string(cam_.uptime_ms) + " ms / " + std::to_string(cam_.heartbeat));
        kv(tr("Active module / loaded", "目前模組 / 已載入大小"), std::to_string(cam_.active_mod_id) + " / " + std::to_string(cam_.loaded_size) + " B");
        kv(tr("Boot hook", "啟動掛鉤"), "busy " + std::to_string(cam_.btn[0]) + "  magic " + hex(cam_.btn[1]) + "  k19 " +
                            std::to_string(cam_.btn[2]) + "  trig " + std::to_string(cam_.btn[3]) + "  open " +
                            hex(cam_.btn[4], 4) + "  read " + std::to_string(cam_.btn[5]) + "  rc " + hex(cam_.btn[6]));
        kv("Stage-1", "done " + hex(cam_.stage1[0]) + "  open " + hex(cam_.stage1[1], 4) + "  read " +
                          hex(cam_.stage1[2], 4) + "  close " + hex(cam_.stage1[3], 4) + "  bytes " +
                          std::to_string(cam_.stage1[4]) + "  rc " + hex(cam_.stage1[5]));
        kv("IMX410", cam_.imx_label + "  (#" + std::to_string(cam_.imx_idx) + ", " + hex(cam_.imx_ptr, 9) + ")");
        ImGui::EndTable();
      }
      break;
    }
  }
  draw_tool_out();
}

}  // namespace lb::ui

// Tab 3: pick patches and apply them to the camera now or save them to the card.
#include <algorithm>
#include <cctype>
#include <cstring>

#include "core/log.h"
#include "imgui.h"
#include "ui/app.h"
#include "ui/i18n.h"
#include "ui/theme.h"
#include "ui/widgets.h"

namespace lb::ui {

static const char* friendly_group(const std::string& g) { return tr_patch_group(g); }

static bool is_processing(const Patch& p) { return p.group == "NR OFF" || p.group == "SHARP OFF"; }

// Patches with a recorded camera test. The rest are on the Experimental page.
static bool tested(const Patch& p) {
  for (const char* id : {"tdnr_spnr", "r2y_csy", "r2y_lpf", "r2y_edge_detail", "tdnr_wght_max"})
    if (p.id == id) return false;
  return is_processing(p);
}

// The choice that takes the most processing away.
static int off_choice(const Patch&) { return 1; }

static std::string clean_name(std::string n) {
  for (const char* tag : {" [EXP]", "[EXP]"})
    if (auto p = n.find(tag); p != std::string::npos) n.erase(p, std::strlen(tag));
  return n;
}

static std::string display_patch_name(const Patch& p) { return tr_patch_name(p.id, clean_name(p.name)); }
static std::string display_patch_desc(const Patch& p) { return tr_patch_desc(p.id, p.desc); }
static std::string display_patch_choice(const Patch& p, int idx) {
  return tr_patch_choice(p.id, idx, p.choices[idx].label);
}
static std::string display_mode_name(const RecMode& m) { return tr_mode_name(m.id, m.name); }
static std::string display_mode_desc(const RecMode& m) { return tr_mode_desc(m.id, m.desc); }
static std::string display_mode_impact(const RecMode& m) { return tr_mode_impact(m.id, m.stock_impact); }

void App::tab_patches() {
  float sc = ImGui::GetStyle().FontScaleDpi;
  const auto& cat = builtin_catalog();
  // Patch choices that can't be on together with a mode or with another patch's choice
  // (the catalogs never change, so worked out once).
  using Pick = std::pair<std::string, int>;
  static const auto pexcl = [&] {
    std::map<Pick, std::pair<std::vector<std::string>, std::vector<Pick>>> e;
    for (auto& p : cat.patches)
      for (int c = 1; c < int(p.choices.size()); ++c) {
        auto& x = e[{p.id, c}];
        x.first = patch_mode_conflicts(builtin_modes(), p, c);
        for (auto& q : cat.patches)
          for (int d = 1; d < int(q.choices.size()); ++d)
            if (patches_clash(p, c, q, d)) x.second.push_back({q.id, d});
      }
    return e;
  }();
  static const std::pair<std::vector<std::string>, std::vector<Pick>> no_excl;
  auto excl_of = [&](const std::string& id, int c) -> const auto& {
    auto it = pexcl.find({id, c});
    return it == pexcl.end() ? no_excl : it->second;
  };
  auto picked = [&](const std::string& id) { auto it = sel_.find(id); return it == sel_.end() ? 0 : it->second; };
  // What switching this patch choice on would switch off: modes and other patches now picked.
  auto switched_off = [&](const Patch& p, int c) {
    std::vector<std::string> names;
    for (auto& id : excl_of(p.id, c).first)
      if (sel_modes_.count(id)) names.push_back(display_mode_name(*builtin_modes().find(id)));
    for (auto& [q, d] : excl_of(p.id, c).second)
      if (picked(q) == d) names.push_back(display_patch_name(*cat.find(q)));
    return names;
  };
  bool b = busy();
  bool live = cam_connected_ && cam_.pre.ok;
  const SdCard* card = selected_card();

  Hero(tr("Patches", "修補項目"));
  TextWrappedDim("%s", tr("Choose a setting for each patch. Apply it to the camera right now (until it powers off), "
                          "or save it to the SD card so Lightbulb applies it on every boot.",
                          "為各項修補選擇設定。您可以立即套用至相機（直到關機為止），或儲存至 SD 記憶卡，讓 Lightbulb 每次啟動時自動套用。"));
  VSpace(10);

  // ---------------------------------------------------------------- target + actions
  BeginCard("##ptop", {0, 0}, true);
  int prev_target = patch_target_;
  if (compact_)
    Segmented("target", {tr("Camera now", "即時套用"), tr("SD card", "SD 卡")}, &patch_target_);
  else
    Segmented("target", {tr("Apply to camera now", "立即套用至相機"), tr("Save to SD card", "儲存至 SD 記憶卡")}, &patch_target_);
  if (patch_target_ != prev_target && patch_target_ == 1) last_scan_ = {};
  VSpace(4);

  auto changes = pending_changes();
  bool action_visible = true;
  int n_changes = int(changes.size()) + pending_modes();
  if (patch_target_ == 0) {
    const char* why = nullptr;
    if (b) why = tr("Busy", "忙碌中");
    else if (!cam_connected_) why = tr("Connect the camera first", "請先連接相機");
    else if (!cam_.pre.ok) why = tr("This camera can't run Lightbulb patches", "此相機無法執行 Lightbulb 修補");
    else if (n_changes == 0) why = tr("Nothing to change; the camera already matches", "無須變更；相機狀態已與設定相符");
    bool code = false;
    for (auto& [id, ch] : changes)
      if (auto* p = cat.find(id); p && ch > 0)
        for (auto& op : p->choices[ch].ops) code |= op.kind == OpKind::Code32;

    std::string lbl;
    if (is_zh()) {
      lbl = n_changes == 0 ? "套用" : "套用 " + std::to_string(n_changes) + " 項變更";
    } else {
      lbl = n_changes == 0 ? "Apply" : "Apply " + std::to_string(n_changes) + (n_changes == 1 ? " change" : " changes");
    }
    float avail = ImGui::GetContentRegionAvail().x;
    if (PrimaryButton(lbl.c_str(), {compact_ ? avail : std::min(220 * sc, avail), 48 * sc}, !why, why)) apply_patches(false);
    action_visible = ImGui::IsItemVisible();
    const char* preview_lbl = tr("Preview", "預覽變更");
    Flow(ButtonWidth(preview_lbl));
    if (SecondaryButton(preview_lbl, {0, 48 * sc}, !why, why)) apply_patches(true);
    const char* copy_cam_lbl = tr("Copy from camera", "從相機讀取");
    Flow(ButtonWidth(copy_cam_lbl));
    if (SecondaryButton(copy_cam_lbl, {0, 48 * sc}, live && !b, tr("Connect the camera first", "請先連接相機"))) {
      for (auto& [id, v] : cam_.patch_states) sel_[id] = v;
      if (cam_.modes_known) sel_modes_ = cam_.modes;
      save_settings();
    }
    if (live && !b && ImGui::IsItemHovered())
      Tooltip("%s", tr("Set every choice below to what the camera has now", "將下方所有選項同步為相機目前狀態"));
    if (why && !b) TextSmallWrappedDim("%s", why);
    else if (live)
      TextSmallWrappedDim("%s", tr("Values are read back and verified. Stock values are backed up before the first write.",
                                   "每次寫入後都會讀回驗證，首次寫入前會自動備份原廠數值。"));
    if (code && live && !cam_.sitea_stock)
      TextColored(col::Warn, "%s",
                  tr("Lightbulb OS is already running, so code changes won't flush the CPU caches over USB. "
                     "Restart the camera (or save to the SD card) to apply code patches immediately.",
                     "Lightbulb OS 已在執行中，透過 USB 修改程式碼無法清除 CPU 快取。請重新啟動相機（或儲存至 SD 卡）以立即套用程式碼修補。"));
  } else {
    const char* why = nullptr;
    if (b) why = tr("Busy", "忙碌中");
    else if (!card) why = tr("Pick an SD card in the SD card tab first", "請先在「SD 記憶卡」分頁選擇記憶卡");
    else if (card->vol.read_only) why = tr("The card is read-only", "記憶卡為唯讀狀態");
    float avail = ImGui::GetContentRegionAvail().x;
    if (PrimaryButton(tr("Save to SD card", "儲存至 SD 記憶卡"), {compact_ ? avail : std::min(220 * sc, avail), 48 * sc}, !why, why)) save_patches_to_sd();
    action_visible = ImGui::IsItemVisible();
    const char* load_card_lbl = tr("Load from card", "從記憶卡載入");
    Flow(ButtonWidth(load_card_lbl));
    bool has_cfg = card && card_cfg_.count(card->vol.mount.string()) && card_cfg_[card->vol.mount.string()].exists;
    if (SecondaryButton(load_card_lbl, {0, 48 * sc}, has_cfg && !b, tr("No BULBCFG.TXT on the card", "記憶卡上沒有 BULBCFG.TXT"))) load_patches_from_sd();
    if (card) {
      if (is_zh()) TextSmallWrappedDim("寫入 %s 的 DATA/BULBCFG.TXT（驗證無誤，舊檔將保留為 BULBCFG.BAK）。", card->vol.label.c_str());
      else TextSmallWrappedDim("Writes DATA/BULBCFG.TXT on %s (verified, old file kept as BULBCFG.BAK).", card->vol.label.c_str());
    } else if (why) {
      TextSmallWrappedDim("%s", why);
    }
  }
  EndCard();
  top_action_visible_ = action_visible;
  draw_busy_card();
  draw_tool_out();
  VSpace(10);

  // ---------------------------------------------------------------- filter
  // What each patch is compared with: the camera, or the config stored on the card.
  auto card_cfg = card_cfg_.find(sel_card_);
  bool on_card = patch_target_ == 1 && card && card_cfg != card_cfg_.end() && card_cfg->second.exists;
  auto stored = [&](const Patch& p) -> int {  // -1: unknown
    if (patch_target_ == 1) {
      if (!on_card) return -1;
      auto it = card_cfg->second.values.find("patch." + p.id);
      long long v = it == card_cfg->second.values.end() ? 0 : it->second;
      return v >= 0 && v < (long long)p.choices.size() ? int(v) : -1;
    }
    if (!live) return -1;
    auto it = cam_.patch_states.find(p.id);
    return it != cam_.patch_states.end() && it->second >= 0 && it->second < int(p.choices.size()) ? it->second : -1;
  };
  auto is_changed = [&](const Patch& p) {
    int s = stored(p);
    return sel_[p.id] != (s >= 0 ? s : 0);
  };
  {
    auto& mc = builtin_modes();
    int n[2] = {};
    for (auto& p : cat.patches) n[!tested(p)] += sel_[p.id] != 0;
    for (auto& id : sel_modes_) n[!mc.find(id)->tested]++;
    std::string a = tr("Tested", "已驗證"), e = tr("Experimental", "實驗性");
    if (n[0]) a += is_zh() ? (" (" + std::to_string(n[0]) + " 項開啟)") : (" (" + std::to_string(n[0]) + " on)");
    if (n[1]) e += is_zh() ? (" (" + std::to_string(n[1]) + " 項開啟)") : (" (" + std::to_string(n[1]) + " on)");
    Segmented("page", {a.c_str(), e.c_str()}, &patch_page_);
    if (patch_page_ == 1)
      TextSmallWrappedDim("%s", tr("Not confirmed on a camera yet. They may record wrong or crash the camera.",
                                   "尚未於實機驗證，可能會導致錄影異常或相機當機。"));
    VSpace(4);
  }
  const char* changed_label = tr("Only changed", "僅顯示已變更");
  float cb_w = CheckWidth(changed_label);
  float row_w = ImGui::GetContentRegionAvail().x;
  ImGui::SetNextItemWidth(compact_ ? row_w : row_w - cb_w - ImGui::GetStyle().ItemSpacing.x);
  ImGui::InputTextWithHint("##filter", tr("Search patches", "搜尋修補項目（支援中英文）"), patch_filter_, sizeof patch_filter_, ImGuiInputTextFlags_EscapeClearsAll);
  Flow(cb_w);
  Check(changed_label, &changed_only_);
  auto contains = [](const std::string& h, const std::string& n) {
    auto eq = [](char x, char y) { return std::tolower((unsigned char)x) == std::tolower((unsigned char)y); };
    return std::search(h.begin(), h.end(), n.begin(), n.end(), eq) != h.end();
  };
  // Bidirectional search: matches both original English fields and Traditional Chinese translations.
  auto shown = [&](const Patch& p) {
    if (tested(p) != (patch_page_ == 0)) return false;
    std::string f = patch_filter_;
    if (!f.empty()) {
      bool match = contains(p.name, f) || contains(p.desc, f) || contains(p.id, f) || contains(p.group, f) ||
                   contains(friendly_group(p.group), f) || contains(display_patch_name(p), f) ||
                   contains(display_patch_desc(p), f);
      if (!match) return false;
    }
    return !changed_only_ || is_changed(p);
  };
  auto mode_shown = [&](const RecMode& m) {
    std::string f = patch_filter_;
    if (m.tested != (patch_page_ == 0)) return false;
    if (!f.empty()) {
      bool match = contains(m.name, f) || contains(m.desc, f) || contains(m.id, f) || contains(m.sensor, f) ||
                   contains(m.group, f) || contains(tr_mode_group(m.group), f) ||
                   contains(display_mode_name(m), f) || contains(display_mode_desc(m), f) ||
                   contains(display_mode_impact(m), f) ||
                   std::any_of(m.entries.begin(), m.entries.end(), [&](auto& e) {
                     return contains(e.size, f) || contains(e.fps, f) || contains(e.codec, f) || contains(e.label, f);
                   });
      if (!match) return false;
    }
    return !changed_only_ || sel_modes_.count(m.id) != (live ? cam_.modes.count(m.id) : 0);
  };
  bool any_mode = false;
  for (auto& m : builtin_modes().modes) any_mode |= mode_shown(m);
  if (!changed_only_ && std::any_of(cat.patches.begin(), cat.patches.end(), [&](const Patch& p) { return is_processing(p) && shown(p); })) {
    bool all_off = std::all_of(cat.patches.begin(), cat.patches.end(), [&](const Patch& p) { return !is_processing(p) || sel_[p.id] == off_choice(p); });
    VSpace(4);
    if (SecondaryButton(all_off ? tr("All processing is set to off", "所有機內影像處理皆已設為關閉")
                                : tr("Set all processing to off", "一鍵關閉所有機內影像處理"),
                        {compact_ ? ImGui::GetContentRegionAvail().x : 0, 0}, !all_off, tr("Already set", "已全部關閉"))) {
      for (auto& p : cat.patches)
        if (is_processing(p)) sel_[p.id] = off_choice(p);
      save_settings();
    }
    TextSmallWrappedDim("%s", tr("Noise reduction and sharpening, on both pages. Closest to RAW.",
                                 "同時關閉「已驗證」與「實驗性」頁面中的降噪與銳化，最接近原始 RAW 畫質。"));
  }
  if (!any_mode && std::none_of(cat.patches.begin(), cat.patches.end(), shown)) {
    TextWrappedDim("%s", changed_only_ && !patch_filter_[0]
                             ? tr("Nothing is changed.", "沒有已變更的項目。")
                             : tr("No patch matches.", "找不到符合條件的修補項目。"));
    if (LinkButton(tr("Show all patches", "顯示全部項目"))) { patch_filter_[0] = 0; changed_only_ = false; }
  }
  VSpace(6);

  // ---------------------------------------------------------------- recording modes
  for (const char* group : {"RECORDING MODES", "ALL-INTRA", "PRORES"}) {
    auto& mc = builtin_modes();
    if (std::none_of(mc.modes.begin(), mc.modes.end(), [&](auto& m) { return m.group == group && mode_shown(m); })) continue;
    bool prores = !std::strcmp(group, "PRORES");
    SectionLabel(tr_mode_group(group));
    BeginCard((std::string("##") + group).c_str());
    TextSmallWrappedDim("%s", prores ? tr("ProRes takes the place of MP4 Lite in Rec File Format, with every mode you switch on. Go back to MOV before you switch ProRes off.",
                                          "ProRes 會取代錄製檔案格式中的「MP4 Lite」並收錄您開啟的所有 ProRes 模式。關閉 ProRes 前請先切回 MOV。")
                                     : tr("Modes add up: each one you switch on is added to the MOV list.",
                                          "模式可同時疊加：每開啟一項就會加入 MOV 錄影品質清單中。"));
    TextSmallWrappedDim("%s", patch_target_ ? tr("Lightbulb switches them on when it starts.", "Lightbulb 啟動時會自動開啟這些模式。")
                                            : tr("Set them before starting Lightbulb; they clear when the battery is out.",
                                                 "請在啟動 Lightbulb 前設定；拔出電池後會恢復原廠狀態。"));
    if (live && cam_.modes_active && !cam_.modes_known)
      TextColored(col::Warn, "%s", tr("Another tool set recording modes on this camera. Applying replaces them.",
                                      "其他工具已在這台相機上設定了錄影模式，套用將會覆寫這些設定。"));
    auto merged = merge_modes(mc, sel_modes_);
    // Modes that can't be on together (the catalog never changes, so worked out once).
    static const auto excl = [&] {
      std::map<std::string, std::vector<std::string>> e;
      for (auto& m : mc.modes) e[m.id] = hard_conflicts(mc, m.id);
      return e;
    }();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x, 4 * sc});
    auto small = [&](ImU32 c, const std::string& t) {
      ImGui::PushFont(fonts().body, size::Small);
      ImGui::PushStyleColor(ImGuiCol_Text, c);
      ImGui::TextWrapped("%s", t.c_str());
      ImGui::PopStyleColor();
      ImGui::PopFont();
    };
    for (auto& m : mc.modes) {
      if (m.group != group || !mode_shown(m)) continue;
      ImGui::PushID(m.id.c_str());
      VSpace(8);
      ImVec2 a = ImGui::GetCursorScreenPos();
      ImGui::GetWindowDrawList()->AddLine(a, {a.x + ImGui::GetContentRegionAvail().x, a.y}, col::Line);
      VSpace(8);
      bool on = sel_modes_.count(m.id) != 0;
      std::string m_name = display_mode_name(m);
      if (SwitchRow(m_name.c_str(), &on)) {
        if (on) {
          for (auto& id : excl.at(m.id))
            if (sel_modes_.erase(id)) log_info("Switched off " + mc.find(id)->name + ": it can't be on together with " + m.name + ".");
          for (auto& p : cat.patches)
            if (int c = picked(p.id); c > 0)
              for (auto& id : excl_of(p.id, c).first)
                if (id == m.id) {
                  sel_[p.id] = 0;
                  log_info("Set " + clean_name(p.name) + " to " + p.choices[0].label + ": it can't be on together with " + m.name + ".");
                  break;
                }
          sel_modes_.insert(m.id);
        } else {
          sel_modes_.erase(m.id);
        }
        save_settings();
      }
      // What each entry records: one line, in columns when there is room.
      std::vector<ModeEntry> lines;  // entries that differ only in speed share a line
      for (auto& e : m.entries) {
        auto it = std::find_if(lines.begin(), lines.end(), [&](auto& l) { return !prores && e.label.empty() && l.size == e.size && l.codec == e.codec && l.mbps == e.mbps; });
        if (it == lines.end()) lines.push_back(e);
        else it->fps.insert(it->fps.size() - 1, ", " + e.fps.substr(0, e.fps.size() - 1));
      }
      for (auto& e : lines) {
        std::string rate = std::to_string(e.mbps) + " Mbps";
        if (narrow_) {
          small(col::Text, e.size + ", " + e.fps + ", " + rate);
          small(col::TextDim, e.codec);
        } else {
          ImGui::PushFont(fonts().body, size::Small);
          float x = ImGui::GetCursorPosX();
          ImGui::TextUnformatted(e.size.c_str());
          // A long list of speeds goes last.
          bool many = e.fps.find(',') != std::string::npos;
          ImGui::SameLine(x + 110 * sc);
          ImGui::TextUnformatted((many ? rate : e.fps).c_str());
          ImGui::SameLine(x + (many ? 210 : 190) * sc);
          ImGui::TextUnformatted((many ? e.codec : rate).c_str());
          ImGui::SameLine(x + (many ? 400 : 290) * sc);
          ImGui::TextUnformatted((many ? e.fps : e.codec).c_str());
          ImGui::PopFont();
        }
      }
      small(col::TextDim, std::string(tr("Sensor: ", "感光元件：")) + m.sensor);
      std::string names;
      for (auto& e : m.entries)
        if (!e.label.empty() && names.find("\"" + e.label + "\"") == std::string::npos) names += (names.empty() ? "\"" : ", \"") + e.label + "\"";
      if (m.entries[0].label.empty()) names = prores ? "" : tr("at the bottom", "位於清單最下方");
      if (!names.empty()) small(col::TextDim, std::string(tr("In the MOV list: ", "於 MOV 清單顯示為：")) + names);
      if (std::string m_desc = display_mode_desc(m); !m_desc.empty()) small(col::TextDim, m_desc);
      if (std::string m_imp = display_mode_impact(m); !m_imp.empty()) small(col::Warn, m_imp);
      if (live && cam_.modes_known && cam_.modes.count(m.id) != sel_modes_.count(m.id))
        small(col::Accent, cam_.modes.count(m.id)
                               ? tr("On the camera now. Apply to switch it off.", "相機目前已開啟此模式，套用後將關閉。")
                               : tr("Not on the camera yet. Apply to switch it on.", "相機尚未開啟此模式，套用後將啟用。"));
      for (auto& c : merged.conflicts) {
        if (c.loser != m.id) continue;
        std::string w = display_mode_name(*mc.find(c.winner));
        if (c.hard) {
          small(col::Warn, is_zh() ? ("無法與「" + w + "」同時開啟：兩者共用相同相機設定，請關閉其中一項。")
                                   : ("Can't be on together with \"" + w + "\": they need the same camera settings. Switch one off."));
        } else {
          small(col::TextDim, is_zh() ? ("與「" + w + "」共用即時預覽設定，將以後者為主，預覽畫面可能略有不同。")
                                      : ("Shares live view settings with \"" + w + "\", which wins. The live view may look different."));
        }
      }
      for (auto& p : cat.patches)
        if (int c = picked(p.id); c > 0)
          for (auto& id : excl_of(p.id, c).first)
            if (id == m.id) {
              std::string pname = display_patch_name(p);
              std::string stock_lbl = display_patch_choice(p, 0);
              if (on) {
                small(col::Warn, is_zh() ? ("無法與修補項目「" + pname + "」同時開啟：兩者共用相同相機設定，請關閉其中一項。")
                                         : ("Can't be on together with the patch \"" + pname + "\": they need the same camera settings. Switch one off."));
              } else {
                small(col::TextDim, is_zh() ? ("開啟此項會將修補項目「" + pname + "」重設為「" + stock_lbl + "」：兩者共用相同相機設定。")
                                            : ("Switching this on sets the patch \"" + pname + "\" to " + stock_lbl + ": they need the same camera settings."));
              }
            }
      if (!on)
        for (auto& id : excl.at(m.id))
          if (sel_modes_.count(id)) {
            std::string other = display_mode_name(*mc.find(id));
            small(col::TextDim, is_zh() ? ("開啟此項將會自動關閉「" + other + "」：兩者共用相同相機設定。")
                                        : ("Switching this on switches off \"" + other + "\": they need the same camera settings."));
          }
      ImGui::PopID();
    }
    ImGui::PopStyleVar();
    EndCard();
    VSpace(10);
  }

  // ---------------------------------------------------------------- patch list
  for (auto& group : cat.groups()) {
    if (std::none_of(cat.patches.begin(), cat.patches.end(), [&](const Patch& p) { return p.group == group && shown(p); })) continue;
    SectionLabel(friendly_group(group));
    BeginCard(("##g" + group).c_str());
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x, 6 * sc});
    bool first = true;
    for (auto& p : cat.patches) {
      if (p.group != group || !shown(p)) continue;
      ImGui::PushID(p.id.c_str());
      if (!first) {
        VSpace(4);
        ImVec2 a = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(a, {a.x + ImGui::GetContentRegionAvail().x, a.y}, col::Line);
        VSpace(6);
      }
      first = false;

      // Wide: description left, picker right. Narrow: picker under the description, full width.
      bool stacked = narrow_;
      float combo_w = stacked ? ImGui::GetContentRegionAvail().x : std::min(270 * sc, ImGui::GetContentRegionAvail().x * 0.42f);
      float text_w = stacked ? ImGui::GetContentRegionAvail().x : ImGui::GetContentRegionAvail().x - combo_w - 20 * sc;
      ImGui::BeginGroup();
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + text_w);
      ImGui::PushFont(fonts().bold, 0);
      ImGui::TextUnformatted(display_patch_name(p).c_str());
      ImGui::PopFont();
      ImGui::PushFont(fonts().body, size::Small);
      ImGui::PushStyleColor(ImGuiCol_Text, col::TextDim);
      ImGui::TextWrapped("%s", display_patch_desc(p).c_str());
      ImGui::PopStyleColor();
      ImGui::PopFont();
      ImGui::PopTextWrapPos();
      ImGui::EndGroup();

      if (!stacked) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (ImGui::GetContentRegionAvail().x - combo_w));
      }
      ImGui::BeginGroup();
      int& cur = sel_[p.id];
      if (cur < 0 || cur >= int(p.choices.size())) cur = 0;
      ImGui::SetNextItemWidth(combo_w);
      bool not_stock = cur != 0;
      if (not_stock) ImGui::PushStyleColor(ImGuiCol_FrameBg, accent_alpha(34));
      std::string cur_lbl = display_patch_choice(p, cur);
      if (ImGui::BeginCombo("##c", cur_lbl.c_str())) {
        for (int i = 0; i < int(p.choices.size()); ++i) {
          bool is_live = stored(p) == i;
          std::string item = display_patch_choice(p, i);
          if (is_live) {
            item += patch_target_ == 1 ? tr("   (on card)", "   (記憶卡目前設定)") : tr("   (on camera)", "   (相機目前設定)");
          }
          if (i > 0 && i != cur)
            if (auto off = switched_off(p, i); !off.empty()) {
              if (is_zh()) item += "   (將關閉 " + off[0] + (off.size() > 1 ? " 等項目)" : ")");
              else item += "   (switches off " + off[0] + (off.size() > 1 ? " and more)" : ")");
            }
          if (ImGui::Selectable(item.c_str(), cur == i)) {
            if (i > 0) {
              for (auto& id : excl_of(p.id, i).first)
                if (sel_modes_.erase(id)) log_info("Switched off " + builtin_modes().find(id)->name + ": it can't be on together with " + clean_name(p.name) + ".");
              for (auto& [q, d] : excl_of(p.id, i).second)
                if (picked(q) == d) {
                  sel_[q] = 0;
                  log_info("Set " + clean_name(cat.find(q)->name) + " to " + cat.find(q)->choices[0].label + ": it can't be on together with " + clean_name(p.name) + ".");
                }
            }
            cur = i;
            save_settings();
          }
        }
        ImGui::EndCombo();
      }
      if (not_stock) ImGui::PopStyleColor();
      if (auto off = cur > 0 ? switched_off(p, cur) : std::vector<std::string>{}; !off.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + combo_w);
        if (is_zh()) {
          TextColored(col::Warn, "無法與「%s」同時開啟：兩者共用相同相機設定，請關閉其中一項。", off[0].c_str());
        } else {
          TextColored(col::Warn, "Can't be on together with \"%s\": they need the same camera settings. Switch one off.", off[0].c_str());
        }
        ImGui::PopTextWrapPos();
      }
      if (int st = stored(p); st >= 0 && st != cur) {
        Dot(col::Accent, 3.5f, false);
        ImGui::SameLine(0, 6 * sc);
        TextSmallDim("%s: %s", patch_target_ == 1 ? tr("Card", "記憶卡") : tr("Camera", "相機"),
                     display_patch_choice(p, st).c_str());
      }
      ImGui::EndGroup();
      ImGui::PopID();
    }
    ImGui::PopStyleVar();
    EndCard();
    VSpace(10);
  }

  // ---------------------------------------------------------------- reset
  SectionLabel(tr("RESET", "重設"));
  BeginCard("##reset");
  if (SecondaryButton(tr("Set all choices to stock", "全部選項設回原廠"), {0, 0}, !b, tr("Busy", "忙碌中")))
    confirm_ = Confirm{tr("Set all choices to stock?", "確定將全部選項設回原廠？"),
                       tr("Clears every choice on this page. Nothing is written until you apply or save.",
                          "將清除本頁所有選擇；在您按下套用或儲存之前，不會寫入任何資料。"),
                       tr("Set to stock", "設回原廠"), [this] {
                         for (auto& [k, v] : sel_) v = 0;
                         sel_modes_.clear();
                         save_settings();
                       }};
  const char* restore_lbl = tr("Restore camera to stock", "將相機還原為原廠值");
  Flow(ButtonWidth(restore_lbl));
  if (DangerButton(restore_lbl, {0, 0}, live && !b, tr("Connect the camera first", "請先連接相機")))
    confirm_ = Confirm{tr("Restore camera to stock?", "確定將相機還原為原廠值？"),
                       tr("Writes the original values back to the camera and sets all choices on this page to stock.",
                          "將會把原始數值寫回相機，並把本頁所有選項重設為原廠預設。"),
                       tr("Restore", "還原"), [this] { restore_stock(); }};
  TextSmallWrappedDim("%s", tr("Restore writes back every original value this app saved before patching, even after a restart.",
                               "還原功能會寫回本程式修補前備份的所有原廠數值，即使重新啟動程式後也依然有效。"));
  EndCard();
}

void App::draw_preview_popup() {
  if (open_preview_ && !confirm_ && !show_settings_) { ImGui::OpenPopup("Preview"); open_preview_ = false; }
  float sc = ImGui::GetStyle().FontScaleDpi;
  ImVec2 vps = ImGui::GetMainViewport()->WorkSize;
  ImGui::SetNextWindowSize({std::min(760 * sc, vps.x - 24 * sc), std::min(560 * sc, vps.y - 24 * sc)});
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetWorkCenter(), ImGuiCond_Always, {0.5f, 0.5f});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {24 * sc, 20 * sc});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 18 * sc);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.f);
  if (ImGui::BeginPopupModal("Preview", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize)) {
    Title(tr("What would be written", "將寫入的變更內容"));
    if (preview_) {
      if (preview_modes_) {
        if (is_zh()) TextDim("錄影模式：共 %d 筆寫入將一次完成（不列於下方）。", preview_modes_);
        else TextDim("Recording modes: %d writes in one step (not listed below).", preview_modes_);
      }
      if (is_zh()) {
        TextDim("共 %zu 筆記憶體寫入，略過 %zu 筆。目前尚未寫入任何資料。", preview_->ops.size(), preview_->skipped.size());
      } else {
        TextDim("%zu memory writes, %zu skipped. Nothing has been written yet.", preview_->ops.size(), preview_->skipped.size());
      }
      ImGui::BeginChild("##ops", {0, -60 * sc}, ImGuiChildFlags_Borders);
      ImGui::PushFont(fonts().mono, size::Small);
      if (ImGui::BeginTable("ops", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn(tr("patch", "修補項目"));
        ImGui::TableSetupColumn(tr("kind", "類型"));
        ImGui::TableSetupColumn(tr("address", "位址"));
        ImGui::TableSetupColumn(tr("now", "目前值"));
        ImGui::TableSetupColumn(tr("new", "新值"));
        ImGui::TableHeadersRow();
        for (auto& op : preview_->ops) {
          ImGui::TableNextRow();
          ImGui::TableNextColumn(); ImGui::TextUnformatted(op.patch.c_str());
          ImGui::TableNextColumn(); ImGui::TextUnformatted(op.action == "restore" ? tr("restore", "還原") : kind_name(op.kind));
          ImGui::TableNextColumn(); ImGui::TextUnformatted(hex(op.addr, 9).c_str());
          ImGui::TableNextColumn(); ImGui::TextUnformatted(op.action == "restore" ? "" : hex(op.prev).c_str());
          ImGui::TableNextColumn(); ImGui::TextUnformatted(hex(op.val).c_str());
        }
        ImGui::EndTable();
      }
      for (auto& s : preview_->skipped) {
        ImGui::PushStyleColor(ImGuiCol_Text, col::Warn);
        if (is_zh()) ImGui::TextWrapped("略過：%s", s.c_str());
        else ImGui::TextWrapped("skipped: %s", s.c_str());
        ImGui::PopStyleColor();
      }
      ImGui::PopFont();
      ImGui::EndChild();
    }
    VSpace(4);
    float w = std::min(130 * sc, (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
    RightAlign(w * 2 + ImGui::GetStyle().ItemSpacing.x);
    if (SecondaryButton(tr("Close", "關閉"), {w, 0}) || ImGui::IsKeyPressed(ImGuiKey_Escape, false) || back_pressed_)
      ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    if (PrimaryButton(tr("Apply now", "立即套用"), {w, 0}, !busy())) {
      ImGui::CloseCurrentPopup();
      apply_patches(false);
    }
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar(3);
}

}  // namespace lb::ui

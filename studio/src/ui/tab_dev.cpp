// Guided Stability Testing tab: evidence-backed bench verification reusing
// production Studio apply, readback, and restore paths, per-step crash-safe
// persistence, ffprobe/ffmpeg clip checks, and structured report export.
#include "ui/app.h"

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>

#include "core/log.h"
#include "imgui.h"
#include "ui/theme.h"
#include "ui/widgets.h"

namespace lb::ui {

namespace fs = std::filesystem;

namespace {

ImU32 outcome_color(CaseOutcome o) {
  switch (o) {
    case CaseOutcome::Pass:    return col::Ok;
    case CaseOutcome::Fail:    return col::Bad;
    case CaseOutcome::Blocked: return col::Warn;
    case CaseOutcome::NotRun:  return col::TextDim;
  }
  return col::TextDim;
}

const char* outcome_label(CaseOutcome o) {
  switch (o) {
    case CaseOutcome::Pass:    return "Pass";
    case CaseOutcome::Fail:    return "Fail";
    case CaseOutcome::Blocked: return "Blocked";
    case CaseOutcome::NotRun:  return "Not run";
  }
  return "Not run";
}

const char* kind_label(CaseKind k) {
  switch (k) {
    case CaseKind::PatchEffect:       return "Patch effect";
    case CaseKind::Interaction:       return "Interaction";
    case CaseKind::RecordingWorkflow: return "Workflow";
    case CaseKind::FailureRecovery:   return "Failure / recovery";
  }
  return "Patch effect";
}

// "visual_artifacts" -> "Visual artifacts", "ssd_prores_alli" -> "SSD ProRes All-I": plan keys
// are identifiers, the screen shows words.
std::string humanize(const std::string& key) {
  static const std::pair<const char*, const char*> kWords[] = {
      {"sd", "SD"}, {"ssd", "SSD"}, {"v30", "V30"}, {"v90", "V90"}, {"raw", "RAW"}, {"prores", "ProRes"},
      {"alli", "All-I"}, {"nr", "NR"}, {"usb", "USB"}, {"ok", "OK"}};
  std::string out, word;
  auto flush = [&] {
    if (word.empty()) return;
    std::string w = word;
    for (auto& [k, v] : kWords)
      if (word == k) w = v;
    if (out.empty() && w[0] >= 'a' && w[0] <= 'z') w[0] = char(w[0] - 'a' + 'A');
    out += (out.empty() ? "" : " ") + w;
    word.clear();
  };
  for (char ch : key) {
    if (ch == '_' || ch == ' ') flush();
    else word += ch;
  }
  flush();
  return out;
}

// The scope line without the case title it usually starts with ("<patch> (<choice>) on tested ...").
std::string scope_text(const TestCaseDef& c) {
  const std::string& b = c.claim_boundary;
  std::string name = c.title.substr(0, c.title.find(':'));
  size_t on = b.find(" on ");
  if (!name.empty() && b.rfind(name, 0) == 0 && on != std::string::npos) return b.substr(on + 4);
  return b;
}

// Equal-width buttons across the row. Returns the index clicked, or -1.
struct GridButton { const char* label; int tier; bool enabled; const char* why; };  // tier: 0 primary, 1 secondary, 2 danger
int button_row(const GridButton* bs, int n, float sc) {
  float gap = 8 * sc;
  float w = (ImGui::GetContentRegionAvail().x - gap * float(n - 1)) / float(n);
  int hit = -1;
  for (int i = 0; i < n; ++i) {
    if (i) ImGui::SameLine(0, gap);
    bool r = bs[i].tier == 0   ? PrimaryButton(bs[i].label, {w, 0}, bs[i].enabled, bs[i].why)
             : bs[i].tier == 2 ? DangerButton(bs[i].label, {w, 0}, bs[i].enabled, bs[i].why)
                               : SecondaryButton(bs[i].label, {w, 0}, bs[i].enabled, bs[i].why);
    if (r) hit = i;
  }
  return hit;
}

void copy_str(char* dst, size_t n, const std::string& s) {
  std::strncpy(dst, s.c_str(), n - 1);
  dst[n - 1] = '\0';
}

void draw_divider(float sc) {
  VSpace(8);
  auto* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  float w = ImGui::GetContentRegionAvail().x;
  dl->AddLine(p, {p.x + w, p.y}, col::Line, 1.0f);
  ImGui::Dummy({0, 8 * sc});
}

// Clean full-width disclosure row with generous vertical & horizontal padding.
bool disclosure_row(const char* id, const char* label, bool* open, float sc) {
  float w = ImGui::GetContentRegionAvail().x;
  float h = 34 * sc;
  ImVec2 p = ImGui::GetCursorScreenPos();
  bool hit = ImGui::InvisibleButton(id, {w, h});
  if (hit) *open = !*open;
  bool hov = ImGui::IsItemHovered();
  auto* dl = ImGui::GetWindowDrawList();
  if (hov || *open) {
    dl->AddRectFilled(p, {p.x + w, p.y + h},
                      hov ? IM_COL32(32, 32, 32, 255) : IM_COL32(22, 22, 22, 255), 8 * sc);
  }
  // Crisp chevron
  ImVec2 c{p.x + 16 * sc, p.y + h * 0.5f};
  float r = 3.5f * sc;
  if (*open) {
    ImVec2 pts[3] = {{c.x - r, c.y - r * 0.5f}, {c.x, c.y + r * 0.7f}, {c.x + r, c.y - r * 0.5f}};
    dl->AddPolyline(pts, 3, col::TextDim, 0, 1.6f * sc);
  } else {
    ImVec2 pts[3] = {{c.x - r * 0.5f, c.y - r}, {c.x + r * 0.7f, c.y}, {c.x - r * 0.5f, c.y + r}};
    dl->AddPolyline(pts, 3, col::TextDim, 0, 1.6f * sc);
  }
  ImGui::PushFont(fonts().bold, size::Small);
  float th = ImGui::GetTextLineHeight();
  dl->AddText({p.x + 30 * sc, p.y + (h - th) * 0.5f}, hov ? col::Text : col::TextDim, label);
  ImGui::PopFont();
  if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  return *open;
}

// Simple inline status text (color carries state — no dots, no pill background).
void status_item(ImU32 color, const char* text, float sc) {
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::PushFont(fonts().bold, size::Small);
  ImVec2 ts = ImGui::CalcTextSize(text);
  float h = std::max(ts.y, 18 * sc);
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddText({p.x, p.y + (h - ts.y) * 0.5f}, color, text);
  ImGui::Dummy({ts.x, h});
  ImGui::PopFont();
}

// Clean flat 3-option segmented control for manual observations (Pass | Fail | Not run).
int segmented_tri_state(const char* id, int active_idx, float sc) {
  static const char* kLabels[3] = {"Pass", "Fail", "Not run"};
  const float widths[3] = {54 * sc, 50 * sc, 66 * sc};
  const float h = 28 * sc;
  const float total_w = widths[0] + widths[1] + widths[2];
  const float rad = 7 * sc;

  ImGui::PushID(id);
  ImVec2 p = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, {p.x + total_w, p.y + h}, IM_COL32(16, 16, 16, 255), rad);

  int clicked = -1;
  float x = p.x;
  ImGui::PushFont(fonts().body, size::Small);
  for (int i = 0; i < 3; ++i) {
    float cw = widths[i];
    ImGui::SetCursorScreenPos({x, p.y});
    ImGui::PushID(i);
    bool hit = ImGui::InvisibleButton("##seg", {cw, h});
    bool hov = ImGui::IsItemHovered();
    ImGui::PopID();

    bool on = (active_idx == i);
    if (on) {
      dl->AddRectFilled({x + 2, p.y + 2}, {x + cw - 2, p.y + h - 2},
                        hov ? IM_COL32(56, 56, 56, 255) : IM_COL32(42, 42, 42, 255), 5 * sc);
      ImU32 ring = (i == 0) ? col::Ok : (i == 1) ? col::Bad : accent_alpha(120);
      dl->AddRect({x + 2, p.y + 2}, {x + cw - 2, p.y + h - 2}, ring, 5 * sc, 0, 1.0f);
    } else if (hov) {
      dl->AddRectFilled({x + 1, p.y + 1}, {x + cw - 1, p.y + h - 1}, IM_COL32(28, 28, 28, 255), 5 * sc);
    }
    if (i > 0) {
      dl->AddLine({x, p.y + 5 * sc}, {x, p.y + h - 5 * sc}, IM_COL32(42, 42, 42, 255), 1.0f);
    }
    ImVec2 ts = ImGui::CalcTextSize(kLabels[i]);
    ImU32 fg = on ? ((i == 0) ? col::Ok : (i == 1) ? col::Bad : col::Text)
                  : (hov ? col::Text : col::TextDim);
    dl->AddText({x + (cw - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f}, fg, kLabels[i]);
    if (hit) clicked = i;
    x += cw;
  }
  ImGui::PopFont();
  dl->AddRect(p, {p.x + total_w, p.y + h}, IM_COL32(46, 46, 46, 255), rad, 0, 1.0f);
  ImGui::SetCursorScreenPos(p);
  ImGui::Dummy({total_w, h});
  ImGui::PopID();
  return clicked;
}

}  // namespace

void App::ensure_test_session() {
  if (!test_plan_loaded_) {
    auto pr = load_test_plan(settings_.repo_root);
    if (pr) {
      test_plan_ = std::move(*pr);
      test_plan_errors_ = test_plan_.validate(builtin_catalog(), builtin_modes());
    } else {
      test_plan_errors_ = {pr.error()};
    }
    test_plan_loaded_ = true;
    dev_saved_sessions_ = TestSession::list_saved_sessions();
  }
  if (!test_session_) {
    if (!dev_saved_sessions_.empty()) {
      if (auto loaded = TestSession::load(dev_saved_sessions_.front())) {
        test_session_ = std::move(*loaded);
      }
    }
    if (!test_session_) {
      BenchConditions cond;
      cond.studio_version = LB_VERSION;
      cond.bulb_sha256 = build_.exists ? build_.sha256 : "";
      if (cam_connected_) {
        cond.camera_model = cam_.pre.model == 0x0522 ? "DC-S5M2" : "";
      }
      EvidenceTier tier = settings_.demo_mode ? EvidenceTier::Simulated : EvidenceTier::Physical;
      test_session_ = TestSession::create_new(test_plan_, cond, tier);
      (void)test_session_->save();
      dev_saved_sessions_ = TestSession::list_saved_sessions();
    }
    copy_str(dev_card_buf_, sizeof dev_card_buf_, test_session_->conditions.card_model);
    copy_str(dev_fs_buf_, sizeof dev_fs_buf_, test_session_->conditions.media_fs);
    copy_str(dev_temp_buf_, sizeof dev_temp_buf_, test_session_->conditions.ambient_c);
    copy_str(dev_notes_buf_, sizeof dev_notes_buf_, test_session_->conditions.notes);
  }
}

void App::dev_run_camera_op(const std::string& title,
                            std::function<Status(Camera&, TestSession&)> fn) {
  if (!test_session_) return;
  auto w = worker_;
  TestSession snap = *test_session_;
  jobs_.submit(
      title,
      [this, w, snap, fn](JobContext& ctx) mutable -> Status {
        if (!w->cam) {
          ctx.progress("Connecting to camera...", -1.f);
          poll_camera();
          return err("Camera not connected yet — open Camera tab or connect USB first");
        }
        Status st = fn(*w->cam, snap);
        auto cst = w->cam->status();
        ctx.post([this, snap = std::move(snap), cst = std::move(cst)]() mutable {
          test_session_ = std::move(snap);
          if (cst) {
            cam_ = *cst;
            cam_connected_ = true;
            cam_checked_ = true;
          }
          dev_saved_sessions_ = TestSession::list_saved_sessions();
        });
        return st;
      },
      false, false);
}

void App::tab_dev() {
  ensure_test_session();
  float sc = ImGui::GetStyle().FontScaleDpi;
  const bool b = busy();

  PageTitle("Stability testing");
  TextWrappedDim("Guided bench verification using production apply, readback, and restore paths. "
                 "Progress saves after every step; missing evidence cannot pass.");
  VSpace(8);

  if (!test_plan_errors_.empty()) {
    BeginCard("##plan_errs");
    TextColored(col::Bad, "Test plan validation warnings (%zu):", test_plan_errors_.size());
    for (size_t i = 0; i < std::min<size_t>(5, test_plan_errors_.size()); ++i) {
      TextSmallWrappedDim("- %s", test_plan_errors_[i].c_str());
    }
    EndCard();
    VSpace(6);
  }

  auto& sess = *test_session_;
  if (build_.exists && sess.conditions.bulb_sha256 != build_.sha256) {
    sess.conditions.bulb_sha256 = build_.sha256;
  }
  if (sess.conditions.studio_version.empty()) sess.conditions.studio_version = LB_VERSION;

  // =========================================================================
  // 1. SESSION BAR & BENCH CONDITIONS (zero pill badges, wraps cleanly on phones)
  // =========================================================================
  ImU32 trust_col = sess.camera_trust == CameraTrust::VerifiedStock   ? col::Ok
                  : sess.camera_trust == CameraTrust::VerifiedPatched ? col::Accent
                                                                      : col::Bad;
  const char* trust_lbl = sess.camera_trust == CameraTrust::VerifiedStock   ? "Camera: Verified stock"
                        : sess.camera_trust == CameraTrust::VerifiedPatched ? "Camera: Verified patched"
                                                                            : "Camera: Unknown (blocked)";
  const char* tier_lbl = sess.tier == EvidenceTier::Physical ? "Physical bench" : "Simulated (not physical proof)";
  ImU32 tier_col = sess.tier == EvidenceTier::Physical ? col::Ok : col::Warn;

  BeginCard("##dev_header", {0, 0}, sess.camera_trust == CameraTrust::Unknown);
  // Wrapping status strip (color text only — no dots, no pills, never overflows on phones)
  status_item(trust_col, trust_lbl, sc);
  ImGui::PushFont(fonts().bold, size::Small);
  float tier_w = ImGui::CalcTextSize(tier_lbl).x;
  ImGui::PopFont();
  Flow(tier_w + 16 * sc);
  status_item(tier_col, tier_lbl, sc);

  char sess_meta[96];
  std::snprintf(sess_meta, sizeof sess_meta, "Plan v%s   %s",
                test_plan_.plan_version.c_str(), sess.session_id.c_str());
  ImGui::PushFont(fonts().mono, size::Small);
  float sm_w = ImGui::CalcTextSize(sess_meta).x;
  ImGui::PopFont();
  Flow(sm_w + 14 * sc);
  ImGui::PushFont(fonts().mono, size::Small);
  TextSmallDim("%s", sess_meta);
  ImGui::PopFont();

  if (!sess.trust_note.empty()) {
    VSpace(2);
    TextSmallWrappedDim("%s", sess.trust_note.c_str());
  }

  VSpace(8);
  // Action bar: the main action, then the two session actions in equal columns. On a wide
  // window all three share one row; on a phone the main action takes the full width.
  auto new_session = [&] {
    BenchConditions cond = sess.conditions;
    cond.studio_version = LB_VERSION;
    cond.bulb_sha256 = build_.exists ? build_.sha256 : "";
    EvidenceTier tier = settings_.demo_mode ? EvidenceTier::Simulated : EvidenceTier::Physical;
    test_session_ = TestSession::create_new(test_plan_, cond, tier);
    (void)test_session_->save();
    dev_saved_sessions_ = TestSession::list_saved_sessions();
  };
  auto export_report = [&] {
    folder_picked([](App& a, std::string out_dir) {
      if (!a.test_session_ || out_dir.empty()) return;
      fs::path out_file = fs::path(out_dir) / (a.test_session_->session_id + "-report.json");
      auto st = a.test_session_->export_report(a.test_plan_, out_file);
      if (st) {
        a.dev_last_report_ = out_file;
        log_ok("Exported stability report to " + out_file.string());
      } else {
        log_error("Report export failed: " + st.error());
      }
    });
  };
  const bool unknown = sess.camera_trust == CameraTrust::Unknown;
  const char* main_lbl = unknown ? "Run recovery & verify stock" : "Verify stock baseline";
  const char* main_why = cam_connected_ ? "Busy" : "Connect camera first";
  auto run_main = [&] {
    if (unknown)
      dev_run_camera_op("Recovering camera & verifying stock", [](Camera& cam, TestSession& s) { return s.run_recovery(cam); });
    else
      dev_run_camera_op("Verifying stock baseline", [](Camera& cam, TestSession& s) { return s.verify_stock_baseline(cam, nullptr); });
  };
  GridButton row3[3] = {{main_lbl, unknown ? 0 : 1, !b && cam_connected_, main_why},
                        {"New session", 1, !b, "Busy"},
                        {"Export report...", 1, !b, "Busy"}};
  float gap = 8 * sc;
  bool one_row = !narrow_ && ButtonWidth(main_lbl) + ButtonWidth("New session") + ButtonWidth("Export report...") + 2 * gap <=
                                 ImGui::GetContentRegionAvail().x;
  int hit = -1;
  if (one_row) {
    hit = button_row(row3, 3, sc);
  } else {
    if (int h = button_row(row3, 1, sc); h == 0) hit = 0;
    if (int h = button_row(row3 + 1, 2, sc); h >= 0) hit = 1 + h;
  }
  if (hit == 0) run_main();
  else if (hit == 1) new_session();
  else if (hit == 2) export_report();
  if (dev_saved_sessions_.size() > 1) {
    ImGui::SetNextItemWidth(narrow_ ? -FLT_MIN : 220 * sc);
    if (ImGui::BeginCombo("##resume_sess", "Resume saved...")) {
      for (const auto& sp : dev_saved_sessions_) {
        std::string nm = sp.stem().string();
        bool cur = (sp == sess.session_file);
        if (ImGui::Selectable(nm.c_str(), cur)) {
          if (auto loaded = TestSession::load(sp)) {
            test_session_ = std::move(*loaded);
            copy_str(dev_card_buf_, sizeof dev_card_buf_, test_session_->conditions.card_model);
            copy_str(dev_fs_buf_, sizeof dev_fs_buf_, test_session_->conditions.media_fs);
            copy_str(dev_temp_buf_, sizeof dev_temp_buf_, test_session_->conditions.ambient_c);
            copy_str(dev_notes_buf_, sizeof dev_notes_buf_, test_session_->conditions.notes);
          }
        }
      }
      ImGui::EndCombo();
    }
  }
  if (!dev_last_report_.empty()) {
    VSpace(4);
    TextColored(col::Ok, "Exported report: %s", dev_last_report_.filename().string().c_str());
    ImGui::SameLine(0, 8 * sc);
    if (LinkButton("Copy path")) copy_text(dev_last_report_.string(), "report path");
  }

  VSpace(8);
  if (disclosure_row("##bench_cond_hdr", "Bench conditions & build info", &dev_cond_open_, sc)) {
    VSpace(6);
    bool cond_changed = false;
    // Flush full-width inputs: NoPadOuterX aligns left/right edges identically with Bench notes,
    // and separate label/input rows keep Card, Filesystem, and Ambient temp on the exact same baseline.
    if (!narrow_) {
      if (ImGui::BeginTable("##cond_grid", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoPadOuterX)) {
        ImGui::TableSetupColumn("c0", ImGuiTableColumnFlags_WidthStretch, 2.2f);
        ImGui::TableSetupColumn("c1", ImGuiTableColumnFlags_WidthStretch, 0.9f);
        ImGui::TableSetupColumn("c2", ImGuiTableColumnFlags_WidthStretch, 0.9f);

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); TextSmallDim("Card / SSD model");
        ImGui::TableSetColumnIndex(1); TextSmallDim("Filesystem");
        ImGui::TableSetColumnIndex(2); TextSmallDim("Ambient temp");

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::SetNextItemWidth(-FLT_MIN);
        cond_changed |= ImGui::InputTextWithHint("##card_model", "e.g. Angelbird V90 256GB", dev_card_buf_, sizeof dev_card_buf_);
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-FLT_MIN);
        cond_changed |= ImGui::InputTextWithHint("##media_fs", "exFAT", dev_fs_buf_, sizeof dev_fs_buf_);
        ImGui::TableSetColumnIndex(2);
        ImGui::SetNextItemWidth(-FLT_MIN);
        cond_changed |= ImGui::InputTextWithHint("##ambient_c", "22C", dev_temp_buf_, sizeof dev_temp_buf_);
        ImGui::EndTable();
      }
    } else {
      TextSmallDim("Card / SSD model");
      ImGui::SetNextItemWidth(-FLT_MIN);
      cond_changed |= ImGui::InputTextWithHint("##card_model", "e.g. Angelbird V90 256GB", dev_card_buf_, sizeof dev_card_buf_);
      VSpace(4);
      if (ImGui::BeginTable("##cond_grid_m", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX)) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); TextSmallDim("Filesystem");
        ImGui::TableSetColumnIndex(1); TextSmallDim("Ambient temp");
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::SetNextItemWidth(-FLT_MIN);
        cond_changed |= ImGui::InputTextWithHint("##media_fs", "exFAT", dev_fs_buf_, sizeof dev_fs_buf_);
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-FLT_MIN);
        cond_changed |= ImGui::InputTextWithHint("##ambient_c", "22C", dev_temp_buf_, sizeof dev_temp_buf_);
        ImGui::EndTable();
      }
    }
    VSpace(6);
    TextSmallDim("Bench notes");
    ImGui::SetNextItemWidth(-FLT_MIN);
    cond_changed |= ImGui::InputTextWithHint("##bench_notes", "Lens, power source, thermal fan setting...",
                                             dev_notes_buf_, sizeof dev_notes_buf_);
    if (cond_changed) {
      sess.conditions.card_model = dev_card_buf_;
      sess.conditions.media_fs = dev_fs_buf_;
      sess.conditions.ambient_c = dev_temp_buf_;
      sess.conditions.notes = dev_notes_buf_;
      (void)sess.save();
    }
    VSpace(4);
    ImGui::PushFont(fonts().mono, size::Small);
    TextSmallWrappedDim("Studio %s   BULB %.12s   Camera %s %s",
                        sess.conditions.studio_version.c_str(),
                        sess.conditions.bulb_sha256.empty() ? "(none)" : sess.conditions.bulb_sha256.c_str(),
                        sess.conditions.camera_model.empty() ? "(unverified)" : sess.conditions.camera_model.c_str(),
                        sess.conditions.camera_fw.c_str());
    ImGui::PopFont();
  }
  EndCard();
  VSpace(10);

  // Build filtered case list & summary counts
  int n_pass = 0, n_fail = 0, n_blocked = 0, n_not_run = 0;
  std::vector<const TestCaseDef*> filtered;
  auto groups = test_plan_.setup_groups();
  for (const auto& c : test_plan_.cases) {
    CaseOutcome eff = sess.effective_outcome(c);
    if (eff == CaseOutcome::Pass) ++n_pass;
    else if (eff == CaseOutcome::Fail) ++n_fail;
    else if (eff == CaseOutcome::Blocked) ++n_blocked;
    else ++n_not_run;

    if (dev_kind_filter_ > 0 && static_cast<int>(c.kind) != (dev_kind_filter_ - 1)) continue;
    if (dev_group_filter_ > 0 && dev_group_filter_ <= static_cast<int>(groups.size()) &&
        c.setup_group != groups[static_cast<size_t>(dev_group_filter_ - 1)]) continue;
    filtered.push_back(&c);
  }

  const TestCaseDef* active = test_plan_.find(sess.active_case_id);
  if (!active && !filtered.empty()) {
    active = filtered.front();
    sess.active_case_id = active->id;
  }

  // =========================================================================
  // 2. ACTIVE CASE ON TOP (structured bands, full width, crisp alignments)
  // =========================================================================
  SectionLabel("ACTIVE CASE");
  BeginCard("##dev_runner", {0, 0});
  if (!active) {
    TextWrappedDim("Select a case from the table below.");
  } else {
    const TestCaseDef& c = *active;
    auto& cs = sess.state_for(c);
    std::string why_blocked;
    CaseOutcome eff = sess.effective_outcome(c, &why_blocked);

    // --- Band A: Case Header & Boundaries ---
    Title(c.title.c_str());
    VSpace(2);
    status_item(outcome_color(eff), outcome_label(eff), sc);
    char case_meta[160];
    std::snprintf(case_meta, sizeof case_meta, "%s   %s   %s%s",
                  c.id.c_str(), kind_label(c.kind), humanize(c.setup_group).c_str(),
                  c.preserves_order ? "   (order fixed)" : "");
    ImGui::PushFont(fonts().body, size::Small);
    float cm_w = ImGui::CalcTextSize(case_meta).x;
    ImGui::PopFont();
    Flow(cm_w + 10 * sc);
    TextSmallWrappedDim("%s", case_meta);

    if (!c.claim_boundary.empty()) {
      VSpace(4);
      TextSmallWrappedDim("Scope: %s", scope_text(c).c_str());
    }
    if (!c.known_stock_impact.empty()) {
      VSpace(2);
      TextColored(col::Warn, "Stock impact: %s", c.known_stock_impact.c_str());
    }
    bool repeats_header = sess.camera_trust == CameraTrust::Unknown && why_blocked.rfind("Camera state unknown", 0) == 0;
    if (eff == CaseOutcome::Blocked && repeats_header) {
      VSpace(4);
      TextColored(col::Warn, "Blocked until the camera is verified (above).");
    } else if (eff == CaseOutcome::Blocked && !why_blocked.empty()) {
      VSpace(4);
      TextColored(col::Warn, "Blocked: %s", why_blocked.c_str());
    }
    if (!cs.fail_reason.empty()) {
      VSpace(4);
      TextColored(col::Bad, "Failure: %s", cs.fail_reason.c_str());
    }

    draw_divider(sc);

    // --- Band B: Structured 4-Step Camera Pipeline ---
    SectionLabel("CAMERA STEPS");
    VSpace(4);
    const bool can_cam = !b && cam_connected_;
    const char* cam_why = b ? "Busy" : (!cam_connected_ ? "Connect camera first" : nullptr);
    const bool can_apply = can_cam && sess.camera_trust != CameraTrust::Unknown;
    const char* apply_why = !can_cam ? cam_why : (sess.camera_trust == CameraTrust::Unknown ? "Camera state unknown — run recovery first" : nullptr);

    int pipe_cols = narrow_ ? 2 : 4;
    if (ImGui::BeginTable("##cam_pipe", pipe_cols, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX)) {
      auto step_cell = [&](int col_i, const char* lbl, bool primary, bool enabled, const char* why,
                           bool done, const std::function<void()>& on_click) {
        if (col_i % pipe_cols == 0) ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(col_i % pipe_cols);
        float cw = ImGui::GetContentRegionAvail().x;
        bool clicked = primary ? PrimaryButton(lbl, {cw, 0}, enabled, why)
                               : SecondaryButton(lbl, {cw, 0}, enabled, why);
        if (clicked) on_click();
        ImGui::PushFont(fonts().mono, size::Small);
        const char* st_txt = done ? "Verified" : "Pending";
        float tw = ImGui::CalcTextSize(st_txt).x;
        if (cw > tw) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (cw - tw) * 0.5f);
        ImGui::PushStyleColor(ImGuiCol_Text, done ? col::Ok : col::TextFaint);
        ImGui::TextUnformatted(st_txt);
        ImGui::PopStyleColor();
        ImGui::PopFont();
        if (narrow_ && col_i < 2) VSpace(4);
      };

      step_cell(0, "1. Verify stock", false, can_cam, cam_why, cs.baseline_verified, [&] {
        dev_run_camera_op("Verify stock baseline (" + c.id + ")", [c](Camera& cam, TestSession& s) {
          return s.verify_stock_baseline(cam, &c);
        });
      });
      step_cell(1, "2. Apply & verify", true, can_apply, apply_why, cs.applied_ok, [&] {
        dev_run_camera_op("Apply & verify (" + c.id + ")", [c](Camera& cam, TestSession& s) {
          return s.apply_case(cam, c);
        });
      });
      step_cell(2, "3. Re-read state", false, can_cam, cam_why, cs.readback_verified, [&] {
        dev_run_camera_op("Read back (" + c.id + ")", [c](Camera& cam, TestSession& s) {
          return s.readback_verify(cam, c);
        });
      });
      step_cell(3, "4. Restore stock", false, can_cam, cam_why, cs.restored_verified, [&] {
        dev_run_camera_op("Restore stock (" + c.id + ")", [c](Camera& cam, TestSession& s) {
          return s.restore_stock(cam, &c);
        });
      });
      ImGui::EndTable();
    }

    VSpace(6);
    if (disclosure_row("##proc_steps_hdr", "Procedure steps", &dev_steps_open_, sc)) {
      VSpace(4);
      if (ImGui::BeginTable("##steps_tbl", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("who", ImGuiTableColumnFlags_WidthFixed, 92 * sc);
        ImGui::TableSetupColumn("desc", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        for (size_t i = 0; i < c.steps.size(); ++i) {
          auto it = test_plan_.step_templates.find(c.steps[i]);
          bool is_auto = (it != test_plan_.step_templates.end() && it->second.automated);
          const char* lbl = (it != test_plan_.step_templates.end()) ? it->second.label.c_str() : c.steps[i].c_str();
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          ImGui::PushFont(fonts().mono, size::Small);
          TextColored(is_auto ? col::TextDim : col::Accent, "%zu. %s", i + 1, is_auto ? "Auto" : "Tester");
          ImGui::PopFont();
          ImGui::TableSetColumnIndex(1);
          TextSmallWrappedDim("%s", lbl);
        }
        ImGui::EndTable();
      }
    }

    draw_divider(sc);

    // --- Band C: Clip Verification & Manual Observations ---
    SectionLabel("CLIP EVIDENCE (FFPROBE / FFMPEG)");
    VSpace(4);
    if (SecondaryButton("Attach & verify clip...", {0, 0}, !b)) {
      bool do_full = dev_full_decode_;
      TestCaseDef c_copy = c;
      show_dialog(false, [c_copy, do_full](App& a, std::string picked) {
        if (picked.empty() || !a.test_session_) return;
        TestSession snap = *a.test_session_;
        a.jobs_.submit(
            "Verifying clip (" + c_copy.id + ")",
            [&a, snap, c_copy, p = fs::path(picked), do_full](JobContext& ctx) mutable -> Status {
              ctx.progress("Hashing SHA-256 & running ffprobe...", -1.f);
              auto res = snap.attach_and_verify_clip(c_copy, p, do_full);
              if (!res) return err(res.error());
              ctx.post([&a, snap = std::move(snap)]() mutable {
                a.test_session_ = std::move(snap);
              });
              return {};
            },
            false, false);
      });
    }
    Flow(CheckWidth("Full ffmpeg decode (for promotion)"));
    Check("Full ffmpeg decode (for promotion)", &dev_full_decode_);

    VSpace(4);
    if (cs.clips.empty()) {
      TextSmallDim(c.clip_required ? "No clip attached yet (required to pass)."
                                   : "No clip attached (optional for this case).");
    } else if (ImGui::BeginTable("##clips_ev_tbl", narrow_ ? 2 : 4,
                                 ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch, 1.3f);
      ImGui::TableSetupColumn("Stream", ImGuiTableColumnFlags_WidthStretch, 1.5f);
      if (!narrow_) {
        ImGui::TableSetupColumn("SHA-256", ImGuiTableColumnFlags_WidthStretch, 1.1f);
        ImGui::TableSetupColumn("Check", ImGuiTableColumnFlags_WidthFixed, 88 * sc);
      }
      ImGui::TableHeadersRow();
      for (const auto& cl : cs.clips) {
        bool cl_ok = cl.probe_ok && cl.failed_checks.empty() && (!cl.full_decode_ran || cl.full_decode_ok);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::PushFont(fonts().mono, size::Small);
        ImGui::TextUnformatted(cl.filename.c_str());
        ImGui::PopFont();
        ImGui::TableSetColumnIndex(1);
        ImGui::PushFont(fonts().mono, size::Small);
        TextSmallDim("%ux%u  %.2ffps  %.1fs  %s", cl.width, cl.height, cl.fps, cl.duration_s, cl.codec.c_str());
        ImGui::PopFont();
        if (!narrow_) {
          ImGui::TableSetColumnIndex(2);
          ImGui::PushFont(fonts().mono, size::Small);
          TextSmallDim("%.12s...", cl.sha256.c_str());
          ImGui::PopFont();
          ImGui::TableSetColumnIndex(3);
          ImGui::PushFont(fonts().mono, size::Small);
          TextColored(cl_ok ? col::Ok : col::Bad, "%s",
                      cl_ok ? (cl.full_decode_ran ? "Probe+Dec" : "Probe OK") : "Failed");
          ImGui::PopFont();
        }
      }
      ImGui::EndTable();
    }

    draw_divider(sc);

    SectionLabel("MANUAL OBSERVATIONS");
    VSpace(4);
    if (!c.required_manual_checks.empty() &&
        ImGui::BeginTable("##man_obs_tbl", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("obs", ImGuiTableColumnFlags_WidthStretch, 1.0f);
      ImGui::TableSetupColumn("ctrl", ImGuiTableColumnFlags_WidthFixed, 178 * sc);
      for (const auto& mname : c.required_manual_checks) {
        ManualCheckVal mv = cs.manual_checks.count(mname) ? cs.manual_checks[mname] : ManualCheckVal::NotRun;
        int cur_idx = (mv == ManualCheckVal::Pass) ? 0 : (mv == ManualCheckVal::Fail) ? 1 : 2;
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        float row_y = ImGui::GetCursorPosY();
        ImGui::SetCursorPosY(row_y + (28 * sc - ImGui::GetTextLineHeight()) * 0.5f);
        ImGui::TextWrapped("%s", humanize(mname).c_str());
        ImGui::TableSetColumnIndex(1);
        int picked = segmented_tri_state(mname.c_str(), cur_idx, sc);
        if (picked == 0) sess.set_manual_check(c, mname, ManualCheckVal::Pass);
        else if (picked == 1) sess.set_manual_check(c, mname, ManualCheckVal::Fail);
        else if (picked == 2) sess.set_manual_check(c, mname, ManualCheckVal::NotRun);
      }
      ImGui::EndTable();
    }
    VSpace(6);
    TextSmallDim("Observation notes");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputTextWithHint("##man_notes", narrow_ ? "Artifacts, sync, geometry..." : "Geometry, visual artifacts, audio sync, processing change...",
                                 dev_case_notes_buf_, sizeof dev_case_notes_buf_)) {
      cs.manual_notes = dev_case_notes_buf_;
      (void)sess.save();
    }

    draw_divider(sc);

    // --- Band D: Verdict Controls ---
    SectionLabel("VERDICT");
    VSpace(4);
    TextSmallDim("Fail or blocked reason (optional)");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##fail_reason", narrow_ ? "What failed or blocked it" : "Describe the failure or what blocked the case...",
                             dev_fail_buf_, sizeof dev_fail_buf_);
    VSpace(8);

    std::string why_not;
    bool pass_ok = sess.can_mark_pass(c, dev_full_decode_, &why_not);
    GridButton verdict[3] = {{"Mark Pass", 0, pass_ok, why_not.c_str()},
                             {"Mark Fail", 2, true, nullptr},
                             {"Mark Blocked", 1, true, nullptr}};
    int v = button_row(verdict, 3, sc);
    if (v == 0) {
      (void)sess.mark_pass(c, dev_full_decode_);
    } else if (v == 1) {
      std::string r = dev_fail_buf_[0] ? std::string(dev_fail_buf_) : std::string("Failed on bench");
      sess.mark_fail(c, r);
    } else if (v == 2) {
      std::string r = dev_fail_buf_[0] ? std::string(dev_fail_buf_) : std::string("Blocked by setup/prerequisite");
      sess.mark_blocked(c, r);
    }
    VSpace(4);
    if (SecondaryButton("Next case", {ImGui::GetContentRegionAvail().x, 0}, !filtered.empty())) {
      for (size_t i = 0; i < filtered.size(); ++i) {
        if (filtered[i]->id == c.id && i + 1 < filtered.size()) {
          sess.active_case_id = filtered[i + 1]->id;
          const auto* nst = sess.find_state(sess.active_case_id);
          copy_str(dev_case_notes_buf_, sizeof dev_case_notes_buf_, nst ? nst->manual_notes : "");
          copy_str(dev_fail_buf_, sizeof dev_fail_buf_, nst ? nst->fail_reason : "");
          (void)sess.save();
          break;
        }
      }
    }
    if (!pass_ok) {
      VSpace(4);
      TextSmallWrappedDim("Cannot mark Pass yet: %s", why_not.c_str());
    }
  }
  EndCard();
  VSpace(12);

  // =========================================================================
  // 3. TEST CASE TABLE BELOW (flush 50/50 filters + full-width table)
  // =========================================================================
  SectionLabel("TEST CASES");
  BeginCard("##dev_table_card", {0, 0});

  // Compact wrapping summary counts
  ImGui::PushFont(fonts().mono, size::Small);
  TextColored(col::Ok, "Pass %d", n_pass);
  ImGui::SameLine(0, 14 * sc);
  TextColored(n_fail ? col::Bad : col::TextDim, "Fail %d", n_fail);
  ImGui::SameLine(0, 14 * sc);
  TextColored(n_blocked ? col::Warn : col::TextDim, "Blocked %d", n_blocked);
  ImGui::SameLine(0, 14 * sc);
  TextDim("Not run %d   (%zu / %zu)", n_not_run, filtered.size(), test_plan_.cases.size());
  ImGui::PopFont();
  VSpace(6);

  // Flush full-width filter dropdowns (50/50 split on desktop, full width stacked on narrow!)
  static const char* kKindOpts[] = {"All kinds", "Patch effect", "Interactions", "Recording workflow", "Failure & recovery"};
  const char* cur_grp = (dev_group_filter_ == 0 || dev_group_filter_ > static_cast<int>(groups.size()))
                            ? "All setups"
                            : nullptr;
  std::string cur_grp_h = cur_grp ? cur_grp : humanize(groups[static_cast<size_t>(dev_group_filter_ - 1)]);
  if (ImGui::BeginTable("##dev_filters", narrow_ ? 1 : 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX)) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::Combo("##dev_kind", &dev_kind_filter_, kKindOpts, 5);
    if (!narrow_) ImGui::TableSetColumnIndex(1);
    else { ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0); VSpace(4); }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##dev_grp", cur_grp_h.c_str())) {
      if (ImGui::Selectable("All setups", dev_group_filter_ == 0)) dev_group_filter_ = 0;
      for (size_t i = 0; i < groups.size(); ++i) {
        bool sel = (dev_group_filter_ == static_cast<int>(i + 1));
        if (ImGui::Selectable(humanize(groups[i]).c_str(), sel)) dev_group_filter_ = static_cast<int>(i + 1);
      }
      ImGui::EndCombo();
    }
    ImGui::EndTable();
  }
  VSpace(8);

  // No scroll area of its own: a list inside a scrolling page traps the finger.
  ImGuiTableFlags kTbl = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp;
  int ncols = narrow_ ? 2 : 4;
  if (ImGui::BeginTable("##cases_tbl", ncols, kTbl)) {
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 76 * sc);
    ImGui::TableSetupColumn("Case",   ImGuiTableColumnFlags_WidthStretch, 2.4f);
    if (!narrow_) {
      ImGui::TableSetupColumn("Kind",  ImGuiTableColumnFlags_WidthStretch, 0.9f);
      ImGui::TableSetupColumn("Setup", ImGuiTableColumnFlags_WidthStretch, 1.1f);
    }
    ImGui::TableHeadersRow();

    for (const TestCaseDef* cp : filtered) {
      CaseOutcome eff = sess.effective_outcome(*cp);
      bool is_sel = (active && active->id == cp->id);
      ImGui::TableNextRow();
      if (is_sel) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, accent_alpha(28));
      ImGui::PushID(cp->id.c_str());

      ImGui::TableSetColumnIndex(0);
      ImGui::PushFont(fonts().mono, size::Small);
      ImGui::PushStyleColor(ImGuiCol_Text, outcome_color(eff));
      if (ImGui::Selectable(outcome_label(eff), is_sel, ImGuiSelectableFlags_SpanAllColumns)) {
        sess.active_case_id = cp->id;
        const auto* st = sess.find_state(cp->id);
        copy_str(dev_case_notes_buf_, sizeof dev_case_notes_buf_, st ? st->manual_notes : "");
        copy_str(dev_fail_buf_, sizeof dev_fail_buf_, st ? st->fail_reason : "");
        (void)sess.save();
      }
      ImGui::PopStyleColor();
      ImGui::PopFont();

      ImGui::TableSetColumnIndex(1);
      ImGui::PushFont(is_sel ? fonts().bold : fonts().body, size::Small);
      ImGui::TextWrapped("%s", cp->title.c_str());
      ImGui::PopFont();

      if (!narrow_) {
        ImGui::TableSetColumnIndex(2);
        TextSmallDim("%s", kind_label(cp->kind));
        ImGui::TableSetColumnIndex(3);
        TextSmallWrappedDim("%s", humanize(cp->setup_group).c_str());
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  EndCard();
}

}  // namespace lb::ui

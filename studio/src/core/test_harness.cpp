#include "core/test_harness.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <set>
#include <sstream>

#include "core/log.h"
#include "core/raw_dng.h"
#include "core/sha256.h"
#include "lb_assets.h"
#include "nlohmann/json.hpp"
#include "platform/platform.h"

namespace lb {

namespace fs = std::filesystem;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

std::string now_utc_iso() {
  std::time_t t = std::time(nullptr);
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}

std::string make_session_id() {
  std::time_t t = std::time(nullptr);
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  char buf[32];
  std::strftime(buf, sizeof buf, "bench-%Y%m%d-%H%M%S", &tm);
  return buf;
}

double parse_fps_str(const std::string& frac) {
  if (frac.empty() || frac == "0/0") return 0.0;
  auto slash = frac.find('/');
  try {
    if (slash == std::string::npos) return std::stod(frac);
    double n = std::stod(frac.substr(0, slash));
    double d = std::stod(frac.substr(slash + 1));
    return d != 0.0 ? (n / d) : 0.0;
  } catch (...) {
    return 0.0;
  }
}

std::string to_lower(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool is_all_stock(const CameraStatus& st) {
  if (!st.pre.ok) return false;
  if (!st.modes_known || !st.modes.empty() || st.modes_active) return false;
  for (const auto& [pid, ch] : st.patch_states) {
    if (ch != 0) return false;
  }
  return true;
}

std::string format_camera_fw(const Preconditions& pre) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "0x%04X (FW %u.%u)", pre.fw16, (pre.fw16 >> 8) & 0xFFU, pre.fw16 & 0xFFU);
  return buf;
}

Result<TestPlan> parse_test_plan_text(const std::string& text) {
  try {
    json j = json::parse(text);
    TestPlan plan;
    plan.schema = j.value("schema", "");
    plan.plan_version = j.value("plan_version", "");
    if (plan.schema != "lightbulb-test-plan-v1") {
      return err("Unsupported test plan schema: " + plan.schema);
    }
    if (j.contains("step_templates") && j["step_templates"].is_object()) {
      for (auto it = j["step_templates"].begin(); it != j["step_templates"].end(); ++it) {
        StepTemplate st;
        st.id = it.key();
        st.action = it.value().value("action", "");
        st.automated = it.value().value("automated", false);
        st.label = it.value().value("label", "");
        plan.step_templates[st.id] = std::move(st);
      }
    }
    if (j.contains("cases") && j["cases"].is_array()) {
      for (const auto& jc : j["cases"]) {
        TestCaseDef c;
        c.id = jc.value("id", "");
        c.kind = case_kind_from_str(jc.value("kind", "patch_effect"));
        c.title = jc.value("title", "");
        c.setup_group = jc.value("setup_group", "general");
        c.preserves_order = jc.value("preserves_order", false);
        c.prerequisites = jc.value("prerequisites", std::vector<std::string>{});
        c.steps = jc.value("steps", std::vector<std::string>{});
        c.required_manual_checks = jc.value("required_manual_checks", std::vector<std::string>{});
        c.claim_boundary = jc.value("claim_boundary", "");
        c.known_stock_impact = jc.value("known_stock_impact", "");

        if (jc.contains("target") && jc["target"].is_object()) {
          const auto& t = jc["target"];
          c.target_type = t.value("type", "");
          c.patch_id = t.value("patch_id", "");
          c.patch_choice = t.value("choice", 0);
          c.patch_choice_label = t.value("choice_label", "");
          c.mode_id = t.value("mode_id", "");
          c.first_mode = t.value("first_mode", "");
          c.second_mode = t.value("second_mode", "");
          c.combo_patches = t.value("patches", std::map<std::string, int>{});
          c.combo_modes = t.value("modes", std::vector<std::string>{});
          c.fault_kind = t.value("fault", "");
        }
        if (jc.contains("expected") && jc["expected"].is_object()) {
          const auto& e = jc["expected"];
          c.readback_matches = e.value("readback_matches", true);
          c.clip_required = e.value("clip_required", false);
          c.full_decode_for_promotion = e.value("full_decode_for_promotion", false);
          c.stock_restored = e.value("stock_restored", true);
          c.conflict_detected = e.value("conflict_detected", false);
          if (e.contains("ffprobe") && e["ffprobe"].is_object()) {
            const auto& fp = e["ffprobe"];
            c.probe_exp.width = fp.value("width", 0);
            c.probe_exp.height = fp.value("height", 0);
            c.probe_exp.fps = fp.value("fps", 0.0);
            c.probe_exp.min_duration_s = fp.value("min_duration_s", 0.0);
            c.probe_exp.min_bitrate_mbps = fp.value("min_bitrate_mbps", 0.0);
            c.probe_exp.codec_contains = fp.value("codec_contains", "");
            c.probe_exp.container = fp.value("container", "");
          }
        }
        plan.cases.push_back(std::move(c));
      }
    }
    return plan;
  } catch (const std::exception& e) {
    return err(std::string("Failed to parse test plan JSON: ") + e.what());
  }
}

json clip_to_json(const ClipEvidence& cl) {
  return json{
      {"filename", cl.filename},
      {"path", cl.path},
      {"size_bytes", cl.size_bytes},
      {"sha256", cl.sha256},
      {"checksum_note", "SHA-256 identifies the file; it does not prove the take passed."},
      {"probe_ran", cl.probe_ran},
      {"probe_ok", cl.probe_ok},
      {"width", cl.width},
      {"height", cl.height},
      {"fps", cl.fps},
      {"duration_s", cl.duration_s},
      {"bitrate_mbps", cl.bitrate_mbps},
      {"codec", cl.codec},
      {"probe_error", cl.probe_error},
      {"full_decode_ran", cl.full_decode_ran},
      {"full_decode_ok", cl.full_decode_ok},
      {"decode_error", cl.decode_error},
      {"failed_checks", cl.failed_checks},
  };
}

ClipEvidence clip_from_json(const json& j) {
  ClipEvidence cl;
  cl.filename = j.value("filename", "");
  cl.path = j.value("path", "");
  cl.size_bytes = j.value("size_bytes", uint64_t{0});
  cl.sha256 = j.value("sha256", "");
  cl.probe_ran = j.value("probe_ran", false);
  cl.probe_ok = j.value("probe_ok", false);
  cl.width = j.value("width", uint32_t{0});
  cl.height = j.value("height", uint32_t{0});
  cl.fps = j.value("fps", 0.0);
  cl.duration_s = j.value("duration_s", 0.0);
  cl.bitrate_mbps = j.value("bitrate_mbps", 0.0);
  cl.codec = j.value("codec", "");
  cl.probe_error = j.value("probe_error", "");
  cl.full_decode_ran = j.value("full_decode_ran", false);
  cl.full_decode_ok = j.value("full_decode_ok", false);
  cl.decode_error = j.value("decode_error", "");
  cl.failed_checks = j.value("failed_checks", std::vector<std::string>{});
  return cl;
}

json case_state_to_json(const CaseState& st) {
  json man = json::object();
  for (const auto& [k, v] : st.manual_checks) man[k] = to_string(v);
  json clips = json::array();
  for (const auto& cl : st.clips) clips.push_back(clip_to_json(cl));
  return json{
      {"case_id", st.case_id},
      {"outcome", to_string(st.outcome)},
      {"current_step", st.current_step},
      {"baseline_verified", st.baseline_verified},
      {"applied_ok", st.applied_ok},
      {"readback_verified", st.readback_verified},
      {"restored_verified", st.restored_verified},
      {"conflict_verified", st.conflict_verified},
      {"requested_patches", st.requested_patches},
      {"observed_patches", st.observed_patches},
      {"requested_modes", st.requested_modes},
      {"observed_modes", st.observed_modes},
      {"clips", clips},
      {"manual_checks", man},
      {"manual_notes", st.manual_notes},
      {"log_excerpt", st.log_excerpt},
      {"block_reason", st.block_reason},
      {"fail_reason", st.fail_reason},
      {"scope_boundary", st.scope_boundary},
      {"updated_utc", st.updated_utc},
  };
}

CaseState case_state_from_json(const json& j) {
  CaseState st;
  st.case_id = j.value("case_id", "");
  st.outcome = case_outcome_from_str(j.value("outcome", "not_run"));
  st.current_step = j.value("current_step", 0);
  st.baseline_verified = j.value("baseline_verified", false);
  st.applied_ok = j.value("applied_ok", false);
  st.readback_verified = j.value("readback_verified", false);
  st.restored_verified = j.value("restored_verified", false);
  st.conflict_verified = j.value("conflict_verified", false);
  st.requested_patches = j.value("requested_patches", std::map<std::string, int>{});
  st.observed_patches = j.value("observed_patches", std::map<std::string, int>{});
  st.requested_modes = j.value("requested_modes", std::vector<std::string>{});
  st.observed_modes = j.value("observed_modes", std::vector<std::string>{});
  if (j.contains("clips") && j["clips"].is_array()) {
    for (const auto& jc : j["clips"]) st.clips.push_back(clip_from_json(jc));
  }
  if (j.contains("manual_checks") && j["manual_checks"].is_object()) {
    for (auto it = j["manual_checks"].begin(); it != j["manual_checks"].end(); ++it) {
      st.manual_checks[it.key()] = manual_check_from_str(it.value().get<std::string>());
    }
  }
  st.manual_notes = j.value("manual_notes", "");
  st.log_excerpt = j.value("log_excerpt", "");
  st.block_reason = j.value("block_reason", "");
  st.fail_reason = j.value("fail_reason", "");
  st.scope_boundary = j.value("scope_boundary", "");
  st.updated_utc = j.value("updated_utc", "");
  return st;
}

void build_case_targets(const TestCaseDef& c, Selections& sel, ModeSet& modes) {
  sel.clear();
  modes.clear();
  if (c.target_type == "patch" && !c.patch_id.empty()) {
    sel.emplace_back(c.patch_id, c.patch_choice);
  } else if (c.target_type == "mode" && !c.mode_id.empty()) {
    modes.insert(c.mode_id);
  } else if (c.target_type == "combo" || c.target_type == "workflow" || c.target_type == "failure") {
    for (const auto& [pid, ch] : c.combo_patches) sel.emplace_back(pid, ch);
    for (const auto& mid : c.combo_modes) modes.insert(mid);
  }
}

void record_requested(CaseState& st, const Selections& sel, const ModeSet& modes) {
  st.requested_patches.clear();
  for (const auto& [pid, ch] : sel) st.requested_patches[pid] = ch;
  st.requested_modes.assign(modes.begin(), modes.end());
}

void record_observed(CaseState& st, const CameraStatus& cst) {
  st.observed_patches = cst.patch_states;
  st.observed_modes.assign(cst.modes.begin(), cst.modes.end());
}

bool observed_matches_requested(const CaseState& st, const CameraStatus& cst, std::string& mismatch_out) {
  if (!cst.pre.ok) {
    mismatch_out = "Camera preconditions failed on readback";
    return false;
  }
  for (const auto& [pid, req_ch] : st.requested_patches) {
    auto it = cst.patch_states.find(pid);
    int obs_ch = (it != cst.patch_states.end()) ? it->second : -1;
    if (obs_ch != req_ch) {
      mismatch_out = "Patch '" + pid + "' mismatch: requested choice " + std::to_string(req_ch) +
                     ", observed " + std::to_string(obs_ch);
      return false;
    }
  }
  if (!st.requested_modes.empty()) {
    if (!cst.modes_known) {
      mismatch_out = "Camera recording mode state unknown on readback";
      return false;
    }
    std::set<std::string> req_set(st.requested_modes.begin(), st.requested_modes.end());
    if (cst.modes != req_set) {
      mismatch_out = "Recording modes mismatch on readback";
      return false;
    }
  }
  return true;
}

}  // namespace

const char* to_string(CaseKind k) {
  switch (k) {
    case CaseKind::PatchEffect: return "patch_effect";
    case CaseKind::Interaction: return "interaction";
    case CaseKind::RecordingWorkflow: return "recording_workflow";
    case CaseKind::FailureRecovery: return "failure_recovery";
  }
  return "patch_effect";
}

const char* to_string(CaseOutcome o) {
  switch (o) {
    case CaseOutcome::NotRun: return "not_run";
    case CaseOutcome::Pass: return "pass";
    case CaseOutcome::Fail: return "fail";
    case CaseOutcome::Blocked: return "blocked";
  }
  return "not_run";
}

const char* to_string(CameraTrust t) {
  switch (t) {
    case CameraTrust::Unknown: return "unknown";
    case CameraTrust::VerifiedStock: return "verified_stock";
    case CameraTrust::VerifiedPatched: return "verified_patched";
  }
  return "unknown";
}

const char* to_string(EvidenceTier t) {
  return t == EvidenceTier::Physical ? "physical" : "simulated";
}

const char* to_string(ManualCheckVal v) {
  switch (v) {
    case ManualCheckVal::NotRun: return "not_run";
    case ManualCheckVal::Pass: return "pass";
    case ManualCheckVal::Fail: return "fail";
  }
  return "not_run";
}

CaseKind case_kind_from_str(const std::string& s) {
  if (s == "interaction") return CaseKind::Interaction;
  if (s == "recording_workflow") return CaseKind::RecordingWorkflow;
  if (s == "failure_recovery") return CaseKind::FailureRecovery;
  return CaseKind::PatchEffect;
}

CaseOutcome case_outcome_from_str(const std::string& s) {
  if (s == "pass") return CaseOutcome::Pass;
  if (s == "fail") return CaseOutcome::Fail;
  if (s == "blocked") return CaseOutcome::Blocked;
  return CaseOutcome::NotRun;
}

CameraTrust camera_trust_from_str(const std::string& s) {
  if (s == "verified_stock") return CameraTrust::VerifiedStock;
  if (s == "verified_patched") return CameraTrust::VerifiedPatched;
  return CameraTrust::Unknown;
}

EvidenceTier evidence_tier_from_str(const std::string& s) {
  return s == "simulated" ? EvidenceTier::Simulated : EvidenceTier::Physical;
}

ManualCheckVal manual_check_from_str(const std::string& s) {
  if (s == "pass") return ManualCheckVal::Pass;
  if (s == "fail") return ManualCheckVal::Fail;
  return ManualCheckVal::NotRun;
}

const TestCaseDef* TestPlan::find(const std::string& id) const {
  for (const auto& c : cases)
    if (c.id == id) return &c;
  return nullptr;
}

std::vector<std::string> TestPlan::setup_groups() const {
  std::vector<std::string> out;
  std::set<std::string> seen;
  for (const auto& c : cases) {
    if (!c.setup_group.empty() && seen.insert(c.setup_group).second) out.push_back(c.setup_group);
  }
  return out;
}

std::vector<std::string> TestPlan::validate(const Catalog& cat, const ModeCatalog& modes) const {
  std::vector<std::string> errs;
  if (schema != "lightbulb-test-plan-v1") errs.push_back("Unexpected plan schema: " + schema);

  std::set<std::string> seen_ids;
  std::set<std::pair<std::string, int>> covered_patches;
  std::set<std::string> covered_modes;
  std::set<std::pair<std::string, std::string>> covered_conflicts;

  for (const auto& c : cases) {
    if (c.id.empty()) { errs.push_back("Empty case id"); continue; }
    if (!seen_ids.insert(c.id).second) errs.push_back("Duplicate case id: " + c.id);
    for (const auto& s : c.steps) {
      if (!step_templates.count(s)) errs.push_back(c.id + ": unknown step template " + s);
    }
    if (c.target_type == "patch") {
      const Patch* p = cat.find(c.patch_id);
      if (!p) errs.push_back(c.id + ": unknown patch_id " + c.patch_id);
      else if (c.patch_choice < 1 || c.patch_choice >= static_cast<int>(p->choices.size()))
        errs.push_back(c.id + ": invalid choice for " + c.patch_id);
      else covered_patches.insert({c.patch_id, c.patch_choice});
    } else if (c.target_type == "mode") {
      if (!modes.find(c.mode_id)) errs.push_back(c.id + ": unknown mode_id " + c.mode_id);
      else covered_modes.insert(c.mode_id);
    } else if (c.target_type == "conflict_pair") {
      if (!modes.find(c.first_mode)) errs.push_back(c.id + ": unknown first_mode " + c.first_mode);
      if (!modes.find(c.second_mode)) errs.push_back(c.id + ": unknown second_mode " + c.second_mode);
      covered_conflicts.insert({c.first_mode, c.second_mode});
    } else if (c.target_type == "combo" || c.target_type == "workflow" || c.target_type == "failure") {
      for (const auto& [pid, ch] : c.combo_patches) {
        const Patch* p = cat.find(pid);
        if (!p) errs.push_back(c.id + ": unknown combo patch " + pid);
        else if (ch < 0 || ch >= static_cast<int>(p->choices.size()))
          errs.push_back(c.id + ": invalid combo choice for " + pid);
      }
      for (const auto& mid : c.combo_modes) {
        if (!modes.find(mid)) errs.push_back(c.id + ": unknown combo mode " + mid);
      }
    }
  }

  for (const auto& p : cat.patches) {
    for (int ch = 1; ch < static_cast<int>(p.choices.size()); ++ch) {
      if (!covered_patches.count({p.id, ch})) {
        errs.push_back("Missing patch_effect coverage for " + p.id + " choice " + std::to_string(ch));
      }
    }
  }
  for (const auto& m : modes.modes) {
    if (!covered_modes.count(m.id)) errs.push_back("Missing patch_effect coverage for mode " + m.id);
    for (const auto& other : hard_conflicts(modes, m.id)) {
      if (!covered_conflicts.count({m.id, other}))
        errs.push_back("Missing conflict order " + m.id + " -> " + other);
      if (!covered_conflicts.count({other, m.id}))
        errs.push_back("Missing conflict order " + other + " -> " + m.id);
    }
  }
  return errs;
}

Result<TestPlan> load_test_plan(const fs::path& repo_root) {
  if (!repo_root.empty()) {
    std::error_code ec;
    fs::path p = repo_root / "docs" / "testing" / "plan.json";
    if (fs::is_regular_file(p, ec)) {
      std::ifstream f(p, std::ios::binary);
      if (f) {
        std::stringstream ss;
        ss << f.rdbuf();
        if (auto r = parse_test_plan_text(ss.str())) return r;
      }
    }
  }
  auto bytes = lb::assets::test_plan_json();
  std::string embedded(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  return parse_test_plan_text(embedded);
}

const TestPlan& builtin_test_plan() {
  static TestPlan p = [] {
    auto r = load_test_plan();
    return r ? *r : TestPlan{};
  }();
  return p;
}

// =========================================================================
// TestSession
// =========================================================================

TestSession TestSession::create_new(const TestPlan& plan, const BenchConditions& cond,
                                    EvidenceTier tier, const fs::path& file) {
  TestSession s;
  s.session_id = make_session_id();
  s.created_utc = now_utc_iso();
  s.updated_utc = s.created_utc;
  s.plan_version = plan.plan_version;
  s.tier = tier;
  s.camera_trust = CameraTrust::Unknown;
  s.trust_note = "Verify stock baseline before running cases";
  s.conditions = cond;
  if (!plan.cases.empty()) s.active_case_id = plan.cases.front().id;
  if (!file.empty()) {
    s.session_file = file;
  } else {
    s.session_file = platform::data_dir() / "test_sessions" / (s.session_id + ".json");
  }
  return s;
}

CaseState& TestSession::state_for(const TestCaseDef& c) {
  auto& st = states[c.id];
  if (st.case_id.empty()) {
    st.case_id = c.id;
    st.scope_boundary = c.claim_boundary;
    for (const auto& m : c.required_manual_checks) {
      st.manual_checks.emplace(m, ManualCheckVal::NotRun);
    }
  }
  return st;
}

const CaseState* TestSession::find_state(const std::string& id) const {
  auto it = states.find(id);
  return it != states.end() ? &it->second : nullptr;
}

CaseOutcome TestSession::effective_outcome(const TestCaseDef& c, std::string* why_blocked) const {
  const CaseState* st = find_state(c.id);
  if (st && st->outcome != CaseOutcome::NotRun) {
    if (st->outcome == CaseOutcome::Blocked && why_blocked) *why_blocked = st->block_reason;
    return st->outcome;
  }
  if (camera_trust == CameraTrust::Unknown && c.kind != CaseKind::FailureRecovery) {
    if (why_blocked) *why_blocked = "Camera state unknown (" + trust_note + ") — run Recovery / verify stock baseline";
    return CaseOutcome::Blocked;
  }
  return CaseOutcome::NotRun;
}

Status TestSession::save() const {
  if (session_file.empty()) return {};
  json j_states = json::object();
  for (const auto& [cid, st] : states) j_states[cid] = case_state_to_json(st);
  json j{
      {"schema", "lightbulb-test-session-v1"},
      {"session_id", session_id},
      {"created_utc", created_utc},
      {"updated_utc", now_utc_iso()},
      {"plan_version", plan_version},
      {"evidence_tier", to_string(tier)},
      {"camera_trust", to_string(camera_trust)},
      {"trust_note", trust_note},
      {"active_case_id", active_case_id},
      {"conditions", {
          {"card_model", conditions.card_model},
          {"media_fs", conditions.media_fs},
          {"ambient_c", conditions.ambient_c},
          {"notes", conditions.notes},
          {"studio_version", conditions.studio_version},
          {"bulb_sha256", conditions.bulb_sha256},
          {"camera_model", conditions.camera_model},
          {"camera_fw", conditions.camera_fw},
      }},
      {"states", j_states},
  };
  std::error_code ec;
  fs::create_directories(session_file.parent_path(), ec);
  fs::path tmp = session_file;
  tmp += ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return err("Cannot write session file: " + tmp.string());
    f << j.dump(2) << "\n";
    if (!f.flush()) return err("Failed flushing session file: " + tmp.string());
  }
  return platform::atomic_replace(tmp, session_file);
}

Result<TestSession> TestSession::load(const fs::path& file) {
  std::ifstream f(file, std::ios::binary);
  if (!f) return err("Cannot open session file: " + file.string());
  try {
    json j = json::parse(f);
    if (j.value("schema", "") != "lightbulb-test-session-v1") {
      return err("Not a Lightbulb test session file");
    }
    TestSession s;
    s.session_id = j.value("session_id", "");
    s.created_utc = j.value("created_utc", "");
    s.updated_utc = j.value("updated_utc", "");
    s.plan_version = j.value("plan_version", "");
    s.tier = evidence_tier_from_str(j.value("evidence_tier", "physical"));
    s.camera_trust = camera_trust_from_str(j.value("camera_trust", "unknown"));
    s.trust_note = j.value("trust_note", "");
    s.active_case_id = j.value("active_case_id", "");
    s.session_file = file;
    if (j.contains("conditions") && j["conditions"].is_object()) {
      const auto& c = j["conditions"];
      s.conditions.card_model = c.value("card_model", "");
      s.conditions.media_fs = c.value("media_fs", "exFAT");
      s.conditions.ambient_c = c.value("ambient_c", "22C");
      s.conditions.notes = c.value("notes", "");
      s.conditions.studio_version = c.value("studio_version", "");
      s.conditions.bulb_sha256 = c.value("bulb_sha256", "");
      s.conditions.camera_model = c.value("camera_model", "");
      s.conditions.camera_fw = c.value("camera_fw", "");
    }
    if (j.contains("states") && j["states"].is_object()) {
      for (auto it = j["states"].begin(); it != j["states"].end(); ++it) {
        s.states[it.key()] = case_state_from_json(it.value());
      }
    }
    return s;
  } catch (const std::exception& e) {
    return err(std::string("Corrupt test session file: ") + e.what());
  }
}

std::vector<fs::path> TestSession::list_saved_sessions() {
  std::vector<fs::path> out;
  std::error_code ec;
  fs::path dir = platform::data_dir() / "test_sessions";
  if (!fs::is_directory(dir, ec)) return out;
  for (const auto& ent : fs::directory_iterator(dir, ec)) {
    if (ent.is_regular_file(ec) && ent.path().extension() == ".json") out.push_back(ent.path());
  }
  std::sort(out.begin(), out.end(), [](const fs::path& a, const fs::path& b) {
    return a.filename().string() > b.filename().string();
  });
  return out;
}

Status TestSession::verify_stock_baseline(Camera& cam, const TestCaseDef* active_case) {
  auto st_res = cam.status();
  if (!st_res) {
    camera_trust = CameraTrust::Unknown;
    trust_note = "Status read failed: " + st_res.error();
    (void)save();
    return err(trust_note);
  }
  const auto& cst = *st_res;
  tier = cst.mock ? EvidenceTier::Simulated : EvidenceTier::Physical;
  conditions.camera_model = cst.pre.model == 0x0522 ? "DC-S5M2" : ("0x" + std::to_string(cst.pre.model));
  conditions.camera_fw = format_camera_fw(cst.pre);

  if (!is_all_stock(cst)) {
    camera_trust = CameraTrust::Unknown;
    trust_note = "Camera is not at stock baseline (restore stock first)";
    if (active_case) {
      auto& cs = state_for(*active_case);
      record_observed(cs, cst);
      cs.baseline_verified = false;
      cs.updated_utc = now_utc_iso();
    }
    (void)save();
    return err(trust_note);
  }

  camera_trust = CameraTrust::VerifiedStock;
  trust_note = "Verified stock baseline via live readback";
  if (active_case) {
    auto& cs = state_for(*active_case);
    record_observed(cs, cst);
    cs.baseline_verified = true;
    cs.current_step = std::max(cs.current_step, 1);
    cs.updated_utc = now_utc_iso();
  }
  updated_utc = now_utc_iso();
  (void)save();
  return {};
}

Status TestSession::apply_case(Camera& cam, const TestCaseDef& c) {
  auto& cs = state_for(c);
  cs.updated_utc = now_utc_iso();

  if (camera_trust == CameraTrust::Unknown) {
    cs.outcome = CaseOutcome::Blocked;
    cs.block_reason = "Camera state unknown (" + trust_note + ") — run Recovery and verify stock baseline first";
    (void)save();
    return err(cs.block_reason);
  }

  // Conflict-pair interaction test: activate first_mode, verify, then verify conflict guard against second_mode!
  if (c.target_type == "conflict_pair") {
    ModeSet m1{c.first_mode};
    ModeSet both{c.first_mode, c.second_mode};
    cs.requested_modes = {c.first_mode, c.second_mode};
    auto r1 = cam.set_modes(m1, {}, false);
    if (!r1) {
      camera_trust = CameraTrust::Unknown;
      trust_note = "First mode apply failed: " + r1.error();
      cs.applied_ok = false;
      cs.fail_reason = trust_note;
      (void)save();
      return err(trust_note);
    }
    std::string cerr = modes_conflict_error(builtin_modes(), both);
    auto r2 = cam.set_modes(both, {}, false);
    // Expected: production conflict guard refuses both simultaneously!
    bool rejected = (!cerr.empty() && !r2);
    auto post_st = cam.status();
    if (!post_st) {
      camera_trust = CameraTrust::Unknown;
      trust_note = "Readback failed during conflict test: " + post_st.error();
      (void)save();
      return err(trust_note);
    }
    tier = post_st->mock ? EvidenceTier::Simulated : EvidenceTier::Physical;
    record_observed(cs, *post_st);
    cs.conflict_verified = rejected && post_st->modes == m1;
    cs.applied_ok = cs.conflict_verified;
    cs.readback_verified = cs.conflict_verified;
    camera_trust = cs.conflict_verified ? CameraTrust::VerifiedPatched : CameraTrust::Unknown;
    trust_note = cs.conflict_verified ? ("Conflict guard rejected " + c.second_mode + " cleanly while keeping " + c.first_mode)
                                      : "Conflict guard failed or corrupted active mode state";
    cs.current_step = std::max(cs.current_step, 3);
    (void)save();
    return cs.conflict_verified ? Status{} : err(trust_note);
  }

  Selections sel;
  ModeSet modes;
  build_case_targets(c, sel, modes);
  record_requested(cs, sel, modes);

  if (!sel.empty()) {
    auto ar = cam.apply(sel, false);
    if (!ar) {
      camera_trust = CameraTrust::Unknown;
      trust_note = "Apply failed: " + ar.error();
      cs.applied_ok = false;
      cs.readback_verified = false;
      cs.fail_reason = trust_note;
      (void)save();
      return err(trust_note);
    }
    if (!ar->verify_failed.empty()) {
      camera_trust = CameraTrust::Unknown;
      trust_note = "Partial apply / verify failed: " + ar->verify_failed.front();
      cs.applied_ok = false;
      cs.readback_verified = false;
      cs.fail_reason = trust_note;
      (void)save();
      return err(trust_note);
    }
  }
  if (!modes.empty()) {
    auto mr = cam.set_modes(modes, sel, false);
    if (!mr) {
      camera_trust = CameraTrust::Unknown;
      trust_note = "Mode apply failed: " + mr.error();
      cs.applied_ok = false;
      cs.readback_verified = false;
      cs.fail_reason = trust_note;
      (void)save();
      return err(trust_note);
    }
  }

  cs.applied_ok = true;
  cs.current_step = std::max(cs.current_step, 2);
  // Immediately verify live readback — USB ACK alone is NEVER proof of camera state!
  return readback_verify(cam, c);
}

Status TestSession::readback_verify(Camera& cam, const TestCaseDef& c) {
  auto& cs = state_for(c);
  auto st_res = cam.status();
  if (!st_res) {
    camera_trust = CameraTrust::Unknown;
    trust_note = "Readback failed: " + st_res.error();
    cs.readback_verified = false;
    cs.fail_reason = trust_note;
    (void)save();
    return err(trust_note);
  }
  const auto& cst = *st_res;
  tier = cst.mock ? EvidenceTier::Simulated : EvidenceTier::Physical;
  record_observed(cs, cst);

  std::string mismatch;
  if (!observed_matches_requested(cs, cst, mismatch)) {
    camera_trust = CameraTrust::Unknown;
    trust_note = "Readback mismatch: " + mismatch;
    cs.readback_verified = false;
    cs.fail_reason = trust_note;
    (void)save();
    return err(trust_note);
  }

  camera_trust = is_all_stock(cst) ? CameraTrust::VerifiedStock : CameraTrust::VerifiedPatched;
  trust_note = "Requested state verified via live readback";
  cs.readback_verified = true;
  cs.current_step = std::max(cs.current_step, 3);
  cs.updated_utc = now_utc_iso();
  (void)save();
  return {};
}

Status TestSession::restore_stock(Camera& cam, const TestCaseDef* active_case) {
  auto r_modes = cam.set_modes({}, {}, false, true);
  auto r_patches = cam.restore_all(false);

  if (!r_modes || !r_patches) {
    camera_trust = CameraTrust::Unknown;
    trust_note = "Restore failed: " + (!r_modes ? r_modes.error() : r_patches.error());
    if (active_case) {
      auto& cs = state_for(*active_case);
      cs.restored_verified = false;
      cs.fail_reason = trust_note;
      cs.updated_utc = now_utc_iso();
    }
    (void)save();
    return err(trust_note);
  }

  // Never trust USB ACK alone: verify actual stock state via live readback!
  auto st_res = cam.status();
  if (!st_res || !is_all_stock(*st_res)) {
    camera_trust = CameraTrust::Unknown;
    trust_note = !st_res ? ("Post-restore readback failed: " + st_res.error())
                         : "Post-restore readback still shows non-stock cells";
    if (active_case) {
      auto& cs = state_for(*active_case);
      if (st_res) record_observed(cs, *st_res);
      cs.restored_verified = false;
      cs.fail_reason = trust_note;
      cs.updated_utc = now_utc_iso();
    }
    (void)save();
    return err(trust_note);
  }

  tier = st_res->mock ? EvidenceTier::Simulated : EvidenceTier::Physical;
  camera_trust = CameraTrust::VerifiedStock;
  trust_note = "Restored and verified stock baseline";
  if (active_case) {
    auto& cs = state_for(*active_case);
    cs.restored_verified = true;
    cs.current_step = std::max(cs.current_step, static_cast<int>(active_case->steps.size()) - 1);
    cs.updated_utc = now_utc_iso();
  }
  updated_utc = now_utc_iso();
  (void)save();
  return {};
}

Status TestSession::run_recovery(Camera& cam) {
  auto rc = restore_stock(cam, nullptr);
  if (!rc) return rc;
  // Clear auto-blocked status only on cases that hadn't already explicitly failed.
  for (auto& [cid, cs] : states) {
    if (cs.outcome == CaseOutcome::Blocked &&
        cs.block_reason.rfind("Camera state unknown", 0) == 0) {
      cs.outcome = CaseOutcome::NotRun;
      cs.block_reason.clear();
    }
  }
  (void)save();
  return {};
}

Result<ClipEvidence> TestSession::attach_and_verify_clip(const TestCaseDef& c, const fs::path& clip_path,
                                                         bool full_decode) {
  std::error_code ec;
  if (!fs::is_regular_file(clip_path, ec)) return err("Clip file not found: " + clip_path.string());

  ClipEvidence ev;
  ev.filename = clip_path.filename().string();
  ev.path = clip_path.string();
  ev.size_bytes = fs::file_size(clip_path, ec);

  auto sha = sha256_file(clip_path);
  if (!sha) return err("Failed hashing clip: " + sha.error());
  ev.sha256 = *sha;

  std::string ext = to_lower(clip_path.extension().string());
  if (ext == ".bin") {
    ev.probe_ran = true;
    auto info = inspect_s5rv_clip(clip_path);
    if (!info) {
      ev.probe_ok = false;
      ev.probe_error = info.error();
      ev.failed_checks.push_back("s5rv_probe");
    } else {
      ev.probe_ok = !info->truncated && info->frame_count > 0;
      ev.width = info->width;
      ev.height = info->height;
      ev.fps = info->fps_measured;
      ev.duration_s = (info->fps_measured > 0.1 && info->frame_count > 1)
                          ? (static_cast<double>(info->frame_count - 1) / info->fps_measured)
                          : 0.0;
      ev.bitrate_mbps = ev.duration_s > 0.0 ? ((static_cast<double>(ev.size_bytes) * 8.0) / ev.duration_s / 1e6) : 0.0;
      ev.codec = info->codec_name;
      if (!ev.probe_ok) ev.failed_checks.push_back("s5rv_truncated");
      if (full_decode) {
        ev.full_decode_ran = true;
        ev.full_decode_ok = ev.probe_ok && info->has_footer;
        if (!ev.full_decode_ok) ev.failed_checks.push_back("s5rv_footer_missing");
      }
    }
  } else {
    ev.probe_ran = true;
    auto pr = platform::run_process(
        {"ffprobe", "-v", "quiet", "-print_format", "json", "-show_format", "-show_streams", clip_path.string()},
        {}, 60s);
    if (!pr || pr->timed_out || pr->exit_code != 0) {
      ev.probe_ok = false;
      ev.probe_error = !pr ? pr.error() : (pr->timed_out ? "ffprobe timed out" : pr->err);
      ev.failed_checks.push_back("ffprobe");
    } else {
      try {
        json pj = json::parse(pr->out);
        const json* vstream = nullptr;
        if (pj.contains("streams") && pj["streams"].is_array()) {
          for (const auto& s : pj["streams"]) {
            if (s.value("codec_type", "") == "video") { vstream = &s; break; }
          }
        }
        if (!vstream) {
          ev.probe_ok = false;
          ev.probe_error = "No video stream in ffprobe output";
          ev.failed_checks.push_back("video_stream");
        } else {
          ev.probe_ok = true;
          ev.width = vstream->value("width", uint32_t{0});
          ev.height = vstream->value("height", uint32_t{0});
          ev.fps = parse_fps_str(vstream->value("avg_frame_rate", vstream->value("r_frame_rate", "0/1")));
          ev.codec = vstream->value("codec_name", "");
          if (pj.contains("format") && pj["format"].is_object()) {
            const auto& fm = pj["format"];
            if (fm.contains("duration") && fm["duration"].is_string()) {
              ev.duration_s = std::stod(fm["duration"].get<std::string>());
            }
            if (fm.contains("bit_rate") && fm["bit_rate"].is_string()) {
              ev.bitrate_mbps = std::stod(fm["bit_rate"].get<std::string>()) / 1e6;
            }
          }
        }
      } catch (const std::exception& e) {
        ev.probe_ok = false;
        ev.probe_error = std::string("ffprobe JSON parse error: ") + e.what();
        ev.failed_checks.push_back("ffprobe_parse");
      }
    }

    if (full_decode && ev.probe_ok) {
      ev.full_decode_ran = true;
      auto dr = platform::run_process({"ffmpeg", "-v", "error", "-i", clip_path.string(), "-f", "null", "-"},
                                      {}, 600s);
      if (!dr || dr->timed_out || dr->exit_code != 0 || !dr->err.empty()) {
        ev.full_decode_ok = false;
        ev.decode_error = !dr ? dr.error() : (dr->timed_out ? "ffmpeg timed out" : dr->err);
        ev.failed_checks.push_back("ffmpeg_full_decode");
      } else {
        ev.full_decode_ok = true;
      }
    }
  }

  // Evaluate objective case expectations against observed probe properties
  if (ev.probe_ok) {
    const auto& exp = c.probe_exp;
    if (exp.width > 0 && static_cast<int>(ev.width) != exp.width) {
      ev.failed_checks.push_back("width(" + std::to_string(ev.width) + "!=" + std::to_string(exp.width) + ")");
    }
    if (exp.height > 0 && static_cast<int>(ev.height) != exp.height) {
      ev.failed_checks.push_back("height(" + std::to_string(ev.height) + "!=" + std::to_string(exp.height) + ")");
    }
    if (exp.fps > 0.1 && std::fabs(ev.fps - exp.fps) > std::max(0.5, exp.fps * 0.02)) {
      ev.failed_checks.push_back("fps");
    }
    if (!exp.codec_contains.empty() && to_lower(ev.codec).find(to_lower(exp.codec_contains)) == std::string::npos) {
      ev.failed_checks.push_back("codec(" + ev.codec + ")");
    }
    if (exp.min_duration_s > 0.0 && ev.duration_s < exp.min_duration_s) {
      ev.failed_checks.push_back("duration(<" + std::to_string(int(exp.min_duration_s)) + "s)");
    }
    if (exp.min_bitrate_mbps > 0.0 && ev.bitrate_mbps < exp.min_bitrate_mbps) {
      ev.failed_checks.push_back("bitrate");
    }
  }

  auto& cs = state_for(c);
  cs.clips.push_back(ev);
  cs.updated_utc = now_utc_iso();
  (void)save();
  return ev;
}

void TestSession::set_manual_check(const TestCaseDef& c, const std::string& check_name, ManualCheckVal val) {
  auto& cs = state_for(c);
  cs.manual_checks[check_name] = val;
  cs.updated_utc = now_utc_iso();
  (void)save();
}

bool TestSession::can_mark_pass(const TestCaseDef& c, bool require_full_decode, std::string* why_not) const {
  auto fail = [&](std::string msg) {
    if (why_not) *why_not = std::move(msg);
    return false;
  };
  if (camera_trust == CameraTrust::Unknown) {
    return fail("Camera state is unknown — run Recovery and verify stock baseline first");
  }
  const CaseState* cs = find_state(c.id);
  if (!cs) return fail("Case has not been started yet");

  if (c.readback_matches && !cs->readback_verified) {
    return fail("Live camera readback has not been verified");
  }
  if (c.conflict_detected && !cs->conflict_verified) {
    return fail("Conflict activation guard has not been verified");
  }
  if (c.stock_restored && !cs->restored_verified) {
    return fail("Return to stock has not been verified via readback");
  }
  if (c.clip_required) {
    if (cs->clips.empty()) return fail("Required clip evidence is missing");
    bool any_good = false;
    for (const auto& cl : cs->clips) {
      bool dec_ok = !require_full_decode || (cl.full_decode_ran && cl.full_decode_ok);
      if (cl.probe_ok && cl.failed_checks.empty() && dec_ok) { any_good = true; break; }
    }
    if (!any_good) {
      return fail(require_full_decode
                      ? "No attached clip passed both ffprobe and full ffmpeg decode"
                      : "No attached clip passed ffprobe verification");
    }
  }
  for (const auto& req : c.required_manual_checks) {
    auto it = cs->manual_checks.find(req);
    if (it == cs->manual_checks.end() || it->second != ManualCheckVal::Pass) {
      return fail("Required manual check '" + req + "' is not marked Pass");
    }
  }
  return true;
}

Status TestSession::mark_pass(const TestCaseDef& c, bool require_full_decode) {
  std::string why;
  if (!can_mark_pass(c, require_full_decode, &why)) return err(why);
  auto& cs = state_for(c);
  cs.outcome = CaseOutcome::Pass;
  cs.block_reason.clear();
  cs.fail_reason.clear();
  cs.updated_utc = now_utc_iso();
  updated_utc = cs.updated_utc;
  (void)save();
  return {};
}

void TestSession::mark_fail(const TestCaseDef& c, const std::string& reason) {
  auto& cs = state_for(c);
  cs.outcome = CaseOutcome::Fail;
  cs.fail_reason = reason;
  cs.updated_utc = now_utc_iso();
  updated_utc = cs.updated_utc;
  (void)save();
}

void TestSession::mark_blocked(const TestCaseDef& c, const std::string& reason) {
  auto& cs = state_for(c);
  cs.outcome = CaseOutcome::Blocked;
  cs.block_reason = reason;
  cs.updated_utc = now_utc_iso();
  updated_utc = cs.updated_utc;
  (void)save();
}

Result<std::string> TestSession::build_report_json(const TestPlan& plan) const {
  json results = json::array();
  int n_pass = 0, n_fail = 0, n_blocked = 0, n_not_run = 0;
  for (const auto& c : plan.cases) {
    const CaseState* st = find_state(c.id);
    if (!st && camera_trust != CameraTrust::Unknown) {
      ++n_not_run;
      continue;
    }
    std::string why_b;
    CaseOutcome eff = effective_outcome(c, &why_b);
    if (eff == CaseOutcome::Pass) ++n_pass;
    else if (eff == CaseOutcome::Fail) ++n_fail;
    else if (eff == CaseOutcome::Blocked) ++n_blocked;
    else ++n_not_run;

    if (!st) continue;  // only serialize touched cases into compact report
    json entry = case_state_to_json(*st);
    entry["kind"] = to_string(c.kind);
    entry["title"] = c.title;
    entry["camera_state_verified"] = (camera_trust != CameraTrust::Unknown);
    results.push_back(std::move(entry));
  }

  json rep{
      {"schema", "lightbulb-test-report-v1"},
      {"session_id", session_id},
      {"exported_utc", now_utc_iso()},
      {"plan_version", plan.plan_version},
      {"evidence_tier", to_string(tier)},
      {"qualifies_for_physical_promotion", tier == EvidenceTier::Physical},
      {"camera_trust", to_string(camera_trust)},
      {"conditions", {
          {"card_model", conditions.card_model},
          {"media_fs", conditions.media_fs},
          {"ambient_c", conditions.ambient_c},
          {"notes", conditions.notes},
          {"studio_version", conditions.studio_version},
          {"bulb_sha256", conditions.bulb_sha256},
          {"camera_model", conditions.camera_model},
          {"camera_fw", conditions.camera_fw},
      }},
      {"summary", {
          {"pass", n_pass},
          {"fail", n_fail},
          {"blocked", n_blocked},
          {"not_run", n_not_run},
      }},
      {"results", results},
  };
  return rep.dump(2) + "\n";
}

Status TestSession::export_report(const TestPlan& plan, const fs::path& out_file) const {
  auto text = build_report_json(plan);
  if (!text) return err(text.error());
  std::error_code ec;
  fs::create_directories(out_file.parent_path(), ec);
  fs::path tmp = out_file;
  tmp += ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return err("Cannot write report: " + tmp.string());
    f << *text;
    if (!f.flush()) return err("Failed writing report: " + tmp.string());
  }
  return platform::atomic_replace(tmp, out_file);
}

std::map<std::string, PublicCaseStatus> load_public_test_status(const TestPlan& plan, const fs::path& runs_dir) {
  std::map<std::string, PublicCaseStatus> out;
  for (const auto& c : plan.cases) {
    if (c.kind != CaseKind::PatchEffect) continue;
    out[c.id] = PublicCaseStatus{c.id, "Experimental", c.claim_boundary, 0, 0};
  }
  std::error_code ec;
  if (runs_dir.empty() || !fs::is_directory(runs_dir, ec)) return out;
  for (const auto& ent : fs::directory_iterator(runs_dir, ec)) {
    if (!ent.is_regular_file(ec) || ent.path().extension() != ".json") continue;
    if (ent.path().filename() == "index.json") continue;
    std::ifstream f(ent.path(), std::ios::binary);
    if (!f) continue;
    try {
      json rep = json::parse(f);
      if (rep.value("schema", "") != "lightbulb-test-report-v1") continue;
      // Simulated passes NEVER count as physical verification!
      if (rep.value("evidence_tier", "") != "physical") continue;
      if (!rep.contains("results") || !rep["results"].is_array()) continue;
      for (const auto& entry : rep["results"]) {
        std::string cid = entry.value("case_id", "");
        auto it = out.find(cid);
        if (it == out.end()) continue;
        std::string oc = entry.value("outcome", "not_run");
        if (oc == "pass") {
          it->second.physical_passes++;
          if (std::string b = entry.value("scope_boundary", ""); !b.empty()) it->second.boundary = b;
        } else if (oc == "fail") {
          it->second.physical_fails++;
        }
      }
    } catch (...) {
      continue;
    }
  }
  for (auto& [cid, st] : out) {
    if (st.physical_fails > 0) st.status = "Experimental (known failure)";
    else if (st.physical_passes > 0) st.status = "Tested";
    else st.status = "Experimental";
  }
  return out;
}

}  // namespace lb

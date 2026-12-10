// Guided Bench Test Harness: shared test plan loader/validator, strict camera-trust
// state machine, per-step crash-safe session persistence, ffprobe/ffmpeg clip verifier,
// and structured bench report exporter.
//
// Reuses the production Camera apply, readback, and restore paths directly.
// Simulated runs are tagged EvidenceTier::Simulated and never qualify as physical proof.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/camera.h"
#include "core/catalog.h"
#include "core/modes.h"
#include "core/result.h"

namespace lb {

enum class CaseKind { PatchEffect, Interaction, RecordingWorkflow, FailureRecovery };
enum class CaseOutcome { NotRun, Pass, Fail, Blocked };
enum class CameraTrust { Unknown, VerifiedStock, VerifiedPatched };
enum class EvidenceTier { Physical, Simulated };
enum class ManualCheckVal { NotRun, Pass, Fail };

const char* to_string(CaseKind k);
const char* to_string(CaseOutcome o);
const char* to_string(CameraTrust t);
const char* to_string(EvidenceTier t);
const char* to_string(ManualCheckVal v);

CaseKind case_kind_from_str(const std::string& s);
CaseOutcome case_outcome_from_str(const std::string& s);
CameraTrust camera_trust_from_str(const std::string& s);
EvidenceTier evidence_tier_from_str(const std::string& s);
ManualCheckVal manual_check_from_str(const std::string& s);

struct StepTemplate {
  std::string id;
  std::string action;
  bool automated = false;
  std::string label;
};

struct ProbeExpectation {
  int width = 0;
  int height = 0;
  double fps = 0.0;
  double min_duration_s = 0.0;
  double min_bitrate_mbps = 0.0;
  std::string codec_contains;
  std::string container;
};

struct TestCaseDef {
  std::string id;
  CaseKind kind = CaseKind::PatchEffect;
  std::string title;
  std::string setup_group;
  bool preserves_order = false;

  // Target specification (reuses production patch & mode IDs)
  std::string target_type;  // patch | mode | conflict_pair | combo | workflow | direct_raw | failure
  std::string patch_id;
  int patch_choice = 0;
  std::string patch_choice_label;
  std::string mode_id;
  std::string first_mode;
  std::string second_mode;
  std::map<std::string, int> combo_patches;
  std::vector<std::string> combo_modes;
  std::string fault_kind;

  std::vector<std::string> prerequisites;
  std::vector<std::string> steps;
  bool readback_matches = true;
  bool clip_required = true;
  bool full_decode_for_promotion = true;
  bool stock_restored = true;
  bool conflict_detected = false;
  ProbeExpectation probe_exp;
  std::vector<std::string> required_manual_checks;
  std::string claim_boundary;
  std::string known_stock_impact;
};

struct TestPlan {
  std::string schema;
  std::string plan_version;
  std::map<std::string, StepTemplate> step_templates;
  std::vector<TestCaseDef> cases;

  const TestCaseDef* find(const std::string& id) const;
  std::vector<std::string> setup_groups() const;
  std::vector<std::string> validate(const Catalog& cat, const ModeCatalog& modes) const;
};

// Loads the embedded docs/testing/plan.json (or live repo copy if repo_root is provided).
Result<TestPlan> load_test_plan(const std::filesystem::path& repo_root = {});
const TestPlan& builtin_test_plan();

struct BenchConditions {
  std::string card_model;
  std::string media_fs = "exFAT";
  std::string ambient_c = "22C";
  std::string notes;
  std::string studio_version;
  std::string bulb_sha256;
  std::string camera_model;
  std::string camera_fw;
};

struct ClipEvidence {
  std::string filename;
  std::string path;
  uint64_t size_bytes = 0;
  std::string sha256;  // identifies the file; does not prove the take passed
  bool probe_ran = false;
  bool probe_ok = false;
  uint32_t width = 0;
  uint32_t height = 0;
  double fps = 0.0;
  double duration_s = 0.0;
  double bitrate_mbps = 0.0;
  std::string codec;
  std::string probe_error;
  bool full_decode_ran = false;
  bool full_decode_ok = false;
  std::string decode_error;
  std::vector<std::string> failed_checks;
};

struct CaseState {
  std::string case_id;
  CaseOutcome outcome = CaseOutcome::NotRun;
  int current_step = 0;
  bool baseline_verified = false;
  bool applied_ok = false;
  bool readback_verified = false;
  bool restored_verified = false;
  bool conflict_verified = false;
  std::map<std::string, int> requested_patches;
  std::map<std::string, int> observed_patches;
  std::vector<std::string> requested_modes;
  std::vector<std::string> observed_modes;
  std::vector<ClipEvidence> clips;
  std::map<std::string, ManualCheckVal> manual_checks;
  std::string manual_notes;
  std::string log_excerpt;
  std::string block_reason;
  std::string fail_reason;
  std::string scope_boundary;
  std::string updated_utc;
};

struct TestSession {
  std::string session_id;
  std::string created_utc;
  std::string updated_utc;
  std::string plan_version;
  EvidenceTier tier = EvidenceTier::Physical;
  CameraTrust camera_trust = CameraTrust::Unknown;
  std::string trust_note = "Baseline not yet verified";
  BenchConditions conditions;
  std::string active_case_id;
  std::map<std::string, CaseState> states;
  std::filesystem::path session_file;

  static TestSession create_new(const TestPlan& plan, const BenchConditions& cond,
                                EvidenceTier tier, const std::filesystem::path& file = {});

  CaseState& state_for(const TestCaseDef& c);
  const CaseState* find_state(const std::string& id) const;

  // Effective outcome: if camera_trust == Unknown, un-finished dependent cases surface as Blocked.
  CaseOutcome effective_outcome(const TestCaseDef& c, std::string* why_blocked = nullptr) const;

  // Atomic per-step persistence (crash/disconnect resume).
  Status save() const;
  static Result<TestSession> load(const std::filesystem::path& file);
  static std::vector<std::filesystem::path> list_saved_sessions();

  // Production camera operations (every step persists automatically when session_file is set).
  Status verify_stock_baseline(Camera& cam, const TestCaseDef* active_case = nullptr);
  Status apply_case(Camera& cam, const TestCaseDef& c);
  Status readback_verify(Camera& cam, const TestCaseDef& c);
  Status restore_stock(Camera& cam, const TestCaseDef* active_case = nullptr);
  Status run_recovery(Camera& cam);

  // Offline clip verification (ffprobe + optional ffmpeg full decode, plus native S5RV .BIN).
  Result<ClipEvidence> attach_and_verify_clip(const TestCaseDef& c, const std::filesystem::path& clip_path,
                                              bool full_decode);

  // Manual observation recording (strictly separate from automated probe checks).
  void set_manual_check(const TestCaseDef& c, const std::string& check_name, ManualCheckVal val);

  // Pass/Fail/Block gates — missing evidence or unverified camera state can NEVER pass.
  bool can_mark_pass(const TestCaseDef& c, bool require_full_decode, std::string* why_not = nullptr) const;
  Status mark_pass(const TestCaseDef& c, bool require_full_decode = false);
  void mark_fail(const TestCaseDef& c, const std::string& reason);
  void mark_blocked(const TestCaseDef& c, const std::string& reason);

  // Structured bench report export (lightbulb-test-report-v1, no large clips).
  Result<std::string> build_report_json(const TestPlan& plan) const;
  Status export_report(const TestPlan& plan, const std::filesystem::path& out_file) const;
};

// Public status summary derived strictly from reviewed physical reports (simulated runs ignored).
struct PublicCaseStatus {
  std::string case_id;
  std::string status;    // "Tested" | "Experimental" | "Experimental (known failure)"
  std::string boundary;
  int physical_passes = 0;
  int physical_fails = 0;
};

std::map<std::string, PublicCaseStatus> load_public_test_status(const TestPlan& plan,
                                                                const std::filesystem::path& runs_dir);

}  // namespace lb

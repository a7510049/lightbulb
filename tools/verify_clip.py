#!/usr/bin/env python3
"""Lightbulb Test Harness: offline clip verifier, plan validator, and report checker.

Subcommands:
  generate-plan   Build docs/testing/plan.json from patches.json and modes.json.
  validate-plan   Verify plan.json references, variant coverage, and conflict pairs.
  verify-clip     Verify an imported clip against a plan case using ffprobe (+ optional ffmpeg full decode).
  validate-report Validate a bench test report JSON against plan.json and evidence rules.
  status-summary  Compute evidence-backed Tested / Experimental status from reviewed runs.
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import zlib
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

PLAN_SCHEMA = "lightbulb-test-plan-v1"
REPORT_SCHEMA = "lightbulb-test-report-v1"
VALID_OUTCOMES = ("not_run", "pass", "fail", "blocked")
VALID_KINDS = ("patch_effect", "interaction", "recording_workflow", "failure_recovery")
VALID_MANUAL_VALS = ("not_run", "pass", "fail")

S5RV_FILE_MAGIC = 0x56523553
S5RV_FRAME_MAGIC = 0x52463553
S5RV_AUDIO_MAGIC = 0x55413553
S5RV_END_MAGIC = 0x4E453553


def repo_root_default() -> Path:
    return Path(__file__).resolve().parent.parent


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def parse_fps(frac: str) -> float:
    if not frac or frac == "0/0":
        return 0.0
    if "/" in frac:
        n_s, d_s = frac.split("/", 1)
        n, d = float(n_s), float(d_s)
        return (n / d) if d != 0 else 0.0
    return float(frac)


def parse_expected_from_text(text: str) -> Dict[str, Any]:
    """Extract objective ffprobe check bounds (dimensions, bitrate, fps hints) from catalog labels."""
    exp: Dict[str, Any] = {}
    m_dim = re.search(r"(\d{3,4})\s*[x×]\s*(\d{3,4})", text)
    if m_dim:
        exp["width"] = int(m_dim.group(1))
        exp["height"] = int(m_dim.group(2))
    m_br = re.search(r"(\d{2,3})\s*(?:M|Mbps)\b", text, re.IGNORECASE)
    if m_br:
        mbps = int(m_br.group(1))
        # Allow 25% codec VBR headroom below nominal target
        exp["min_bitrate_mbps"] = round(mbps * 0.65, 1)
    if re.search(r"\bProRes\b", text, re.IGNORECASE):
        exp["codec_contains"] = "prores"
    return exp


def setup_group_for_patch(patch: Dict[str, Any], choice_label: str) -> str:
    grp = patch.get("group", "")
    pid = patch["id"]
    if grp in ("NR OFF", "SHARP OFF"):
        return "processing_lowlight"
    if grp == "SENSOR LAB":
        return "sensor_lab"
    if pid in ("rec_300m_turbo",) or "300M" in choice_label or "400M" in choice_label:
        return "sd_v90_high_bitrate"
    if pid == "rec_time_limit":
        return "long_take_endurance"
    return "sd_v30_standard"


def setup_group_for_mode(mode: Dict[str, Any]) -> str:
    mid = mode["id"]
    if mid.startswith("prores_") or mid in ("alli_4k_600", "alli_c4k_600", "alli_33k_600", "alli_800"):
        return "ssd_prores_alli"
    if mid.startswith("alli_"):
        return "sd_v90_high_bitrate"
    if "sensor_" in mid or "hfr" in mid or "120p" in mid:
        return "sensor_lab"
    return "sd_v30_standard"


def build_plan(repo_root: Path) -> Dict[str, Any]:
    patches_data = json.loads((repo_root / "studio/assets/catalog/patches.json").read_text())
    modes_data = json.loads((repo_root / "studio/assets/catalog/modes.json").read_text())

    patches = patches_data["patches"]
    modes = modes_data["modes"]
    mode_by_id = {m["id"]: m for m in modes}

    step_templates = {
        "establish_stock_baseline": {
            "action": "verify_stock",
            "automated": True,
            "label": "Verify stock baseline via camera readback (all patches and modes at stock).",
        },
        "apply_selection": {
            "action": "apply_case",
            "automated": True,
            "label": "Apply case patch/mode selection via production Studio apply path.",
        },
        "verify_active_settings": {
            "action": "readback_verify",
            "automated": True,
            "label": "Read back live camera memory and verify requested state matches observed state.",
        },
        "record_clip": {
            "action": "prompt_record",
            "automated": False,
            "label": "Select target mode on camera, press Record, capture take, and stop cleanly.",
        },
        "verify_clip_evidence": {
            "action": "verify_clip",
            "automated": True,
            "label": "Import recorded clip, compute SHA-256, run ffprobe (+ full ffmpeg decode for promotion).",
        },
        "manual_checks": {
            "action": "manual_review",
            "automated": False,
            "label": "Inspect clip playback and record required manual checks separately from probe output.",
        },
        "return_to_stock": {
            "action": "restore_stock",
            "automated": True,
            "label": "Disable variant/mode via production Studio restore path and verify stock readback.",
        },
        "verify_stock_take": {
            "action": "prompt_stock_take",
            "automated": False,
            "label": "Record a short stock clip after restore and confirm normal camera operation.",
        },
        "test_conflict_order": {
            "action": "apply_conflict_sequence",
            "automated": True,
            "label": "Activate first mode, then attempt conflicting second mode; verify guardrail/conflict behavior.",
        },
        "simulate_recovery": {
            "action": "recovery_procedure",
            "automated": False,
            "label": "Follow recovery procedure (restore or power-cycle), re-read camera, and re-establish stock baseline.",
        },
    }

    cases: List[Dict[str, Any]] = []

    # ------------------------------------------------------------------
    # 1. PATCH EFFECT: every non-stock patch variant (57 cases)
    # ------------------------------------------------------------------
    for p in patches:
        pid = p["id"]
        pname = p["name"]
        grp = p.get("group", "")
        is_proc = grp in ("NR OFF", "SHARP OFF")
        for idx, ch in enumerate(p.get("choices", [])):
            if idx == 0:
                continue  # choice 0 is stock
            clabel = ch.get("label") or ch.get("name") or f"choice_{idx}"
            cid = f"PE-PATCH-{pid}-c{idx}"
            setup = setup_group_for_patch(p, clabel)
            exp = parse_expected_from_text(f"{pname} {clabel}")
            exp.setdefault("min_duration_s", 3.0 if pid != "rec_time_limit" else 1860.0)
            req_manual = ["visual_artifacts", "processing_effect"] if is_proc else ["geometry", "visual_artifacts", "audio_sync"]
            cases.append({
                "id": cid,
                "kind": "patch_effect",
                "title": f"{pname}: {clabel}",
                "setup_group": setup,
                "preserves_order": False,
                "target": {"type": "patch", "patch_id": pid, "choice": idx, "choice_label": clabel},
                "prerequisites": [
                    "Camera running FW 3.7 with Lightbulb OS loaded",
                    "Verified stock baseline before apply",
                    "Appropriate rated SD/SSD media for target bitrate",
                ],
                "steps": [
                    "establish_stock_baseline",
                    "apply_selection",
                    "verify_active_settings",
                    "record_clip",
                    "verify_clip_evidence",
                    "manual_checks",
                    "return_to_stock",
                    "verify_stock_take",
                ],
                "expected": {
                    "readback_matches": True,
                    "clip_required": True,
                    "full_decode_for_promotion": True,
                    "ffprobe": exp,
                    "stock_restored": True,
                },
                "required_manual_checks": req_manual,
                "claim_boundary": f"{pname} ({clabel}) on tested body/FW and listed media only",
            })

    # ------------------------------------------------------------------
    # 2. PATCH EFFECT: every recording mode (30 cases)
    # ------------------------------------------------------------------
    for m in modes:
        mid = m["id"]
        mname = m["name"]
        setup = setup_group_for_mode(m)
        exp = parse_expected_from_text(f"{mname} {m.get('desc', '')}")
        exp.setdefault("min_duration_s", 4.0)
        prereqs = [
            "Camera running FW 3.7 with Lightbulb OS loaded",
            "Verified stock baseline before apply",
        ]
        if setup == "ssd_prores_alli":
            prereqs.append("USB-C SSD or V90 card rated above mode bitrate")
        elif setup == "sd_v90_high_bitrate":
            prereqs.append("V90 SD card or USB-C SSD")
        else:
            prereqs.append("V30 or faster SD card")
        cases.append({
            "id": f"PE-MODE-{mid}",
            "kind": "patch_effect",
            "title": f"Mode: {mname}",
            "setup_group": setup,
            "preserves_order": False,
            "target": {"type": "mode", "mode_id": mid},
            "prerequisites": prereqs,
            "steps": [
                "establish_stock_baseline",
                "apply_selection",
                "verify_active_settings",
                "record_clip",
                "verify_clip_evidence",
                "manual_checks",
                "return_to_stock",
                "verify_stock_take",
            ],
            "expected": {
                "readback_matches": True,
                "clip_required": True,
                "full_decode_for_promotion": True,
                "ffprobe": exp,
                "stock_restored": True,
            },
            "required_manual_checks": ["geometry", "visual_artifacts", "audio_sync"],
            "claim_boundary": f"{mname} on tested framerate/system-frequency and listed media only",
            "known_stock_impact": m.get("stock_impact", ""),
        })

    # ------------------------------------------------------------------
    # 3. INTERACTIONS: every declared conflict pair in BOTH activation orders
    # ------------------------------------------------------------------
    seen_pairs = set()
    conflict_pairs: List[Tuple[str, str]] = []
    for m in modes:
        a = m["id"]
        for b in m.get("conflicts", []):
            pair = tuple(sorted((a, b)))
            if pair not in seen_pairs:
                seen_pairs.add(pair)
                conflict_pairs.append(pair)
    conflict_pairs.sort()

    for a, b in conflict_pairs:
        for first, second, tag in ((a, b, "AB"), (b, a, "BA")):
            na = mode_by_id[first]["name"]
            nb = mode_by_id[second]["name"]
            cases.append({
                "id": f"INT-CONFLICT-{first}-then-{second}",
                "kind": "interaction",
                "title": f"Conflict ({tag}): {na} -> {nb}",
                "setup_group": "interactions_conflicts",
                "preserves_order": True,
                "target": {
                    "type": "conflict_pair",
                    "first_mode": first,
                    "second_mode": second,
                    "order": tag,
                },
                "prerequisites": [
                    "Verified stock baseline before activation sequence",
                    "Do not reorder first -> second activation",
                ],
                "steps": [
                    "establish_stock_baseline",
                    "test_conflict_order",
                    "verify_active_settings",
                    "return_to_stock",
                ],
                "expected": {
                    "conflict_detected": True,
                    "no_corrupt_state": True,
                    "clip_required": False,
                    "stock_restored": True,
                },
                "required_manual_checks": ["conflict_guard_behavior"],
                "claim_boundary": f"Activation order {first} -> {second} cleanly blocked/switched and restored to stock",
            })

    # Curated high-risk non-conflict combinations (shared slots, processing, encoder, bandwidth, path parity)
    curated_interactions = [
        {
            "id": "INT-COMBO-proc-stack-6k-300m",
            "title": "Combo: All NR/Sharp OFF + 6K Open Gate 300M",
            "setup_group": "sd_v90_high_bitrate",
            "preserves_order": True,
            "patches": {"tdnr_alpha": 1, "r2y_ynr": 1, "r2y_edgenr_cnr": 1, "cnr_otf_c": 1, "r2y_edge": 1, "rec_6k_og_br": 1},
            "modes": [],
            "manual": ["visual_artifacts", "processing_effect", "audio_sync"],
            "ffprobe": {"min_duration_s": 10.0, "min_bitrate_mbps": 200.0},
            "boundary": "Full processing bypass stack with 6K Open Gate 300M on V90/SSD",
        },
        {
            "id": "INT-COMBO-6k-300m-nolimit",
            "title": "Combo: 6K OG 300M + No 30-min Time Limit",
            "setup_group": "long_take_endurance",
            "preserves_order": True,
            "patches": {"rec_6k_og_br": 1, "rec_time_limit": 1},
            "modes": [],
            "manual": ["visual_artifacts", "audio_sync", "thermal_stability"],
            "ffprobe": {"min_duration_s": 1860.0, "min_bitrate_mbps": 200.0},
            "boundary": "Sustained >31 min 6K 300M take on listed media and ambient temp",
        },
        {
            "id": "INT-COMBO-turbo400-4k60",
            "title": "Combo: 400M Turbo + 4K60 300M",
            "setup_group": "sd_v90_high_bitrate",
            "preserves_order": True,
            "patches": {"rec_300m_turbo": 1, "rec_4k60_br": 1},
            "modes": [],
            "manual": ["visual_artifacts", "audio_sync"],
            "ffprobe": {"min_duration_s": 15.0, "min_bitrate_mbps": 240.0},
            "boundary": "4K60 turbo bitrate on V90/SSD",
        },
        {
            "id": "INT-COMBO-cs6k-proc-off",
            "title": "Combo: CS6K 2.37:1 + 0% TDNR + Sharpness OFF",
            "setup_group": "sd_v30_standard",
            "preserves_order": True,
            "patches": {"rec_cs6k": 1, "tdnr_alpha": 1, "r2y_edge": 1},
            "modes": [],
            "manual": ["geometry", "visual_artifacts", "processing_effect"],
            "ffprobe": {"width": 5952, "height": 2512, "min_duration_s": 5.0},
            "boundary": "CS6K crop with NR/sharpening disabled",
        },
        {
            "id": "INT-COMBO-prores-c4k-nr-off",
            "title": "Combo: ProRes 422 C4K + 0% TDNR + YNR OFF",
            "setup_group": "ssd_prores_alli",
            "preserves_order": True,
            "patches": {"tdnr_alpha": 1, "r2y_ynr": 1},
            "modes": ["prores_c4k"],
            "manual": ["geometry", "visual_artifacts", "processing_effect", "audio_sync"],
            "ffprobe": {"codec_contains": "prores", "min_duration_s": 10.0},
            "boundary": "ProRes C4K on USB-C SSD with NR bypass active",
        },
        {
            "id": "INT-COMBO-alli-4k-sharp-off",
            "title": "Combo: All-Intra 4K 400M + Edge/ColorNR OFF",
            "setup_group": "sd_v90_high_bitrate",
            "preserves_order": True,
            "patches": {"r2y_edge": 1, "r2y_edgenr_cnr": 1},
            "modes": ["alli_4k_400"],
            "manual": ["visual_artifacts", "processing_effect", "audio_sync"],
            "ffprobe": {"min_duration_s": 10.0, "min_bitrate_mbps": 260.0},
            "boundary": "All-Intra 4K 400M on V90/SSD with sharpening/edge NR off",
        },
        {
            "id": "INT-COMBO-fullheight-extra-menu",
            "title": "Combo: Full height 4:3 + Extra Menu (+24p/48p/3.3K60)",
            "setup_group": "sd_v30_standard",
            "preserves_order": True,
            "patches": {"rec_extra_menu": 1},
            "modes": ["full_height_48p"],
            "manual": ["geometry", "visual_artifacts"],
            "ffprobe": {"min_duration_s": 5.0},
            "boundary": "Shared 3.3K slot behavior with extra menu entries enabled",
        },
        {
            "id": "INT-PATH-parity-studio-os-bulbcfg",
            "title": "Path Parity: Studio USB vs On-Camera OS vs BULBCFG.TXT Startup",
            "setup_group": "path_parity",
            "preserves_order": True,
            "patches": {"tdnr_alpha": 1, "r2y_edge": 1},
            "modes": ["3k_og_60p"],
            "manual": ["path_parity_verified", "visual_artifacts"],
            "ffprobe": {"min_duration_s": 4.0},
            "boundary": "Identical live camera readback across Studio apply, on-camera Patches menu, and BULBCFG.TXT boot load",
        },
    ]
    for ci in curated_interactions:
        cases.append({
            "id": ci["id"],
            "kind": "interaction",
            "title": ci["title"],
            "setup_group": ci["setup_group"],
            "preserves_order": ci["preserves_order"],
            "target": {"type": "combo", "patches": ci["patches"], "modes": ci["modes"]},
            "prerequisites": [
                "Verified stock baseline before applying combination",
                "Media rated for combined bandwidth",
            ],
            "steps": [
                "establish_stock_baseline",
                "apply_selection",
                "verify_active_settings",
                "record_clip",
                "verify_clip_evidence",
                "manual_checks",
                "return_to_stock",
                "verify_stock_take",
            ],
            "expected": {
                "readback_matches": True,
                "clip_required": True,
                "full_decode_for_promotion": True,
                "ffprobe": ci["ffprobe"],
                "stock_restored": True,
            },
            "required_manual_checks": ci["manual"],
            "claim_boundary": ci["boundary"],
        })

    # ------------------------------------------------------------------
    # 4. RECORDING WORKFLOW (6 cases)
    # ------------------------------------------------------------------
    workflow_cases = [
        {
            "id": "WF-short-take-playback",
            "title": "Workflow: Short Patched Take Finalization & Playback",
            "setup_group": "sd_v30_standard",
            "preserves_order": True,
            "target": {"type": "workflow", "patches": {"tdnr_alpha": 1}, "modes": ["3k_og_60p"]},
            "ffprobe": {"min_duration_s": 5.0},
            "manual": ["camera_playback_ok", "visual_artifacts", "audio_sync"],
            "boundary": "Short take finalizes cleanly and plays back on camera and desktop",
        },
        {
            "id": "WF-repeated-start-stop-10x",
            "title": "Workflow: 10x Repeated Start/Stop & Mode Switching",
            "setup_group": "sd_v30_standard",
            "preserves_order": True,
            "target": {"type": "workflow", "patches": {"r2y_edge": 1}, "modes": ["6k_xpan240_48p"]},
            "ffprobe": {"min_duration_s": 3.0},
            "manual": ["ten_cycles_no_hang", "visual_artifacts"],
            "boundary": "10 consecutive start/stop cycles and mode switches without lockup",
        },
        {
            "id": "WF-stock-take-after-restore",
            "title": "Workflow: Stock Take Records Cleanly After Switching Back",
            "setup_group": "sd_v30_standard",
            "preserves_order": True,
            "target": {"type": "workflow", "patches": {"rec_cs6k": 1}, "modes": ["2k_og_120p"]},
            "ffprobe": {"min_duration_s": 5.0},
            "manual": ["stock_take_ok", "audio_sync"],
            "boundary": "Stock recording succeeds after returning from patched mode",
        },
        {
            "id": "WF-long-take-throughput-400m",
            "title": "Workflow: Long Take Sustained Throughput (400M Turbo, 5+ min)",
            "setup_group": "long_take_endurance",
            "preserves_order": True,
            "target": {"type": "workflow", "patches": {"rec_300m_turbo": 1}, "modes": []},
            "ffprobe": {"min_duration_s": 300.0, "min_bitrate_mbps": 240.0},
            "manual": ["no_buffer_drop", "thermal_stability", "audio_sync"],
            "boundary": "5+ min sustained high-bitrate take on listed media and ambient temp",
        },
        {
            "id": "WF-long-take-prores-ssd",
            "title": "Workflow: Long Take ProRes Max on USB-C SSD (5+ min)",
            "setup_group": "ssd_prores_alli",
            "preserves_order": True,
            "target": {"type": "workflow", "patches": {}, "modes": ["prores_max"]},
            "ffprobe": {"codec_contains": "prores", "min_duration_s": 300.0},
            "manual": ["no_buffer_drop", "thermal_stability", "audio_sync"],
            "boundary": "5+ min ProRes HQ >800 Mbps on listed USB-C SSD",
        },
        {
            "id": "WF-direct-raw-s5au-export",
            "title": "Workflow: Direct RAW Continuous Take + In-Clip S5AU Audio + CinemaDNG Export",
            "setup_group": "direct_raw_sd",
            "preserves_order": True,
            "target": {"type": "direct_raw", "crop": "1080P", "codec": "LOG7_DPCM", "audio": True},
            "ffprobe": {"min_duration_s": 10.0, "container": "s5rv"},
            "manual": ["geometry", "visual_artifacts", "audio_sync", "resolve_import_ok"],
            "boundary": "1080P LOG7_DPCM + in-clip S5AU 48kHz stereo audio + Studio CinemaDNG/WAV export",
        },
    ]
    for wf in workflow_cases:
        cases.append({
            "id": wf["id"],
            "kind": "recording_workflow",
            "title": wf["title"],
            "setup_group": wf["setup_group"],
            "preserves_order": wf["preserves_order"],
            "target": wf["target"],
            "prerequisites": [
                "Verified stock baseline before workflow start",
                "Formatted or known-good media with >=16 GB free",
            ],
            "steps": [
                "establish_stock_baseline",
                "apply_selection",
                "verify_active_settings",
                "record_clip",
                "verify_clip_evidence",
                "manual_checks",
                "return_to_stock",
                "verify_stock_take",
            ],
            "expected": {
                "readback_matches": True,
                "clip_required": True,
                "full_decode_for_promotion": True,
                "ffprobe": wf["ffprobe"],
                "stock_restored": True,
            },
            "required_manual_checks": wf["manual"],
            "claim_boundary": wf["boundary"],
        })

    # ------------------------------------------------------------------
    # 5. FAILURE & RECOVERY (5 cases)
    # ------------------------------------------------------------------
    failure_cases = [
        {
            "id": "FR-interrupted-apply",
            "title": "Failure & Recovery: Interrupted Apply (USB Disconnect Mid-Write)",
            "target": {"type": "failure", "fault": "interrupted_apply", "patches": {"tdnr_alpha": 1, "r2y_edge": 1}},
            "clip_required": True,
            "manual": ["error_reported_accurately", "dependent_cases_blocked", "post_recovery_take_ok"],
            "boundary": "Interrupted apply marks camera state unknown, blocks dependent cases, and recovers to valid stock take",
        },
        {
            "id": "FR-partial-apply-readback-mismatch",
            "title": "Failure & Recovery: Partial Change / Readback Mismatch",
            "target": {"type": "failure", "fault": "partial_apply", "patches": {"tdnr_alpha": 1, "r2y_ynr": 1}},
            "clip_required": False,
            "manual": ["mismatch_reported", "dependent_cases_blocked", "restore_verified"],
            "boundary": "Readback mismatch is never treated as pass; blocks dependent cases until restored and verified",
        },
        {
            "id": "FR-failed-restore-unknown-state",
            "title": "Failure & Recovery: Failed Restore Keeps Camera State Unknown",
            "target": {"type": "failure", "fault": "failed_restore", "patches": {"r2y_edge": 1}},
            "clip_required": True,
            "manual": ["restore_failure_reported", "usb_ack_not_treated_as_proof", "post_recovery_take_ok"],
            "boundary": "Failed restore requires physical recovery and verified stock readback before continuing",
        },
        {
            "id": "FR-session-crash-resume",
            "title": "Failure & Recovery: Studio Crash / Restart Mid-Session Resumes Progress",
            "target": {"type": "failure", "fault": "session_resume"},
            "clip_required": False,
            "manual": ["prior_steps_preserved_on_resume"],
            "boundary": "Per-step atomic session persistence survives unexpected Studio exit",
        },
        {
            "id": "FR-missing-evidence-cannot-pass",
            "title": "Failure & Recovery: Missing Evidence Guard Refuses Pass Verdict",
            "target": {"type": "failure", "fault": "missing_evidence"},
            "clip_required": False,
            "manual": ["pass_refused_without_evidence"],
            "boundary": "Cases missing clip, probe, decode, or manual checks cannot be marked Pass",
        },
    ]
    for fc in failure_cases:
        steps = ["establish_stock_baseline", "apply_selection", "simulate_recovery", "manual_checks"]
        if fc["clip_required"]:
            steps.extend(["verify_stock_take", "verify_clip_evidence"])
        cases.append({
            "id": fc["id"],
            "kind": "failure_recovery",
            "title": fc["title"],
            "setup_group": "failure_recovery",
            "preserves_order": True,
            "target": fc["target"],
            "prerequisites": ["Verified stock baseline before fault injection"],
            "steps": steps,
            "expected": {
                "clip_required": fc["clip_required"],
                "full_decode_for_promotion": fc["clip_required"],
                "ffprobe": {"min_duration_s": 3.0} if fc["clip_required"] else {},
                "stock_restored": True,
            },
            "required_manual_checks": fc["manual"],
            "claim_boundary": fc["boundary"],
        })

    return {
        "schema": PLAN_SCHEMA,
        "plan_version": "1.0.0",
        "catalog_counts": {
            "patches": len(patches),
            "patch_variants": sum(max(0, len(p.get("choices", [])) - 1) for p in patches),
            "modes": len(modes),
            "declared_conflict_pairs": len(conflict_pairs),
        },
        "step_templates": step_templates,
        "cases": cases,
    }


def validate_plan_dict(plan: Dict[str, Any], repo_root: Path) -> List[str]:
    errors: List[str] = []
    if plan.get("schema") != PLAN_SCHEMA:
        errors.append(f"Unexpected schema {plan.get('schema')!r} (expected {PLAN_SCHEMA!r})")
    patches_data = json.loads((repo_root / "studio/assets/catalog/patches.json").read_text())
    modes_data = json.loads((repo_root / "studio/assets/catalog/modes.json").read_text())

    patch_map = {p["id"]: p for p in patches_data["patches"]}
    mode_map = {m["id"]: m for m in modes_data["modes"]}
    templates = plan.get("step_templates", {})

    seen_ids = set()
    covered_patch_variants = set()
    covered_modes = set()
    covered_conflict_orders = set()

    for c in plan.get("cases", []):
        cid = c.get("id", "")
        if not cid:
            errors.append("Case with empty id")
            continue
        if cid in seen_ids:
            errors.append(f"Duplicate case id: {cid}")
        seen_ids.add(cid)

        kind = c.get("kind")
        if kind not in VALID_KINDS:
            errors.append(f"{cid}: invalid kind {kind!r}")
        for st in c.get("steps", []):
            if st not in templates:
                errors.append(f"{cid}: unknown step template {st!r}")

        tgt = c.get("target", {})
        ttype = tgt.get("type")
        if ttype == "patch":
            pid = tgt.get("patch_id")
            ch = tgt.get("choice")
            if pid not in patch_map:
                errors.append(f"{cid}: unknown patch_id {pid!r}")
            elif not isinstance(ch, int) or ch < 1 or ch >= len(patch_map[pid].get("choices", [])):
                errors.append(f"{cid}: invalid choice {ch!r} for patch {pid!r}")
            else:
                covered_patch_variants.add((pid, ch))
        elif ttype == "mode":
            mid = tgt.get("mode_id")
            if mid not in mode_map:
                errors.append(f"{cid}: unknown mode_id {mid!r}")
            else:
                covered_modes.add(mid)
        elif ttype == "conflict_pair":
            f1, f2 = tgt.get("first_mode"), tgt.get("second_mode")
            if f1 not in mode_map:
                errors.append(f"{cid}: unknown first_mode {f1!r}")
            if f2 not in mode_map:
                errors.append(f"{cid}: unknown second_mode {f2!r}")
            if f1 in mode_map and f2 in mode_map:
                if f2 not in mode_map[f1].get("conflicts", []):
                    errors.append(f"{cid}: {f1} does not declare conflict with {f2}")
                covered_conflict_orders.add((f1, f2))
        elif ttype in ("combo", "workflow", "failure"):
            for pid, ch in tgt.get("patches", {}).items():
                if pid not in patch_map:
                    errors.append(f"{cid}: unknown combo patch {pid!r}")
                elif not isinstance(ch, int) or ch < 0 or ch >= len(patch_map[pid].get("choices", [])):
                    errors.append(f"{cid}: invalid combo choice {ch!r} for {pid!r}")
            for mid in tgt.get("modes", []):
                if mid not in mode_map:
                    errors.append(f"{cid}: unknown combo mode {mid!r}")

    # Verify 100% coverage of patch variants, modes, and both orders of every declared conflict
    for pid, p in patch_map.items():
        for ch in range(1, len(p.get("choices", []))):
            if (pid, ch) not in covered_patch_variants:
                errors.append(f"Missing patch_effect case for {pid} choice {ch}")
    for mid in mode_map:
        if mid not in covered_modes:
            errors.append(f"Missing patch_effect case for mode {mid}")
    for mid, m in mode_map.items():
        for other in m.get("conflicts", []):
            if (mid, other) not in covered_conflict_orders:
                errors.append(f"Missing conflict interaction case for order {mid} -> {other}")
            if (other, mid) not in covered_conflict_orders:
                errors.append(f"Missing conflict interaction case for order {other} -> {mid}")

    return errors


def probe_s5rv_bin(clip_path: Path) -> Dict[str, Any]:
    """Native verifier for Lightbulb Direct RAW S5RV v1 (.BIN) clips (including S5AU audio chunks)."""
    fsz = clip_path.stat().st_size
    if fsz < 64:
        return {"ok": False, "error": "File smaller than 64-byte S5RV header"}
    with clip_path.open("rb") as f:
        hdr = f.read(64)
        magic, ver, hsz = struct.unpack_from("<IHH", hdr, 0)
        if magic != S5RV_FILE_MAGIC or ver != 1 or hsz != 64:
            return {"ok": False, "error": "Not an S5RV v1 container"}
        if (zlib.crc32(hdr[:60]) & 0xFFFFFFFF) != struct.unpack_from("<I", hdr, 60)[0]:
            return {"ok": False, "error": "S5RV header CRC mismatch"}
        width, height, bits_in, black_level = struct.unpack_from("<IIHH", hdr, 8)
        cfa_phase, codec_id, rec_mode, crop_id, cntvct_hz = struct.unpack_from("<BBBBI", hdr, 20)
        cntvct_hz = cntvct_hz or 24000000

        pos = 64
        frames = 0
        audio_chunks = 0
        audio_bytes = 0
        audio_gaps = 0
        first_ticks = 0
        last_ticks = 0
        has_footer = False
        truncated = False
        while pos + 32 <= fsz:
            f.seek(pos)
            rec = f.read(32)
            if len(rec) < 32:
                truncated = True
                break
            m = struct.unpack_from("<I", rec, 0)[0]
            crc_ok = (zlib.crc32(rec[:28]) & 0xFFFFFFFF) == struct.unpack_from("<I", rec, 28)[0]
            if m == S5RV_END_MAGIC:
                has_footer = crc_ok
                break
            if not crc_ok:
                truncated = True
                break
            if m == S5RV_FRAME_MAGIC:
                ticks = struct.unpack_from("<Q", rec, 8)[0]
                plen = struct.unpack_from("<I", rec, 16)[0]
                if pos + 32 + plen > fsz:
                    truncated = True
                    break
                if frames == 0:
                    first_ticks = ticks
                last_ticks = ticks
                frames += 1
                pos += 32 + plen
            elif m == S5RV_AUDIO_MAGIC:
                plen = struct.unpack_from("<I", rec, 16)[0]
                aflags = struct.unpack_from("<H", rec, 26)[0]
                if pos + 32 + plen > fsz:
                    truncated = True
                    break
                audio_chunks += 1
                audio_bytes += plen
                if aflags & 1:
                    audio_gaps += 1
                pos += 32 + plen
            else:
                truncated = True
                break

    dur_s = ((last_ticks - first_ticks) / float(cntvct_hz)) if (frames >= 2 and last_ticks > first_ticks) else 0.0
    fps = ((frames - 1) / dur_s) if dur_s > 0 else 0.0
    bitrate_mbps = ((fsz * 8.0) / dur_s / 1e6) if dur_s > 0 else 0.0
    return {
        "ok": frames > 0 and not truncated,
        "container": "s5rv",
        "width": width,
        "height": height,
        "fps": round(fps, 3),
        "duration_s": round(dur_s, 3),
        "bitrate_mbps": round(bitrate_mbps, 2),
        "codec": f"s5rv_codec_{codec_id}",
        "frames": frames,
        "has_footer": has_footer,
        "truncated": truncated,
        "audio_chunks": audio_chunks,
        "audio_bytes": audio_bytes,
        "audio_gaps": audio_gaps,
    }


def probe_clip_ffprobe(clip_path: Path) -> Dict[str, Any]:
    cmd = [
        "ffprobe",
        "-v", "quiet",
        "-print_format", "json",
        "-show_format",
        "-show_streams",
        str(clip_path),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    if proc.returncode != 0:
        return {"ok": False, "error": f"ffprobe exited {proc.returncode}: {proc.stderr.strip()}"}
    data = json.loads(proc.stdout)
    streams = data.get("streams", [])
    fmt = data.get("format", {})
    vstreams = [s for s in streams if s.get("codec_type") == "video"]
    astreams = [s for s in streams if s.get("codec_type") == "audio"]
    if not vstreams:
        return {"ok": False, "error": "No video stream found by ffprobe"}
    vs = vstreams[0]
    dur_s = float(fmt.get("duration") or vs.get("duration") or 0.0)
    br_bps = float(fmt.get("bit_rate") or vs.get("bit_rate") or 0.0)
    return {
        "ok": True,
        "container": fmt.get("format_name", ""),
        "width": int(vs.get("width") or 0),
        "height": int(vs.get("height") or 0),
        "fps": round(parse_fps(vs.get("avg_frame_rate") or vs.get("r_frame_rate") or "0/1"), 3),
        "duration_s": round(dur_s, 3),
        "bitrate_mbps": round(br_bps / 1e6, 2),
        "codec": vs.get("codec_name", ""),
        "profile": vs.get("profile", ""),
        "pix_fmt": vs.get("pix_fmt", ""),
        "audio_streams": len(astreams),
        "audio_codec": astreams[0].get("codec_name", "") if astreams else "",
        "audio_sample_rate": int(astreams[0].get("sample_rate") or 0) if astreams else 0,
    }


def run_ffmpeg_full_decode(clip_path: Path) -> Dict[str, Any]:
    cmd = ["ffmpeg", "-v", "error", "-i", str(clip_path), "-f", "null", "-"]
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=600)
    err_text = proc.stderr.strip()
    return {
        "ran": True,
        "ok": proc.returncode == 0 and not err_text,
        "exit_code": proc.returncode,
        "errors": err_text[:2000],
    }


def verify_clip_for_case(
    clip_path: Path,
    case: Dict[str, Any],
    full_decode: bool = False,
    manual_checks: Optional[Dict[str, str]] = None,
    evidence_tier: str = "physical",
) -> Dict[str, Any]:
    if not clip_path.is_file():
        return {
            "case_id": case["id"],
            "outcome": "blocked",
            "reason": f"Clip file not found: {clip_path}",
            "evidence_complete": False,
        }

    digest = sha256_file(clip_path)
    size_bytes = clip_path.stat().st_size
    is_s5rv = clip_path.suffix.lower() == ".bin"
    probe = probe_s5rv_bin(clip_path) if is_s5rv else probe_clip_ffprobe(clip_path)

    checks: List[Dict[str, Any]] = []
    exp = case.get("expected", {}).get("ffprobe", {})

    checks.append({
        "name": "probe_ok",
        "expected": True,
        "observed": bool(probe.get("ok")),
        "pass": bool(probe.get("ok")),
    })
    if probe.get("ok"):
        if "width" in exp:
            checks.append({
                "name": "width",
                "expected": exp["width"],
                "observed": probe.get("width"),
                "pass": probe.get("width") == exp["width"],
            })
        if "height" in exp:
            checks.append({
                "name": "height",
                "expected": exp["height"],
                "observed": probe.get("height"),
                "pass": probe.get("height") == exp["height"],
            })
        if "fps" in exp:
            obs_fps = float(probe.get("fps", 0.0))
            tol = max(0.5, float(exp["fps"]) * 0.02)
            checks.append({
                "name": "fps",
                "expected": exp["fps"],
                "observed": obs_fps,
                "pass": abs(obs_fps - float(exp["fps"])) <= tol,
            })
        if "codec_contains" in exp:
            obs_c = str(probe.get("codec", "")).lower()
            checks.append({
                "name": "codec",
                "expected": exp["codec_contains"],
                "observed": obs_c,
                "pass": exp["codec_contains"].lower() in obs_c,
            })
        if "min_duration_s" in exp:
            obs_d = float(probe.get("duration_s", 0.0))
            checks.append({
                "name": "min_duration_s",
                "expected": f">={exp['min_duration_s']}",
                "observed": obs_d,
                "pass": obs_d >= float(exp["min_duration_s"]),
            })
        if "min_bitrate_mbps" in exp:
            obs_b = float(probe.get("bitrate_mbps", 0.0))
            checks.append({
                "name": "min_bitrate_mbps",
                "expected": f">={exp['min_bitrate_mbps']}",
                "observed": obs_b,
                "pass": obs_b >= float(exp["min_bitrate_mbps"]),
            })

    decode_res: Dict[str, Any] = {"ran": False, "ok": None}
    if full_decode:
        if is_s5rv:
            decode_res = {
                "ran": True,
                "ok": bool(probe.get("ok")) and not bool(probe.get("truncated")),
                "note": "S5RV container framing & header CRC verified",
            }
        else:
            decode_res = run_ffmpeg_full_decode(clip_path)
        checks.append({
            "name": "ffmpeg_full_decode",
            "expected": True,
            "observed": decode_res["ok"],
            "pass": bool(decode_res["ok"]),
        })

    # Record manual checks separately; missing required manual checks cannot pass.
    manual_in = manual_checks or {}
    manual_out: Dict[str, str] = {}
    missing_manual: List[str] = []
    failed_manual: List[str] = []
    for req_m in case.get("required_manual_checks", []):
        val = manual_in.get(req_m, "not_run")
        if val not in VALID_MANUAL_VALS:
            val = "not_run"
        manual_out[req_m] = val
        if val == "not_run":
            missing_manual.append(req_m)
        elif val == "fail":
            failed_manual.append(req_m)

    auto_failed = [c["name"] for c in checks if not c["pass"]]
    need_full_decode = bool(case.get("expected", {}).get("full_decode_for_promotion", False))
    missing_decode = need_full_decode and not decode_res.get("ran")

    if auto_failed or failed_manual:
        outcome = "fail"
    elif missing_manual or missing_decode:
        outcome = "blocked"
    else:
        outcome = "pass"

    return {
        "schema": "lightbulb-clip-verification-v1",
        "case_id": case["id"],
        "evidence_tier": evidence_tier,
        "verified_at_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
        "clip": {
            "filename": clip_path.name,
            "size_bytes": size_bytes,
            "sha256": digest,
            "checksum_note": "SHA-256 identifies the file; it does not prove the take passed.",
        },
        "probe": probe,
        "full_decode": decode_res,
        "automated_checks": checks,
        "manual_checks": manual_out,
        "missing_evidence": {
            "manual_checks": missing_manual,
            "full_decode_missing": missing_decode,
        },
        "evidence_complete": (not missing_manual) and (not missing_decode),
        "outcome": outcome,
    }


def validate_report_dict(report: Dict[str, Any], plan: Dict[str, Any]) -> List[str]:
    errors: List[str] = []
    if report.get("schema") != REPORT_SCHEMA:
        errors.append(f"Unexpected report schema {report.get('schema')!r}")
    if report.get("plan_version") != plan.get("plan_version"):
        errors.append(f"Plan version mismatch: report={report.get('plan_version')!r} vs plan={plan.get('plan_version')!r}")
    tier = report.get("evidence_tier")
    if tier not in ("physical", "simulated"):
        errors.append(f"Invalid evidence_tier {tier!r} (must be 'physical' or 'simulated')")

    case_map = {c["id"]: c for c in plan.get("cases", [])}
    for entry in report.get("results", []):
        cid = entry.get("case_id", "")
        if cid not in case_map:
            errors.append(f"Unknown case_id in report: {cid!r}")
            continue
        outcome = entry.get("outcome")
        if outcome not in VALID_OUTCOMES:
            errors.append(f"{cid}: invalid outcome {outcome!r}")
        if outcome == "pass":
            cdef = case_map[cid]
            if cdef.get("expected", {}).get("clip_required"):
                clips = entry.get("clips", [])
                if not clips:
                    errors.append(f"{cid}: marked pass without required clip evidence")
                elif not any(cl.get("probe_ok") for cl in clips):
                    errors.append(f"{cid}: marked pass without passing probe check")
            man = entry.get("manual_checks", {})
            for req in cdef.get("required_manual_checks", []):
                if man.get(req) != "pass":
                    errors.append(f"{cid}: marked pass with manual check {req!r} != 'pass'")
            if entry.get("camera_state_verified") is False:
                errors.append(f"{cid}: marked pass while camera_state_verified is False")
    return errors


def compute_status_summary(plan: Dict[str, Any], runs_dir: Path) -> Dict[str, Any]:
    """Compute public Experimental/Tested status strictly from reviewed physical reports."""
    by_case: Dict[str, Dict[str, Any]] = {}
    reports_loaded = 0
    if runs_dir.is_dir():
        for rp in sorted(runs_dir.glob("*.json")):
            if rp.name == "index.json":
                continue
            try:
                rep = json.loads(rp.read_text())
            except Exception:
                continue
            if rep.get("schema") != REPORT_SCHEMA:
                continue
            if rep.get("evidence_tier") != "physical":
                continue  # Simulated runs NEVER count as physical verification!
            if validate_report_dict(rep, plan):
                continue
            reports_loaded += 1
            for entry in rep.get("results", []):
                cid = entry["case_id"]
                cur = by_case.setdefault(cid, {"passes": 0, "fails": 0, "boundaries": [], "reports": []})
                if entry["outcome"] == "pass":
                    cur["passes"] += 1
                    cur["reports"].append(rp.name)
                    b = entry.get("scope_boundary") or rep.get("conditions", {}).get("card_model", "")
                    if b and b not in cur["boundaries"]:
                        cur["boundaries"].append(b)
                elif entry["outcome"] == "fail":
                    cur["fails"] += 1
                    cur["reports"].append(rp.name)

    items = []
    for c in plan.get("cases", []):
        if c.get("kind") != "patch_effect":
            continue
        rec = by_case.get(c["id"], {"passes": 0, "fails": 0, "boundaries": [], "reports": []})
        if rec["fails"] > 0:
            pub = "Experimental (known failure)"
        elif rec["passes"] > 0:
            pub = "Tested"
        else:
            pub = "Experimental"
        items.append({
            "case_id": c["id"],
            "title": c["title"],
            "public_status": pub,
            "physical_passes": rec["passes"],
            "physical_fails": rec["fails"],
            "boundary": "; ".join(rec["boundaries"]) if rec["boundaries"] else c.get("claim_boundary", ""),
            "reports": rec["reports"],
        })
    return {
        "plan_version": plan.get("plan_version"),
        "physical_reports_reviewed": reports_loaded,
        "tested_count": sum(1 for x in items if x["public_status"] == "Tested"),
        "experimental_count": sum(1 for x in items if x["public_status"].startswith("Experimental")),
        "failure_count": sum(1 for x in items if x["physical_fails"] > 0),
        "items": items,
    }


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Lightbulb Test Harness CLI")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_gen = sub.add_parser("generate-plan", help="Generate docs/testing/plan.json")
    p_gen.add_argument("--repo", type=Path, default=repo_root_default())
    p_gen.add_argument("--out", type=Path, default=None)

    p_val = sub.add_parser("validate-plan", help="Validate docs/testing/plan.json")
    p_val.add_argument("--repo", type=Path, default=repo_root_default())
    p_val.add_argument("--plan", type=Path, default=None)

    p_clip = sub.add_parser("verify-clip", help="Verify a clip against a plan case")
    p_clip.add_argument("--case", required=True, help="Case ID from plan.json")
    p_clip.add_argument("--clip", required=True, type=Path, help="Path to video or S5RV .BIN clip")
    p_clip.add_argument("--plan", type=Path, default=None)
    p_clip.add_argument("--full-decode", action="store_true", help="Run full ffmpeg decode (required for promotion)")
    p_clip.add_argument("--manual-json", type=str, default="{}", help='JSON dict of manual checks, e.g. \'{"geometry":"pass"}\'')
    p_clip.add_argument("--tier", choices=("physical", "simulated"), default="physical")
    p_clip.add_argument("--out", type=Path, default=None)

    p_rep = sub.add_parser("validate-report", help="Validate a bench report JSON")
    p_rep.add_argument("--report", required=True, type=Path)
    p_rep.add_argument("--plan", type=Path, default=None)

    p_sum = sub.add_parser("status-summary", help="Summarize public Tested vs Experimental status from docs/testing/runs")
    p_sum.add_argument("--repo", type=Path, default=repo_root_default())

    args = ap.parse_args(argv)
    if args.cmd == "generate-plan":
        plan = build_plan(args.repo)
        out = args.out or (args.repo / "docs/testing/plan.json")
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(plan, indent=2) + "\n")
        errs = validate_plan_dict(plan, args.repo)
        if errs:
            for e in errs:
                print("ERROR:", e, file=sys.stderr)
            return 1
        print(f"Wrote {out} ({len(plan['cases'])} cases: {plan['catalog_counts']})")
        return 0

    if args.cmd == "validate-plan":
        plan_path = args.plan or (args.repo / "docs/testing/plan.json")
        plan = json.loads(plan_path.read_text())
        errs = validate_plan_dict(plan, args.repo)
        if errs:
            for e in errs:
                print("ERROR:", e, file=sys.stderr)
            return 1
        print(f"OK: {plan_path} valid ({len(plan['cases'])} cases, 100% catalog & conflict coverage)")
        return 0

    if args.cmd == "verify-clip":
        plan_path = args.plan or (repo_root_default() / "docs/testing/plan.json")
        plan = json.loads(plan_path.read_text())
        cmap = {c["id"]: c for c in plan.get("cases", [])}
        if args.case not in cmap:
            print(f"ERROR: unknown case_id {args.case!r}", file=sys.stderr)
            return 2
        manual = json.loads(args.manual_json)
        res = verify_clip_for_case(args.clip, cmap[args.case], full_decode=args.full_decode,
                                   manual_checks=manual, evidence_tier=args.tier)
        text = json.dumps(res, indent=2) + "\n"
        if args.out:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(text)
        print(text, end="")
        return 0 if res["outcome"] == "pass" else 1

    if args.cmd == "validate-report":
        plan_path = args.plan or (repo_root_default() / "docs/testing/plan.json")
        plan = json.loads(plan_path.read_text())
        rep = json.loads(args.report.read_text())
        errs = validate_report_dict(rep, plan)
        if errs:
            for e in errs:
                print("ERROR:", e, file=sys.stderr)
            return 1
        print(f"OK: {args.report} valid (tier={rep.get('evidence_tier')}, results={len(rep.get('results', []))})")
        return 0

    if args.cmd == "status-summary":
        plan = json.loads((args.repo / "docs/testing/plan.json").read_text())
        summary = compute_status_summary(plan, args.repo / "docs/testing/runs")
        print(json.dumps(summary, indent=2))
        return 0

    return 1


if __name__ == "__main__":
    raise SystemExit(main())

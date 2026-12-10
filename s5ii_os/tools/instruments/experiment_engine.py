#!/usr/bin/env python3
"""
Lumix Lightbulb OS v0.4 — Canonical Experiment Engine & Manifest Parity (B1, B4, B5, B7, B8)

Shared schema contract between on-camera C (`kern_recipe_format_canonical_manifest` in
kernel/kern_recipe.c) and host Python (`rigctl.py` / `run_manager.py`):
  - Byte-for-byte identical `lightbulb-manifest-v0.4` JSON serialization.
  - First-class result vocabulary (unknown is NEVER zero):
      OK | UNAVAILABLE | sensor-reject | pipeline-error | indeterminate | unsupported-transition
  - First-class export state:
      not-applicable | captured-not-exported | exported | export-failed
  - Strict separation of:
      link_recovery         (transport retries / USB resets)
      run_outcome           (experiment execution & result vocabulary)
      verified_restoration  (post-run stock anchor, GR1, audio, TSK4302, trampoline check)
  - Idempotent request-ID deduplication for timeout/retry safety.
"""

from __future__ import annotations

import json
from typing import Any

CANONICAL_SCHEMA = "lightbulb-manifest-v0.4"
OS_VERSION = "Lightbulb OS v1.8"
BODY_ID = "DC-S5M2 (MC8223)"
FW_ID = "MC8223-FW3.7"
CNTVCT_HZ = 24000000

VALID_RESULT_VOCAB = frozenset({
    "OK",
    "UNAVAILABLE",
    "sensor-reject",
    "pipeline-error",
    "indeterminate",
    "unsupported-transition",
})

VALID_EXPORT_STATES = frozenset({
    "not-applicable",
    "captured-not-exported",
    "exported",
    "export-failed",
})

VALID_CAPTURE_STATUS = frozenset({"COMPLETE", "PARTIAL", "INVALID"})
VALID_MODE_TAGS = frozenset({"service", "stock", "offline-host"})


def format_canonical_manifest(
    *,
    run_id: str,
    recipe: str,
    mode_tag: str = "service",
    control_run_id: str = "none",
    snap_base_id: int = 0,
    snap_follow_id: int = 0,
    capture_status: str = "COMPLETE",
    changed_count: int = 0,
    missing_count: int = 0,
    missing_bitmap_hi: int = 0,
    missing_bitmap_lo: int = 0,
    reg_count: int = 63,
    overrun_flags: int = 0,
    export_state: str = "exported",
    result_vocab: str = "OK",
) -> str:
    """Emit canonical lightbulb-manifest-v0.4 JSON byte-for-byte identical to C."""
    if result_vocab not in VALID_RESULT_VOCAB:
        raise ValueError(f"Invalid result_vocab: {result_vocab}")
    if export_state not in VALID_EXPORT_STATES:
        raise ValueError(f"Invalid export_state: {export_state}")
    if capture_status not in VALID_CAPTURE_STATUS:
        raise ValueError(f"Invalid capture_status: {capture_status}")
    if mode_tag not in VALID_MODE_TAGS:
        raise ValueError(f"Invalid mode_tag: {mode_tag}")

    obj = {
        "body": BODY_ID,
        "capture_status": capture_status,
        "changed_count": int(changed_count),
        "cntvct_hz": CNTVCT_HZ,
        "control_run_id": control_run_id or "none",
        "export_state": export_state,
        "fw_id": FW_ID,
        "missing_bitmap": f"0x{int(missing_bitmap_hi):016x}{int(missing_bitmap_lo):016x}",
        "missing_count": int(missing_count),
        "mode_tag": mode_tag,
        "os": OS_VERSION,
        "overrun_flags": int(overrun_flags),
        "recipe": recipe,
        "reg_count": int(reg_count),
        "result_vocab": result_vocab,
        "run_id": run_id,
        "schema": CANONICAL_SCHEMA,
        "snap_base_id": int(snap_base_id),
        "snap_follow_id": int(snap_follow_id),
    }
    return json.dumps(obj, indent=2, sort_keys=True) + "\n"


def build_evidence_triad(
    *,
    declared: Any,
    accepted: Any,
    produced: Any,
    notes: str = "",
) -> dict[str, Any]:
    """B4/C1: Explicitly separate declared vs accepted vs produced evidence."""
    return {
        "declared": declared,
        "accepted": accepted,
        "produced": produced,
        "notes": notes,
    }


def build_separated_report(
    *,
    link_resets: int,
    transport_timeouts: int,
    run_ok: bool,
    result_vocab: str,
    export_state: str,
    duplicate_suppressed: bool,
    anchors: dict[str, Any],
    post_status: dict[str, Any],
    sd_artifacts_persistent: bool = False,
) -> tuple[dict[str, Any], dict[str, Any], dict[str, Any]]:
    """Gate #6: Return strictly separated (link_recovery, run_outcome, verified_restoration)."""
    if result_vocab not in VALID_RESULT_VOCAB:
        result_vocab = "indeterminate"
    if export_state not in VALID_EXPORT_STATES:
        export_state = "not-applicable"

    link_recovery = {
        "resets": int(link_resets),
        "transport_timeouts": int(transport_timeouts),
        "recovered": bool(link_resets > 0 and run_ok),
    }

    run_outcome = {
        "ok": bool(run_ok),
        "result_vocab": result_vocab,
        "export_state": export_state,
        "duplicate_suppressed": bool(duplicate_suppressed),
    }

    stock_anchors = bool(anchors.get("stock_match", False))
    gr1_restored = int(post_status.get("gr1_hidden", 0)) == 0
    audio_stopped = int(post_status.get("audio_active", 0)) == 0
    tsk4302_unhooked = int(post_status.get("tsk4302_hooked", 0)) == 0
    trampoline_cleared = anchors.get("trampoline_word", "0x00000000") in ("0x00000000", 0, None)
    verified = stock_anchors and gr1_restored and audio_stopped and tsk4302_unhooked and trampoline_cleared

    verified_restoration = {
        "verified": verified,
        "stock_anchors": stock_anchors,
        "gr1_restored": gr1_restored,
        "audio_stopped": audio_stopped,
        "tsk4302_unhooked": tsk4302_unhooked,
        "trampoline_cleared": trampoline_cleared,
        "sd_artifacts_persistent": bool(sd_artifacts_persistent),
    }
    return link_recovery, run_outcome, verified_restoration


class RequestDeduplicator:
    """B7: Idempotent request-ID tracker preventing duplicate command execution after timeout."""

    def __init__(self, max_entries: int = 256):
        self.max_entries = max_entries
        self._seen: dict[str, dict[str, Any]] = {}
        self._order: list[str] = []

    def check(self, request_id: str | None) -> dict[str, Any] | None:
        if not request_id:
            return None
        return self._seen.get(request_id)

    def record(self, request_id: str | None, response: dict[str, Any]) -> None:
        if not request_id:
            return
        if request_id not in self._seen:
            self._order.append(request_id)
            if len(self._order) > self.max_entries:
                oldest = self._order.pop(0)
                self._seen.pop(oldest, None)
        self._seen[request_id] = dict(response)

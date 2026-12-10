# Lightbulb Bench Testing & Verification Guide

This folder defines the shared test plan, evidence rules, and reviewed bench reports for Lumix Lightbulb OS and Lightbulb Studio.

## Architecture

1. **Shared Plan (`docs/testing/plan.json`)** — Single source of truth referencing exact patch IDs from `studio/assets/catalog/patches.json` and mode IDs from `studio/assets/catalog/modes.json`. Generated and checked by `tools/verify_clip.py`.
2. **Guided Developer Tab (Lightbulb Studio)** — Runs bench sessions using the **production** Studio apply, readback, and restore paths. Saves progress atomically after every step so a disconnect or crash never erases work.
3. **Offline Clip Verifier (`tools/verify_clip.py`)** — Runs `ffprobe` (dimensions, frame rate, codec, bitrate, duration, audio streams) and `ffmpeg -v error -i <clip> -f null -` (full decode for promotion) plus SHA-256 identity hashing and native S5RV `.BIN` checks.
4. **Reviewed Bench Reports (`docs/testing/runs/`)** — Small structured JSON reports referencing plan version, exact builds, bench conditions, logs, clip checksums, and verification summaries. Large video files stay outside Git.

---

## Bench Setup

- **Camera:** Lumix DC-S5M2 (S5 II), verified FW 3.7, fully charged battery or dummy battery on stable power.
- **Media:** Record the exact card or SSD model, capacity, and filesystem (`exFAT` vs `FAT32`) in the session's Bench Conditions:
  - `sd_v30_standard`: V30 SD card (standard 100–200 Mbps takes).
  - `sd_v90_high_bitrate`: V90 SD card or USB-C SSD (300–400 Mbps takes, All-Intra 400M).
  - `ssd_prores_alli`: USB-C SSD (ProRes 422 / HQ, All-Intra 600–800 Mbps).
  - `processing_lowlight`: Controlled high-ISO / detailed scene to judge NR and sharpening changes.
  - `long_take_endurance`: Record ambient room temperature and thermal fan setting.
- **Host:** Linux/Windows/macOS with `ffprobe` and `ffmpeg` on `PATH` for automated clip checks.

---

## Running a Bench Session

1. Open **Lightbulb Studio → Developer** tab (or click **New Session / Resume**).
2. Enter bench conditions (card/SSD model, filesystem, ambient temperature, notes).
3. Filter by test kind or physical setup batch (`setup_group`) to minimize card swaps. **Never reorder** cases marked `preserves_order: true` (conflict activation orders and transition tests).
4. For each case:
   - **Verify Stock Baseline** (re-reads camera memory; confirms stock state before touching anything).
   - **Apply Case Settings** (uses production `Camera::apply` / `Camera::apply_modes`).
   - **Read Back & Verify** (confirms observed memory matches requested state).
   - Follow on-screen physical prompts (select mode on camera, press Record, stop).
   - **Attach Clip** from card → Studio hashes SHA-256, runs `ffprobe`, and runs `ffmpeg` full-decode for promotion takes.
   - Complete **Manual Checks** separately (`geometry`, `visual_artifacts`, `audio_sync`, `processing_effect`).
   - **Restore Stock** and verify stock readback + post-restore stock take.
5. **Export Report JSON** and review before adding it to `docs/testing/runs/`.

---

## Camera Trust State & Recovery Rules

- Pass, Fail, Blocked, and Not Run are strictly distinct.
- **Any unverified apply, readback mismatch, timeout, partial write, or failed restore marks the camera state `UNKNOWN`.**
- While camera state is `UNKNOWN`:
  - All dependent cases are automatically **Blocked**.
  - Neither a USB acknowledgement nor a manual "looks good" clears `UNKNOWN`.
  - The tester must run the recovery procedure (restore or physical power-cycle / battery pull) and complete a **verified stock readback** before continuing.

---

## What Counts as a Pass

A case can only be marked `pass` when **all** of the following hold:
1. `evidence_tier` is `"physical"` for any public promotion claim (CI / fake-camera `"simulated"` passes **never** count as physical verification).
2. Camera state readback matched requested values before recording AND stock readback matched after restore.
3. For cases with `clip_required: true`: an imported clip is explicitly associated with the `case_id`, its SHA-256 is recorded, `ffprobe` checks pass, and (for promotion) `ffmpeg` full-decode passes with zero errors.
4. Every entry in `required_manual_checks` is explicitly marked `"pass"`.
5. **Missing evidence cannot pass** — incomplete checks keep the case `not_run` or `blocked`.

Note: A clip SHA-256 identifies the file; it does **not** prove the take passed.

---

## Public Status & Retest Triggers

- **Experimental:** Default for every patch variant and mode without a qualifying reviewed physical report in `docs/testing/runs/`.
- **Tested:** Allowed **only** for the exact scope supported by a reviewed `"physical"` report. Always state the boundary next to the claim (for example: *"Tested at 59.94p on Angelbird V90 256GB; 50p not run"*).
- **Known failures:** Always surface failures explicitly rather than hiding them behind a badge.
- **When to retest (reopen claims):** Any change touching the patch definition, recording mode table, `kern_patches.c` / `kern_modes.c`, Studio apply/restore protocol, or RAW recorder/audio pipeline reopens affected claims until a new reviewed physical report is added.

---

## CLI Validation Commands

```bash
# Validate plan.json IDs, 100% patch/mode coverage, and both orders of every conflict pair
python3 tools/verify_clip.py validate-plan

# Verify an offline clip for a specific case (promotion mode with full ffmpeg decode)
python3 tools/verify_clip.py verify-clip \
  --case PE-MODE-3k_og_60p \
  --clip /path/to/P1000001.MOV \
  --full-decode \
  --manual-json '{"geometry":"pass","visual_artifacts":"pass","audio_sync":"pass"}'

# Validate an exported bench report
python3 tools/verify_clip.py validate-report --report docs/testing/runs/<report>.json

# Compute public Tested vs Experimental summary from reviewed physical reports
python3 tools/verify_clip.py status-summary
```

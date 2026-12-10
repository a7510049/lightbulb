#!/usr/bin/env python3
"""
Lightbulb Studio — Unified USB, Patch, SD Deploy & Diagnostics Bridge
(lightbulb_studio/bridge/lightbulb_bridge.py)

Strict Guardrails:
  - Volatile RAM as of now.
  - ZERO codec-path rewrites; recorder codec selection and behaviour are unchanged.
  - Reuses battle-tested s5ii_os/tools/rig.py & s5ii_m5_fbscan.py transport
    and guardrails (op 0x75 for DRAM, op 0x48 ONLY for MMIO).
  - Supports --mock for 100% offline testing without touching live hardware.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
STUDIO_DIR = SCRIPT_DIR.parent
REPO_ROOT = STUDIO_DIR.parent
LANTERN_DIR = REPO_ROOT / "s5ii_os"
TOOLS_DIR = LANTERN_DIR / "tools"
BUILD_DIR = LANTERN_DIR / "build"
BULB_BIN = BUILD_DIR / "BULB.TXT"
BACKUP_STATE_FILE = STUDIO_DIR / ".live_usb_patch_backup.json"

if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

# Proven MC8223 FW 3.7 constants (verified word-for-word against rtdump.bin)
MODEL_VA = 0x10F93601C
FW_VA = 0x10F936008
MODEL_EXPECTED = 0x0157
FW_LOW16_EXPECTED = 0x0374
TDNR_NR10_VA = 0x10F883EA6
TDNR_NR10_STOCK = 0xA680

OP66_VA = 0x11FCF02D0
OP66_STOCK = 0xAA0003E4
SITEA_VA = 0x11D0ABA10
SITEA_STOCK = 0x97FFFCAC
SITEB_VA = 0x11D0ABB80
SITEB_STOCK = 0x97F09EBC

BTN_DIAG_BASE_UNCACHED = 0x41FCF0280
STAGE1_DIAG_BASE_UNCACHED = 0x41FCF02B0
STATUS_PAGE_UNCACHED = 0x4C8C0F000
LOG_RING_UNCACHED = 0x4C8C00000
LOG_RING_SIZE = 0xE000
IMX410_MODE_PTR_VA = 0x1172B1220
IMX410_MODES_BASE_VA = 0x11EAD94B0

UNCACHED_DELTA = 0x300000000

HEVC_BR_50M = 0x1DC227F8
HEVC_BR_100M = 0x1DC226A8
HEVC_BR_150M = 0x1DC22718
HEVC_BR_200M = 0x1DC22768
HEVC_BR_300M = 0x1DC227C8


def _enc_movz_w0(imm16: int) -> int:
    return 0x52800000 | ((imm16 & 0xFFFF) << 5)


def _utf16_diff_ops(va: int, stock_str: str, new_str: str) -> List[Dict[str, Any]]:
    if len(new_str) > len(stock_str):
        raise ValueError(f"UTF-16 label too long: {new_str!r} > {stock_str!r}")
    ops: List[Dict[str, Any]] = []
    for i in range(len(new_str) + 1):
        sv = ord(stock_str[i]) if i < len(stock_str) else 0
        nv = ord(new_str[i]) if i < len(new_str) else 0
        if sv != nv:
            ops.append({"kind": "dram16", "addr": va + i * 2, "stock": sv, "val": nv})
    return ops


def _hevc_br_ops(
    mt_br_va: int,
    desc_va: int,
    gui_mbps_va: int,
    br_lo32: int,
    max_mbps: int,
    avg_bps: int,
    tgt_kbps: int,
    gui_mbps: int,
) -> List[Dict[str, Any]]:
    ops = [
        {"kind": "dram32", "addr": mt_br_va, "val": br_lo32},
        {"kind": "dram32", "addr": desc_va + 0x2C, "val": avg_bps},
        {"kind": "dram32", "addr": desc_va + 0x30, "val": tgt_kbps},
    ]
    if max_mbps:
        ops.append({"kind": "dram32", "addr": desc_va + 0x00, "val": max_mbps})
    if gui_mbps_va and gui_mbps:
        ops.append({"kind": "dram32", "addr": gui_mbps_va, "val": gui_mbps})
    return ops


def _tile2_ops(tile_va: int, w: int, h: int, w0: int, w1: int) -> List[Dict[str, Any]]:
    return [
        {"kind": "dram32", "addr": tile_va + 0x18, "val": w0},
        {"kind": "dram32", "addr": tile_va + 0x1C, "val": h},
        {"kind": "dram32", "addr": tile_va + 0x20, "val": w},
        {"kind": "dram32", "addr": tile_va + 0x24, "val": h},
        {"kind": "dram32", "addr": tile_va + 0x38, "val": w0},
        {"kind": "dram32", "addr": tile_va + 0x40, "val": w1},
        {"kind": "dram32", "addr": tile_va + 0x44, "val": h},
        {"kind": "dram32", "addr": tile_va + 0x48, "val": w},
        {"kind": "dram32", "addr": tile_va + 0x4C, "val": h},
    ]


def _og_size_ops(
    w: int, h: int, w0: int, w1: int, lbl2398: str, lbl2400: str
) -> List[Dict[str, Any]]:
    h32 = h >> 5
    mbs = ((w >> 4) * (h >> 4)) >> 1
    ops: List[Dict[str, Any]] = []
    for d in (0x11DC3F808, 0x11DC3F868, 0x11DC3F8C8, 0x11DC3F928):
        ops.extend([
            {"kind": "dram32", "addr": d + 0x04, "val": w},
            {"kind": "dram32", "addr": d + 0x08, "val": h},
            {"kind": "dram32", "addr": d + 0x40, "val": h32},
            {"kind": "dram32", "addr": d + 0x48, "val": h32},
            {"kind": "dram32", "addr": d + 0x4C, "val": mbs},
        ])
    ops.extend(_tile2_ops(0x11DD15F80, w, h, w0, w1))
    ops.extend([
        {"kind": "code32", "addr": 0x11CE5A084, "stock": 0x5282E800, "val": _enc_movz_w0(w)},
        {"kind": "code32", "addr": 0x11CE5A08C, "stock": 0x5281F000, "val": _enc_movz_w0(h)},
        {"kind": "code32", "addr": 0x11D153CD4, "stock": 0x5282E800, "val": _enc_movz_w0(w)},
        {"kind": "code32", "addr": 0x11D153CDC, "stock": 0x5281F000, "val": _enc_movz_w0(h)},
    ])
    ops.extend(_utf16_diff_ops(0x11F2005F0, "5952x3968(3:2),23.98p", lbl2398))
    ops.extend(_utf16_diff_ops(0x11F200A10, "5952x3968(3:2),24.00p", lbl2400))
    return ops


def _ntsc_menu_swap_ops(
    ui0: int, ui1: int, wl0: int, wl1: int, new_mid: int
) -> List[Dict[str, Any]]:
    return [
        {"kind": "dram32", "addr": ui0, "val": 0x01010000 | new_mid},
        {"kind": "dram32", "addr": ui1, "val": 0x01018000 | new_mid},
        {"kind": "dram16", "addr": wl0, "val": new_mid},
        {"kind": "dram16", "addr": wl1, "val": 0x8000 | new_mid},
    ]


def build_patch_catalog() -> List[Dict[str, Any]]:
    """Canonical Lightbulb OS patch catalog (1:1 parity with kernel/kern_patches.c)."""
    cs6k_base_ops = [
        {"kind": "dram32", "addr": 0x11DD08858, "val": 0x1DC3F208},
        {"kind": "dram32", "addr": 0x11DD08840, "val": 0x1DC3F2C8},
        {"kind": "dram32", "addr": 0x11DD08828, "val": 0x1DC3F388},
        {"kind": "dram32", "addr": 0x11DD08810, "val": 0x1DC3F448},
        {"kind": "dram32", "addr": 0x11DD0CCF8, "val": 0x1DD15D00},
        {"kind": "code32", "addr": 0x11CE5A05C, "stock": 0x5282E000, "val": 0x5282E800},
        {"kind": "code32", "addr": 0x11CE5A064, "stock": 0x52819E00, "val": 0x52813A00},
        {"kind": "code32", "addr": 0x11D153C98, "stock": 0x5282E000, "val": 0x5282E800},
        {"kind": "code32", "addr": 0x11D153CA0, "stock": 0x52819E00, "val": 0x52813A00},
        {"kind": "code32", "addr": 0x11D2AEA2C, "stock": 0x5282E000, "val": 0x5282E800},
        {"kind": "code32", "addr": 0x11D2AEA34, "stock": 0x52819E00, "val": 0x52813A00},
        *_utf16_diff_ops(0x11F200680, "5888x3312(16:9),23.98p", "5952x2512(CS6K),23.98p"),
        *_utf16_diff_ops(0x11F200A40, "5888x3312(16:9),24.00p", "5952x2512(CS6K),24.00p"),
        *_utf16_diff_ops(0x11F2008F0, "5888x3312(16:9),25.00p", "5952x2512(CS6K),25.00p"),
        *_utf16_diff_ops(0x11F200650, "5888x3312(16:9),29.97p", "5952x2512(CS6K),29.97p"),
    ]
    cs6k_fast_ops = cs6k_base_ops + [
        {"kind": "dram32", "addr": 0x11EADA6C8, "val": 0x1EADA3B0},
        {"kind": "dram32", "addr": 0x11EADA758, "val": 0x1EADA3B0},
    ]

    return [
        # --- SECTION 1: NR OFF (pure volatile Code32 bypasses; 0 EEPROM-mirror writes!) ---
        {
            "id": "tdnr_alpha",
            "name": "3DNR Alpha 100% Live (SW)",
            "group": "NR OFF",
            "desc": "IM_3DNR_Set_Alpha -> ALPHASEL=1, VAL=0xFFFFFF (TRUE 0% lag!)",
            "probe": {"kind": "code32", "addr": 0x11DA61544},
            "choices": [
                {"label": "STOCK (AUTO)", "probe_val": 0x39400023, "ops": []},
                {
                    "label": "TRUE 0% NR (0xFFFFFF)",
                    "probe_val": 0x52800023,
                    "ops": [
                        {"kind": "code32", "addr": 0x11DA61544, "stock": 0x39400023, "val": 0x52800023},
                        {"kind": "code32", "addr": 0x11DA61570, "stock": 0x39400C21, "val": 0x529FFFE2},
                        {"kind": "code32", "addr": 0x11DA61574, "stock": 0x33101C22, "val": 0x72A01FE2},
                    ],
                },
            ],
        },
        {
            "id": "r2y_ynr",
            "name": "R2Y Luma NR (SW Bypass)",
            "group": "NR OFF",
            "desc": "SW bypass: IM_R2Y_Ctrl_Ynr -> YNREN=0 (PCLK-safe, 0 MMIO)",
            "probe": {"kind": "code32", "addr": 0x11DABEEC8},
            "choices": [
                {"label": "STOCK (ACTIVE)", "probe_val": 0x33000443, "ops": []},
                {"label": "DISABLED (SW OFF)", "probe_val": 0xD503201F, "ops": [{"kind": "code32", "addr": 0x11DABEEC8, "stock": 0x33000443, "val": 0xD503201F}]},
            ],
        },
        {
            "id": "r2y_edgenr_cnr",
            "name": "R2Y EdgeNR (SW Bypass)",
            "group": "NR OFF",
            "desc": "SW bypass: IM_R2Y_Ctrl_EdgeNR -> EDGENREN=0 (PCLK-safe)",
            "probe": {"kind": "code32", "addr": 0x11DABF048},
            "choices": [
                {"label": "STOCK (ACTIVE)", "probe_val": 0x33000062, "ops": []},
                {"label": "DISABLED (SW OFF)", "probe_val": 0x121F7842, "ops": [{"kind": "code32", "addr": 0x11DABF048, "stock": 0x33000062, "val": 0x121F7842}]},
            ],
        },
        {
            "id": "cnr_otf_c",
            "name": "Chroma NR (live + offline)",
            "group": "NR OFF",
            "desc": "IM_CNR_OTF_Ctrl_C and IM_CNR_OFL_Ctrl_C: chroma NR off",
            "probe": {"kind": "code32", "addr": 0x11DA69C78},
            "choices": [
                {"label": "STOCK (ACTIVE)", "probe_val": 0x33000002, "ops": []},
                {
                    "label": "DISABLED (SW OFF)",
                    "probe_val": 0xD503201F,
                    "ops": [
                        {"kind": "code32", "addr": 0x11DA69C78, "stock": 0x33000002, "val": 0xD503201F},
                        {"kind": "code32", "addr": 0x11DA69C94, "stock": 0x33000062, "val": 0xD503201F},
                        {"kind": "code32", "addr": 0x11DA69CA4, "stock": 0x33000062, "val": 0xD503201F},
                        {"kind": "code32", "addr": 0x11DA698E4, "stock": 0x33000003, "val": 0xD503201F},
                        {"kind": "code32", "addr": 0x11DA69908, "stock": 0x33000062, "val": 0xD503201F},
                        {"kind": "code32", "addr": 0x11DA69918, "stock": 0x33000062, "val": 0xD503201F},
                    ],
                },
            ],
        },
        {
            "id": "tdnr_spnr",
            "name": "Spatial NR",
            "group": "NR OFF",
            "desc": "Second noise filter inside the 3DNR block (both units off)",
            "probe": {"kind": "code32", "addr": 0x11DA61254},
            "choices": [
                {"label": "STOCK (ACTIVE)", "probe_val": 0x39400022, "ops": []},
                {
                    "label": "DISABLED (SW OFF)",
                    "probe_val": 0x52800002,
                    "ops": [
                        {"kind": "code32", "addr": 0x11DA61254, "stock": 0x39400022, "val": 0x52800002},
                        {"kind": "code32", "addr": 0x11DA6126C, "stock": 0x39400422, "val": 0x52800002},
                    ],
                },
            ],
        },
        {
            "id": "r2y_csy",
            "name": "Color Suppression",
            "group": "NR OFF",
            "desc": "Fades color in shadows and highlights. Off = color kept",
            "probe": {"kind": "code32", "addr": 0x11DAC1698},
            "choices": [
                {"label": "STOCK (ACTIVE)", "probe_val": 0x33000062, "ops": []},
                {
                    "label": "DISABLED (SW OFF)",
                    "probe_val": 0xD503201F,
                    "ops": [
                        {"kind": "code32", "addr": 0x11DAC1698, "stock": 0x33000062, "val": 0xD503201F},
                        {"kind": "code32", "addr": 0x11DAC148C, "stock": 0x33000047, "val": 0x121F78E7},
                    ],
                },
            ],
        },
        {
            "id": "r2y_lpf",
            "name": "Skin Smoothing + Color NR",
            "group": "NR OFF",
            "desc": "Skin smoothing filter and R2Y color NR off in every setting",
            "probe": {"kind": "code32", "addr": 0x11DAC4F44},
            "choices": [
                {"label": "STOCK (AUTO)", "probe_val": 0xB9330002, "ops": []},
                {
                    "label": "DISABLED (SW OFF)",
                    "probe_val": 0xB933001F,
                    "ops": [
                        {"kind": "code32", "addr": 0x11DAC4F44, "stock": 0xB9330002, "val": 0xB933001F},
                        {"kind": "code32", "addr": 0x11DAC11D4, "stock": 0xB9340002, "val": 0xB934001F},
                    ],
                },
            ],
        },
        {
            "id": "tdnr_wght_max",
            "name": "3DNR Weight Max (code)",
            "group": "NR OFF",
            "desc": "Least temporal blending at any NR setting (code, not eep_fix)",
            "probe": {"kind": "code32", "addr": 0x11D217654},
            "choices": [
                {"label": "STOCK (BY NR)", "probe_val": 0x12001C00, "ops": []},
                {
                    "label": "MAX WEIGHT (0x7FF)",
                    "probe_val": 0x52800000,
                    "ops": [{"kind": "code32", "addr": 0x11D217654, "stock": 0x12001C00, "val": 0x52800000}],
                },
            ],
        },
        # --- SECTION 2: SHARP OFF ---
        {
            "id": "r2y_edge",
            "name": "R2Y Sharpening H/M/L (SW)",
            "group": "SHARP OFF",
            "desc": "SW bypass: High/Med/Low Edge en=0 inside IM_R2Y (0 MMIO)",
            "probe": {"kind": "code32", "addr": 0x11DABF618},
            "choices": [
                {"label": "STOCK (ACTIVE)", "probe_val": 0x330000C2, "ops": []},
                {
                    "label": "ALL 3 OFF (SW)",
                    "probe_val": 0x121F7842,
                    "ops": [
                        {"kind": "code32", "addr": 0x11DABF618, "stock": 0x330000C2, "val": 0x121F7842},
                        {"kind": "code32", "addr": 0x11DABFE28, "stock": 0x330000C2, "val": 0x121F7842},
                        {"kind": "code32", "addr": 0x11DAC0654, "stock": 0x330000A2, "val": 0x121F7842},
                        {"kind": "code32", "addr": 0x11DABF28C, "stock": 0x33000222, "val": 0x121F7842},
                        {"kind": "code32", "addr": 0x11DABFA9C, "stock": 0x33000222, "val": 0x121F7842},
                        {"kind": "code32", "addr": 0x11DAC02B8, "stock": 0x33000122, "val": 0x121F7842},
                        {"kind": "dram32_rmw", "addr": 0x117D1A518, "clear_mask": 1, "val": 0},
                        {"kind": "dram32_rmw", "addr": 0x117D1A520, "clear_mask": 1, "val": 0},
                        {"kind": "dram32_rmw", "addr": 0x117D1A528, "clear_mask": 1, "val": 0},
                    ],
                },
            ],
        },
        {
            "id": "r2y_edge_detail",
            "name": "Edge Dot-Noise + CRef Adj",
            "group": "SHARP OFF",
            "desc": "Edge dot-noise filter and color-reference edge adjust off",
            "probe": {"kind": "code32", "addr": 0x11DAC09B8},
            "choices": [
                {"label": "STOCK (ACTIVE)", "probe_val": 0xB9310003, "ops": []},
                {
                    "label": "DISABLED (SW OFF)",
                    "probe_val": 0xB931001F,
                    "ops": [
                        {"kind": "code32", "addr": 0x11DAC09B8, "stock": 0xB9310003, "val": 0xB931001F},
                        {"kind": "code32", "addr": 0x11DAC0ECC, "stock": 0xB9321402, "val": 0xB932141F},
                    ],
                },
            ],
        },
        # --- SECTION 3: REC MODES ---
        {
            "id": "rec_cs6k",
            "name": "6K CinemaScope (5.9K)",
            "group": "REC MODES",
            "desc": "Replaces 5.9K -> 5952x2512 2.37:1 CS6K (+optional 15ms 0x0B + GUI)",
            "probe": {"kind": "dram32", "addr": 0x11DD08858},
            "choices": [
                {"label": "STOCK (5.9K 16:9)", "probe_val": 0x1DC3ED88, "ops": []},
                {"label": "CS6K 5952x2512 (2.37)", "probe_val": 0x1DC3F208, "ops": cs6k_base_ops},
                {"label": "CS6K 15ms FAST (0x0B)", "probe_val": 0x1DC3F208, "ops": cs6k_fast_ops},
            ],
        },
        {
            "id": "rec_cs4k_60p",
            "name": "CinemaScope 4K 48/60p",
            "group": "REC MODES",
            "desc": "Full-width 6064x2360 (0x0B) 48/60p: CS4K 4096x1728 or 3840x1600",
            "probe": {"kind": "dram32", "addr": 0x11EADA788},
            "choices": [
                {"label": "STOCK (APS-C 4K60)", "probe_val": 0x1EADA530, "ops": []},
                {
                    "label": "CS4K 4096x1728 (FF)",
                    "probe_val": 0x1EADA3B0,
                    "ops": [
                        {"kind": "dram32", "addr": 0x11EADA788, "val": 0x1EADA3B0},
                        {"kind": "dram32", "addr": 0x11DC3A590, "val": 1728},
                        {"kind": "dram32", "addr": 0x11DC3A5C8, "val": 54},
                        {"kind": "dram32", "addr": 0x11DC3A5D0, "val": 54},
                        {"kind": "dram32", "addr": 0x11DC3A5D4, "val": 13824},
                        {"kind": "dram32", "addr": 0x11DC3A350, "val": 1728},
                        {"kind": "dram32", "addr": 0x11DC3A388, "val": 54},
                        {"kind": "dram32", "addr": 0x11DC3A390, "val": 54},
                        {"kind": "dram32", "addr": 0x11DC3A394, "val": 13824},
                        *_tile2_ops(0x11DD14EA0, 4096, 1728, 2048, 2048),
                        *_utf16_diff_ops(0x11F200770, "4096x2160(17:9),59.94p", "4096x1728(CS4K),59.94p"),
                    ],
                },
                {
                    "label": "UHD 3840x1600 (FF)",
                    "probe_val": 0x1EADA3B0,
                    "ops": [
                        {"kind": "dram32", "addr": 0x11EADA788, "val": 0x1EADA3B0},
                        {"kind": "dram32", "addr": 0x11DC35EB0, "val": 1600},
                        {"kind": "dram32", "addr": 0x11DC35EE8, "val": 50},
                        {"kind": "dram32", "addr": 0x11DC35EF0, "val": 50},
                        {"kind": "dram32", "addr": 0x11DC35EF4, "val": 12000},
                        {"kind": "dram32", "addr": 0x11DC35C70, "val": 1600},
                        {"kind": "dram32", "addr": 0x11DC35CA8, "val": 50},
                        {"kind": "dram32", "addr": 0x11DC35CB0, "val": 50},
                        {"kind": "dram32", "addr": 0x11DC35CB4, "val": 12000},
                        {"kind": "dram32", "addr": 0x11DC373B0, "val": 1600},
                        {"kind": "dram32", "addr": 0x11DC373E8, "val": 50},
                        {"kind": "dram32", "addr": 0x11DC373F0, "val": 50},
                        {"kind": "dram32", "addr": 0x11DC373F4, "val": 12000},
                        *_tile2_ops(0x11DD14AE0, 3840, 1600, 1920, 1920),
                        *_utf16_diff_ops(0x11F2004A0, "3840x2160(16:9),59.94p", "3840x1600(CS4K),59.94p"),
                    ],
                },
            ],
        },
        {
            "id": "rec_og_size",
            "name": "Open Gate Size (3:2)",
            "group": "REC MODES",
            "desc": "Oversampled 3:2 Open Gate (DESC + TILE + MOVZ + GUI labels)",
            "probe": {"kind": "dram32", "addr": 0x11DC3F80C},
            "choices": [
                {"label": "STOCK (6K 5952x3968)", "probe_val": 5952, "ops": []},
                {"label": "5.4K (5376x3584)", "probe_val": 5376, "ops": _og_size_ops(5376, 3584, 2688, 2688, "5376x3584(3:2),23.98p", "5376x3584(3:2),24.00p")},
                {"label": "4.6K (4608x3072)", "probe_val": 4608, "ops": _og_size_ops(4608, 3072, 2304, 2304, "4608x3072(3:2),23.98p", "4608x3072(3:2),24.00p")},
                {"label": "4.2K (4224x2816)", "probe_val": 4224, "ops": _og_size_ops(4224, 2816, 2176, 2048, "4224x2816(3:2),23.98p", "4224x2816(3:2),24.00p")},
                {"label": "2.88K (2880x1920)", "probe_val": 2880, "ops": _og_size_ops(2880, 1920, 1536, 1344, "2880x1920(3:2),23.98p", "2880x1920(3:2),24.00p")},
            ],
        },
        {
            "id": "rec_extra_menu",
            "name": "Extra MOV Menu Modes",
            "group": "REC MODES",
            "desc": "Adds True 24p/48p/3.3K60/FHD120 or 4K120[EXP] into NTSC MOV!",
            "probe": {"kind": "dram32", "addr": 0x10FA00718},
            "choices": [
                {"label": "STOCK (NTSC MOV)", "probe_val": 0x010100FD, "ops": []},
                {
                    "label": "+24p/48p/3.3K60/120p",
                    "probe_val": 0x0101013B,
                    "ops": [
                        *_ntsc_menu_swap_ops(0x10FA00718, 0x10FA00728, 0x11E757204, 0x11E757206, 0x013B),
                        *_ntsc_menu_swap_ops(0x10FA00738, 0x10FA00748, 0x11E75720C, 0x11E75720E, 0x013F),
                        *_ntsc_menu_swap_ops(0x10FA00758, 0x10FA00768, 0x11E757210, 0x11E757212, 0x0154),
                        *_ntsc_menu_swap_ops(0x10FA00778, 0x10FA00788, 0x11E757214, 0x11E757216, 0x00E7),
                        *_ntsc_menu_swap_ops(0x10FA00798, 0x10FA007A8, 0x11E757218, 0x11E75721A, 0x00D8),
                        *_ntsc_menu_swap_ops(0x10FA007D8, 0x10FA007E8, 0x11E757224, 0x11E757226, 0x0112),
                    ],
                },
                {
                    "label": "+4K120/C4K120 [EXP]",
                    "probe_val": 0x010100B4,
                    "ops": [
                        *_ntsc_menu_swap_ops(0x10FA00718, 0x10FA00728, 0x11E757204, 0x11E757206, 0x00B4),
                        *_ntsc_menu_swap_ops(0x10FA00738, 0x10FA00748, 0x11E75720C, 0x11E75720E, 0x008E),
                        *_ntsc_menu_swap_ops(0x10FA00758, 0x10FA00768, 0x11E757210, 0x11E757212, 0x00D8),
                        *_ntsc_menu_swap_ops(0x10FA00778, 0x10FA00788, 0x11E757214, 0x11E757216, 0x0112),
                        *_ntsc_menu_swap_ops(0x10FA00798, 0x10FA007A8, 0x11E757218, 0x11E75721A, 0x00FC),
                        *_ntsc_menu_swap_ops(0x10FA007D8, 0x10FA007E8, 0x11E757224, 0x11E757226, 0x0094),
                    ],
                },
            ],
        },
        {
            "id": "rec_6k_og_br",
            "name": "6K Open Gate Bitrate",
            "group": "REC MODES",
            "desc": "5952x3968 3:2 (all fps): 300M HQ, 150M Bal, or 100M Light + GUI",
            "probe": {"kind": "dram32", "addr": 0x11DD087C0},
            "choices": [
                {"label": "STOCK (200M)", "probe_val": HEVC_BR_200M, "ops": []},
                {
                    "label": "300M HIGH (+50%)",
                    "probe_val": HEVC_BR_300M,
                    "ops": [
                        *_hevc_br_ops(0x11DD087C0, 0x11DC3F808, 0x10FA510E4, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD087A8, 0x11DC3F868, 0x10FA5110C, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD09930, 0x11DC3F8C8, 0x10FA510BC, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD09918, 0x11DC3F928, 0x10FA51094, HEVC_BR_300M, 600, 288000000, 300000, 300),
                    ],
                },
                {
                    "label": "150M BALANCED (-25%)",
                    "probe_val": HEVC_BR_150M,
                    "ops": [
                        *_hevc_br_ops(0x11DD087C0, 0x11DC3F808, 0x10FA510E4, HEVC_BR_150M, 0, 144000000, 150000, 150),
                        *_hevc_br_ops(0x11DD087A8, 0x11DC3F868, 0x10FA5110C, HEVC_BR_150M, 0, 144000000, 150000, 150),
                        *_hevc_br_ops(0x11DD09930, 0x11DC3F8C8, 0x10FA510BC, HEVC_BR_150M, 0, 144000000, 150000, 150),
                        *_hevc_br_ops(0x11DD09918, 0x11DC3F928, 0x10FA51094, HEVC_BR_150M, 0, 144000000, 150000, 150),
                    ],
                },
                {
                    "label": "100M LIGHT (-50%)",
                    "probe_val": HEVC_BR_100M,
                    "ops": [
                        *_hevc_br_ops(0x11DD087C0, 0x11DC3F808, 0x10FA510E4, HEVC_BR_100M, 0, 96000000, 100000, 100),
                        *_hevc_br_ops(0x11DD087A8, 0x11DC3F868, 0x10FA5110C, HEVC_BR_100M, 0, 96000000, 100000, 100),
                        *_hevc_br_ops(0x11DD09930, 0x11DC3F8C8, 0x10FA510BC, HEVC_BR_100M, 0, 96000000, 100000, 100),
                        *_hevc_br_ops(0x11DD09918, 0x11DC3F928, 0x10FA51094, HEVC_BR_100M, 0, 96000000, 100000, 100),
                    ],
                },
            ],
        },
        {
            "id": "rec_384k_og_br",
            "name": "3.84K Open Gate 200M",
            "group": "REC MODES",
            "desc": "Raises MP4 Lite 3840x2560 3:2 from 50M to 200M HQ (4.0x!) + GUI",
            "probe": {"kind": "dram32", "addr": 0x11DD0A0C8},
            "choices": [
                {"label": "STOCK (50M LITE)", "probe_val": HEVC_BR_50M, "ops": []},
                {
                    "label": "200M HQ (4.0x!)",
                    "probe_val": HEVC_BR_200M,
                    "ops": [
                        *_hevc_br_ops(0x11DD0A0C8, 0x11DC37768, 0x10FA52B24, HEVC_BR_200M, 0, 192000000, 200000, 200),
                        *_hevc_br_ops(0x11DD0A0E0, 0x11DC377C8, 0x10FA52B4C, HEVC_BR_200M, 0, 192000000, 200000, 200),
                        *_hevc_br_ops(0x11DD0A0B0, 0x11DC37828, 0, HEVC_BR_200M, 0, 192000000, 200000, 0),
                        *_hevc_br_ops(0x11DD0A098, 0x11DC37888, 0, HEVC_BR_200M, 0, 192000000, 200000, 0),
                    ],
                },
                {
                    "label": "150M MED (3.0x)",
                    "probe_val": HEVC_BR_150M,
                    "ops": [
                        *_hevc_br_ops(0x11DD0A0C8, 0x11DC37768, 0x10FA52B24, HEVC_BR_150M, 0, 144000000, 150000, 150),
                        *_hevc_br_ops(0x11DD0A0E0, 0x11DC377C8, 0x10FA52B4C, HEVC_BR_150M, 0, 144000000, 150000, 150),
                        *_hevc_br_ops(0x11DD0A0B0, 0x11DC37828, 0, HEVC_BR_150M, 0, 144000000, 150000, 0),
                        *_hevc_br_ops(0x11DD0A098, 0x11DC37888, 0, HEVC_BR_150M, 0, 144000000, 150000, 0),
                    ],
                },
                {
                    "label": "100M ECO (2.0x)",
                    "probe_val": HEVC_BR_100M,
                    "ops": [
                        *_hevc_br_ops(0x11DD0A0C8, 0x11DC37768, 0x10FA52B24, HEVC_BR_100M, 0, 96000000, 100000, 100),
                        *_hevc_br_ops(0x11DD0A0E0, 0x11DC377C8, 0x10FA52B4C, HEVC_BR_100M, 0, 96000000, 100000, 100),
                        *_hevc_br_ops(0x11DD0A0B0, 0x11DC37828, 0, HEVC_BR_100M, 0, 96000000, 100000, 0),
                        *_hevc_br_ops(0x11DD0A098, 0x11DC37888, 0, HEVC_BR_100M, 0, 96000000, 100000, 0),
                    ],
                },
            ],
        },
        {
            "id": "rec_59k_br",
            "name": "5.9K / CS6K Bitrate",
            "group": "REC MODES",
            "desc": "5.9K & CS6K (24-30p): 300M HQ (+50%) or 100M Light + GUI sync",
            "probe": {"kind": "dram32", "addr": 0x11DD08850},
            "choices": [
                {"label": "STOCK (200M)", "probe_val": HEVC_BR_200M, "ops": []},
                {
                    "label": "300M HIGH (+50%)",
                    "probe_val": HEVC_BR_300M,
                    "ops": [
                        *_hevc_br_ops(0x11DD08850, 0x11DC3ED88, 0x10FA51184, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD08838, 0x11DC3EE48, 0x10FA511AC, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD08820, 0x11DC3EF08, 0x10FA511FC, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD08808, 0x11DC3EFC8, 0x10FA511D4, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        {"kind": "dram32", "addr": 0x11DC3F234, "val": 288000000},
                        {"kind": "dram32", "addr": 0x11DC3F238, "val": 300000},
                        {"kind": "dram32", "addr": 0x11DC3F2F4, "val": 288000000},
                        {"kind": "dram32", "addr": 0x11DC3F2F8, "val": 300000},
                        {"kind": "dram32", "addr": 0x11DC3F3B4, "val": 288000000},
                        {"kind": "dram32", "addr": 0x11DC3F3B8, "val": 300000},
                        {"kind": "dram32", "addr": 0x11DC3F474, "val": 288000000},
                        {"kind": "dram32", "addr": 0x11DC3F478, "val": 300000},
                    ],
                },
                {
                    "label": "100M LIGHT (-50%)",
                    "probe_val": HEVC_BR_100M,
                    "ops": [
                        *_hevc_br_ops(0x11DD08850, 0x11DC3ED88, 0x10FA51184, HEVC_BR_100M, 0, 96000000, 100000, 100),
                        *_hevc_br_ops(0x11DD08838, 0x11DC3EE48, 0x10FA511AC, HEVC_BR_100M, 0, 96000000, 100000, 100),
                        *_hevc_br_ops(0x11DD08820, 0x11DC3EF08, 0x10FA511FC, HEVC_BR_100M, 0, 96000000, 100000, 100),
                        *_hevc_br_ops(0x11DD08808, 0x11DC3EFC8, 0x10FA511D4, HEVC_BR_100M, 0, 96000000, 100000, 100),
                    ],
                },
            ],
        },
        {
            "id": "rec_6k_dci_br",
            "name": "6K 17:9 DCI Bitrate",
            "group": "REC MODES",
            "desc": "5952x3136 17:9 DCI (24-30p): 300M HQ (+50%) or 100M Light + GUI",
            "probe": {"kind": "dram32", "addr": 0x11DD09DE0},
            "choices": [
                {"label": "STOCK (200M)", "probe_val": HEVC_BR_200M, "ops": []},
                {
                    "label": "300M HIGH (+50%)",
                    "probe_val": HEVC_BR_300M,
                    "ops": [
                        *_hevc_br_ops(0x11DD09DE0, 0x11DC3F688, 0x10FA5129C, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD09DF8, 0x11DC3F6E8, 0x10FA51274, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD09E10, 0x11DC3F748, 0x10FA5124C, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD09E28, 0x11DC3F7A8, 0x10FA51224, HEVC_BR_300M, 600, 288000000, 300000, 300),
                    ],
                },
                {
                    "label": "100M LIGHT (-50%)",
                    "probe_val": HEVC_BR_100M,
                    "ops": [
                        *_hevc_br_ops(0x11DD09DE0, 0x11DC3F688, 0x10FA5129C, HEVC_BR_100M, 0, 96000000, 100000, 100),
                        *_hevc_br_ops(0x11DD09DF8, 0x11DC3F6E8, 0x10FA51274, HEVC_BR_100M, 0, 96000000, 100000, 100),
                        *_hevc_br_ops(0x11DD09E10, 0x11DC3F748, 0x10FA5124C, HEVC_BR_100M, 0, 96000000, 100000, 100),
                        *_hevc_br_ops(0x11DD09E28, 0x11DC3F7A8, 0x10FA51224, HEVC_BR_100M, 0, 96000000, 100000, 100),
                    ],
                },
            ],
        },
        {
            "id": "rec_4k24_br",
            "name": "4K/C4K 24-30p Bitrate",
            "group": "REC MODES",
            "desc": "Boosts 4K & C4K 10-bit 4:2:2 24-30p from 150M to 200M/300M + GUI",
            "probe": {"kind": "dram32", "addr": 0x11DD083B8},
            "choices": [
                {"label": "STOCK (150M)", "probe_val": HEVC_BR_150M, "ops": []},
                {
                    "label": "200M HIGH (+33%)",
                    "probe_val": HEVC_BR_200M,
                    "ops": [
                        *_hevc_br_ops(0x11DD083B8, 0x11DC32D88, 0x10FA51954, HEVC_BR_200M, 0, 192000000, 200000, 200),
                        *_hevc_br_ops(0x11DD08E20, 0x11DC33868, 0x10FA5197C, HEVC_BR_200M, 0, 192000000, 200000, 200),
                        *_hevc_br_ops(0x11DD083A0, 0x11DC34528, 0x10FA519CC, HEVC_BR_200M, 0, 192000000, 200000, 200),
                        *_hevc_br_ops(0x11DD08388, 0x11DC35608, 0x10FA50234, HEVC_BR_200M, 0, 192000000, 200000, 200),
                        *_hevc_br_ops(0x11DD08748, 0x11DC395C8, 0x10FA515E4, HEVC_BR_200M, 0, 192000000, 200000, 200),
                        *_hevc_br_ops(0x11DD08730, 0x11DC39988, 0x10FA5160C, HEVC_BR_200M, 0, 192000000, 200000, 200),
                        *_hevc_br_ops(0x11DD08718, 0x11DC39CE8, 0x10FA5165C, HEVC_BR_200M, 0, 192000000, 200000, 200),
                        *_hevc_br_ops(0x11DD08700, 0x11DC3A048, 0x10FA5188C, HEVC_BR_200M, 0, 192000000, 200000, 200),
                    ],
                },
                {
                    "label": "300M MAX (2.0x)",
                    "probe_val": HEVC_BR_300M,
                    "ops": [
                        *_hevc_br_ops(0x11DD083B8, 0x11DC32D88, 0x10FA51954, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD08E20, 0x11DC33868, 0x10FA5197C, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD083A0, 0x11DC34528, 0x10FA519CC, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD08388, 0x11DC35608, 0x10FA50234, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD08748, 0x11DC395C8, 0x10FA515E4, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD08730, 0x11DC39988, 0x10FA5160C, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD08718, 0x11DC39CE8, 0x10FA5165C, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD08700, 0x11DC3A048, 0x10FA5188C, HEVC_BR_300M, 600, 288000000, 300000, 300),
                    ],
                },
            ],
        },
        {
            "id": "rec_4k60_br",
            "name": "4K/C4K 48-60p Bitrate",
            "group": "REC MODES",
            "desc": "Boosts 4K & C4K 48/50/60p LongGOP from 200M to 300M (+50%) + GUI",
            "probe": {"kind": "dram32", "addr": 0x11DD08358},
            "choices": [
                {"label": "STOCK (200M)", "probe_val": HEVC_BR_200M, "ops": []},
                {
                    "label": "300M HIGH (+50%)",
                    "probe_val": HEVC_BR_300M,
                    "ops": [
                        *_hevc_br_ops(0x11DD08358, 0x11DC373A8, 0x10FA4FFB4, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD08370, 0x11DC368C8, 0x10FA4FFDC, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD088C8, 0x11DC3A588, 0x10FA4FD0C, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD088E0, 0x11DC3A348, 0x10FA4FD5C, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD088F8, 0x11DC35EA8, 0x10FA51B5C, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        *_hevc_br_ops(0x11DD08910, 0x11DC35C68, 0x10FA51BD4, HEVC_BR_300M, 600, 288000000, 300000, 300),
                        {"kind": "dram32", "addr": 0x10FA517EC, "val": 300},
                        {"kind": "dram32", "addr": 0x10FA51864, "val": 300},
                    ],
                },
            ],
        },
        {
            "id": "rec_300m_turbo",
            "name": "300M -> 400M Turbo Cap",
            "group": "REC MODES",
            "desc": "Upgrades ALL 300M modes to 400 Mbps (V90 SD or USB-SSD) + GUI",
            "probe": {"kind": "dram32", "addr": 0x11DC227D0},
            "choices": [
                {"label": "STOCK (300M CAP)", "probe_val": 300000000, "ops": []},
                {
                    "label": "400M TURBO (V90/SSD)",
                    "probe_val": 400000000,
                    "ops": [
                        {"kind": "dram32", "addr": 0x11DC227D0, "val": 400000000},
                        {"kind": "dram32", "addr": 0x11DC227D4, "val": 400000000},
                        *_utf16_diff_ops(0x11F2097D0, "300Mbps", "400Mbps"),
                    ],
                },
            ],
        },
        {
            "id": "rec_time_limit",
            "name": "5.9K/6K Time Limit",
            "group": "REC MODES",
            "desc": "Stock: 5.9K and 6K at 25/30p stop after 30 min. Can get hot",
            "probe": {"kind": "code32", "addr": 0x11CF7F9B4},
            "choices": [
                {"label": "STOCK (30 MIN)", "probe_val": 0x1A801294, "ops": []},
                {"label": "NO LIMIT (LIKE 4K)", "probe_val": 0xD503201F, "ops": [{"kind": "code32", "addr": 0x11CF7F9B4, "stock": 0x1A801294, "val": 0xD503201F}]},
            ],
        },
        # --- SECTION 4: SENSOR LAB ---
        {
            "id": "rec_sensor_lab",
            "name": "IMX410 Sensor Lab [EXP]",
            "group": "SENSOR LAB",
            "desc": "Swaps FF 6K readout (0x01/0A) to fast/ultra-wide IMX410 modes!",
            "probe": {"kind": "dram32", "addr": 0x11EADA6C8},
            "choices": [
                {"label": "STOCK (6064x4040)", "probe_val": 0x1EAD9570, "ops": []},
                {"label": "2.57:1 6K Scope 15ms", "probe_val": 0x1EADA3B0, "ops": [{"kind": "dram32", "addr": 0x11EADA6C8, "val": 0x1EADA3B0}, {"kind": "dram32", "addr": 0x11EADA758, "val": 0x1EADA3B0}]},
                {"label": "4.52:1 6K Pano 8ms", "probe_val": 0x1EAD97B0, "ops": [{"kind": "dram32", "addr": 0x11EADA6C8, "val": 0x1EAD97B0}, {"kind": "dram32", "addr": 0x11EADA758, "val": 0x1EAD97B0}]},
                {"label": "3:2 Fast 3K OG 10ms", "probe_val": 0x1EAD9DB0, "ops": [{"kind": "dram32", "addr": 0x11EADA6C8, "val": 0x1EAD9DB0}, {"kind": "dram32", "addr": 0x11EADA758, "val": 0x1EAD9DB0}]},
                {"label": "2.63:1 120p Scp 5ms", "probe_val": 0x1EAD9F30, "ops": [{"kind": "dram32", "addr": 0x11EADA6C8, "val": 0x1EAD9F30}, {"kind": "dram32", "addr": 0x11EADA758, "val": 0x1EAD9F30}]},
                {"label": "3.18:1 Ultra 3K 4ms", "probe_val": 0x1EAD9E70, "ops": [{"kind": "dram32", "addr": 0x11EADA6C8, "val": 0x1EAD9E70}, {"kind": "dram32", "addr": 0x11EADA758, "val": 0x1EAD9E70}]},
                {"label": "3:2 APS-C 4.1K OG", "probe_val": 0x1EADA470, "ops": [{"kind": "dram32", "addr": 0x11EADA6C8, "val": 0x1EADA470}, {"kind": "dram32", "addr": 0x11EADA758, "val": 0x1EADA470}]},
                {"label": "3:1 Strip 2020x672", "probe_val": 0x1EAD9C30, "ops": [{"kind": "dram32", "addr": 0x11EADA6C8, "val": 0x1EAD9C30}, {"kind": "dram32", "addr": 0x11EADA758, "val": 0x1EAD9C30}]},
            ],
        },
    ]


def file_sha256(path: Path) -> Optional[str]:
    if not path.is_file():
        return None
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def _to_uncached(va: int) -> int:
    return (va + UNCACHED_DELTA) if 0x100000000 <= va < 0x200000000 else va


def _addr_allowed(kind: str, addr: int) -> bool:
    """Hardcoded volatile-only guardrail mirroring kernel/kern_patches.c."""
    if 0x11FCF0000 <= addr < 0x11FD00000 or 0x41FCF0000 <= addr < 0x41FD00000:
        return False
    if kind in ("mmio32", "mmio32_rmw"):
        return 0x16200000 <= addr < 0x164A0000 and (addr & 3) == 0
    if kind == "code32":
        if (addr & 3) != 0:
            return False
        for lo, hi in (
            (0x11CF7F9B4, 0x11CF7F9B8),
            (0x11DA61254, 0x11DA61270),
            (0x11DA61530, 0x11DA61590),
            (0x11DA698C0, 0x11DA69D00),
            (0x11DABEEB0, 0x11DAC0700),
            (0x11DAC09B8, 0x11DAC09BC),
            (0x11DAC0ECC, 0x11DAC0ED0),
            (0x11DAC11D4, 0x11DAC11D8),
            (0x11DAC1698, 0x11DAC169C),
            (0x11DAC148C, 0x11DAC1490),
            (0x11D217654, 0x11D217658),
            (0x11DAC4F44, 0x11DAC4F48),
            (0x11CE5A050, 0x11CE5A0C0),
            (0x11D153C90, 0x11D153CF0),
            (0x11D2AEA20, 0x11D2AEA50),
        ):
            if lo <= addr < hi:
                return True
        return False
    if kind in ("dram16", "dram32", "dram32_rmw"):
        align = 1 if kind == "dram16" else 3
        if (addr & align) != 0:
            return False
        for lo, hi in (
            (0x10FA00300, 0x10FA00B00),
            (0x10FA4EC00, 0x10FA53600),
            (0x110C83000, 0x110CA0000),
            (0x1172B0000, 0x117880000),
            (0x117D1A510, 0x117D1A538),
            (0x11DC22600, 0x11DC22A00),
            (0x11DC30000, 0x11DC40800),
            (0x11DD08000, 0x11DD16200),
            (0x11E757000, 0x11E757400),
            (0x11EADA6B0, 0x11EADA840),
            (0x11F200000, 0x11F2C0000),
        ):
            if lo <= addr < hi:
                return True
        return False
    return False


class MockTransport:
    """100% offline mock transport for automated unit tests and UI preview."""

    def __init__(self) -> None:
        self.mem: Dict[int, int] = {
            MODEL_VA: MODEL_EXPECTED,
            FW_VA: (0x0000 << 16) | FW_LOW16_EXPECTED,
            TDNR_NR10_VA & ~3: (TDNR_NR10_STOCK << 16) | 0xA080,
            OP66_VA: OP66_STOCK,
            SITEA_VA: SITEA_STOCK,
            SITEB_VA: SITEB_STOCK,
            IMX410_MODE_PTR_VA: (IMX410_MODES_BASE_VA + 0xC0) & 0xFFFFFFFF,
            IMX410_MODE_PTR_VA + 4: 0x00000001,
            BTN_DIAG_BASE_UNCACHED + 0x00: 0,
            BTN_DIAG_BASE_UNCACHED + 0x04: 0x424F4F54,
            BTN_DIAG_BASE_UNCACHED + 0x08: 142,
            BTN_DIAG_BASE_UNCACHED + 0x0C: 0,
            BTN_DIAG_BASE_UNCACHED + 0x10: 0,
            BTN_DIAG_BASE_UNCACHED + 0x14: 0,
            BTN_DIAG_BASE_UNCACHED + 0x18: 0,
            0x10F883E7C: (0x8080 << 16) | 0x8080,
            0x10F881BD8: 0x00000000,
            0x11DA61544: 0x39400023,
            0x11DA61570: 0x39400C21,
            0x11DA61574: 0x33101C22,
            0x11DABEEC8: 0x33000443,
            0x11DABF048: 0x33000062,
            0x11DA69C78: 0x33000002,
            0x11DA69C94: 0x33000062,
            0x11DA69CA4: 0x33000062,
            0x11DA698E4: 0x33000003,
            0x11DA69908: 0x33000062,
            0x11DA69918: 0x33000062,
            0x11DABF618: 0x330000C2,
            0x11DABFE28: 0x330000C2,
            0x11DAC0654: 0x330000A2,
            0x10F883E54: 0x08800080,
            0x11DA61254: 0x39400022,
            0x11DA6126C: 0x39400422,
            0x11DAC1698: 0x33000062,
            0x11DAC148C: 0x33000047,
            0x11DABF28C: 0x33000222,
            0x11DABFA9C: 0x33000222,
            0x11DAC02B8: 0x33000122,
            0x11D217654: 0x12001C00,
            0x11DAC4F44: 0xB9330002,
            0x11DAC11D4: 0xB9340002,
            0x11DAC09B8: 0xB9310003,
            0x11DAC0ECC: 0xB9321402,
            0x11CF7F9B4: 0x1A801294,
            0x11CE5A05C: 0x5282E000,
            0x11CE5A064: 0x52819E00,
            0x11D153C98: 0x5282E000,
            0x11D153CA0: 0x52819E00,
            0x11D2AEA2C: 0x5282E000,
            0x11D2AEA34: 0x52819E00,
            0x11CE5A084: 0x5282E800,
            0x11CE5A08C: 0x5281F000,
            0x11D153CD4: 0x5282E800,
            0x11D153CDC: 0x5281F000,
            0x11DD08858: 0x1DC3ED88,
            0x11EADA788: 0x1EADA530,
            0x11DC3F80C: 5952,
            0x10FA00718: 0x010100FD,
            0x11DD087C0: HEVC_BR_200M,
            0x11DD0A0C8: HEVC_BR_50M,
            0x11DD08850: HEVC_BR_200M,
            0x11DD09DE0: HEVC_BR_200M,
            0x11DD083B8: HEVC_BR_150M,
            0x11DD08358: HEVC_BR_200M,
            0x11DC227D0: 300000000,
            0x11EADA6C8: 0x1EAD9570,
        }
        self.writes: List[Tuple[int, int]] = []

    def read32(self, va: int) -> int:
        va_c = va - UNCACHED_DELTA if 0x400000000 <= va < 0x500000000 else va
        if va in self.mem:
            return self.mem[va]
        return self.mem.get(va_c, 0)

    def read16(self, va: int) -> int:
        aligned = va & ~3
        w = self.read32(aligned)
        return (w >> (16 if (va & 2) else 0)) & 0xFFFF

    def read_bytes(self, va: int, length: int) -> bytes:
        if va == LOG_RING_UNCACHED:
            msg = b"=== Lightbulb OS v1.8 (MC8223-FW3.7) MOCK LOG ===\nAUDIT: op66=0xaa0003e4 siteA=0x97fffcac siteB=0x97f09ebc -> PASS\nPATCH: precompiled patches registered\n"
            return msg.ljust(min(length, 512), b"\x00")
        out = bytearray()
        for off in range(0, length, 4):
            out.extend(struct.pack("<I", self.read32(va + off)))
        return bytes(out[:length])

    def write32(self, va: int, val: int) -> None:
        va_c = va - UNCACHED_DELTA if 0x400000000 <= va < 0x500000000 else va
        self.mem[va_c] = val & 0xFFFFFFFF
        self.writes.append((va, val & 0xFFFFFFFF))

    def write16(self, va: int, val: int) -> None:
        aligned = va & ~3
        cur = self.read32(aligned)
        if va & 2:
            nxt = (cur & 0x0000FFFF) | ((val & 0xFFFF) << 16)
        else:
            nxt = (cur & 0xFFFF0000) | (val & 0xFFFF)
        self.write32(aligned, nxt)

    def close(self) -> None:
        pass


class LiveUSBTransport:
    """Safe wrapper over s5ii_m5_fbscan.S5II (op 0x75 for DRAM, op 0x48 ONLY for MMIO)."""

    def __init__(self) -> None:
        import s5ii_m5_fbscan as fb  # type: ignore

        self.dev = fb.S5II()

    def read32(self, va: int) -> int:
        if 0x16000000 <= va < 0x17000000:
            return self.dev.read_u32(va)
        raw = self.dev.read_mem_75(_to_uncached(va), 4)
        return struct.unpack("<I", raw)[0]

    def read16(self, va: int) -> int:
        aligned = va & ~3
        w = self.read32(aligned)
        return (w >> (16 if (va & 2) else 0)) & 0xFFFF

    def read_bytes(self, va: int, length: int) -> bytes:
        u = _to_uncached(va)
        out = bytearray()
        off = 0
        while off < length:
            n = min(1024, length - off)
            out.extend(self.dev.read_mem_75(u + off, n))
            off += n
        return bytes(out)

    def write32(self, va: int, val: int) -> None:
        if 0x16000000 <= va < 0x17000000:
            self.dev.write_u32(va, val & 0xFFFFFFFF)
        else:
            self.dev.write_u32(_to_uncached(va), val & 0xFFFFFFFF)

    def write16(self, va: int, val: int) -> None:
        aligned = va & ~3
        cur = self.read32(aligned)
        if va & 2:
            nxt = (cur & 0x0000FFFF) | ((val & 0xFFFF) << 16)
        else:
            nxt = (cur & 0xFFFF0000) | (val & 0xFFFF)
        self.write32(aligned, nxt)

    def close(self) -> None:
        try:
            self.dev.close()
        except Exception:
            pass


def _open_transport(mock: bool):
    return MockTransport() if mock else LiveUSBTransport()


def _imx410_label(mode_ptr: int) -> Tuple[int, str]:
    names = {
        0: "6K 6064x4040 14b",
        1: "6K 6064x4040 1x1",
        4: "6K 6064x1342 (4.52:1 Pano)",
        5: "2K 2020x1342 3x3",
        10: "2K 2020x672 (3:1 Strip)",
        11: "3K 3032x1708 2x2",
        12: "3K 3032x2012 (3:2 Fast OG)",
        13: "3K 3032x952 (3.18:1 Ultra)",
        14: "3K 3032x1152 (120p Scope)",
        20: "6K 6064x2360 (2.57:1 Scope 15ms)",
        21: "4K 4160x2772 (APS-C 3:2)",
        22: "4K 4160x2320 (APS-C 16:9)",
    }
    if IMX410_MODES_BASE_VA <= mode_ptr < IMX410_MODES_BASE_VA + 24 * 0xC0:
        rel = mode_ptr - IMX410_MODES_BASE_VA
        if rel % 0xC0 == 0:
            idx = rel // 0xC0
            return idx, names.get(idx, f"Mode #{idx}")
    return -1, "UNKNOWN"


def cmd_catalog(_args: argparse.Namespace) -> Dict[str, Any]:
    cat = build_patch_catalog()
    bulb_exists = BULB_BIN.is_file()
    return {
        "ok": True,
        "os_version": "Lightbulb OS v1.8",
        "fw_target": "MC8223 FW 3.7",
        "bulb_bin": {
            "path": str(BULB_BIN),
            "exists": bulb_exists,
            "size": BULB_BIN.stat().st_size if bulb_exists else 0,
            "sha256": file_sha256(BULB_BIN),
            "mtime": datetime.fromtimestamp(BULB_BIN.stat().st_mtime, timezone.utc).isoformat()
            if bulb_exists
            else None,
        },
        "patches": cat,
    }


def cmd_usb_status(args: argparse.Namespace) -> Dict[str, Any]:
    try:
        tr = _open_transport(args.mock)
    except Exception as exc:
        return {"ok": True, "connected": False, "error": str(exc)}

    try:
        model = tr.read16(MODEL_VA)
        fw16 = tr.read32(FW_VA) & 0xFFFF
        nr10 = tr.read16(TDNR_NR10_VA)
        precond_ok = (model == MODEL_EXPECTED and fw16 == FW_LOW16_EXPECTED and nr10 == TDNR_NR10_STOCK)

        op66 = tr.read32(OP66_VA)
        sitea = tr.read32(SITEA_VA)
        siteb = tr.read32(SITEB_VA)

        # Button-boot stub live breadcrumbs @ 0x4_1FCF_0280..0298
        btn_raw = struct.unpack("<7I", tr.read_bytes(BTN_DIAG_BASE_UNCACHED, 28))
        btn_diag = {
            "busy": btn_raw[0],
            "magic": f"0x{btn_raw[1]:08x}",
            "armed": (btn_raw[1] == 0x424F4F54 and sitea != SITEA_STOCK),
            "k19_hits": btn_raw[2],
            "trig_flag": btn_raw[3],
            "open_rc": f"0x{btn_raw[4]:04x}",
            "read_bytes": btn_raw[5],
            "main_rc": f"0x{btn_raw[6]:08x}",
        }

        # Stage-1 loader diag @ 0x4_1FCF_02B0..02C4
        s1_raw = struct.unpack("<6I", tr.read_bytes(STAGE1_DIAG_BASE_UNCACHED, 24))
        stage1_diag = {
            "done": f"0x{s1_raw[0]:08x}",
            "dfs_open": f"0x{s1_raw[1]:04x}",
            "dfs_read": f"0x{s1_raw[2]:04x}",
            "dfs_close": f"0x{s1_raw[3]:04x}",
            "bytes": s1_raw[4],
            "main_rc": f"0x{s1_raw[5]:08x}",
        }

        # Status page @ 0x4_C8C0_F000 (152 B)
        st_bytes = tr.read_bytes(STATUS_PAGE_UNCACHED, 152)
        st_magic = struct.unpack_from("<I", st_bytes, 0)[0]
        os_running = (st_magic == 0x4C54524E and sitea != SITEA_STOCK and btn_raw[1] != 0x424F4F54)
        st_parsed = {
            "magic": f"0x{st_magic:08x}",
            "running": os_running,
            "heartbeat": struct.unpack_from("<I", st_bytes, 8)[0],
            "uptime_ms": struct.unpack_from("<I", st_bytes, 12)[0],
            "active_mod_id": struct.unpack_from("<I", st_bytes, 16)[0],
            "log_len": struct.unpack_from("<I", st_bytes, 36)[0],
            "loaded_size": struct.unpack_from("<I", st_bytes, 40)[0],
            "tsk4302_hooked": struct.unpack_from("<I", st_bytes, 60)[0],
            "gr1_hidden": struct.unpack_from("<I", st_bytes, 56)[0],
            "anchor_ok": struct.unpack_from("<I", st_bytes, 68)[0],
        }

        # IMX410 active mode
        mptr_lo = tr.read32(IMX410_MODE_PTR_VA)
        mptr_hi = tr.read32(IMX410_MODE_PTR_VA + 4)
        mptr = (mptr_hi << 32) | mptr_lo
        imx_idx, imx_lbl = _imx410_label(mptr)

        # Probe current live state of all 20 patches
        patch_states: Dict[str, int] = {}
        for p in build_patch_catalog():
            pr = p["probe"]
            val = tr.read16(pr["addr"]) if pr["kind"] == "dram16" else tr.read32(pr["addr"])
            matched = 0
            for idx, ch in enumerate(p["choices"]):
                if ch.get("probe_val") == val:
                    matched = idx
                    break
            patch_states[p["id"]] = matched

        return {
            "ok": True,
            "connected": True,
            "mock": bool(args.mock),
            "preconditions": {
                "ok": precond_ok,
                "model": f"0x{model:04x}",
                "fw16": f"0x{fw16:04x}",
                "nr10": f"0x{nr10:04x}",
            },
            "anchors": {
                "op66": f"0x{op66:08x}",
                "op66_stock": op66 == OP66_STOCK,
                "sitea": f"0x{sitea:08x}",
                "sitea_stock": sitea == SITEA_STOCK,
                "siteb": f"0x{siteb:08x}",
                "siteb_stock": siteb == SITEB_STOCK,
            },
            "status_page": st_parsed,
            "btn_boot_diag": btn_diag,
            "stage1_diag": stage1_diag,
            "imx410": {"mode_idx": imx_idx, "label": imx_lbl, "ptr": f"0x{mptr:09x}"},
            "patch_states": patch_states,
        }
    finally:
        tr.close()


def _load_backup() -> Dict[str, Any]:
    if BACKUP_STATE_FILE.is_file():
        try:
            return json.loads(BACKUP_STATE_FILE.read_text())
        except Exception:
            pass
    return {"cells": {}}


def _save_backup(data: Dict[str, Any]) -> None:
    BACKUP_STATE_FILE.write_text(json.dumps(data, indent=2))


def cmd_patch_apply(args: argparse.Namespace) -> Dict[str, Any]:
    selections: Dict[str, int] = json.loads(args.selections)
    cat = {p["id"]: p for p in build_patch_catalog()}

    tr = _open_transport(args.mock)
    try:
        model = tr.read16(MODEL_VA)
        fw16 = tr.read32(FW_VA) & 0xFFFF
        nr10 = tr.read16(TDNR_NR10_VA)
        if not (model == MODEL_EXPECTED and fw16 == FW_LOW16_EXPECTED and nr10 == TDNR_NR10_STOCK):
            return {
                "ok": False,
                "error": f"Precondition check failed (model=0x{model:04x}, fw16=0x{fw16:04x}, nr10=0x{nr10:04x})",
            }

        backup = _load_backup()
        cells = backup.setdefault("cells", {})
        applied_ops: List[Dict[str, Any]] = []
        skipped: List[str] = []

        for pid, choice_idx in selections.items():
            p = cat.get(pid)
            if not p:
                skipped.append(f"unknown patch {pid}")
                continue
            if choice_idx < 0 or choice_idx >= len(p["choices"]):
                skipped.append(f"invalid choice {choice_idx} for {pid}")
                continue
            ch = p["choices"][choice_idx]
            if choice_idx == 0:
                # Restore all cells touched by non-stock choices of this patch from backup
                addrs = set()
                for c_alt in p["choices"][1:]:
                    for op in c_alt["ops"]:
                        cnt = op.get("count", 1)
                        stride = op.get("stride", 2 if op["kind"] == "dram16" else 4)
                        for k in range(cnt):
                            addrs.add((op["kind"], op["addr"] + k * stride))
                for kind, addr in sorted(addrs):
                    key = f"{kind}:0x{addr:09x}"
                    if key in cells:
                        orig = int(cells[key])
                        if not args.dry_run:
                            if kind == "dram16":
                                tr.write16(addr, orig)
                            else:
                                tr.write32(addr, orig)
                        applied_ops.append({"action": "restore", "patch": pid, "kind": kind, "addr": f"0x{addr:09x}", "val": f"0x{orig:08x}"})
                continue

            for op in ch["ops"]:
                kind = op["kind"]
                cnt = op.get("count", 1)
                stride = op.get("stride", 2 if kind == "dram16" else 4)
                for k in range(cnt):
                    addr = op["addr"] + k * stride
                    if not _addr_allowed(kind, addr):
                        skipped.append(f"guardrail blocked {kind} @0x{addr:09x}")
                        continue
                    cur = tr.read16(addr) if kind == "dram16" else tr.read32(addr)
                    if kind == "code32" and "stock" in op:
                        if cur != op["stock"] and cur != op["val"]:
                            skipped.append(f"CODE32 mismatch @0x{addr:09x} cur=0x{cur:08x} exp=0x{op['stock']:08x}")
                            continue
                    key = f"{kind}:0x{addr:09x}"
                    if key not in cells and not args.dry_run:
                        cells[key] = cur
                    if kind in ("dram32_rmw", "mmio32_rmw"):
                        tgt = (cur & ~op["clear_mask"]) | op["val"]
                    else:
                        tgt = op["val"]
                    if not args.dry_run:
                        if kind == "dram16":
                            tr.write16(addr, tgt)
                        else:
                            tr.write32(addr, tgt)
                    applied_ops.append({
                        "action": "write",
                        "patch": pid,
                        "kind": kind,
                        "addr": f"0x{addr:09x}",
                        "prev": f"0x{cur:08x}",
                        "val": f"0x{tgt:08x}",
                    })

        if not args.dry_run and not args.mock:
            _save_backup(backup)

        return {
            "ok": True,
            "dry_run": bool(args.dry_run),
            "mock": bool(args.mock),
            "ops_count": len(applied_ops),
            "ops": applied_ops[:80],
            "skipped": skipped,
            "note": "NOTE: Live USB CODE32 writes require Lightbulb OS or a mode change to flush CPU I-cache on ARM64; for CODE32 ISP bypasses, prefer saving to BULBCFG.TXT or toggling inside Lightbulb OS.",
        }
    finally:
        tr.close()


def cmd_patch_restore_all(args: argparse.Namespace) -> Dict[str, Any]:
    backup = _load_backup()
    cells = backup.get("cells", {})
    tr = _open_transport(args.mock)
    restored = 0
    try:
        for key, orig in list(cells.items()):
            kind, addr_s = key.split(":", 1)
            addr = int(addr_s, 16)
            if not _addr_allowed(kind, addr):
                continue
            if not args.dry_run:
                if kind == "dram16":
                    tr.write16(addr, int(orig))
                else:
                    tr.write32(addr, int(orig))
            restored += 1
        if not args.dry_run and not args.mock:
            _save_backup({"cells": {}})
        return {"ok": True, "restored_cells": restored, "dry_run": bool(args.dry_run)}
    finally:
        tr.close()


def cmd_isp_audit(args: argparse.Namespace) -> Dict[str, Any]:
    if args.mock:
        return {
            "ok": True,
            "mock": True,
            "active_count": 0,
            "total_stages": 12,
            "stages": [
                {"id": "1_B2B_ELF", "name": "PRO/B2B RAW Spatial ELF NR", "active": False, "detail": "elf_en=0x0"},
                {"id": "2_B2R_HPF", "name": "B2R Demosaic High-Pass Filter", "active": False, "detail": "ctl=0x0"},
                {"id": "3_LTM", "name": "LTM Local Tone Mapping / HF", "active": False, "detail": "hf=0x0"},
                {"id": "4a_TDNR_TEMP", "name": "TDNR0 3D Temporal NR", "active": False, "detail": "Wght0=2047 ALPHASEL=1 ALPHAVAL=0xFFFFFF"},
                {"id": "4b_TDNR_SPNR", "name": "TDNR0 Spatial NR (SPNR0/1)", "active": False, "detail": "SPNR0EN=0x0 SPNR1EN=0x0"},
                {"id": "5a_R2Y_YNR", "name": "R2Y Luma Noise Reduction", "active": False, "detail": "ctl=0x0"},
                {"id": "5b_R2Y_EDGENR", "name": "R2Y Edge Noise Reduction", "active": False, "detail": "ctl=0x0"},
                {"id": "5c_R2Y_EDGE", "name": "R2Y Sharpening (High/Med/Low)", "active": False, "detail": "H=0 M=0 L=0"},
                {"id": "5d_R2Y_EDGEDETAIL", "name": "R2Y Edge Dot-Noise & CRef Edge Adj", "active": False, "detail": "ctl=0x0"},
                {"id": "5e_R2Y_LPF", "name": "R2Y Skin LPF & Color NR", "active": False, "detail": "SLPF=0 CLPF=0"},
                {"id": "5f_R2Y_COLORSUP", "name": "R2Y Color Suppression", "active": False, "detail": "ctl=0x0"},
                {"id": "6_CNR_OTF", "name": "Post-R2Y OTF Chroma & Luma NR", "active": False, "detail": "OTF_C=0 OTF_Y=0"},
            ],
        }
    out_tmp = STUDIO_DIR / ".last_isp_audit.json"
    p = subprocess.run(
        [sys.executable, str(TOOLS_DIR / "b22_isp_pipeline_audit.py"), "audit", "--label", "studio_live", "--out", str(out_tmp)],
        capture_output=True,
        text=True,
        timeout=30,
    )
    if p.returncode != 0:
        return {"ok": False, "error": p.stderr or p.stdout}
    raw = json.loads(out_tmp.read_text()) if out_tmp.is_file() else {}
    return {"ok": True, "stdout": p.stdout, "raw": raw}


def cmd_boot(args: argparse.Namespace) -> Dict[str, Any]:
    cmd = [sys.executable, str(TOOLS_DIR / "rig.py"), "boot"]
    if not args.dry_run:
        cmd.append("--execute")
    if args.warm:
        cmd.append("--warm")
    if args.mock:
        return {"ok": True, "mock": True, "cmd": " ".join(cmd), "stdout": "[MOCK] Lightbulb OS v1.8 BG-OSAL booted cleanly!"}
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=45, cwd=str(REPO_ROOT))
    return {"ok": p.returncode == 0, "returncode": p.returncode, "stdout": p.stdout, "stderr": p.stderr}


def cmd_rig_cmd(args: argparse.Namespace) -> Dict[str, Any]:
    if args.mock:
        return {"ok": True, "mock": True, "action": args.action, "stdout": f"[MOCK] RIG! {args.action} acknowledged"}
    if args.action == "unload-rec":
        # Send RIG_CMD_QUIT (15) with arg0=1 (keep patches + arm AF-ON+DISP!)
        tr = _open_transport(False)
        try:
            cmd_base = 0x4C8C0F100
            seq = tr.read32(cmd_base + 4) + 1
            tr.write32(cmd_base + 12, 15)  # RIG_CMD_QUIT
            tr.write32(cmd_base + 16, 1)   # arg0=1 -> keep patches + arm AF-ON+DISP!
            tr.write32(cmd_base + 4, seq)
            return {"ok": True, "action": "unload-rec", "seq": seq}
        finally:
            tr.close()
    rig_map = {
        "quit": ["quit"],
        "audit": ["audit"],
        "launch-patches": ["launch", "4"],
        "launch-workbench": ["launch", "0"],
        "launch-doom": ["launch", "2"],
        "launch-settings": ["launch", "3"],
        "stop-mod": ["stop"],
    }
    sub = rig_map.get(args.action)
    if not sub:
        return {"ok": False, "error": f"Unknown rig action: {args.action}"}
    p = subprocess.run([sys.executable, str(TOOLS_DIR / "rig.py"), *sub], capture_output=True, text=True, timeout=30, cwd=str(REPO_ROOT))
    return {"ok": p.returncode == 0, "stdout": p.stdout, "stderr": p.stderr}


def cmd_logs_read(args: argparse.Namespace) -> Dict[str, Any]:
    tr = _open_transport(args.mock)
    try:
        st_bytes = tr.read_bytes(STATUS_PAGE_UNCACHED, 152)
        log_len = min(struct.unpack_from("<I", st_bytes, 36)[0], LOG_RING_SIZE)
        if args.mock and log_len == 0:
            log_len = 256
        read_len = max(256, min(log_len if log_len > 0 else 4096, 16384))
        raw = tr.read_bytes(LOG_RING_UNCACHED, read_len)
        text = raw.split(b"\x00", 1)[0].decode("utf-8", errors="replace")
        btn_raw = struct.unpack("<7I", tr.read_bytes(BTN_DIAG_BASE_UNCACHED, 28))
        s1_raw = struct.unpack("<6I", tr.read_bytes(STAGE1_DIAG_BASE_UNCACHED, 24))
        return {
            "ok": True,
            "log_len": len(text),
            "ram_log": text,
            "btn_boot_diag": {
                "busy": btn_raw[0],
                "magic": f"0x{btn_raw[1]:08x}",
                "k19_hits": btn_raw[2],
                "trig_flag": btn_raw[3],
                "open_rc": f"0x{btn_raw[4]:04x}",
                "read_bytes": btn_raw[5],
                "main_rc": f"0x{btn_raw[6]:08x}",
            },
            "stage1_diag": {
                "done": f"0x{s1_raw[0]:08x}",
                "dfs_open": f"0x{s1_raw[1]:04x}",
                "dfs_read": f"0x{s1_raw[2]:04x}",
                "dfs_close": f"0x{s1_raw[3]:04x}",
                "bytes": s1_raw[4],
                "main_rc": f"0x{s1_raw[5]:08x}",
            },
        }
    finally:
        tr.close()


def _detect_sd_mounts(extra_path: Optional[str] = None) -> List[Dict[str, Any]]:
    candidates: List[Path] = []
    if extra_path:
        p = Path(extra_path)
        if p.is_dir():
            candidates.append(p)
    for root in (Path("/run/media"), Path("/media"), Path("/mnt")):
        if not root.is_dir():
            continue
        try:
            for entry in sorted(root.iterdir()):
                if not entry.is_dir():
                    continue
                if root.name == "media" and (entry / "DCIM").is_dir() or (entry / "BULB.TXT").is_file():
                    candidates.append(entry)
                elif root.name == "media" and entry.parent == Path("/run/media"):
                    # /run/media/<user>/<label>
                    for sub in sorted(entry.iterdir()):
                        if sub.is_dir():
                            candidates.append(sub)
                else:
                    candidates.append(entry)
        except PermissionError:
            pass

    seen = set()
    local_sha = file_sha256(BULB_BIN)
    out = []
    for c in candidates:
        rc = str(c.resolve())
        if rc in seen:
            continue
        seen.add(rc)
        bulb = c / "BULB.TXT"
        sd_sha = file_sha256(bulb)
        try:
            usage = shutil.disk_usage(c)
            free_mb = usage.free // (1024 * 1024)
            total_mb = usage.total // (1024 * 1024)
        except Exception:
            free_mb, total_mb = 0, 0
        out.append({
            "path": str(c),
            "name": c.name,
            "has_dcim": (c / "DCIM").is_dir(),
            "has_data": (c / "DATA").is_dir(),
            "has_bulb": bulb.is_file(),
            "bulb_size": bulb.stat().st_size if bulb.is_file() else 0,
            "bulb_sha256": sd_sha,
            "up_to_date": bool(sd_sha and local_sha and sd_sha == local_sha),
            "free_mb": free_mb,
            "total_mb": total_mb,
        })
    return out


def cmd_sd_list(args: argparse.Namespace) -> Dict[str, Any]:
    return {
        "ok": True,
        "local_bulb": {"path": str(BULB_BIN), "exists": BULB_BIN.is_file(), "sha256": file_sha256(BULB_BIN), "size": BULB_BIN.stat().st_size if BULB_BIN.is_file() else 0},
        "mounts": _detect_sd_mounts(args.extra_path),
    }


def cmd_sd_deploy(args: argparse.Namespace) -> Dict[str, Any]:
    dst_dir = Path(args.sd_path)
    if not dst_dir.is_dir():
        return {"ok": False, "error": f"SD mount path not found: {dst_dir}"}
    if not BULB_BIN.is_file():
        return {"ok": False, "error": f"Local BULB.TXT not found: {BULB_BIN}"}

    src_bytes = BULB_BIN.read_bytes()
    src_sha = hashlib.sha256(src_bytes).hexdigest()
    dst_file = dst_dir / "BULB.TXT"
    with dst_file.open("wb") as f:
        f.write(src_bytes)
        f.flush()
        os.fsync(f.fileno())
    verify_sha = file_sha256(dst_file)
    ok = (verify_sha == src_sha)
    return {
        "ok": ok,
        "dst": str(dst_file),
        "bytes": len(src_bytes),
        "src_sha256": src_sha,
        "dst_sha256": verify_sha,
        "verified": ok,
    }


def cmd_sd_config_read(args: argparse.Namespace) -> Dict[str, Any]:
    cfg_path = Path(args.sd_path) / "DATA" / "BULBCFG.TXT"
    if not cfg_path.is_file():
        return {"ok": True, "exists": False, "path": str(cfg_path), "values": {}, "raw": ""}
    raw = cfg_path.read_text(errors="replace")
    vals: Dict[str, int] = {}
    for line in raw.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            k = k.strip()
            try:
                vals[k] = int(v.strip())
            except ValueError:
                pass
    return {"ok": True, "exists": True, "path": str(cfg_path), "values": vals, "raw": raw}


def cmd_sd_config_write(args: argparse.Namespace) -> Dict[str, Any]:
    sd_dir = Path(args.sd_path)
    if not sd_dir.is_dir():
        return {"ok": False, "error": f"SD path not found: {sd_dir}"}
    data_dir = sd_dir / "DATA"
    data_dir.mkdir(parents=True, exist_ok=True)
    cfg_path = data_dir / "BULBCFG.TXT"
    values: Dict[str, Any] = json.loads(args.values)
    lines = ["version=9"]
    for k, v in sorted(values.items()):
        if k == "version":
            continue
        lines.append(f"{k}={int(v)}")
    content = "\n".join(lines) + "\n"
    with cfg_path.open("w", encoding="utf-8") as f:
        f.write(content)
        f.flush()
        os.fsync(f.fileno())
    return {"ok": True, "path": str(cfg_path), "bytes": len(content)}


def cmd_sd_logs_list(args: argparse.Namespace) -> Dict[str, Any]:
    data_dir = Path(args.sd_path) / "DATA"
    if not data_dir.is_dir():
        return {"ok": True, "path": str(data_dir), "files": []}
    files = []
    for p in sorted(data_dir.iterdir(), key=lambda x: x.stat().st_mtime, reverse=True):
        if p.is_file() and p.suffix.upper() in (".TXT", ".LOG", ".JSON", ".CSV"):
            st = p.stat()
            files.append({
                "name": p.name,
                "path": str(p),
                "size": st.st_size,
                "mtime": datetime.fromtimestamp(st.st_mtime, timezone.utc).isoformat(),
            })
    return {"ok": True, "path": str(data_dir), "files": files}


def cmd_sd_log_read(args: argparse.Namespace) -> Dict[str, Any]:
    p = Path(args.file_path)
    if not p.is_file():
        return {"ok": False, "error": f"File not found: {p}"}
    raw = p.read_bytes()[:262144]
    return {"ok": True, "path": str(p), "size": p.stat().st_size, "content": raw.decode("utf-8", errors="replace")}


def cmd_export_bundle(args: argparse.Namespace) -> Dict[str, Any]:
    ts = datetime.now(timezone.utc).strftime("%Y%m%d_%H%M%S")
    out_dir = Path(args.out_dir) if args.out_dir else (STUDIO_DIR / "exports")
    out_dir.mkdir(parents=True, exist_ok=True)
    bundle_path = out_dir / f"lightbulb_support_{ts}.json"

    bundle: Dict[str, Any] = {
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "catalog_bulb": cmd_catalog(args)["bulb_bin"],
        "usb_status": cmd_usb_status(args),
    }
    try:
        bundle["ram_logs"] = cmd_logs_read(args)
    except Exception as exc:
        bundle["ram_logs"] = {"ok": False, "error": str(exc)}
    if args.sd_path and Path(args.sd_path).is_dir():
        bundle["sd_config"] = cmd_sd_config_read(args)
        sd_logs = cmd_sd_logs_list(args).get("files", [])[:12]
        bundle["sd_logs"] = []
        for lf in sd_logs:
            try:
                txt = Path(lf["path"]).read_bytes()[:65536].decode("utf-8", errors="replace")
            except Exception as exc:
                txt = f"<read error: {exc}>"
            bundle["sd_logs"].append({"name": lf["name"], "size": lf["size"], "content": txt})

    bundle_path.write_text(json.dumps(bundle, indent=2), encoding="utf-8")
    return {"ok": True, "path": str(bundle_path), "bytes": bundle_path.stat().st_size}


def cmd_rebuild(_args: argparse.Namespace) -> Dict[str, Any]:
    p = subprocess.run(["make", "-C", str(LANTERN_DIR), "all"], capture_output=True, text=True, timeout=180)
    return {
        "ok": p.returncode == 0,
        "returncode": p.returncode,
        "stdout": p.stdout[-8000:],
        "stderr": p.stderr[-4000:],
        "bulb_sha256": file_sha256(BULB_BIN),
        "bulb_size": BULB_BIN.stat().st_size if BULB_BIN.is_file() else 0,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Lightbulb Studio JSON Bridge")
    ap.add_argument("--mock", action="store_true", help="Use offline mock camera transport")
    sub = ap.add_subparsers(dest="cmd", required=True)

    sub.add_parser("catalog")
    sub.add_parser("usb-status")
    sub.add_parser("isp-audit")

    p_app = sub.add_parser("patch-apply")
    p_app.add_argument("--selections", required=True, help="JSON map {patch_id: choice_idx}")
    p_app.add_argument("--dry-run", action="store_true")

    p_rst = sub.add_parser("patch-restore-all")
    p_rst.add_argument("--dry-run", action="store_true")

    p_boot = sub.add_parser("boot")
    p_boot.add_argument("--dry-run", action="store_true")
    p_boot.add_argument("--warm", action="store_true")

    p_rig = sub.add_parser("rig-cmd")
    p_rig.add_argument("--action", required=True)

    sub.add_parser("logs-read")

    p_sdl = sub.add_parser("sd-list")
    p_sdl.add_argument("--extra-path", default=None)

    p_sdd = sub.add_parser("sd-deploy")
    p_sdd.add_argument("--sd-path", required=True)

    p_cr = sub.add_parser("sd-config-read")
    p_cr.add_argument("--sd-path", required=True)

    p_cw = sub.add_parser("sd-config-write")
    p_cw.add_argument("--sd-path", required=True)
    p_cw.add_argument("--values", required=True)

    p_ll = sub.add_parser("sd-logs-list")
    p_ll.add_argument("--sd-path", required=True)

    p_lr = sub.add_parser("sd-log-read")
    p_lr.add_argument("--file-path", required=True)

    p_exp = sub.add_parser("export-bundle")
    p_exp.add_argument("--sd-path", default=None)
    p_exp.add_argument("--out-dir", default=None)

    sub.add_parser("rebuild")

    args = ap.parse_args()
    dispatch = {
        "catalog": cmd_catalog,
        "usb-status": cmd_usb_status,
        "isp-audit": cmd_isp_audit,
        "patch-apply": cmd_patch_apply,
        "patch-restore-all": cmd_patch_restore_all,
        "boot": cmd_boot,
        "rig-cmd": cmd_rig_cmd,
        "logs-read": cmd_logs_read,
        "sd-list": cmd_sd_list,
        "sd-deploy": cmd_sd_deploy,
        "sd-config-read": cmd_sd_config_read,
        "sd-config-write": cmd_sd_config_write,
        "sd-logs-list": cmd_sd_logs_list,
        "sd-log-read": cmd_sd_log_read,
        "export-bundle": cmd_export_bundle,
        "rebuild": cmd_rebuild,
    }
    try:
        res = dispatch[args.cmd](args)
    except Exception as exc:
        res = {"ok": False, "error": str(exc)}
    print(json.dumps(res))
    return 0 if res.get("ok") else 1


if __name__ == "__main__":
    raise SystemExit(main())

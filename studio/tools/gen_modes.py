#!/usr/bin/env python3
"""
Regenerate assets/catalog/modes.json and s5ii_os/kernel/kern_modes_data.h from s5ii_os/tools/mode_lab.py.

  python3 tools/gen_modes.py path/to/ram_dump_folder

The dump supplies the stock value of every cell, so Studio and Lightbulb OS can add modes
together and take them away again. Move a mode to TESTED once it records cleanly.
FIRST comes first, then the rest. The order is also the priority: where two modes need
the same cell, the earlier one wins.
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT.parent / "s5ii_os/tools"))
import mode_lab as ml  # noqa: E402

# Not offered: 3k_og_hfr has no sensor timing (falls back to 59.94p); 6k_xpan_48p and 6k_xpan_60p
# are the old 12%-stretched modes replaced by 6k_xpan240_* (2.40:1) and 6k_xpan83_* (full width 8:3).
BROKEN = ["3k_og_hfr", "6k_xpan_48p", "6k_xpan_60p"]
# Listed first, in this order. Keep the order even when a mode leaves TESTED.
FIRST = ["full_height_48p", "6k_xpan240_48p", "6k_xpan83_48p", "3k_og_60p", "3k_og_48p", "ff_12bit_48p", "2k_og_120p"]
# Recorded cleanly on the camera.
TESTED = {"6k_xpan240_48p", "6k_xpan83_48p", "3k_og_60p", "3k_og_48p", "ff_12bit_48p", "2k_og_120p", "3k_scope_hfr", "3k_scope_hfr_3p"}
NAMES = {
    "full_height_48p": "Full height 4:3",
    "6k_xpan_60p": "6K XPan, 50/60p",
    "3k_og_60p": "3K Open Gate, 50/60p",
    "3k_og_48p": "3K Open Gate, 48p",
    "ff_12bit_48p": "Full-frame 4K, 48p (12-bit sensor)",
    "2k_og_120p": "2K Open Gate, 100/120p",
    "sensor_xpan_48p": "XPan sensor baseline, 48p",
    "6k_xpan_48p": "6K XPan, 48p",
    "6k_xpan_24p": "6K XPan, 24p",
    "6k_xpan240_48p": "6K XPan 2.40:1 crop, 48p",
    "6k_xpan240_60p": "6K XPan 2.40:1 crop, 50/60p",
    "6k_xpan83_48p": "6K XPan full width 8:3, 48p",
    "6k_xpan83_60p": "6K XPan full width 8:3, 50/60p",
    "3k_og_24p": "3K Open Gate, 24p",
    "3k_scope_hfr": "3K CinemaScope, 100/120p",
    "3k_scope_hfr_3p": "3K CinemaScope, 100/120p, 3 pipes",
    "3k_ultra_hfr": "3K UltraScope, 100/120p",
    "2k_og_60p": "2K Open Gate, 50/60p",
}
NOTES = {
    "full_height_48p": "Tested at 48p: full sensor height 4:3. An 8-pixel strip in the middle is still there (x=1280 to 1287): it repeats the picture 32 pixels to its right, and the right half sits 8 pixels too far right.",
    "6k_xpan_60p": "The picture is 12% too tall: the camera squeezes a 2.70:1 sensor area into the 2.40:1 file. The 2.40:1 crop and full width 8:3 modes fix that. At 59.94p it recorded a few seconds, then the camera asked to be switched off and on. Probably too many pixels per second: 6064x2360 at 59.94p is about 17% more than stock 6K 30p. 50p stays below that; not tested yet.",
    "3k_og_60p": "Tested at 59.94p: clean full-sensor 3:2. Live view looks stretched; the recording is not.",
    "3k_og_48p": "Tested at 48p: clean full-sensor 3:2. Live view looks stretched; the recording is not.",
    "ff_12bit_48p": "Tested at 48p (H.265 4:2:0).",
    "2k_og_120p": "Tested at 119.88p. Live view looks stretched; the recording is not. 100p now has sensor timing, not tested yet.",
    "sensor_xpan_48p": "Only the sensor readout changes, for comparing.",
    "3k_scope_hfr": "Tested at 119.88p: full 2880x1152 picture at about 150 Mbps, and it plays back cleanly on the camera. On a computer it needs hardware decoding: VLC without it falls behind and smears. 100p not tested yet.",
    "3k_ultra_hfr": "Same fix as 3K CinemaScope. Not tested yet.",
    "3k_scope_hfr_3p": "Tested at 119.88p: full 2880x1152 picture at about 150 Mbps, spread over 3 encoder pipes like stock 4K 60p, so each pipe has more time per frame than in 3K CinemaScope. On a computer it needs hardware decoding: VLC without it falls behind and smears. 100p not tested yet.",
    "6k_xpan_24p": "24p sensor timing was missing and is added now.",
    "6k_xpan_48p": "The picture is 12% too tall: the camera squeezes a 2.70:1 sensor area into the 2.40:1 file. The 2.40:1 crop and full width 8:3 modes fix that.",
    "6k_xpan240_48p": "Tested at 48p (3840x1600 and 4096x1728): true 2.40:1 proportions from 5536x2304 / 5456x2304 (~93% sensor width). Live view looks stretched; the recording is not.",
    "6k_xpan240_60p": "Keeps the 2.40:1 file (3840x1600) and records a matching 5536x2304 crop (~93% sensor width). Untested at 50/60p: 59.94p reads as many pixels per second as the old XPan 60p, which stopped after a few seconds; try 50p first.",
    "6k_xpan83_48p": "Tested at 48p (3840x1440 and 4096x1536): full sensor width (5952x2232) at true 8:3 (2.67:1) proportions. Live view looks stretched; the recording is not.",
    "6k_xpan83_60p": "Full sensor width (5952x2232) recorded as 3840x1440 (8:3, 2.67:1). Untested at 50/60p: 59.94p reads as many pixels per second as the old XPan 60p, which stopped after a few seconds; try 50p first.",
    "3k_og_24p": "24p sensor timing was missing and is added now.",
    "alli_c4k_400": "29.97p was recorded once in an early test, with another method.",
    "alli_fhd_hfr": "Uses the stock Full HD 100/120p sensor mode.",
    "alli_4k_600": "About 75 MB/s: needs a V90 card.",
    "alli_c4k_600": "About 75 MB/s: needs a V90 card.",
    "alli_33k_600": "About 75 MB/s: needs a V90 card.",
    "alli_800": "About 100 MB/s, more than V90 guarantees. The camera's 800 Mbps check is raised.",
    "prores_fhd": "29.97p was recorded in early tests, with another method.",
    "prores_c4k": "65 to 81 MB/s: needs a V90 card. The camera's size check for ProRes is raised.",
    "prores_33k": "61 to 76 MB/s: needs a V90 card. The camera's size check for ProRes is raised.",
    "prores_33k_hq": "About 91 MB/s, at the limit of V90. The camera's size check for ProRes is raised.",
    "prores_c4k_hq": "About 97 MB/s, more than V90 guarantees. The camera's size check for ProRes is raised.",
    "prores_max": "101 to 122 MB/s, probably too fast for an SD card. The camera's size check for ProRes is raised.",
}
# Warn which stock recording modes share the patched size code
STOCK_IMPACT = {
    "6k_xpan_60p": "Shares 4K size code: normal 4K recordings may fail while this mode is on.",
    "6k_xpan_48p": "Shares 4K and C4K size code: normal 4K/C4K recordings may fail while this mode is on.",
    "6k_xpan240_60p": "Shares 4K size code: normal 4K recordings may fail while this mode is on.",
    "6k_xpan240_48p": "Shares 4K and C4K size code: normal 4K/C4K recordings may fail while this mode is on.",
    "6k_xpan83_60p": "Shares 4K size code: normal 4K recordings may fail while this mode is on.",
    "6k_xpan83_48p": "Shares 4K and C4K size code: normal 4K/C4K recordings may fail while this mode is on.",
    "3k_og_60p": "Shares 4K size code: normal 4K recordings may fail while this mode is on.",
    "3k_og_48p": "Shares 4K size code: normal 4K recordings may fail while this mode is on.",
    "full_height_48p": "Shares 3.3K size code: normal 3.3K 4:3 recordings may fail while this mode is on.",
    "6k_xpan_24p": "Shares 5.9K size code: normal 5.9K recordings may fail while this mode is on.",
    "3k_og_24p": "Shares 6K Open Gate size code: normal 6K Open Gate recordings may fail while this mode is on.",
    "2k_og_60p": "Shares Full HD size code: normal Full HD recordings may fail while this mode is on.",
    "2k_og_120p": "Shares Full HD size code: normal Full HD recordings may fail while this mode is on.",
    "3k_scope_hfr": "Shares Full HD size code: normal Full HD recordings may fail while this mode is on.",
    "3k_ultra_hfr": "Shares Full HD size code: normal Full HD recordings may fail while this mode is on.",
    "3k_scope_hfr_3p": "Shares Full HD size code: normal Full HD recordings may fail while this mode is on.",
}
CODEC = {"prores_422": "ProRes 422 10-bit", "prores_422_hq": "ProRes 422 HQ 10-bit"}
SIZE = {"c4k_4096x2160": "4096x2160", "4k_3840x2160": "3840x2160", "3.3k_a4k_3328x2496": "3328x2496", "fhd_1920x1080": "1920x1080"}
# menu entry -> (encoder settings, menu text) in memory
ENTRY = ml.APPEND_ENTRIES


def records():
    """The camera's own record of each menu entry, from the decoded table."""
    import csv

    path = ROOT.parent / "research/tables/rtdump/master_459.csv"
    return {int(r["id_hex"], 16): r for r in csv.DictReader(path.open())}


def describe(m, dump, recs):
    now = {o["addr"]: o["val"] for o in m["ops"]}
    out = []
    for q in sorted({q for r in ml.menu_rows(m)[1::2] for q in r} - set(m["append_qids"]), key=lambda q: (SIZE[recs[q]["raster_label"]], -int(recs[q]["w5_mbps"]), -float(recs[q]["fps_label"].split("p")[0]))):
        r = recs[q]
        if m["group"] == "ALL-INTRA":
            assert r["f1_name"] == "mov" and r["w6_gop"] == "0" and r["bitdepth_label"] == "10bit" and r["chroma_prof_label"] == "422", hex(q)
            codec = "H.264 10-bit 4:2:2 All-Intra"
        else:
            assert r["f1_name"] == "prores", hex(q)
            codec = CODEC[r["chroma_prof_label"]]
        out.append({"size": SIZE[r["raster_label"]], "fps": r["fps_label"].split("p")[0] + "p", "codec": codec, "mbps": int(r["w5_mbps"]), "label": ""})
    for q in m["append_qids"]:
        desc, text = ENTRY[q]
        w, h = (now.get(desc + o, dump.read(desc + o, 4)) for o in (4, 8))
        label = ""
        for a in range(text, text + 96, 2):
            c = now.get(a, dump.read(a, 2))
            if not c:
                break
            label += chr(c)
        r = recs[q]
        # 4:2:0 10-bit MOV is H.265 on this camera, 4:2:2 LongGOP is H.264
        codec = "H.265" if r["chroma_prof_label"] == "420" else "H.264"
        assert r["f1_name"] == "mov" and r["w6_gop"] in ("1", "2") and r["bitdepth_label"] == "10bit"
        chroma = ":".join(r["chroma_prof_label"])
        mbps = now.get(int(r["va_hex"], 16) + 0x14, int(r["w5_mbps"]))  # a mode may raise the rate
        out.append({"size": f"{w}x{h}", "fps": r["fps_label"].split("p")[0] + "p", "codec": f"{codec} 10-bit {chroma} LongGOP",
                    "mbps": mbps, "label": label})
    return out


# readout times as measured on other modes with the same sensor setting
def sensor(m, times):
    if m["sensor"] == "stock":
        return "same as the normal mode of this size and speed"
    d = re.search(r"drv=(0x\w+) \((\d+x\d+)\s+(\d+)-bit (\dx\d)", m["sensor"])
    s = f"{d[2]}, {d[3]}-bit, " + ("no binning" if d[4] == "1x1" else f"{d[4]} binning")
    return s + (f", about {times[d[1]]} ms readout" if d[1] in times else "")


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    ml.RTDUMP_DIR = Path(sys.argv[1])
    dump = ml._LocalRtdump()
    modes = ml.build_modes()
    modes.pop("all")
    for key in BROKEN:
        modes.pop(key)
    missing = [k for k in modes if k not in NAMES and modes[k]["sensor"] != "stock"]
    assert not missing, missing
    cells, index, out, recs, times = [], {}, [], records(), {}
    twin_recs = ml.menu_records()
    for m in modes.values():
        t = re.search(r"drv=(0x\w+).*?~([\d.]+) ?ms", m["sensor"])
        if t:
            times[t[1]] = t[2]
    for key in FIRST + [k for k in modes if k not in FIRST]:
        m = modes[key]
        ops = []
        for op in m["ops"]:
            kind, addr = op["kind"], op["addr"]
            if (kind, addr) not in index:
                stock = dump.read(addr, 2 if kind == "dram16" else 4)
                if stock is None or op.get("stock", stock) != stock:
                    raise SystemExit(f"{key}: stock value of {kind} 0x{addr:x} is unknown or differs from the dump")
                index[(kind, addr)] = len(cells)
                cells.append([kind, addr, stock])
            ops.append([index[(kind, addr)], op["val"]])
        group = "RECORDING MODES" if m["group"] == "REC MODES" else m["group"]
        swaps = ml.twin_swaps(m, lambda va: dump.read(va, 4), twin_recs)
        impact = STOCK_IMPACT.get(key, "")
        if swaps:  # PS529169: the renamed 4:2:2 Full HD 120p entry recorded a green picture
            impact += (" " if impact else "") + ("While it is on, the 4:2:2 entry it renames is replaced by this "
                                                 "mode in the MOV list: that one recorded a green picture.")
        out.append({"id": key, "name": NAMES.get(key, m["name"]), "desc": NOTES.get(key, ""),
                    "stock_impact": impact, "tested": key in TESTED, "group": group,
                    "sensor": sensor(m, times), "entries": describe(m, dump, recs), "rows": ml.menu_rows(m),
                    "swaps": swaps, "ops": ops})
    assert len(out) <= 32  # the mark in camera memory has 32 bits
    for m in out:
        m["conflicts"] = [o["id"] for o in out if o is not m and hard_conflict(cells, m, o)]
    text = json.dumps({"stub": ml.COMMIT_STUB.hex(), "cells": cells, "modes": out}, separators=(",", ":"))
    (ROOT / "assets/catalog/modes.json").write_text(text.replace('{"id"', '\n{"id"') + "\n")
    (ROOT.parent / "s5ii_os/kernel/kern_modes_data.h").write_text(os_header(cells, out))
    print(f"{len(out)} modes, {len(cells)} cells written")
    return 0


def soft_cell(a):
    """Same as soft_cell() in src/core/modes.cpp: cells that only change the live view.
    The sensor crop table starts at 0x11EABEFE0 and is not soft: a mode that loses a crop records
    the other mode's sensor area at its own size."""
    if 0x11EABEF00 <= a < 0x11EABEFE0 or 0x11EAC99E0 <= a < 0x11EAC9A40:
        return True
    if 0x11D325440 <= a < 0x11D325480 or 0x11D363B50 <= a < 0x11D363BC4:
        return True
    for lo in (0x11D14E320, 0x11D14F818, 0x11D158438, 0x11D15BC30, 0x11D253020, 0x11D2F5770, 0x11D2F5760, 0x11D328800):
        if a in (lo, lo + 4):
            return True
    return a in (0x11D153D54, 0x11D153DA4, 0x11D153DAC, 0x11D153CB0)


def hard_conflict(cells, a, b):
    """Same rule as merge_modes() in src/core/modes.cpp: a cell both set to different values, or the
    same menu entry. Such modes can't be on together: the one that loses a cell still writes the rest
    of its cells, which breaks the other (6K XPan 60p + 3K Open Gate 60p kept recording forever)."""
    bv = dict((i, v) for i, v in b["ops"])
    if any(i in bv and bv[i] != v and not soft_cell(cells[i][1]) for i, v in a["ops"]):
        return True
    return any(set(ra) & set(rb) for ra, rb in zip(a["rows"], b["rows"]))


def catalog_id(cells, modes):
    """Same as catalog_id() in camera_modes.cpp."""
    h = 2166136261
    def mix(v):
        nonlocal h
        h = ((h ^ (v & 0xFFFFFFFF)) * 16777619) & 0xFFFFFFFF
    for m in modes:
        for c in m["id"]:
            mix(ord(c))
        for i, v in m["ops"]:
            mix(cells[i][1])
            mix(v)
        for t, r in enumerate(m["rows"]):
            for q in r:
                mix(t << 16 | q)
        for t, off, w in m["swaps"]:
            mix(t << 16 | off)
            mix(w)
    return h


def one_line(m):
    """What fits in the 63 characters under the camera menu."""
    e = m["entries"]
    sizes = list(dict.fromkeys(x["size"] for x in e))
    fps = sorted({x["fps"].rstrip("p") for x in e}, key=float, reverse=True)
    mbps = sorted({x["mbps"] for x in e})
    rate = f"{mbps[0]}M" if len(mbps) == 1 else f"{mbps[0]}-{mbps[-1]}M"
    codec = e[0]["codec"].split()[0] + (" All-I" if "Intra" in e[0]["codec"] else "")
    for size in ("/".join(sizes), sizes[0]):
        for f in (f"{'/'.join(fps)}p", f"{fps[-1]}-{fps[0]}p" if len(fps) > 1 else f"{fps[0]}p"):
            t = f"{size} {f} {codec} {rate}"
            if len(t) <= 63:
                return t
    raise SystemExit(f"{m['id']}: description too long")


def os_header(cells, modes):
    kinds = {"dram16": 0, "dram32": 1, "code32": 2}
    L = ["/* Made by studio/tools/gen_modes.py from tools/mode_lab.py. Don't edit. */",
         "/* Addresses are 0x1_0000_0000 + lo. kind: 0 = 16-bit data, 1 = 32-bit data, 2 = code. */", ""]
    L.append(f"#define KMODES_CATALOG_ID 0x{catalog_id(cells, modes):08X}U")
    L.append(f"static const kmode_cell_t k_mode_cells[{len(cells)}] = {{")
    for k, a, st in cells:
        assert a >> 32 == 1
        L.append(f"    {{ 0x{a & 0xFFFFFFFF:08X}U, 0x{st:08X}U, {kinds[k]} }},")
    L.append("};")
    L.append(f"static const kmode_op_t k_mode_ops[{sum(len(m['ops']) for m in modes)}] = {{")
    start, n = [], 0
    for m in modes:
        start.append(n)
        for i, v in m["ops"]:
            L.append(f"    {{ 0x{v:08X}U, {i} }},")
        n += len(m["ops"])
    L.append("};")
    q = [x for m in modes for r in m["rows"] for x in r]
    L.append(f"static const uint16_t k_mode_qids[{len(q)}] = {{")
    for i in range(0, len(q), 12):
        L.append("    " + " ".join(f"0x{x:04X}," for x in q[i:i + 12]))
    L.append("};")
    sw = [x for m in modes for x in m["swaps"]]
    L.append("/* Stock MOV list rows pointed at the mode's own entry while it is on: the 4:2:2 twin shows the")
    L.append("   mode's text but keeps its stock size and records a green picture. { new word, byte offset, table } */")
    L.append(f"static const kmode_swap_t k_mode_swaps[{max(len(sw), 1)}] = {{")
    for t, off, w in sw or [[0, 0, 0]]:
        L.append(f"    {{ 0x{w:08X}U, 0x{off:03X}U, {t} }},")
    L.append("};")
    L.append(f"static const kmode_t k_modes[{len(modes)}] = {{")
    qn = sn = 0
    for m, st in zip(modes, start):
        rows = [len(r) for r in m["rows"]]
        name = m["name"].replace("All-Intra", "All-I").replace(" Mbps", "M").replace("ProRes 422 and 422 HQ", "ProRes 422/HQ").replace("CinemaScope", "Scope")
        if len(name) > 31:
            name = name.replace(" (12-bit sensor)", ", 12-bit").replace("4K, C4K, 3.3K", "all sizes").replace("Full HD", "FHD")
        assert len(name) <= 31 and len(m["id"]) <= 23, name
        L.append(f'    {{ "{m["id"]}", "{name}", "{one_line(m)}",')
        L.append(f'      {st}, {len(m["ops"])}, {qn}, {{ {", ".join(map(str, rows))} }}, {int(m["tested"])}, {sn}, {len(m["swaps"])} }},')
        qn += sum(rows)
        sn += len(m["swaps"])
    L.append("};")
    ids = [m["id"] for m in modes]
    L.append("/* Modes each mode can't be on together with (bit = index in k_modes). */")
    L.append(f"static const uint32_t k_mode_excl[{len(modes)}] = {{")
    for m in modes:
        bits = sum(1 << ids.index(c) for c in m["conflicts"])
        L.append(f"    0x{bits:08X}U, /* {m['id']} */")
    L += ["};", ""]
    return "\n".join(L)


if __name__ == "__main__":
    raise SystemExit(main())

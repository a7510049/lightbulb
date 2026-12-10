#!/usr/bin/env python3
"""Find the camera's ISO in Workbench memory snapshots (\\DATA\\MEMSNnn.BIN + .TXT).

Take snapshots in Workbench (5. MEMORY SNAPSHOT @ ISO < n >) with the ISO changed on the camera
in between, e.g. 640, 800, 1000, 4000, 640 again. Repeats of one ISO filter out memory that
changes by itself (counters, timers); three or more ISOs show which values follow it.

    python3 -I tools/memsnap_diff.py /run/media/$USER/LUMIX/DATA [--top 60]
    python3 -I tools/memsnap_diff.py --selftest

A candidate is an aligned 8/16/32-bit word that is the same in every snapshot of one ISO and
not the same for all ISOs. They are ranked:
  EXACT     the value is the ISO (or ISO x 10 / x 100 / / 10)
  STOPS     the value moves a fixed amount per 1/3 stop (EV-style index or gain in dB steps)
  SCALED    the value is the ISO times one constant
  MONOTONIC the value only rises (or only falls) as the ISO goes up (needs 3+ ISOs)
Read-only: needs numpy.
"""
import argparse
import math
import os
import re
import sys
import tempfile

import numpy as np

CHUNK = 16 * 1024 * 1024


def parse_manifest(path):
    snap = {"txt": path, "regions": []}
    with open(path, "r", errors="replace") as f:
        for line in f:
            line = line.strip()
            if line.startswith("ISO="):
                snap["iso"] = int(line[4:])
            elif line.startswith("FILE="):
                snap["file"] = line[5:]
            elif line.startswith("STATUS="):
                snap["status"] = line[7:]
            elif line.startswith("REGION "):
                _, name, va, off, size, zero = line.split()
                snap["regions"].append((name, int(va, 16), int(off), int(size), int(zero)))
    snap["bin"] = os.path.join(os.path.dirname(path), snap.get("file", ""))
    return snap


def load_snapshots(folder):
    snaps = []
    for name in sorted(os.listdir(folder)):
        if re.fullmatch(r"MEMSN\d\d\.TXT", name, re.I):
            s = parse_manifest(os.path.join(folder, name))
            if s.get("status") != "OK" or not s.get("iso") or not os.path.exists(s["bin"]):
                print(f"skip {name}: status={s.get('status')} iso={s.get('iso')}", file=sys.stderr)
                continue
            snaps.append(s)
    return snaps


def stops_of(iso):
    return 3.0 * math.log2(iso / 100.0)


def classify(isos, values):
    """isos: sorted distinct ISOs; values: one int per ISO (unsigned). Returns (score, tag)."""
    n = len(isos)
    for mul, lbl in ((1, ""), (10, " x10"), (100, " x100")):
        if all(v == i * mul for i, v in zip(isos, values)):
            return 100, "EXACT" + lbl
    if all(i % 10 == 0 and v == i // 10 for i, v in zip(isos, values)):
        return 100, "EXACT /10"
    st = [round(stops_of(i)) for i in isos]
    if n >= 2 and len(set(st)) == n:
        for width_vals in (values,):
            d0 = (width_vals[1] - width_vals[0])
            ds = st[1] - st[0]
            if ds and d0 % ds == 0 and d0 != 0:
                a = d0 // ds
                b = width_vals[0] - a * st[0]
                if all(v == a * s + b for v, s in zip(width_vals, st)):
                    return (90 if n >= 3 else 30), f"STOPS {a:+d}/third"
    if n >= 2 and values[0] and isos[0]:
        ratio = values[0] / isos[0]
        if ratio > 0 and all(abs(v - ratio * i) <= max(1.0, 0.002 * v) for i, v in zip(isos, values)):
            return (80 if n >= 3 else 25), f"SCALED x{ratio:.4g}"
    if n >= 3:
        inc = all(b > a for a, b in zip(values, values[1:]))
        dec = all(b < a for a, b in zip(values, values[1:]))
        if inc or dec:
            return 50, "MONOTONIC " + ("up" if inc else "down")
    return 0, "follows ISO"


def find_candidates(snaps, top):
    isos = sorted({s["iso"] for s in snaps})
    groups = {iso: [k for k, s in enumerate(snaps) if s["iso"] == iso] for iso in isos}
    repeats = sum(1 for g in groups.values() if len(g) > 1)
    print(f"{len(snaps)} snapshots, ISOs {isos}, {repeats} repeated")
    if len(isos) < 2:
        print("Need snapshots at two or more ISOs.")
        return []
    if repeats == 0:
        print("Note: no ISO was captured twice, so values that change by themselves are not filtered.")
    maps = [np.memmap(s["bin"], dtype=np.uint8, mode="r") for s in snaps]
    regions = snaps[0]["regions"]
    found = []
    counts = {}
    for name, va, off, size, _ in regions:
        for pos in range(0, size, CHUNK):
            n = min(CHUNK, size - pos)
            n -= n % 4
            if n <= 0:
                continue
            raw = np.stack([m[off + pos: off + pos + n] for m in maps])
            for width, dt in ((4, np.uint32), (2, np.uint16), (1, np.uint8)):
                v = raw.view(dt) if width > 1 else raw
                same = np.ones(v.shape[1], dtype=bool)
                for g in groups.values():
                    if len(g) > 1:
                        same &= (v[g] == v[g[0]]).all(axis=0)
                differs = ~(v == v[0]).all(axis=0)
                cand = np.nonzero(same & differs)[0]
                counts[width] = counts.get(width, 0) + len(cand)
                if len(cand) > 200000:
                    cand = cand[:200000]
                gv = v[:, cand][[groups[i][0] for i in isos]].astype(np.int64)
                for j, c in enumerate(cand):
                    vals = [int(x) for x in gv[:, j]]
                    score, tag = classify(isos, vals)
                    if score <= 0:
                        continue
                    found.append((score, width, name, va + pos + int(c) * width, vals, tag))
    print("words that follow the ISO (before ranking): " +
          ", ".join(f"{w * 8}-bit {counts.get(w, 0)}" for w in (4, 2, 1)))
    found.sort(key=lambda r: (-r[0], -r[1], r[3]))
    print(f"\n{'SCORE':>5} {'BITS':>4} {'REGION':8} {'VA':>14}  VALUES @ " + " / ".join(map(str, isos)) + "  KIND")
    for score, width, name, addr, vals, tag in found[:top]:
        print(f"{score:5d} {width * 8:4d} {name:8} 0x{addr:012x}  " +
              " / ".join(f"0x{x:x}" for x in vals) + f"  {tag}")
    if not found:
        print("No ranked candidates. Try more ISOs (3+) and one repeat.")
    return found


def selftest():
    rng = np.random.default_rng(1)
    with tempfile.TemporaryDirectory() as d:
        size = 1 << 16
        base = rng.integers(0, 256, size, dtype=np.uint8)
        plan = [(640, 0), (800, 1), (4000, 2), (640, 3)]
        for idx, (iso, t) in enumerate(plan):
            mem = base.copy()
            mem[0x100:0x104] = np.frombuffer(np.uint32(iso).tobytes(), np.uint8)          # EXACT
            st = round(stops_of(iso))
            mem[0x200:0x202] = np.frombuffer(np.uint16(1000 + 85 * st).tobytes(), np.uint8)  # STOPS
            mem[0x300:0x304] = np.frombuffer(np.uint32(t * 7 + 1).tobytes(), np.uint8)    # a counter
            with open(os.path.join(d, f"MEMSN{idx:02d}.BIN"), "wb") as f:
                f.write(mem.tobytes())
            with open(os.path.join(d, f"MEMSN{idx:02d}.TXT"), "w") as f:
                f.write(f"SCHEMA=memsnap-v1\nISO={iso}\nFILE=MEMSN{idx:02d}.BIN\n"
                        f"REGION test 0x110000000 0 {size} 0\nSTATUS=OK\n")
        found = find_candidates(load_snapshots(d), 10)
        addrs = {(r[3], r[5].split()[0]) for r in found}
        ok = (0x110000100, "EXACT") in addrs and (0x110000200, "STOPS") in addrs
        ok = ok and not any(0x110000300 <= r[3] < 0x110000304 for r in found)
        print("SELFTEST", "OK" if ok else "FAILED")
        return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("folder", nargs="?", help="folder with MEMSNnn.TXT and .BIN (the card's DATA)")
    ap.add_argument("--top", type=int, default=60)
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if not a.folder:
        ap.error("folder required")
    snaps = load_snapshots(a.folder)
    if not snaps:
        print("No complete MEMSNnn.TXT found.")
        return 1
    find_candidates(snaps, a.top)
    return 0


if __name__ == "__main__":
    sys.exit(main())

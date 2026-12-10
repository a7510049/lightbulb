#!/usr/bin/env python3
"""
Regenerate assets/catalog/patches.json and tests/data/golden_apply.json from a
Python bridge that defines build_patch_catalog() (the original
lightbulb_studio/bridge/lightbulb_bridge.py).

  python3 -I tools/gen_catalog.py path/to/lightbulb_bridge.py

Run it whenever the patch table changes on the firmware side, then rebuild and
run the tests: the golden file proves the native app issues exactly the same
USB writes as the Python reference.
"""
import importlib.util
import json
import sys
from argparse import Namespace
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def load(path):
    spec = importlib.util.spec_from_file_location("lb_bridge", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def enrich_stock_from_dump(cat, dump_dir):
    sys.path.insert(0, str(ROOT.parent / "s5ii_os/tools"))
    import mode_lab as ml  # noqa: E402

    ml.RTDUMP_DIR = Path(dump_dir)
    dump = ml._LocalRtdump()
    filled = 0
    for p in cat:
        for ch in p["choices"]:
            for op in ch["ops"]:
                if "stock" in op or op.get("count", 1) != 1:
                    continue
                if op["kind"] not in ("dram16", "dram32", "code32"):
                    continue
                # Dynamic .bss shadows (e.g. R2Y edge shadow) vary with camera settings, not static ROM
                if 0x117000000 <= op["addr"] < 0x118000000:
                    continue
                n = 2 if op["kind"] == "dram16" else 4
                v = dump.read(op["addr"], n)
                if v is not None:
                    op["stock"] = v
                    filled += 1
    dump.close()
    print(f"Filled {filled} static stock values from {dump_dir}")


def main():
    if len(sys.argv) not in (2, 3):
        print(__doc__)
        return 2
    m = load(sys.argv[1])
    cat = m.build_patch_catalog()
    if len(sys.argv) == 3:
        enrich_stock_from_dump(cat, sys.argv[2])
    out = {"os_version": "Lightbulb OS v1.8", "fw_target": "MC8223 FW 3.7", "patches": cat}
    (ROOT / "assets/catalog/patches.json").write_text(json.dumps(out, indent=1))

    cases = []

    def run(pairs):
        holder = {}

        def opener(_mock):
            holder["t"] = m.MockTransport()
            return holder["t"]

        m._open_transport = opener
        r = m.cmd_patch_apply(Namespace(mock=True, selections=json.dumps(dict(pairs)), dry_run=False))
        return {"selections": [[k, v] for k, v in pairs], "ops_count": r["ops_count"],
                "skipped": len(r["skipped"]), "writes": [[a, v] for a, v in holder["t"].writes]}

    for p in cat:
        for i in range(1, len(p["choices"])):
            cases.append(run([(p["id"], i)]))
    cases.append(run([(p["id"], len(p["choices"]) - 1) for p in cat]))
    (ROOT / "tests/data/golden_apply.json").write_text(json.dumps(cases))
    print(f"{len(cat)} patches, {len(cases)} golden cases written")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

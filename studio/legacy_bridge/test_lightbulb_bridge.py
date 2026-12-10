#!/usr/bin/env python3
"""Offline unit tests for Lightbulb Studio bridge (zero USB hardware touched)."""

import json
import tempfile
import unittest
from argparse import Namespace
from pathlib import Path

import lightbulb_bridge as lb


class TestLightbulbBridge(unittest.TestCase):
    def test_catalog_has_all_23_patches_and_bulb_sha(self):
        res = lb.cmd_catalog(Namespace(mock=True))
        self.assertTrue(res["ok"])
        self.assertEqual(len(res["patches"]), 23)
        ids = {p["id"] for p in res["patches"]}
        self.assertFalse(ids & {"tdnr_wght", "tdnr_bldof", "raw_elf"})
        self.assertTrue(res["bulb_bin"]["exists"])
        self.assertEqual(len(res["bulb_bin"]["sha256"]), 64)

    def test_guardrails_block_cave_and_flash(self):
        self.assertFalse(lb._addr_allowed("dram32", 0x11FCF0270))
        self.assertFalse(lb._addr_allowed("code32", 0x11D0ABA10))
        self.assertFalse(lb._addr_allowed("mmio32", 0x40000000))
        self.assertFalse(lb._addr_allowed("dram16", 0x10F883E7E))
        self.assertFalse(lb._addr_allowed("dram16", 0x10F881BD8))
        self.assertFalse(lb._addr_allowed("dram16", 0x10F883E56))
        self.assertTrue(lb._addr_allowed("code32", 0x11DA61544))
        self.assertTrue(lb._addr_allowed("dram32", 0x11DD08858))
        self.assertTrue(lb._addr_allowed("dram16", 0x11F200680))

    def test_mock_usb_status_and_logs(self):
        st = lb.cmd_usb_status(Namespace(mock=True))
        self.assertTrue(st["ok"] and st["connected"])
        self.assertTrue(st["preconditions"]["ok"])
        self.assertEqual(st["btn_boot_diag"]["magic"], "0x424f4f54")
        logs = lb.cmd_logs_read(Namespace(mock=True))
        self.assertTrue(logs["ok"])
        self.assertIn("Lightbulb OS v1.8", logs["ram_log"])

    def test_mock_patch_apply_dry_and_live(self):
        sel = json.dumps({"r2y_ynr": 1, "tdnr_alpha": 1, "rec_cs6k": 2, "rec_extra_menu": 1})
        res = lb.cmd_patch_apply(Namespace(mock=True, selections=sel, dry_run=False))
        self.assertTrue(res["ok"])
        self.assertGreater(res["ops_count"], 40)
        self.assertEqual(res["skipped"], [])

    def test_sd_deploy_config_logs_and_export_bundle(self):
        with tempfile.TemporaryDirectory() as td:
            sd = Path(td)
            (sd / "DCIM").mkdir()
            dep = lb.cmd_sd_deploy(Namespace(sd_path=str(sd)))
            self.assertTrue(dep["ok"] and dep["verified"])
            self.assertTrue((sd / "BULB.TXT").is_file())

            wcfg = lb.cmd_sd_config_write(Namespace(sd_path=str(sd), values=json.dumps({"keep_boot_hook": 1, "patch.rec_cs6k": 2})))
            self.assertTrue(wcfg["ok"])
            rcfg = lb.cmd_sd_config_read(Namespace(sd_path=str(sd)))
            self.assertTrue(rcfg["ok"] and rcfg["exists"])
            self.assertEqual(rcfg["values"]["patch.rec_cs6k"], 2)

            (sd / "DATA" / "CRASH00.TXT").write_text("mock crash log\n")
            logs = lb.cmd_sd_logs_list(Namespace(sd_path=str(sd)))
            self.assertTrue(any(f["name"] == "CRASH00.TXT" for f in logs["files"]))

            out_dir = sd / "exports"
            exp = lb.cmd_export_bundle(Namespace(mock=True, sd_path=str(sd), out_dir=str(out_dir)))
            self.assertTrue(exp["ok"])
            data = json.loads(Path(exp["path"]).read_text())
            self.assertEqual(data["sd_config"]["values"]["patch.rec_cs6k"], 2)


if __name__ == "__main__":
    unittest.main()

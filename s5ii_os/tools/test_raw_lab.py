#!/usr/bin/env python3
"""Offline unit tests + rtdump.bin VA cross-checks for raw_lab.py (Internal RAW Milestone 1)."""

import json
import struct
import tempfile
import unittest
import zlib
from argparse import Namespace
from pathlib import Path

import raw_lab as rl


class TestRawLab(unittest.TestCase):
    def test_mock_probe_plan_and_dng_grab_produce_valid_dng14(self):
        self.assertEqual(rl.cmd_probe(Namespace(mock=True, pace=0.0)), 0)
        self.assertEqual(rl.cmd_plan(Namespace()), 0)
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "frame.dng"
            rc = rl.cmd_grab(Namespace(mock=True, pace=0.0, out=str(out), addr="", width=64, rows=16, stride=96, packing="12p", force=False))
            self.assertEqual(rc, 0)
            blob = out.read_bytes()
            # Valid little-endian TIFF header + 19 ascending IFD tags + DNG 1.4 version tag
            magic, ver, ifd_off = struct.unpack_from("<2sHI", blob, 0)
            self.assertEqual((magic, ver, ifd_off), (b"II", 42, 8))
            n_tags = struct.unpack_from("<H", blob, ifd_off)[0]
            self.assertEqual(n_tags, 34)
            tags = [struct.unpack_from("<HHII", blob, ifd_off + 2 + i * 12) for i in range(n_tags)]
            tag_ids = [t[0] for t in tags]
            self.assertEqual(tag_ids, sorted(tag_ids))  # Strictly ascending per TIFF/DNG spec!
            self.assertIn(33422, tag_ids)  # CFAPattern
            self.assertIn(50706, tag_ids)  # DNGVersion
            self.assertIn(50722, tag_ids)  # ColorMatrix2 (D65)
            self.assertIn(50829, tag_ids)  # ActiveArea
            self.assertIn(51044, tag_ids)  # CinemaDNG FrameRate (DaVinci Resolve!)
            # Verify exact pixel payload length (64 * 16 * 2 = 2048 bytes)
            strip_off = dict((t[0], t[3]) for t in tags)[273]
            strip_len = dict((t[0], t[3]) for t in tags)[279]
            self.assertEqual(strip_len, 64 * 16 * 2)
            self.assertEqual(len(blob), strip_off + strip_len)

    def test_unpack_bayer_12le_packed_roundtrip(self):
        # Pack two known 12-bit pixels: p0 = 0xABC (2748), p1 = 0x123 (291)
        b0 = 0xBC
        b1 = (0xA) | ((0x3) << 4)
        b2 = 0x12
        out = rl.unpack_bayer_12le_packed(bytes([b0, b1, b2]), 2, 1, 3)
        p0, p1 = struct.unpack("<HH", out)
        self.assertEqual((p0, p1), (0xABC, 0x123))

    def test_normalize_ddr_va_handles_32bit_offsets_and_b2r_placeholder(self):
        va, warn = rl.normalize_ddr_va(0x00FC00000)
        self.assertEqual(va, 0x10FC00000)
        self.assertIsNotNone(warn)
        va2, warn2 = rl.normalize_ddr_va(0x543D2000)
        self.assertEqual(va2, 0x1543D2000)
        self.assertIsNone(warn2)
        va3, warn3 = rl.normalize_ddr_va(0x4A0000000)
        self.assertEqual(va3, 0x1A0000000)
        self.assertIsNone(warn3)

    def test_parse_probe_and_unpack_raw_offline(self):
        sample = "\n".join([
            "# LUMIX LIGHTBULB OS — DIRECT BAYER RAW HW PROBE (READ-ONLY)",
            "SCHEMA=rawprobe-v1",
            "FW_ID=MC8223-FW3.7",
            "SENSOR_PTR=0x11ead9db0",
            "B2R_PIPE0_MMIO=0x1a0000000",
            "B2R_PIPE1_MMIO=0x00fc00000",
            "TOP SENTOP base=0x16000000 sr=0x0 clkstp=0x0 macro1=0x1 ctl1_0=0x10 chout=0x0",
            "TOP SRO0_TOP base=0x16100000 sr=0x0 clkstp=0x0 ctl1=0x0000000101000001 chout=0x0",
            "P2M SRO0_P2M0 base=0x16103c00 trg=0x1 paen=0x1 ctl=0x00000120 ofs=0x0 crop=0,0 size=3032x2012",
            "PWCH SRO0_PWCH0 base=0x16103e00 act=1 trg=0x1 paen=0x1 lsize=4548 dw=1 bmoni=0x1 sa0=0x1a0000000 sa1=0x1a1000000",
        ])
        parsed = rl.parse_rawprobe_text(sample)
        self.assertEqual(parsed["schema"], "rawprobe-v1")
        self.assertEqual(parsed["drv_id"], 0x07)
        self.assertEqual((parsed["width"], parsed["height"]), (3032, 2012))
        self.assertEqual(len(parsed["active_pwch"]), 1)
        self.assertEqual(parsed["active_pwch"][0]["name"], "SRO0_PWCH0")
        self.assertIn("p2m0=1", rl.decode_srotop_ctl1(0x0000000101000001))

        with tempfile.TemporaryDirectory() as td:
            pfile = Path(td) / "RAWPROBE.TXT"
            pfile.write_text(sample)
            self.assertEqual(rl.cmd_parse_probe(Namespace(file=str(pfile))), 0)

            raw_bin = Path(td) / "frame.bin"
            raw_bin.write_bytes(bytes((i * 7) & 0xFF for i in range(64 * 16 * 3 // 2)))
            dng_out = Path(td) / "unpacked.dng"
            rc = rl.cmd_unpack_raw(
                Namespace(
                    file=str(raw_bin),
                    width=64,
                    height=16,
                    stride=0,
                    packing="12p",
                    bits=12,
                    cfa="RGGB",
                    black=256,
                    out=str(dng_out),
                )
            )
            self.assertEqual(rc, 0)
            self.assertGreater(dng_out.stat().st_size, 64 * 16 * 2)

    def test_rtdump_verifies_b2r_and_sro_pwch_mmio_anchors(self):
        dump_dir = rl.ml.RTDUMP_DIR
        if not (dump_dir / "rtdump.bin").is_file():
            self.skipTest("rtdump.bin not present")
        ranges = json.loads((dump_dir / "s5ii_rtdump_full_ranges.json").read_text())["ranges"]
        pr = [(r["start"], r["len"], r["offset"]) for r in ranges]
        with (dump_dir / "rtdump.bin").open("rb") as f:
            def r64(va: int) -> int:
                for s, sz, fo in pr:
                    if s <= va < s + sz:
                        f.seek(fo + va - s)
                        return struct.unpack("<Q", f.read(8))[0]
                raise AssertionError(f"VA 0x{va:09x} not in rtdump")

            # Verify B2R MMIO base 0x16220000 & shadow .bss 0x117D18B90 in IM_B2R_Set_InAddr_Info
            self.assertEqual(r64(0x11DA64C08), 0x117D18B90)
            self.assertEqual(r64(0x11DA64C18), 0x16220000)
            # Verify IM_PRO_SRO_PWCH base 0x16000000 in IM_PRO_SRO_PWCH_Ctrl_Bank
            self.assertEqual(r64(0x11DAAFE88), 0x16000000)
            # Verify IM_PRO_SROTOP_Ctrl base 0x16000000 (+ 0x100000 = 0x16100000)
            self.assertEqual(r64(0x11DAACEA8), 0x16000000)

    def test_s5rv_clip_parse_decode_trailing_garbage_and_unpack_clip(self):
        w, h = 32, 4
        # Build a valid 2-frame S5RV clip with RAW16 + trailing garbage after S5EN footer
        pix0 = b"".join(struct.pack("<H", 512 + (i * 17) % 4000) for i in range(w * h))
        pix1 = b"".join(struct.pack("<H", 512 + (i * 23) % 4000) for i in range(w * h))

        hdr_body = struct.pack(
            "<IHHIIHHBBBBIIIIQ3I",
            rl.S5RV_FILE_MAGIC, 1, 64, w, h, 16, 512, 0, 0, 0, 0,
            24000000, 0x300, 0x200, 1, 1000, 0, 0, 0,
        )
        hdr = hdr_body + struct.pack("<I", zlib.crc32(hdr_body) & 0xFFFFFFFF)
        buf = bytearray(hdr)
        for seq, p in enumerate((pix0, pix1)):
            fbody = struct.pack(
                "<IIQIIHH",
                rl.S5RV_FRAME_MAGIC, seq, 1000 + seq * 1000000,
                len(p), zlib.crc32(p) & 0xFFFFFFFF, 4200, 1,
            )
            buf.extend(fbody + struct.pack("<I", zlib.crc32(fbody) & 0xFFFFFFFF))
            buf.extend(p)
        ebody = struct.pack("<IIQQI", rl.S5RV_END_MAGIC, 2, len(buf), 3000000, 0)
        buf.extend(ebody + struct.pack("<I", zlib.crc32(ebody) & 0xFFFFFFFF))
        # Append trailing stale-FAT bytes — parser MUST stop cleanly at S5EN!
        buf.extend(b"\xDE\xAD\xBE\xEF" * 16)

        parsed = rl.parse_s5rv_clip(bytes(buf))
        self.assertEqual((parsed["width"], parsed["height"]), (w, h))
        self.assertEqual(len(parsed["frames"]), 2)
        self.assertIsNotNone(parsed["end_footer"])
        self.assertEqual(parsed["end_footer"]["frame_count"], 2)
        self.assertFalse(parsed["truncated"])

        with tempfile.TemporaryDirectory() as td:
            clip_file = Path(td) / "RAW000.BIN"
            clip_file.write_bytes(bytes(buf))
            out_dir = Path(td) / "dng_seq"
            rc = rl.cmd_unpack_clip(Namespace(file=str(clip_file), out_dir=str(out_dir), max_frames=0))
            self.assertEqual(rc, 0)
            self.assertTrue((out_dir / "RAW000_000000.dng").is_file())
            self.assertTrue((out_dir / "RAW000_000001.dng").is_file())
            manifest = json.loads((out_dir / "manifest.json").read_text())
            self.assertEqual(manifest["frame_count"], 2)
            self.assertAlmostEqual(manifest["fps_measured"], 24.0, delta=0.1)


if __name__ == "__main__":
    unittest.main()

#!/usr/bin/env python3
"""
Lumix S5 II (MC8223 FW 3.7) — Internal Bayer RAW Video Lab (Milestone 1: Live DDR Probe & DNG Grabber)
(s5ii_os/tools/raw_lab.py)

100% READ-ONLY against camera hardware (uses only op 0x48 MMIO reads & op 0x75 DRAM reads).
Volatile as of now.

PROVEN S5 II BAYER RAW HARDWARE DMA REGISTERS (verified in rtdump.bin):
  1. IM_PRO_SRO_PWCH (Sensor Readout -> DDR Bayer Pixel Write Channels, 0x11DAAFC20 / 0x11DAA4FF0):
     - Unit 0 Ch 0: 0x16103E00   Unit 0 Ch 1: 0x16103F00
     - Unit 1 Ch 0: 0x1610BE00   Unit 1 Ch 1: 0x1610BF00
     - Unit 2 Ch 0: 0x16113E00   Unit 2 Ch 1: 0x16113F00
     - Offsets: +0x08 PWTRG, +0x10 PWCTL (width/bits), +0x14 PWCIR (circular ring),
                +0x18 PWBANK (bank count/en), +0x40..+0x58 PWSA[0..3] (4x64b DDR addrs),
                +0x60..+0x78 PWSB[0..3], +0x80 PWSFS (line stride in bytes!)
  2. IM_B2R (Bayer-to-RGB Input DDR DMA, 0x11DA64AD8):
     - Pipe 0: 0x16220A90 (64-bit Bayer DDR addr)   shadow .bss @ 0x117D18BC0
     - Pipe 1: 0x16221A90 (64-bit Bayer DDR addr)   shadow .bss @ 0x117D18C18
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
import zlib
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent.parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

import mode_lab as ml  # noqa: E402

# Proven IM_PRO SEN / SRO / B2B / B2R hardware MMIO bases (verified via dump_* in FW 3.7 rtdump.elf)
SENTOP_BASE = 0x16000000
SEN_PWCH_CHANNELS: List[Tuple[str, int]] = [(f"SEN_PWCH{i}", 0x16007000 + i * 0x100) for i in range(8)]
SEN_P2M_CHANNELS: List[Tuple[str, int]] = [(f"SEN_P2M{i}", 0x16006800 + i * 0x100) for i in range(8)]

SRO_TOP_UNITS: List[Tuple[str, int]] = [(f"SRO{u}_TOP", 0x16100000 + u * 0x8000) for u in range(3)]
SRO_P2M_CHANNELS: List[Tuple[str, int]] = [
    (f"SRO{u}_P2M{ch}", 0x16103C00 + u * 0x8000 + ch * 0x100)
    for u in range(3) for ch in range(2)
]
SRO_PWCH_CHANNELS: List[Tuple[str, int]] = [
    (f"SRO{u}_PWCH{ch}", 0x16103E00 + u * 0x8000 + ch * 0x100)
    for u in range(3) for ch in range(2)
]

B2B_TOP_UNITS: List[Tuple[str, int]] = [(f"B2B{u}_TOP", 0x16200000 + u * 0x8000) for u in range(3)]
B2B_P2M_CHANNELS: List[Tuple[str, int]] = [
    (f"B2B{u}_P2M{ch}", 0x16202500 + u * 0x8000 + ch * 0x100)
    for u in range(3) for ch in range(2)
]
B2B_PWCH_CHANNELS: List[Tuple[str, int]] = [
    (f"B2B{u}_PWCH{ch}", 0x16202A00 + u * 0x8000 + ch * 0x100)
    for u in range(3) for ch in range(2)
]

CFA_PATTERNS: Dict[str, bytes] = {
    "RGGB": b"\x00\x01\x01\x02",
    "GRBG": b"\x01\x00\x02\x01",
    "GBRG": b"\x01\x02\x00\x01",
    "BGGR": b"\x02\x01\x01\x00",
}

B2R_INADDR_MMIO: List[Tuple[str, int, int]] = [
    ("B2R_PIPE0", 0x16220A90, 0x117D18BC0),
    ("B2R_PIPE1", 0x16221A90, 0x117D18C18),
]

# Known static B2R boot/init placeholder & RTOS kernel VA span (not a live Bayer pixel ring)
B2R_INIT_PLACEHOLDER = 0x00FC00000
RTOS_KERNEL_LO = 0x10F926000
RTOS_KERNEL_HI = 0x11464E280


def normalize_ddr_va(addr: int) -> Tuple[int, Optional[str]]:
    """
    Convert a hardware DMA DDR address into a valid 0x1_... CPU cached VA for op 0x75.
    Returns (va_cached, warning_or_none).
    """
    if addr == 0:
        return 0, "address is 0"
    if addr == B2R_INIT_PLACEHOLDER:
        return 0x100000000 + addr, (
            "0x00FC00000 is the static B2R boot/init placeholder (maps into RTOS kernel 0x10FC00000), "
            "not a live Bayer frame! Video live view runs inline (SEN->SRO->B2R) without writing Bayer to DDR."
        )
    if addr < 0x100000000:
        va = 0x100000000 + addr
    elif 0x400000000 <= addr < 0x500000000:
        va = addr - 0x300000000
    elif 0x100000000 <= addr < 0x200000000:
        va = addr
    else:
        return addr, f"address 0x{addr:x} is outside LPDDR4 0x1_/0x4_ alias window"
    if RTOS_KERNEL_LO <= va < RTOS_KERNEL_HI:
        return va, f"normalized VA 0x{va:09x} falls inside RTOS kernel (not a Bayer buffer)"
    return va, None

# IMX410 (W, H, bits) lookup by drv_id for RAW frame sizing
DRV_RAW_GEOM: Dict[int, Tuple[int, int, int]] = {
    0x00: (6064, 4040, 14),
    0x01: (6064, 4040, 12),
    0x04: (2020, 1352, 12),
    0x05: (2020, 1352, 11),
    0x07: (3032, 2012, 12),
    0x08: (3032, 2012, 11),
    0x0B: (6064, 2360, 11),
    0x12: (3032, 1718, 12),
    0x13: (3032, 962, 11),
    0x14: (3032, 1152, 11),
    0x16: (3032, 1186, 11),
    0x17: (6064, 1342, 12),
}


def _read64_mmio(bus: Any, base: int) -> int:
    lo = bus.read32(base)
    hi = bus.read32(base + 4)
    return (hi << 32) | lo


def probe_bayer_dma(bus: Any) -> Dict[str, Any]:
    """Read live IMX410 mode + SENTOP/SROTOP/B2BTOP + SEN/SRO/B2B P2M & PWCH + B2R addresses."""
    sensor_ptr = bus.read64(ml.IMX410_ACTIVE_PTR_VA)
    drv_id, sensor_desc = ml.IMX410_PTR_TO_INFO.get(sensor_ptr, (-1, f"unknown @0x{sensor_ptr:09x}"))
    geom = DRV_RAW_GEOM.get(drv_id, (3032, 2012, 12))

    sentop = {
        "base": SENTOP_BASE,
        "sr": bus.read32(SENTOP_BASE + 0x00),
        "clkstp": _read64_mmio(bus, SENTOP_BASE + 0x08),
        "macroen1": _read64_mmio(bus, SENTOP_BASE + 0x10),
        "macroen2": _read64_mmio(bus, SENTOP_BASE + 0x18),
        "ctl1_0": _read64_mmio(bus, SENTOP_BASE + 0x20),
        "ctl1_1": _read64_mmio(bus, SENTOP_BASE + 0x28),
        "ctl1_2": _read64_mmio(bus, SENTOP_BASE + 0x30),
        "ctl2": _read64_mmio(bus, SENTOP_BASE + 0x40),
        "chout": bus.read32(SENTOP_BASE + 0x1DC),
        "ctl3": _read64_mmio(bus, SENTOP_BASE + 0x228),
    }

    sro_top_list = []
    for name, base in SRO_TOP_UNITS:
        sro_top_list.append({
            "name": name,
            "base": base,
            "sr": bus.read32(base + 0x00),
            "clkstp": bus.read32(base + 0x04),
            "ctl1": _read64_mmio(bus, base + 0x10),
            "ctl2": bus.read32(base + 0x18),
            "dwctl": bus.read32(base + 0x1C),
            "chout": bus.read32(base + 0x50),
            "ctl3": bus.read32(base + 0x60),
            "cstop": bus.read32(base + 0xA0),
            "cmoni": bus.read32(base + 0xA4),
        })

    b2b_top_list = []
    for name, base in B2B_TOP_UNITS:
        b2b_top_list.append({
            "name": name,
            "base": base,
            "sr": bus.read32(base + 0x00),
            "clkstp": bus.read32(base + 0x04),
            "ctl1": _read64_mmio(bus, base + 0x10),
            "ctl2": bus.read32(base + 0x18),
        })

    def _read_p2m_list(channels: List[Tuple[str, int]]) -> List[Dict[str, Any]]:
        out = []
        for name, base in channels:
            out.append({
                "name": name,
                "base": base,
                "trg": bus.read32(base + 0x00),
                "paen": bus.read32(base + 0x04),
                "ctl": bus.read32(base + 0x08),
                "vstart": bus.read32(base + 0x50) & 0xFFFF,
                "hstart": bus.read32(base + 0x54) & 0xFFFF,
                "vsize": bus.read32(base + 0x58) & 0xFFFF,
                "hsize": bus.read32(base + 0x5C) & 0xFFFF,
            })
        return out

    def _read_pwch_list(channels: List[Tuple[str, int]], full_banks: bool) -> List[Dict[str, Any]]:
        out = []
        for name, base in channels:
            pwtrg = bus.read32(base + 0x00)
            paen = bus.read32(base + 0x04)
            pws = bus.read32(base + 0x08)
            pwctl = bus.read32(base + 0x10)
            pwcir = bus.read32(base + 0x14)
            pwbank = bus.read32(base + 0x18)
            intflg = bus.read32(base + 0x20)
            pwsa = [_read64_mmio(bus, base + 0x40 + i * 8) for i in range(4 if full_banks else 1)]
            pwsb = [_read64_mmio(bus, base + 0x60 + i * 8) for i in range(4)] if full_banks else []
            pwlsize = bus.read32(base + 0x80)
            pwdw = bus.read32(base + 0x84)
            bmoni = bus.read32(base + 0x88)
            out.append({
                "name": name,
                "base": base,
                "pwtrg": pwtrg,
                "paen": paen,
                "pws": pws,
                "pwctl": pwctl,
                "pwcir": pwcir,
                "pwbank": pwbank,
                "intflg": intflg,
                "pwsaa0": pwsa[0],
                "pwsa": pwsa,
                "pwsb": pwsb,
                "stride_bytes": pwlsize,
                "pwdw": pwdw,
                "bmoni": bmoni,
                "active": bool((pwtrg & 1) or paen or pwlsize),
            })
        return out

    sen_p2m_list = _read_p2m_list(SEN_P2M_CHANNELS[:2])
    sen_pwch_list = _read_pwch_list(SEN_PWCH_CHANNELS, full_banks=False)
    sro_p2m_list = _read_p2m_list(SRO_P2M_CHANNELS)
    pwch_list = _read_pwch_list(SRO_PWCH_CHANNELS, full_banks=True)
    b2b_p2m_list = _read_p2m_list(B2B_P2M_CHANNELS[:2])
    b2b_pwch_list = _read_pwch_list(B2B_PWCH_CHANNELS, full_banks=False)

    b2r_list = []
    for name, mmio_va, bss_va in B2R_INADDR_MMIO:
        mmio_addr = _read64_mmio(bus, mmio_va)
        bss_addr = bus.read64(bss_va)
        norm_va, warn = normalize_ddr_va(mmio_addr)
        b2r_list.append({
            "name": name,
            "mmio_va": mmio_va,
            "mmio_addr": mmio_addr,
            "bss_va": bss_va,
            "bss_addr": bss_addr,
            "va_cached": norm_va,
            "warning": warn,
        })

    w, h, bits = geom
    raw12_frame_mb = (w * h * 12 / 8) / 1e6
    raw16_frame_mb = (w * h * 2) / 1e6
    return {
        "sensor_ptr": sensor_ptr,
        "drv_id": drv_id,
        "sensor_desc": sensor_desc,
        "width": w,
        "height": h,
        "bits": bits,
        "raw12_mb_per_frame": raw12_frame_mb,
        "raw12_mbps_24p": raw12_frame_mb * 24.0,
        "raw16_mb_per_frame": raw16_frame_mb,
        "sentop": sentop,
        "sro_top": sro_top_list,
        "b2b_top": b2b_top_list,
        "sen_pwch": sen_pwch_list,
        "sen_p2m": sen_p2m_list,
        "sro_p2m": sro_p2m_list,
        "pwch": pwch_list,
        "b2b_p2m": b2b_p2m_list,
        "b2b_pwch": b2b_pwch_list,
        "b2r": b2r_list,
    }


def unpack_bayer_12le_packed(raw: bytes, width: int, height: int, stride: int) -> bytes:
    """Unpack 12-bit tightly-packed little-endian Bayer (3 bytes = 2 pixels) -> 16-bit LE samples."""
    out = bytearray(width * height * 2)
    dst = 0
    for y in range(height):
        row_off = y * stride
        for x in range(0, width - 1, 2):
            off = row_off + (x // 2) * 3
            if off + 3 > len(raw):
                break
            b0, b1, b2 = raw[off], raw[off + 1], raw[off + 2]
            p0 = b0 | ((b1 & 0x0F) << 8)
            p1 = (b1 >> 4) | (b2 << 4)
            struct.pack_into("<HH", out, dst, p0, p1)
            dst += 4
    return bytes(out)


# ============================================================================
# S5RV v1 Direct Internal Bayer RAW Video Container & Codec Decoder
# (Bit-exact mirror of s5ii_os/kernel/kern_raw_codec.c)
# ============================================================================
S5RV_FILE_MAGIC = 0x56523553   # "S5RV"
S5RV_FRAME_MAGIC = 0x52463553  # "S5FR"
S5RV_END_MAGIC = 0x4E453553    # "S5EN"
S5RV_AUDIO_MAGIC = 0x55413553  # "S5AU": 48 kHz 16-bit stereo PCM chunk (header flag bit 2)

S5RV_CODEC_NAMES = {
    0: "RAW16",
    1: "RAW12P",
    2: "LOSSLESS12",
    3: "LOG8_DPCM",
    4: "LOG9_DPCM",
    5: "LOG8_RAW",
    6: "HW12P",
    7: "LOG7_DPCM",
    8: "LOG6_DPCM",
}

S5RV_CFA_NAMES = {0: "RGGB", 1: "GRBG", 2: "GBRG", 3: "BGGR"}


def _build_pwl_dec_lut(segments: List[Tuple[int, int]], size: int) -> List[int]:
    lut = [4095] * size
    code = 0
    pos = 0
    for end, sh in segments:
        step = 1 << sh
        n = (end - pos) >> sh
        for i in range(n):
            rec = pos + i * step + (step >> 1 if step > 1 else 0)
            lut[code + i] = min(4095, rec)
        code += n
        pos = end
    return lut


_S5RV_LUT_8TO12 = _build_pwl_dec_lut([(64, 1), (192, 2), (448, 3), (1472, 4), (4096, 5)], 256)
_S5RV_LUT_7TO12 = _build_pwl_dec_lut([(64, 2), (256, 3), (512, 4), (1536, 5), (4096, 6)], 128)
_S5RV_LUT_6TO12 = _build_pwl_dec_lut([(64, 3), (256, 4), (512, 5), (1536, 6), (4096, 7)], 64)
_S5RV_LUT_9TO12 = _build_pwl_dec_lut([(64, 0), (192, 1), (448, 2), (960, 3), (4096, 4)], 512)


S5RV_FLAG_DPCM_XBLK = 1 << 3  # file header: DPCM continues across 16-pixel blocks


def frame_codec(parsed: dict, frame_flags: int) -> int:
    """AUTO quality clips: frame flags bits 8..11 hold the frame's codec + 1 (0 = the file's)."""
    c = (frame_flags >> 8) & 0xF
    return c - 1 if c else parsed["codec_id"]


def decode_s5rv_payload(codec_id: int, payload: bytes, width: int, height: int, file_flags: int = 0) -> bytes:
    """Decode any S5RV v1 codec payload into tightly-packed 16-bit LE linear Bayer pixels."""
    if codec_id == 0:  # RAW16
        need = width * height * 2
        if len(payload) != need:
            raise ValueError(f"RAW16 length {len(payload)} != {need}")
        return payload

    if codec_id in (1, 6):  # RAW12P or HW12P (identical standard LE 12-bit packed!)
        need = (width * height * 3) // 2
        if len(payload) != need:
            raise ValueError(f"RAW12P/HW12P length {len(payload)} != {need}")
        raw12 = unpack_bayer_12le_packed(payload, width, height, (width * 3) // 2)
        # Shift 12-bit -> 16-bit LE to match SRO0 black=512 / white=65535 scale
        out = bytearray(len(raw12))
        for i in range(0, len(raw12), 2):
            v = struct.unpack_from("<H", raw12, i)[0]
            struct.pack_into("<H", out, i, (v << 4) & 0xFFFF)
        return bytes(out)

    if codec_id == 5:  # LOG8_RAW (12->8-bit PWL Log-RAW, no DPCM)
        need = width * height
        if len(payload) != need:
            raise ValueError(f"LOG8_RAW length {len(payload)} != {need}")
        lut = _S5RV_LUT_8TO12
        out = bytearray(need * 2)
        for i, code in enumerate(payload):
            struct.pack_into("<H", out, i * 2, (lut[code] << 4) & 0xFFFF)
        return bytes(out)

    if codec_id not in (2, 3, 4, 7, 8):
        raise ValueError(f"Unknown S5RV codec_id={codec_id}")

    bits = {2: 12, 3: 8, 4: 9, 7: 7, 8: 6}[codec_id]
    max_code = (1 << bits) - 1
    nb = (width + 15) // 16
    hb = (nb + 1) // 2
    lut = {3: _S5RV_LUT_8TO12, 4: _S5RV_LUT_9TO12, 7: _S5RV_LUT_7TO12, 8: _S5RV_LUT_6TO12}.get(codec_id)
    xblk = bool(file_flags & S5RV_FLAG_DPCM_XBLK)
    mid = 1 << (bits - 1)

    out = bytearray(width * height * 2)
    pos = 0
    nlen = len(payload)
    dst_off = 0

    for _y in range(height):
        if pos + hb > nlen:
            raise ValueError("Truncated S5RV row header")
        hdr = payload[pos:pos + hb]
        pos += hb
        acc = 0
        nbits = 0
        pv0 = pv1 = mid  # cross-block DPCM: the previous block's last two codes

        for b in range(nb):
            x0 = b * 16
            z = min(16, width - x0)
            h = (hdr[b >> 1] >> 4) if (b & 1) else (hdr[b >> 1] & 0x0F)
            vals = [0] * z

            if h == 15:
                mask = max_code
                for i in range(z):
                    while nbits < bits:
                        if pos >= nlen:
                            raise ValueError("Truncated S5RV raw block")
                        acc |= payload[pos] << nbits
                        pos += 1
                        nbits += 8
                    vals[i] = acc & mask
                    acc >>= bits
                    nbits -= bits
            else:
                if h > bits + 1:
                    raise ValueError(f"Invalid S5RV residual width k={h}")
                mask_b = max_code
                first = 0 if xblk else 2
                for i in range(first):
                    while nbits < bits:
                        if pos >= nlen:
                            raise ValueError("Truncated S5RV literal")
                        acc |= payload[pos] << nbits
                        pos += 1
                        nbits += 8
                    vals[i] = acc & mask_b
                    acc >>= bits
                    nbits -= bits
                if h == 0:
                    for i in range(first, z):
                        vals[i] = vals[i - 2] if i >= 2 else (pv0 if i == 0 else pv1)
                else:
                    mask_k = (1 << h) - 1
                    for i in range(first, z):
                        while nbits < h:
                            if pos >= nlen:
                                raise ValueError("Truncated S5RV residual")
                            acc |= payload[pos] << nbits
                            pos += 1
                            nbits += 8
                        u = acc & mask_k
                        acc >>= h
                        nbits -= h
                        d = (u >> 1) ^ (-(u & 1))
                        s = (vals[i - 2] if i >= 2 else (pv0 if i == 0 else pv1)) + d
                        if s < 0 or s > max_code:
                            raise ValueError(f"S5RV DPCM sample out of range: {s}")
                        vals[i] = s

            if z >= 2:
                pv0, pv1 = vals[z - 2], vals[z - 1]
            if lut is not None:
                for i in range(z):
                    struct.pack_into("<H", out, dst_off, (lut[vals[i]] << 4) & 0xFFFF)
                    dst_off += 2
            else:
                for i in range(z):
                    struct.pack_into("<H", out, dst_off, (vals[i] << 4) & 0xFFFF)
                    dst_off += 2

        # Row byte-alignment (rewind any unused whole prefetched bytes)
        drop = nbits & 7
        acc >>= drop
        nbits -= drop
        pos -= (nbits >> 3)

    if pos != nlen:
        raise ValueError(f"S5RV trailing payload bytes: pos={pos} != len={nlen}")
    return bytes(out)


def parse_s5rv_clip(data: bytes) -> Dict[str, Any]:
    """Parse an S5RV v1 .BIN clip with header/payload CRC checks & graceful stop at S5EN."""
    if len(data) < 64:
        raise ValueError("File smaller than 64-byte S5RV header")
    hdr_fields = struct.unpack_from("<IHHIIHHBBBBIIIIQ3II", data, 0)
    magic, ver, hsz, w, h, bits_in, black, cfa, codec_id, rec_mode, crop_id, hz, p2m_ctl, p2m_ofs, flags, start_ticks = hdr_fields[:16]
    hdr_crc = hdr_fields[19]
    if magic != S5RV_FILE_MAGIC or ver != 1 or hsz != 64:
        raise ValueError(f"Invalid S5RV header magic=0x{magic:08x} ver={ver} hsz={hsz}")
    calc_crc = zlib.crc32(data[:60]) & 0xFFFFFFFF
    if calc_crc != hdr_crc:
        raise ValueError(f"S5RV file header CRC mismatch: 0x{calc_crc:08x} != 0x{hdr_crc:08x}")

    frames: List[Dict[str, Any]] = []
    audio: List[Dict[str, Any]] = []
    pos = 64
    end_footer: Optional[Dict[str, Any]] = None
    truncated = False

    while pos + 32 <= len(data):
        m = struct.unpack_from("<I", data, pos)[0]
        if m == S5RV_END_MAGIC:
            ef = struct.unpack_from("<IIQQII", data, pos)
            if (zlib.crc32(data[pos:pos + 28]) & 0xFFFFFFFF) == ef[5]:
                end_footer = {
                    "frame_count": ef[1],
                    "total_bytes": ef[2],
                    "end_ticks": ef[3],
                    "dropped": ef[4],
                }
            break
        if m == S5RV_AUDIO_MAGIC:
            _am, aseq, astart, alen, afirst, ablock, aflags, acrc = struct.unpack_from("<IIQIIHHI", data, pos)
            if (zlib.crc32(data[pos:pos + 28]) & 0xFFFFFFFF) != acrc or pos + 32 + alen > len(data):
                truncated = True
                break
            audio.append({
                "seq": aseq,
                "start_ticks": astart,
                "first_sample": afirst,
                "block_frames": ablock,
                "flags": aflags,
                "pcm": data[pos + 32:pos + 32 + alen],
            })
            pos += 32 + alen
            continue
        if m != S5RV_FRAME_MAGIC:
            truncated = True
            break
        f_magic, seq, ticks, plen, pcrc, enc_us, fflags, fcrc = struct.unpack_from("<IIQIIHHI", data, pos)
        if (zlib.crc32(data[pos:pos + 28]) & 0xFFFFFFFF) != fcrc:
            truncated = True
            break
        pos += 32
        if pos + plen > len(data):
            truncated = True
            break
        payload = data[pos:pos + plen]
        pos += plen
        if (fflags & 1) and ((zlib.crc32(payload) & 0xFFFFFFFF) != pcrc):
            raise ValueError(f"Frame {seq} payload CRC mismatch")
        frames.append({
            "seq": seq,
            "ticks": ticks,
            "payload_bytes": plen,
            "encode_us": enc_us,
            "flags": fflags,
            "payload": payload,
        })

    return {
        "width": w,
        "height": h,
        "bits_in": bits_in,
        "black_level": black,
        "cfa_phase": cfa,
        "cfa": S5RV_CFA_NAMES.get(cfa, "RGGB"),
        "codec_id": codec_id,
        "codec": S5RV_CODEC_NAMES.get(codec_id, f"ID{codec_id}"),
        "file_flags": flags,
        "rec_mode": rec_mode,
        "crop_id": crop_id,
        "cntvct_hz": hz,
        "p2m_ctl": p2m_ctl,
        "p2m_ofs": p2m_ofs,
        "start_ticks": start_ticks,
        "frames": frames,
        "audio": audio,
        "end_footer": end_footer,
        "truncated": truncated,
    }


def snap_cinema_fps(fps: float) -> Tuple[int, int]:
    """Snap measured CNTVCT frame rate to closest standard CinemaDNG rational (within 3%)."""
    if fps <= 0.1:
        return (24, 1)
    standards = [
        (24000, 1001), (24, 1), (25, 1), (30000, 1001),
        (30, 1), (48, 1), (50, 1), (60000, 1001), (60, 1),
    ]
    best = min(standards, key=lambda nd: abs(fps - nd[0] / nd[1]) / (nd[0] / nd[1]))
    best_val = best[0] / best[1]
    if abs(fps - best_val) / best_val <= 0.03:
        return best
    return (max(1, int(round(fps * 1000))), 1000)


def write_dng_16bit(
    path: Path,
    pixels_u16le: bytes,
    width: int,
    height: int,
    bits: int = 12,
    cfa_pattern: bytes = b"\x00\x01\x01\x02",  # RGGB
    black_level: int = 256,
    frame_rate: Tuple[int, int] = (24, 1),
) -> None:
    """
    Write a valid uncompressed 16-bit CFA Adobe CinemaDNG 1.1 / DNG 1.4 (.dng) file.
    Includes Panasonic DC-S5M2 dual-illuminant ColorMatrix1/2, FrameRate (51044),
    ActiveArea, BlackLevelRepeatDim, and CFALayout for native DaVinci Resolve import!
    """
    expected = width * height * 2
    if len(pixels_u16le) != expected:
        raise ValueError(f"Expected {expected} bytes of 16-bit pixels, got {len(pixels_u16le)}")

    white_level = (1 << bits) - 1
    # Panasonic DC-S5M2 / Sony IMX410 dual-illuminant XYZ->Camera RGB matrices (StdA & D65)
    cm1_stda = [
        (8242, 10000), (-2698, 10000), (-823, 10000),
        (-4531, 10000), (12485, 10000), (2294, 10000),
        (-982, 10000), (2058, 10000), (6182, 10000),
    ]
    cm2_d65 = [
        (7362, 10000), (-2125, 10000), (-674, 10000),
        (-4328, 10000), (12286, 10000), (2298, 10000),
        (-864, 10000), (1894, 10000), (6512, 10000),
    ]
    make_bytes = b"Panasonic\x00"
    model_bytes = b"DC-S5M2\x00"
    uniq_bytes = b"Panasonic DC-S5M2\x00"
    soft_bytes = b"Lightbulb Studio CinemaDNG\x00\x00"

    n_entries = 32
    ifd_off = 8
    entries: List[Tuple[int, int, int, bytes]] = []
    extra = bytearray()
    extra_base = ifd_off + 2 + n_entries * 12 + 4

    def add_extra(blob: bytes) -> int:
        pos = extra_base + len(extra)
        extra.extend(blob)
        if len(extra) & 1:
            extra.append(0)
        return pos

    def put_inline(tag: int, typ: int, cnt: int, val_bytes: bytes) -> None:
        assert len(val_bytes) <= 4
        entries.append((tag, typ, cnt, val_bytes.ljust(4, b"\x00")))

    def put_ref(tag: int, typ: int, cnt: int, blob: bytes) -> None:
        off = add_extra(blob)
        entries.append((tag, typ, cnt, struct.pack("<I", off)))

    # TIFF/CinemaDNG tags MUST be sorted strictly ascending by tag ID!
    put_inline(254, 4, 1, struct.pack("<I", 0))                    # NewSubfileType = full-res RAW
    put_inline(256, 4, 1, struct.pack("<I", width))                # ImageWidth
    put_inline(257, 4, 1, struct.pack("<I", height))               # ImageLength
    put_inline(258, 3, 1, struct.pack("<H", 16))                   # BitsPerSample = 16
    put_inline(259, 3, 1, struct.pack("<H", 1))                    # Compression = Uncompressed
    put_inline(262, 3, 1, struct.pack("<H", 32803))                # PhotometricInterpretation = CFA
    put_ref(271, 2, len(make_bytes), make_bytes)                   # Make
    put_ref(272, 2, len(model_bytes), model_bytes)                 # Model
    strip_idx = len(entries)
    put_inline(273, 4, 1, b"\x00\x00\x00\x00")                     # StripOffsets (patched below)
    put_inline(274, 3, 1, struct.pack("<H", 1))                    # Orientation = TopLeft
    put_inline(277, 3, 1, struct.pack("<H", 1))                    # SamplesPerPixel = 1
    put_inline(278, 4, 1, struct.pack("<I", height))               # RowsPerStrip
    put_inline(279, 4, 1, struct.pack("<I", expected))             # StripByteCounts
    put_ref(305, 2, len(soft_bytes), soft_bytes)                   # Software
    put_inline(33421, 3, 2, struct.pack("<HH", 2, 2))              # CFARepeatPatternDim = 2x2
    put_inline(33422, 1, 4, cfa_pattern)                           # CFAPattern = RGGB
    put_inline(50706, 1, 4, bytes([1, 4, 0, 0]))                   # DNGVersion = 1.4.0.0
    put_inline(50707, 1, 4, bytes([1, 4, 0, 0]))                   # DNGBackwardVersion = 1.4.0.0
    put_ref(50708, 2, len(uniq_bytes), uniq_bytes)                 # UniqueCameraModel
    put_inline(50710, 1, 3, bytes([0, 1, 2]))                      # CFAPlaneColor = RGB
    put_inline(50711, 3, 1, struct.pack("<H", 1))                  # CFALayout = Rectangular
    put_inline(50713, 3, 2, struct.pack("<HH", 2, 2))              # BlackLevelRepeatDim = 2x2
    put_ref(50714, 4, 4, struct.pack("<4I", black_level, black_level, black_level, black_level))  # BlackLevel
    put_inline(50717, 4, 1, struct.pack("<I", white_level))        # WhiteLevel
    put_ref(50719, 4, 2, struct.pack("<2I", 0, 0))                 # DefaultCropOrigin
    put_ref(50720, 4, 2, struct.pack("<2I", width, height))        # DefaultCropSize
    put_ref(50721, 10, 9, b"".join(struct.pack("<ii", n, d) for n, d in cm1_stda))  # ColorMatrix1 (StdA)
    put_ref(50722, 10, 9, b"".join(struct.pack("<ii", n, d) for n, d in cm2_d65))   # ColorMatrix2 (D65)
    put_ref(50728, 5, 3, struct.pack("<IIIIII", 5000, 10000, 10000, 10000, 6200, 10000))  # AsShotNeutral
    put_ref(50730, 10, 1, struct.pack("<ii", 0, 100))              # BaselineExposure = 0.0 EV
    put_inline(50778, 3, 1, struct.pack("<H", 17))                 # CalibrationIlluminant1 = StdA
    put_inline(50779, 3, 1, struct.pack("<H", 21))                 # CalibrationIlluminant2 = D65
    # ActiveArea (50829) & CinemaDNG FrameRate (51044)
    # Append 2 more tags -> total 34 entries (recompute extra_base cleanly below!)
    put_ref(50829, 4, 4, struct.pack("<4I", 0, 0, height, width))  # ActiveArea [T, L, B, R]
    put_ref(51044, 10, 1, struct.pack("<ii", int(frame_rate[0]), int(frame_rate[1])))  # CinemaDNG FrameRate

    assert len(entries) == 34
    # Patch all reference offsets since n_entries was 32 vs 34 (adjust cleanly by building with exact 34!)
    delta = (len(entries) - n_entries) * 12
    fixed_entries = []
    for tag, typ, cnt, val in entries:
        # Reference entries are those whose total byte size > 4
        type_sz = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 10: 8}[typ]
        if cnt * type_sz > 4:
            off = struct.unpack("<I", val)[0] + delta
            fixed_entries.append((tag, typ, cnt, struct.pack("<I", off)))
        else:
            fixed_entries.append((tag, typ, cnt, val))
    pixel_off = extra_base + delta + len(extra)
    fixed_entries[strip_idx] = (273, 4, 1, struct.pack("<I", pixel_off))

    out = bytearray(struct.pack("<2sHI", b"II", 42, ifd_off))
    out.extend(struct.pack("<H", len(fixed_entries)))
    for tag, typ, cnt, val in fixed_entries:
        out.extend(struct.pack("<HHII", tag, typ, cnt, struct.unpack("<I", val)[0]))
    out.extend(struct.pack("<I", 0))  # next IFD = 0
    out.extend(extra)
    out.extend(pixels_u16le)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(out))


class _MockRawBus(ml._MockBus):
    def __init__(self) -> None:
        super().__init__()
        # Simulate live 3K Open Gate 12-bit 2x2 (drv=0x07, 3032x2012) writing to 0x1A0000000!
        self.mem[ml.IMX410_ACTIVE_PTR_VA] = 0x1EAD9DB0
        self.mem[ml.IMX410_ACTIVE_PTR_VA + 4] = 1
        self.mem[0x16100010] = 0x01000001  # SRO0_TOP.SROTOPCTL1 lo (in=1, p2m0_tap=1)
        self.mem[0x16100014] = 0x00000001  # SRO0_TOP.SROTOPCTL1 hi (inline_out=1)
        self.mem[0x16103C00] = 1           # SRO0_P2M0.P2MTRG
        self.mem[0x16103C08] = 0x00000120  # SRO0_P2M0.P2MCTL
        self.mem[0x16103C58] = 2012        # SRO0_P2M0.PTRMVW
        self.mem[0x16103C5C] = 3032        # SRO0_P2M0.PTRMHW
        self.mem[0x16103E00] = 1           # SRO0_PWCH0.PWCHTRG
        self.mem[0x16103E04] = 1           # SRO0_PWCH0.PWCHPAEN
        self.mem[0x16103E08] = 1           # SRO0_PWCH0.PWS
        self.mem[0x16103E10] = 0x00000021
        self.mem[0x16103E14] = 0x07DC0001
        self.mem[0x16103E18] = 0x00000031
        self.mem[0x16103E40] = 0xA0000000
        self.mem[0x16103E44] = 0x00000001
        self.mem[0x16103E48] = 0xA1000000
        self.mem[0x16103E4C] = 0x00000001
        self.mem[0x16103E80] = 3032 * 3 // 2  # 4548 bytes/line (12-bit packed!)
        self.mem[0x16103E88] = 0x00000001  # SRO0_PWCH0.PWBANKMONI
        self.mem[0x16220A90] = 0xA0000000
        self.mem[0x16220A94] = 0x00000001
        self.mem[0x117D18BC0] = 0xA0000000
        self.mem[0x117D18BC4] = 0x00000001

    def read_bytes(self, va: int, length: int) -> bytes:
        # Return deterministic smooth synthetic 12-bit packed gradient for offline DNG tests
        return bytes((i * 13) & 0xFF for i in range(length))


def _open_raw_bus(mock: bool, pace_ms: float):
    return _MockRawBus() if mock else ml._LiveBus(pace_ms=pace_ms)


def decode_srotop_ctl1(ctl1: int) -> str:
    """Decode verified IM_PRO_SROTOP_Ctrl (0x11DAACDC0) bitfields."""
    return (
        f"in={ctl1 & 1} mode={(ctl1 >> 4) & 1} muxA={(ctl1 >> 12) & 3} "
        f"muxB={(ctl1 >> 20) & 3} p2m0={(ctl1 >> 24) & 1} "
        f"p2m1={(ctl1 >> 28) & 1} out={(ctl1 >> 32) & 1}"
    )


def parse_rawprobe_text(text: str) -> Dict[str, Any]:
    """Parse on-camera Lightbulb OS \\DATA\\RAWPROBE.TXT (schema rawprobe-v1)."""
    meta: Dict[str, str] = {}
    tops: Dict[str, Dict[str, str]] = {}
    p2ms: List[Dict[str, str]] = []
    pwchs: List[Dict[str, str]] = []

    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        if "=" in line and " " not in line.split("=", 1)[0]:
            k, v = line.split("=", 1)
            meta[k.strip()] = v.strip()
            continue
        parts = line.split()
        if len(parts) < 2:
            continue
        kind, name = parts[0], parts[1]
        kv: Dict[str, str] = {"name": name}
        for tok in parts[2:]:
            if "=" in tok:
                tk, tv = tok.split("=", 1)
                kv[tk] = tv
        if kind == "TOP":
            tops[name] = kv
        elif kind == "P2M":
            p2ms.append(kv)
        elif kind == "PWCH":
            pwchs.append(kv)

    sensor_ptr = int(meta.get("SENSOR_PTR", "0"), 0)
    drv_id, sensor_desc = ml.IMX410_PTR_TO_INFO.get(sensor_ptr, (-1, f"unknown @0x{sensor_ptr:09x}"))
    geom = DRV_RAW_GEOM.get(drv_id, (3032, 2012, 12))
    active_pwch = [c for c in pwchs if c.get("act") == "1"]
    return {
        "schema": meta.get("SCHEMA", "unknown"),
        "fw_id": meta.get("FW_ID", "unknown"),
        "sensor_ptr": sensor_ptr,
        "drv_id": drv_id,
        "sensor_desc": sensor_desc,
        "width": geom[0],
        "height": geom[1],
        "bits": geom[2],
        "b2r0_mmio": int(meta.get("B2R_PIPE0_MMIO", "0"), 0),
        "b2r1_mmio": int(meta.get("B2R_PIPE1_MMIO", "0"), 0),
        "tops": tops,
        "p2ms": p2ms,
        "pwchs": pwchs,
        "active_pwch": active_pwch,
    }


def cmd_parse_probe(args: argparse.Namespace) -> int:
    text = Path(args.file).read_text(errors="replace")
    parsed = parse_rawprobe_text(text)
    w, h, bits = parsed["width"], parsed["height"], parsed["bits"]
    mb_frame = (w * h * 12 / 8) / 1e6
    print(f"=== Parsed On-Camera RAWPROBE ({parsed['schema']}, {parsed['fw_id']}) ===")
    print(f"  Active Sensor: drv=0x{parsed['drv_id']:02x} ({parsed['sensor_desc']}) [ptr=0x{parsed['sensor_ptr']:09x}]")
    print(f"  RAW Geometry:  {w}x{h} @ {bits}-bit -> {mb_frame:.2f} MB/frame ({mb_frame * 24:.1f} MB/s @ 24p)")
    b2r0_va, b2r0_warn = normalize_ddr_va(parsed["b2r0_mmio"])
    print(f"  B2R_PIPE0:     0x{parsed['b2r0_mmio']:09x} (VA=0x{b2r0_va:09x}){' [' + b2r0_warn + ']' if b2r0_warn else ''}")
    if "SENTOP" in parsed["tops"]:
        st = parsed["tops"]["SENTOP"]
        print(f"  SENTOP:        clkstp={st.get('clkstp')} macro1={st.get('macro1')} ctl1_0={st.get('ctl1_0')} chout={st.get('chout')}")
    for u in range(3):
        k = f"SRO{u}_TOP"
        if k in parsed["tops"]:
            st = parsed["tops"][k]
            c1 = int(st.get("ctl1", "0"), 0)
            print(f"  {k:10s}:    clkstp={st.get('clkstp')} ctl1=0x{c1:016x} ({decode_srotop_ctl1(c1)}) chout={st.get('chout')}")
    print(f"  Active PWCH ({len(parsed['active_pwch'])}):")
    for ch in parsed["active_pwch"]:
        print(
            f"    [ACTIVE] {ch['name']:10s} trg={ch.get('trg')} paen={ch.get('paen')} "
            f"lsize={ch.get('lsize')}B dw={ch.get('dw')} bmoni={ch.get('bmoni')} "
            f"sa0={ch.get('sa0')} sa1={ch.get('sa1')}"
        )
    if not parsed["active_pwch"]:
        print("  VERDICT: All SEN/SRO/B2B PWCH channels were idle during this probe (inline pipeline).")
        print("           Compare against a RAWPROBE taken right after a RAW still/SH30 burst to see live routing bits.")
    else:
        first = parsed["active_pwch"][0]
        print(f"  VERDICT: Live Bayer DMA detected on {first['name']} (sa0={first.get('sa0')}, stride={first.get('lsize')}B)!")
    return 0


def cmd_unpack_raw(args: argparse.Namespace) -> int:
    raw = Path(args.file).read_bytes()
    w, h = args.width, args.height
    stride = args.stride if args.stride > 0 else ((w * 3) // 2 if args.packing == "12p" else w * 2)
    need = stride * h
    if len(raw) < need:
        print(f"ERROR: {args.file} is {len(raw)} bytes, need at least {need} bytes ({w}x{h}, stride={stride}B).")
        return 1
    if args.packing == "12p":
        pixels = unpack_bayer_12le_packed(raw, w, h, stride)
    else:
        pixels = b"".join(raw[y * stride:y * stride + w * 2] for y in range(h))
    cfa = CFA_PATTERNS[args.cfa.upper()]
    out_path = Path(args.out)
    write_dng_16bit(out_path, pixels, w, h, bits=args.bits, cfa_pattern=cfa, black_level=args.black)
    print(f"Unpacked {args.file} ({w}x{h}, {args.packing}, stride={stride}B, CFA={args.cfa}) -> {out_path} ({out_path.stat().st_size / 1024:.1f} KiB)")
    return 0


def cmd_probe(args: argparse.Namespace) -> int:
    bus = _open_raw_bus(args.mock, args.pace)
    try:
        info = probe_bayer_dma(bus)
        print("=== S5 II Internal Bayer RAW Hardware DMA Probe (READ-ONLY) ===")
        print(f"  Active Sensor: drv=0x{info['drv_id']:02x} ({info['sensor_desc']})")
        print(f"  RAW Geometry:  {info['width']}x{info['height']} @ {info['bits']}-bit")
        print(f"  12b Packed:    {info['raw12_mb_per_frame']:.2f} MB/frame -> {info['raw12_mbps_24p']:.1f} MB/s @ 24p")
        st = info["sentop"]
        print(f"  SENTOP @0x{st['base']:08x}: clkstp=0x{st['clkstp']:016x} macro1=0x{st['macroen1']:016x} ctl1_0=0x{st['ctl1_0']:016x} chout=0x{st['chout']:08x}")
        for u in info["sro_top"]:
            print(f"  {u['name']:10s} @0x{u['base']:08x}: clkstp=0x{u['clkstp']:08x} ctl1=0x{u['ctl1']:016x} ({decode_srotop_ctl1(u['ctl1'])})")
        print("  SEN_P2M0..1 (0x16006800..0x16006900):")
        for p in info["sen_p2m"]:
            print(
                f"    {p['name']:10s} @0x{p['base']:08x}: "
                f"trg={p['trg']} paen={p['paen']} ctl=0x{p['ctl']:04x} size={p['hsize']}x{p['vsize']}"
            )
        print("  SEN_PWCH0..7 Bayer Write Channels (0x16007000..0x16007700):")
        for ch in info["sen_pwch"]:
            tag = "ACTIVE" if ch["active"] else "idle  "
            print(
                f"    [{tag}] {ch['name']:10s} @0x{ch['base']:08x}: "
                f"trg={ch['pwtrg']} paen={ch['paen']} lsize={ch['stride_bytes']}B "
                f"dw={ch['pwdw']} bmoni=0x{ch['bmoni']:x} iflg=0x{ch['intflg']:x} sa0=0x{ch['pwsaa0']:09x}"
            )
        print("  SRO_P2M & SRO_PWCH Bayer Write Channels (0x16103C00..0x16113F00):")
        for p in info["sro_p2m"]:
            if p["trg"] or p["hsize"] or p["vsize"]:
                print(f"    {p['name']:10s} @0x{p['base']:08x}: trg={p['trg']} ctl=0x{p['ctl']:04x} size={p['hsize']}x{p['vsize']}")
        for ch in info["pwch"]:
            tag = "ACTIVE" if ch["active"] else "idle  "
            addrs = ", ".join(f"0x{a:09x}" for a in ch["pwsa"] if a)
            print(
                f"    [{tag}] {ch['name']:10s} @0x{ch['base']:08x}: "
                f"trg={ch['pwtrg']} paen={ch['paen']} ctl=0x{ch['pwctl']:03x} bank=0x{ch['pwbank']:03x} "
                f"bmoni=0x{ch['bmoni']:x} stride={ch['stride_bytes']}B addrs=[{addrs}]"
            )
        print("  B2B_PWCH Bayer Write Channels (0x16202A00..0x16212B00):")
        for ch in info["b2b_pwch"]:
            tag = "ACTIVE" if ch["active"] else "idle  "
            print(
                f"    [{tag}] {ch['name']:10s} @0x{ch['base']:08x}: "
                f"trg={ch['pwtrg']} paen={ch['paen']} lsize={ch['stride_bytes']}B sa0=0x{ch['pwsaa0']:09x}"
            )
        print("  B2R Bayer-to-RGB Input Channels (0x16220A90 / 0x16221A90):")
        for b in info["b2r"]:
            note = f"  [{b['warning']}]" if b["warning"] else f"  (VA=0x{b['va_cached']:09x})"
            print(f"    {b['name']:9s}: MMIO=0x{b['mmio_addr']:09x}  BSS@0x{b['bss_va']:09x}=0x{b['bss_addr']:09x}{note}")
        if (
            not any(ch["active"] for ch in info["sen_pwch"])
            and not any(ch["active"] for ch in info["pwch"])
            and not any(ch["active"] for ch in info["b2b_pwch"])
        ):
            print("  NOTE: All SEN/SRO/B2B PWCH write channels are idle (video live view runs inline).")
            print("        Run Workbench -> 4:RAW LAB -> RAW HW Probe on camera, or take 1 RAW still/SH30 burst.")
        return 0
    finally:
        bus.close()


def cmd_grab(args: argparse.Namespace) -> int:
    bus = _open_raw_bus(args.mock, args.pace)
    try:
        info = probe_bayer_dma(bus)
        addr = int(args.addr, 16) if args.addr else 0
        stride = args.stride
        if addr == 0:
            for ch in info["pwch"]:
                if ch["active"] and ch["pwsa"][0]:
                    addr = ch["pwsa"][0]
                    if stride <= 0:
                        stride = ch["stride_bytes"]
                    break
        if addr == 0:
            for ch in info["sen_pwch"]:
                if ch["active"] and ch["pwsaa0"]:
                    addr = ch["pwsaa0"]
                    if stride <= 0:
                        stride = ch["stride_bytes"]
                    break
        if addr == 0:
            for ch in info["b2b_pwch"]:
                if ch["active"] and ch["pwsaa0"]:
                    addr = ch["pwsaa0"]
                    if stride <= 0:
                        stride = ch["stride_bytes"]
                    break
        if addr == 0:
            for b in info["b2r"]:
                if b["mmio_addr"] and (not b["warning"] or args.force):
                    addr = b["mmio_addr"]
                    break
        if addr == 0:
            print("ERROR: No live Bayer DDR buffer detected in SEN_PWCH, SRO_PWCH, B2B_PWCH, or B2R.")
            print("  Video live view runs inline (SEN->SRO->B2B->B2R) without writing Bayer frames to DDR.")
            print("  Take 1 RAW still (or SH30 burst) and run `raw_lab.py probe`, or pass --addr 0x... explicitly.")
            return 1

        va, warn = normalize_ddr_va(addr)
        if warn and not args.force:
            print(f"REFUSING to grab 0x{addr:09x}: {warn}")
            print("  Pass --force to override, or --addr 0x1... with a verified Bayer DDR buffer.")
            return 1

        w = args.width if args.width > 0 else info["width"]
        h = args.rows if args.rows > 0 else min(64, info["height"])
        if stride <= 0:
            stride = (w * 3) // 2 if args.packing == "12p" else w * 2
        total_bytes = stride * h
        print(f"Grabbing {w}x{h} ({args.packing}, stride={stride}B, {total_bytes/1024:.1f} KiB) from VA 0x{va:09x} (raw=0x{addr:09x})...")
        raw = bytearray()
        chunk = 1024
        for off in range(0, total_bytes, chunk):
            n = min(chunk, total_bytes - off)
            raw.extend(bus.read_bytes(va + off, n))
        if args.packing == "12p":
            pixels = unpack_bayer_12le_packed(bytes(raw), w, h, stride)
        else:
            # 16-bit LE per pixel
            pixels = b"".join(bytes(raw[y * stride:y * stride + w * 2]) for y in range(h))
        out_path = Path(args.out)
        write_dng_16bit(out_path, pixels, w, h, bits=info["bits"])
        print(f"Wrote valid DNG 1.4 file: {out_path} ({out_path.stat().st_size / 1024:.1f} KiB)")
        return 0
    finally:
        bus.close()


def cmd_unpack_clip(args: argparse.Namespace) -> int:
    clip_path = Path(args.file)
    parsed = parse_s5rv_clip(clip_path.read_bytes())
    w, h = parsed["width"], parsed["height"]
    cfa_bytes = CFA_PATTERNS[parsed["cfa"]]
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    frames = parsed["frames"]
    if args.max_frames > 0:
        frames = frames[:args.max_frames]

    fps = 0.0
    if len(frames) >= 2 and frames[-1]["ticks"] > frames[0]["ticks"]:
        dt = (frames[-1]["ticks"] - frames[0]["ticks"]) / float(parsed["cntvct_hz"] or 24000000)
        if dt > 0:
            fps = (len(frames) - 1) / dt

    fps_rat = snap_cinema_fps(fps)
    stem = clip_path.stem

    print(f"=== Unpacking S5RV Clip: {clip_path.name} ===")
    print(f"  Geometry: {w}x{h} | Codec: {parsed['codec']} | CFA: {parsed['cfa']} | Black: {parsed['black_level']}")
    print(f"  Frames:   {len(frames)} (total={len(parsed['frames'])}, fps={fps:.2f} -> DNG {fps_rat[0]}/{fps_rat[1]}, footer={'OK' if parsed['end_footer'] else 'MISSING/RECOVERED'})")

    manifest_frames = []
    for fr in frames:
        pix16 = decode_s5rv_payload(frame_codec(parsed, fr["flags"]), fr["payload"], w, h, parsed["file_flags"])
        dng_path = out_dir / f"{stem}_{fr['seq']:06d}.dng"
        write_dng_16bit(
            dng_path, pix16, w, h, bits=16, cfa_pattern=cfa_bytes,
            black_level=parsed["black_level"], frame_rate=fps_rat,
        )
        manifest_frames.append({
            "seq": fr["seq"],
            "ticks": fr["ticks"],
            "payload_bytes": fr["payload_bytes"],
            "encode_us": fr["encode_us"],
            "file": dng_path.name,
        })

    manifest = {
        "source": str(clip_path),
        "width": w,
        "height": h,
        "bits_out": 16,
        "black_level": parsed["black_level"],
        "cfa": parsed["cfa"],
        "codec": parsed["codec"],
        "fps_measured": round(fps, 3),
        "frame_count": len(manifest_frames),
        "truncated": parsed["truncated"],
        "frames": manifest_frames,
    }
    (out_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"  Wrote {len(manifest_frames)} CinemaDNG 1.4 frames + manifest.json -> {out_dir}")
    return 0


def cmd_plan(_args: argparse.Namespace) -> int:
    print("=== S5 II Direct Internal Bayer RAW Video Roadmap (100% Volatile RAM) ===")
    print("  Gate G1 [READY NOW]:  Workbench -> 4:RAW LAB -> RAW HW Probe (\\DATA\\RAWPROBE.TXT)")
    print("     - Captures live IMX410, SENTOP, SRO0..2_TOP, B2B0..2_TOP, all P2M/PWCH & B2R.")
    print("     - Parse on PC with `raw_lab.py parse-probe RAWPROBE.TXT`.")
    print("  Gate G3 [READY NOW]:  Workbench -> 4:RAW LAB -> SD Write Benchmark (\\DATA\\SDBENCH.TXT)")
    print("     - Measures sustained 24 MHz DFS write MB/s & worst chunk stall on your SD card.")
    print("  Gate G2 [NEXT]:       1-Frame Bayer Tap -> DDR -> \\DATA\\RAWTEST.BIN -> `raw_lab.py unpack-raw`")
    print("  Milestone 2 [TARGET]: 2K Open Gate 24p Internal RAW (drv=0x04, 2020x1352 12-bit)")
    print("     - 4.10 MB/frame * 24 fps = 98.3 MB/s raw (~55 MB/s with 2:1 NRF2 codec).")
    print("  Milestone 3 [GOAL]:   3K Open Gate 24p Internal RAW (drv=0x07, 3032x2012 12-bit)")
    print("     - 9.15 MB/frame * 24 fps = 219.6 MB/s raw (~115 MB/s with 2:1 NRF2 codec).")
    return 0


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="S5 II Direct Internal Bayer RAW Lab (Read-Only Probe, Parser & DNG Converter)")
    ap.add_argument("--mock", action="store_true", help="Run against synthetic in-memory mock camera")
    ap.add_argument("--pace", type=float, default=2.0, help="USB pacing in ms (default: 2.0)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("probe", help="Read live SENTOP/SROTOP/B2BTOP, P2M/PWCH & B2R Bayer RAW DMA registers")
    p_grab = sub.add_parser("grab", help="Grab live Bayer strip/frame from DDR into a valid .DNG file")
    p_grab.add_argument("--out", required=True, help="Output .dng path")
    p_grab.add_argument("--addr", default="", help="Override hex DDR address (auto-detected from PWCH/B2R if omitted)")
    p_grab.add_argument("--width", type=int, default=0, help="Override width in pixels")
    p_grab.add_argument("--rows", type=int, default=64, help="Number of rows to grab (default 64 for fast USB verify)")
    p_grab.add_argument("--stride", type=int, default=0, help="Override line stride in bytes")
    p_grab.add_argument("--packing", choices=["12p", "16le"], default="12p", help="Bayer packing (default: 12p packed)")
    p_grab.add_argument("--force", action="store_true", help="Allow grabbing even if address looks like B2R init placeholder")
    p_parse = sub.add_parser("parse-probe", help="Parse an on-camera Lightbulb OS \\DATA\\RAWPROBE.TXT dump")
    p_parse.add_argument("file", help="Path to RAWPROBE.TXT")
    p_unpack = sub.add_parser("unpack-raw", help="Convert a raw DDR/SD Bayer binary dump directly to Adobe DNG 1.4")
    p_unpack.add_argument("file", help="Path to raw Bayer .bin file")
    p_unpack.add_argument("--width", type=int, required=True, help="Image width in pixels")
    p_unpack.add_argument("--height", type=int, required=True, help="Image height in lines")
    p_unpack.add_argument("--stride", type=int, default=0, help="Line stride in bytes (0 = tightly packed)")
    p_unpack.add_argument("--packing", choices=["12p", "16le"], default="12p", help="Bayer packing (default: 12p)")
    p_unpack.add_argument("--bits", type=int, default=12, help="Bit depth for DNG WhiteLevel (default: 12)")
    p_unpack.add_argument("--cfa", choices=["RGGB", "GRBG", "GBRG", "BGGR"], default="RGGB", help="CFA Bayer phase")
    p_unpack.add_argument("--black", type=int, default=256, help="DNG BlackLevel (default: 256)")
    p_unpack.add_argument("--out", required=True, help="Output .dng path")
    p_clip = sub.add_parser("unpack-clip", help="Decode an S5RV v1 multi-frame RAW clip (.BIN) to CinemaDNG 1.4 sequence")
    p_clip.add_argument("file", help="Path to \\DATA\\RAWnnn.BIN clip")
    p_clip.add_argument("--out-dir", required=True, help="Output directory for frame_XXXXXX.dng + manifest.json")
    p_clip.add_argument("--max-frames", type=int, default=0, help="Optional limit on number of frames to extract (0=all)")
    sub.add_parser("plan", help="Print the Direct Internal Bayer RAW roadmap & hardware gates")

    args = ap.parse_args(argv)
    return {
        "probe": cmd_probe,
        "grab": cmd_grab,
        "parse-probe": cmd_parse_probe,
        "unpack-raw": cmd_unpack_raw,
        "unpack-clip": cmd_unpack_clip,
        "plan": cmd_plan,
    }[args.cmd](args)


if __name__ == "__main__":
    raise SystemExit(main())

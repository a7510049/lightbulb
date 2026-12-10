# Lumix S5 II (MC8223 FW 3.7) — Direct Internal Bayer RAW (`IO_PRO` SEN / SRO / B2B / B2R) Hardware Map

Every address and register offset below is verified directly against FW 3.7 `rtdump.elf` via Panasonic's embedded `dump_SEN_*`, `dump_SRO_*`, `dump_B2B_*`, `IM_PRO_*`, and `IM_B2R_*` routines.

> **Priority:** Direct Internal Bayer RAW (`SEN`/`SRO`/`B2B` → `P2M`/`PWCH` → DDR → SD) is the active RAW track. ProRes RAW (`0x0158`) is deprioritized.

---

## 1. Verified `IO_PRO` MMIO Base Map

| Block | Base Address | Unit / Channel Stride | Firmware Verification Anchor |
|---|---|---|---|
| **`SEN.SENTOP`** | `0x16000000` | single unit | `dump_SEN_SENTOP` (`0x11D923314`), `IM_PRO_SENTOP_Ctrl` (`0x11DAA7888`) |
| **`SEN.P2M[0..7]`** | `0x16006800` | `+ ch * 0x100` | `dump_SEN_P2M0` (`0x11D926500`), `IM_PRO_SEN_P2M_Ctrl` (`0x11DAAB930`) |
| **`SEN.PWCH[0..7]`** | `0x16007000` | `+ ch * 0x100` | `dump_SEN_PWCH0` (`0x11D92A400`), `IM_PRO_SEN_PWCH_Ctrl` (`0x11DAABBA0`) |
| **`SEN.PRCH[0..8]`** | `0x1600F500` | `+ ch * 0x100` | `0x11DAAC6C0 -> 0x11DAA5150` |
| **`SRO[0..2].SROTOP`** | `0x16100000` | `+ unit * 0x8000` | `dump_SRO_SROTOP` (`0x11D99DA08`), `IM_PRO_SROTOP_Ctrl` (`0x11DAACDC0`) |
| **`SRO[0..2].P2M[0..1]`** | `0x16103C00` | `+ unit * 0x8000 + ch * 0x100` | `dump_SRO_P2M0` (`0x11D99F450`), `IM_PRO_SRO_P2M_Ctrl` (`0x11DAAF940`) |
| **`SRO[0..2].PWCH[0..1]`** | `0x16103E00` | `+ unit * 0x8000 + ch * 0x100` | `dump_SRO_PWCH0` (`0x11D9A0400`), `IM_PRO_SRO_PWCH_Ctrl` (`0x11DAAFC10`) |
| **`SRO[0..2].PRCH[0..9]`** | `0x16104800` | `+ unit * 0x8000 + ch * 0x100` | `0x11DAB0320` / `0x11DAB0370` |
| **`B2B[0..2].B2BTOP`** | `0x16200000` | `+ unit * 0x8000` | `dump_B2B_B2BTOP` (`0x11D83F788`) |
| **`B2B[0..2].P2M[0..1]`** | `0x16202500` | `+ unit * 0x8000 + ch * 0x100` | `0x11D840C44` (`+0x202500 + unit * 0x8000`) |
| **`B2B[0..2].PWCH[0..1]`** | `0x16202A00` | `+ unit * 0x8000 + ch * 0x100` | `0x11D842928` (`+0x202A00 + unit * 0x8000`) |
| **`B2R.PIPE0` / `PIPE1`** | `0x16220A90` / `0x16221A90` | 64-bit DDR input addr | `IM_B2R_Set_InAddr_Info` (`0x11DA64C18`); `.bss` shadows `0x117D18BC0` / `0x117D18C18` |

> **Fix applied:** `lantern_mem.h` previously held an unverified placeholder `S5II_IMPRO_SROTOP_BASE = 0x16800000UL`. Confirmed live base is **`0x16100000UL`** (`unit 0..2` at `0x16100000`, `0x16108000`, `0x16110000`).

---

## 2. Shared Register Offsets

### `P2M` (`SEN.P2M[0..7]`, `SRO[0..2].P2M[0..1]`, `B2B[0..2].P2M[0..1]`)
Verified in `0x11DAA4B40..0x11DAA4CA0` and `dump_SEN_P2M0` (`0x11D926500`):

| Offset | Register | Notes |
|---|---|---|
| `+0x00` | `P2MTRG` | Trigger (`1` = running, `2` = stop) |
| `+0x04` | `P2MPAEN` | Clock / PA enable |
| `+0x08` | `P2MCTL` | `[0]` dknen, `[5:4]` bit depth, `[10:8]` packing |
| `+0x0C` | `P2MOFS` | Offset |
| `+0x10` | `PBSFT` | Bit shift |
| `+0x14` | `PCLPH` | High clip |
| `+0x18` | `PKNECTL` | Knee control |
| `+0x50` | `PTRMV` | Vertical crop start |
| `+0x54` | `PTRMH` | Horizontal crop start |
| `+0x58` | `PTRMVW` | Vertical active height (lines) |
| `+0x5C` | `PTRMHW` | Horizontal active width (pixels) |
| `+0x60` | `PTRMXVCYC` | Vertical thinning cycle |
| `+0x64` | `PTRMXHCYC` | Horizontal thinning cycle |
| `+0x68` / `+0x70` | `PTRMXVEN` / `PTRMXHEN` | 64-bit thinning bitmasks |
| `+0x78` | `P2MMIR` | Horizontal mirror |

### `PWCH` (`SEN.PWCH[0..7]`, `SRO[0..2].PWCH[0..1]`, `B2B[0..2].PWCH[0..1]`)
Verified in `0x11DAA4EF0..0x11DAA50E0` and `dump_SEN_PWCH0` (`0x11D92A400`):

| Offset | Register | Notes |
|---|---|---|
| `+0x00` | `PWCHTRG` | Trigger (`1` = running, `2` = stop) |
| `+0x04` | `PWCHPAEN` | Clock / PA enable |
| `+0x08` | `PWS` | Mode (`PWMD`) |
| `+0x0C` | `PWAXCTL` | AXI burst / cache attributes |
| `+0x10` | `PWCHCTL` | Channel control |
| `+0x14` | `PWCHSCCTL` | Ring / circular line control |
| `+0x18` | `PWCHABCTL` | Bank ring (`[0]` en, `[5:4]` bank count `0..3` → `1..4` banks) |
| `+0x1C` | `PWCHINTENB` | Interrupt enable (`bit 0` = `PWF`, `bit 4` = `PWEF`, `bit 8` = `PWXF`) |
| `+0x20` | `_PWCHINTFLG` | Interrupt status flags (write-1-to-clear!) |
| `+0x24` | `PWCHBRESP` | AXI write response status |
| `+0x40..+0x58` | `PWSAA[0..3]` | 4 × 64-bit Bank A DDR addresses |
| `+0x60..+0x78` | `PWSAB[0..3]` | 4 × 64-bit Bank B DDR addresses |
| `+0x80` | `PWLSIZE` | Line stride in bytes |
| `+0x84` | `PWDW` | 2-bit data width |
| `+0x88` | `PWBANKMONI` | Active / completed bank monitor |

### `SENTOP` (`0x16000000`) & `SROTOP` (`0x16100000 + u*0x8000`)
- **`SENTOP` (`dump_SEN_SENTOP`):**
  - `+0x00` `SR`, `+0x08` `CLKSTP` (64b), `+0x10` `MACROEN1` (64b), `+0x18` `MACROEN2` (64b)
  - `+0x20/+0x28/+0x30` `SENTOPCTL1[0..2]` (3 × 64b), `+0x40` `SENTOPCTL2` (64b)
  - `+0x1DC` `CHOUTCTL`, `+0x228` `SENTOPCTL3` (64b), `+0x230` `SENTOPCTL1P` (64b), `+0x238` `SENTOPCTL2P` (64b)
- **`SROTOP` (`dump_SRO_SROTOP` & `IM_PRO_SROTOP_Ctrl` at `0x11DAACDC0`):**
  - `+0x00` `SR`, `+0x04` `CLKSTP`
  - `+0x10` `SROTOPCTL1` (64b): `[0]` input sel, `[4]` mode, `[13:12]` mux A, `[21:20]` mux B, `[24]` P2M0 tap, `[28]` P2M1 tap, `[32]` downstream output
  - `+0x18` `SROTOPCTL2` (`[1:0]`, `[9:8]`), `+0x1C` `SRODWCTL`, `+0x50` `CHOUTCTL`, `+0x60` `SROTOPCTL3`, `+0xA0` `CHOUTSTOP`, `+0xA4` `CHOUTMONI`

---

## 3. Live Camera Probe Results (`2026-12-06`, Gate G1 & Gate G3 Baseline)

From on-camera `\DATA\RAWPROBE.TXT` (Movie live view, `drv=0x05` `2020×1352` 2K Open Gate) and `\DATA\SDBENCH.TXT` (V30 SD card):

- **Live Bayer DMA confirmed active in Movie live view on `B2B0_P2M0/1` → `B2B0_PWCH0/1` (`trg=0x3, paen=1`):**
  - `B2B0_P2M0` (`0x16202500`) & `B2B0_P2M1` (`0x16202600`): `size=2008×672` each (`2008×1344` interleaved even/odd rows), `crop=(0,16)`, `P2MCTL=0x300`, `P2MOFS=0x200`.
  - `B2B0_PWCH0` (`sa0=0x00FC00000`) & `B2B0_PWCH1` (`sa0=0x00FC01200`, `+4608 B`): `PWAXCTL=0x203`, `PWCHCTL=0x101`, `PWCHSCCTL=0x00630001` (100-line-pair circular ring in 1 MiB on-chip SRAM), `PWLSIZE=9216`, `PWDW=1`.
  - `B2R_PIPE0` (`0x16220A90 = 0x00FC00000`) reads directly out of that SRAM circular ring (`.bss` shadow `0x117D18BC0` confirms `2008×1344`, `4608 B/row`).
- **Idle parallel tap channels ready with clocks ON:**
  - `SRO0_TOP` (`0x16100000`) has `clkstp=0`, `ctl1=0x100010`, `ctl2=0x300`, `ctl3=1` while **`SRO0_P2M0/1` & `SRO0_PWCH0/1` are idle** (`trg=0x2, paen=0`).
  - `SEN_P2M0..3` & `SEN_PWCH0..3` are also idle and retain Panasonic's last full-res still setup (`3008×2012` + `3016×2012`, `P2MCTL=0x300`, `P2MOFS=0x800`).
- **Gate G3 Baseline (V30 card, 64 KiB `dfs_write` chunks):** `17.6 MB/s` (`32 MiB` in `1,898 ms`, `47–89 ms/MiB`). Upgraded `SDBENCH` to sweep **`64 KiB` / `256 KiB` / `1 MiB` / `4 MiB`** direct `dfs_write()` chunks (`kern_broker_file_write_fd_chunk`).
- **Gate G2 PASSED (`2026-12-06`, First Live Direct Internal Bayer RAW Frame from Movie Pipeline!):**
  - Captured on first attempt via idle **`SRO0_P2M0/1 → SRO0_PWCH0/1`** parallel tap (`B2B0`/`SRO0_TOP`/`SENTOP` completely untouched; zero live-view disruption; registers cleanly restored).
  - Frame telemetry (`\DATA\RAWTEST.TXT`): `SOURCE=SRO0`, `GEOM=2984x1992` (3K Open Gate), `ROW_STRIDE=6656`, `PAIR_LSIZE=13312`, `FRAME_BYTES=13,258,752`, `NON_SENTINEL=11,866,282` (`iflg0=0x1, iflg1=0x1, bresp0=0, bresp1=0`, elapsed **`41 ms`**).
  - Pixel format verified: **16-bit LE linear Bayer** (`P2MCTL=0x300`, `P2MOFS=0x200` → black level `512`, range `413..63,853`), CFA phase **`RGGB`** confirmed visually on unpacked DNG 1.4 (`rawtest_3k_og.dng`, `rawtest_preview_rggb.png` — sharp full-color frame with zero tearing or banding).
- **Gate G3 Multi-Chunk DFS Sweep PASSED (`2026-12-06`, V30 SD card, 16 MiB/pass):**
  - `64 KiB` chunks: **`15.5 MB/s`** (`50..90 ms/MiB`)
  - `256 KiB` chunks: **`23.8 MB/s`** (`33..66 ms/MiB`)
  - `1 MiB` chunks: **`25.6 MB/s`** (`26..62 ms/MiB`)
  - **`4 MiB` chunks: `39.6 MB/s`** (`99..110 ms / 4 MiB`, **2.55× faster**, zero stalls — exceeds V30 rating!)
  - Confirms `dfs_write` accepts 4 MiB buffers directly with massive throughput gains.

---

## 4. Direct RAW Video Recorder (`S5RV` v1, V30-Ready, Offline-Verified on Real `RAWTEST.BIN`)

Implemented in `s5ii_os/include/lantern_raw.h`, `s5ii_os/kernel/kern_raw_codec.c`, `s5ii_os/kernel/kern_raw_rec.c`, `s5ii_os/kernel/kern_broker.c` (async 4 MiB OSAL write), `s5ii_os/modules/mod_workbench.c` (`4:RAW LAB`), and `s5ii_os/tools/raw_lab.py` (`unpack-clip`).

- **Expanded DMA Capture Ring (`lantern_mem.h`):** `LANTERN_FRAME_POOL` expanded from `36 MiB` → **`76 MiB`** (`0x1C8D60000..0x1CD960000`, strictly inside proven idle video ring `0x1C27E0000..0x1CDBE0000`, verified by `_Static_assert` + `verify_layout.py`).
  - Partitioned dynamically: `2 × 4 MiB` async ping-pong SD write staging buffers + single-frame encode scratch + `56–64 MiB` contiguous DMA Bayer banks.
- **Pure-Integer ARM64 Codecs (`0` FP/NEON, `0` LSE, `-mstrict-align` safe, C==Python bit-exact verified on real S5 II `RAWTEST.BIN`):**

| Raster (real `RAWTEST.BIN` pixels) | Codec | Frame Size | @ 24p | PSNR vs 12-bit | V30 (`39.6 MB/s`) |
|---|---|---:|---:|---:|---|
| **2K Open Gate (`2008×1344`)** | `LOG8_DPCM` (12→8b PWL) | `1.37 MB` | **`32.9 MB/s`** | `71.2 dB` | **YES (20% headroom)** |
| **2K Open Gate (`2008×1344`)** | `LOG9_DPCM` (1:1 shadows) | `1.68 MB` | `40.4 MB/s` | `76.8 dB` | Tight / 16:9 fits (`33.6 MB/s`) |
| **2K Open Gate (`2008×1344`)** | `LOSSLESS12` (bit-exact) | `2.01 MB` | `48.3 MB/s` | `∞ dB` | Burst / V60 |
| **2K 2.39:1 Scope (`2008×840`)** | `LOSSLESS12` (bit-exact) | `1.27 MB` | **`30.4 MB/s`** | `∞ dB` | **YES (30% headroom)** |
| **2K 2.39:1 Scope (`2008×840`)** | `LOG9_DPCM` (1:1 shadows) | `1.05 MB` | **`25.3 MB/s`** | `76.6 dB` | **YES (56% headroom)** |
| **2K 2.39:1 Scope (`2008×840`)** | `LOG8_DPCM` (12→8b PWL) | `0.86 MB` | **`20.6 MB/s`** | `70.9 dB` | **YES (92% headroom)** |
| **3K Open Gate (`2984×1992`)** | `LOG8_DPCM` / `LOSSLESS12` | `3.01 / 4.35 MB` | `72.2 / 104.4 MB/s` | `69.8 / ∞ dB` | **BURST mode (DDR ring)** |

- **Hardware Packing Probe (`RAWFMT.TXT`) — ALL 4/4 PASSED ON REAL S5 II SILICON (`2026-12-06`):**
  - `CAND 0 16B_BASE` (`P2MCTL=0x300, PBSFT=0, PWDW=1`): `6016 B/row`, `11.98 MB`, `bresp=0`, `29 ms`.
  - `CAND 1 12P_S4_DW1` (`P2MCTL=0x200, PBSFT=4, PWDW=1`): `4480 B/row`, `8.92 MB`, `bresp=0`, `61 ms`.
  - **`CAND 2 12P_S4_DW0` (`P2MCTL=0x200, PBSFT=4, PWDW=0`): `4480 B/row`, `8.92 MB`, `bresp=0`, `39 ms` — PROVEN standard LE 12-bit packed (`byte0=p0[7:0], byte1=p0[11:8]|(p1[3:0]<<4), byte2=p1[11:4]`)!** Unpacked `\DATA\RAW12P.BIN` verified clean full-color 12-bit Bayer frame with zero artifacts. Integrated as `S5RV_CODEC_HW12P` (0 ms CPU packing, 7× 3K OG or 15× 2K OG frames in DDR burst).
  - `CAND 3 8B_S8_DW0` (`P2MCTL=0x000, PBSFT=8, PWDW=0`): `3008 B/row`, `5.99 MB`, `bresp=0`, `35 ms`.
- **First Real Multi-Frame Direct Internal Bayer RAW Clips (`2026-12-06`, V30 SD card, `2984×1992` 3K Open Gate):**
  - **`RAW001.BIN` (`BURST`, `LOG8_DPCM`):** **5 consecutive 3K OG frames at exact `24.10 FPS`** (`dts = [40, 42, 42, 42] ms`), `DROPPED=0`, `15.75 MB`, `SD_WAIT_MS=89 ms`, `footer=OK`. Unpacked frames show clean motion, natural grain, zero banding/tearing.
  - **`RAW000.BIN` (`STREAM`, `LOG8_DPCM`):** **13 continuous 3K OG frames**, `41.23 MB`, `DROPPED=0`, `SD_WAIT_MS=95 ms`, `footer=OK`, `AVG_ENCODE_US=159,732 µs`.
  - **`RAW002.BIN` (`STREAM`, `LOG8_DPCM`, `2984×1992`):** **92 continuous 3K OG frames (`294.0 MB`, 11.2 s), `DROPPED=0`, `SD_WAIT_MS=365 ms`, `AVG_ENCODE_US=106,590 µs` (8.2 FPS)** — confirmed 100% that V30 SD sustained 294 MB with negligible wait and that scalar CPU encode time at 5.94 MP was the sole FPS limiter.
  - **Lossy High-Compression + Speed Upgrades:** Added **`S5RV_CODEC_LOG7_DPCM` (5:1 Cinema Lossy HQ, 128 levels, `63.9 dB`, `3.31 bpp`)** and **`S5RV_CODEC_LOG6_DPCM` (6:1 Compact Lossy, 64 levels, `57.9 dB`, `2.67 bpp`)**, `uint64_t` 4-pixel aligned loads, branch-free 2-group bitpacking for `k<=4` (`94–98.3%` of blocks!), and `-O3 -mcpu=cortex-a53` on `kern_raw_codec.c`.
- **Dedicated On-Camera `[ RAW VIDEO ]` Home Tab (`modules/mod_raw.c`) + Flicker-Free Live-View Cinema REC HUD:**
  - Elevated all RAW tools to a top-level Home Screen tab (`[ CAMERA & OS ]  [ RAW VIDEO ]  [ DEV TOOLS ]`) with instant `L/R` selection of Mode (`STREAM`/`BURST`), Codec (`LOG7 5:1` default), and Crop (`1080P` / `2.39:1` / `16:9` / `FULL`) + live estimated `MB/s` V30/V60/V90 badge.
  - **Flicker-Free Transparent Live-View REC HUD:** Clears center (`y=44..436`) to `LCOL_TRANSP` (`0xFA`) so live view is unobstructed, draws dark top/bottom cinema HUD bars (`● REC`, timecode, frames, live color-coded `FPS`, `MB/s`, `ENC ms`, `DROP`), and pumps `kern_disp_anti_clear_tick()` every 12 ms inside `sro_wait_pwf()` so Panasonic's ~2 Hz clearer never flickers or erases the HUD.
  - **5-Pass 64 MiB Sustained Endurance SD Benchmark (`SCHEMA=sdbench-v3`):** Adds Pass 5 (`16 × 4 MiB = 64 MiB` nonstop) measuring post-SLC-cache tail speed (`SUSTAINED_TAIL_MBPS`) and worst chunk stall (`SUSTAINED_MAX_MS`) so SLC burst caches cannot inflate the card grade.
- **Dedicated Lightbulb Studio `RAW Video` Tab (`studio/src/ui/tab_raw.cpp`, `raw_dng.cpp`):**
  - Clip browser (auto-scans SD cards + open any `.BIN` on disk), **live OpenGL 2×2 Bayer demosaic player** (Play/Pause at real FPS or 24p, timeline scrub, frame stepping, Exposure EV slider, Daylight/Tungsten/Auto WB, live 64-bin luma histogram + clip %), **frame-interval pacing graph & telemetry inspector**, **64 MiB SD endurance readiness card**, and 1-click **DaVinci Resolve CinemaDNG 1.4 export** with **FPS override (`Auto`, `23.976`, `24`, `25`, `29.97`, `30`)** and **In/Out frame trim**.

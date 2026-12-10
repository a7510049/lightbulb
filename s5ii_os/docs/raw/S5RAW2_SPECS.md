# S5RAW 2: specifications for a professional RAW format tailored to the S5 II

**Date:** 2026-12-07
**Purpose:** collect every number, constraint and requirement needed to design the next RAW format (codec + container + metadata + post workflow) for Lightbulb on the DC-S5M2 (MC8223, FW 3.7). This is a requirements document, not the format itself.

Every fact carries a source tag:

| Tag | Meaning |
|---|---|
| **[M]** | measured on this camera or on its recordings (file named) |
| **[F]** | read from the firmware, register dumps or live register reads (doc named) |
| **[X]** | external: standard, vendor spec or third-party test |
| **[A]** | assumption; must be checked |
| **[?]** | unknown; listed in §13 with a way to measure it |

---

## 1. The numbers that drive the design

| Quantity | Value | Source |
|---|---|---|
| Recordable raster today | 2984×1992 (3K open gate, 5.94 Mpx), crops of it, or 2008×1344 (2K open gate), depending on the stock video mode | [M] RAW022–025, RAWTEST |
| Pixel rate, 3K open gate 23.976p | 142.5 Mpx/s | computed |
| Tap sample format | 16-bit LE, RGGB, black 512, clip ≈ 63995 | [M] RAWTEST, RAW022 |
| Real precision of the tap | all 16 bits carry data (36,317 distinct values in one frame); the low 4 bits are noise | [M] §3.3 |
| Noise at black | σ ≈ 16 (16-bit units) = 1.0 DN in 12-bit units | [M] §3.4 |
| Lossless 12-bit, best realistic coder | 4.2 bpp on a noisy frame → 75 MB/s at 3K OG 24p | [M] §5.1 |
| Noise-matched lossy, step = 1 σ | 2.8 bpp → 51 MB/s at 3K OG 24p | [M] §5.3 |
| Current coder vs a context-adaptive coder | the same LOG8 codes: 3.73 → 2.74 bpp (−27%); on the user's dim clips −26 to −50% | [M] §5.2 |
| Banding cause | LOG7/LOG6 steps are 2–7× the noise σ | [M] §3.5 |
| CPU | 3 × Cortex-A53 for the RTOS (core 3 runs Linux); clock [?] | [F] |
| Current encoder speed | 10.4–11.7 ns/pixel on one core (scalar) | [M] RAW022–025 |
| CPU budget, 3K OG 23.976p | 21.1 ns/px with 3 cores fully used; plan for ≤ 12.6 (60%) | computed |
| Card write, this V30 card | 15.5 / 23.8 / 25.6 / 39.6 MB/s with 64 KiB / 256 KiB / 1 MiB / 4 MiB writes | [M] SDBENCH |
| Stock card budgets | V30 → 200 Mbps (25 MB/s), V60 → 400 Mbps (50 MB/s), V90 → 600 Mbps (75 MB/s) | [F] SD_THROUGHPUT_VERDICT |
| Camera SD ceiling | about 90–110 MB/s | [X] third-party tests |
| USB-C SSD (same chip, S5 IIX) | up to 1.9 Gbps ≈ 238 MB/s; would need our own write path on the S5 II ([USB_SSD_RAW_PIPE.md](USB_SSD_RAW_PIPE.md)) | [X] / [F] |
| Capture buffer | 76 MiB pool (ring + 2 × 4 MiB write staging) | [F] lantern_mem.h |
| Timebase | CNTVCT 24 MHz | [M] S5II_TIMING_AND_PERF |

Bottom line: at 3K open gate 23.976p a V60 card holds noise-matched quality at about 1 σ steps, and a V90 card holds near-lossless. A V30 card holds 3K open gate only at about 3 σ steps, or a 2.39:1 crop at about 1.5 σ. Getting there needs a better entropy coder, and a quantiser built from the measured noise instead of fixed log curves.

---

## 2. Goals and non-goals

### Goals (what "professional" means here)

1. **No dropped frames, ever, in a supported mode.** Rate control lowers quality before it drops a frame. A dropped frame is an error that is reported and recorded in the file.
2. **The noise sets the quality, not the codec.** At the default setting the quantisation error is ≤ 1 σ of the sensor noise at every level, so no banding is visible after a +2 EV push.
3. **Exact, standard delivery.** One click to CinemaDNG that DaVinci Resolve and Premiere open with correct black level, white level, colour, timecode, reel name, frame rate and synced audio.
4. **Crash-safe.** Pulling the card or the battery loses at most the last write unit (≤ 4 MiB). Everything before it is recoverable with no manual steps.
5. **Self-describing.** A file decodes without outside knowledge: the curve, black/white levels, CFA, geometry and colour data are all in the file.
6. **Fast.** Encoding fits the frame period with margin on the camera. Decoding runs faster than real time on a laptop, so Studio plays at full resolution.
7. **Bounded worst case.** Every frame has a known maximum size, and the encoder never writes past it.

### Non-goals

- Inter-frame (temporal) prediction. Sensor noise is independent from frame to frame, so a frame difference has √2 × the noise: no gain at useful quality. It also breaks random access.
- Bit-compatibility with BRAW, ProRes RAW, R3D, N-RAW or other closed formats.
- 4K/6K 1:1 full-resolution RAW to SD (see §4). That is a separate track that needs a different tap and far more bandwidth.

---

## 3. Sensor and image data

### 3.1 Stock sensor modes (live register reads) [F] B21_LIVE_STRIDE1_STRIDE2_RESULTS

| Stock mode | Sensor mode | Sensor active | Binning | Line time (HMAX) | ISP input |
|---|---|---|---|---|---|
| 6K 30p open gate | `mode[1]` | 6064×4040 12-bit | 1×1 | 5200 | 5952×3968 |
| 4K 60p APS-C | `mode[22]` | 4160×2320 12-bit | 1×1 | 2600 | 3984×2240 |
| FHD 60p full frame | `mode[11]` | 3032×1708 12-bit | 2×2 | 2600 | 3000×1684 |
| FHD 120p full frame | `mode[7]` | 2020×1156 12-bit | 3×3 | 1760 | 2000×1124 |
| Live-view standby | `mode[9]` | 2020×1342 | 3×3 | – | – |

The sensor's ADC delivers 12 bits in every video mode found so far [F].

### 3.2 The raw tap [F] DIRECT_RAW_SRO_SEN_MAP

- **Path.** The idle `SRO0_P2M0/1 → SRO0_PWCH0/1` channels are a parallel tap of the live Bayer stream. The stock live view (`B2B0`) is not touched. The tap copies the live `B2B0` geometry (`kern_raw_rec.c: read_live_b2b0_geom`), so the raster depends on the stock video mode the camera is in.
- **Rasters seen:**
  - 2984×1992 (3K open gate). This is about half of the 6K 5952×3968 ISP raster, so it is a 2:1 Bayer-domain scale, not a sensor 2×2 bin [A].
  - 2008×1344 (2K open gate) in other modes.
  - Crops are made in the P2M trim registers (`PTRMV/H`, `PTRMVW/HW`): 2984×1678 (16:9), 2984×1248 (2.39:1), 1920×1080 (centre crop of the 3K raster).
- **Output formats proven on silicon** [M] RAWFMT.TXT:

  | P2MCTL / PBSFT / PWDW | Format | 3K row | Note |
  |---|---|---|---|
  | 0x300 / 0 / 1 | 16-bit LE | 6016 B | used today |
  | 0x200 / 4 / 0 | 12-bit packed LE (2 px in 3 B) | 4480 B | zero CPU cost (`HW12P`) |
  | 0x000 / 8 / 0 | 8-bit (top 8 bits) | 3008 B | too coarse for RAW |

- **Other P2M features:** thinning (`PTRMX*`), mirroring, a knee (`PKNECTL`) and a high clip (`PCLPH`). The knee might give a hardware companding curve: untested [?].
- **Frame cadence.** The recorder measures the rate from two V-blanks. It recorded 22.73, 23.25 and 23.81 Hz in 24p modes [M], so the two-interval method is too coarse. Frame intervals at 1080p were 38–45 ms (median 42 ms) [M] RAW025.

### 3.3 What the 16-bit samples contain [M] rawtest_3k_og.dng (first lossless tap frame, 2026-12-06)

- Range 413…63,853, black 512.
- The low 4 bits are evenly spread over all 16 values: 371–373 k samples each.
- One frame contains 36,317 distinct values.
- Coding all 16 bits losslessly costs 8.06 bpp; the top 12 bits cost 4.12 bpp. The extra 3.94 bpp is almost exactly 4 bits of noise.

**Consequences:**
- The tap is not "12-bit ADC << 4". The ISP has already scaled, offset or filtered the data, which fits a 2:1 Bayer scaler (averaging gives fractional bits).
- Truncating to 12 bits (`>> 4`, what `LOSSLESS12` does today) adds quantisation noise of 16/√12 = 4.6 units against σ ≈ 16 at black, about +4% noise. That is acceptable, but `LOSSLESS12` is lossless only for the 12-bit version.
- Blue noise at black is about 30% lower than R/G (10.9 vs 15.7) [M]. So per-channel gains or filtering happen before the tap [?]. Noise tables must be per channel.

### 3.4 Noise model [M] rawtest_3k_og.dng, ISO unknown

Robust σ from same-colour second differences in low-activity areas, 16-bit units:

| Level (16-bit) | R | G1 | G2 | B |
|---|---:|---:|---:|---:|
| 512–560 (black) | 15.7 | 15.7 | 15.7 | 10.9 |
| 700–800 | 31.5 | 32.1 | 31.5 | 22.4 |
| 1000–1200 | 47.2 | 47.8 | 47.2 | 31.5 |
| 1500–2000 | 66.0 | 67.8 | 68.4 | 50.2 |
| 2000–3000 | 84.1 | 80.5 | 81.7 | 71.4 |
| 4500–7000 | 165 | 158 | 155 | 171 |

Fit for green, low levels: **σ²(x) ≈ 290 + 3.1·(x − 512)** in 16-bit units. In 12-bit DN this is σ² ≈ 1.13 + 0.194·(v − 32), giving:
- σ ≈ 1.1 DN at black;
- σ ≈ 13.7 DN at v = 1000;
- σ ≈ 27.7 DN at clip.

Above about 4,000 (16-bit) the estimate includes scene texture, so it is an upper bound.

**Correction, 2026-12-08 [M] RAWTEST.BIN (16-bit tap, 2984×1992):** the table above is about 2.4× too high. Second differences in low-activity areas still pick up texture. Measured from the full 16-bit tap with flat-patch statistics:

| Level above black (16-bit) | σ R/G | σ B |
|---|---:|---:|
| 0 | ≈ 7 | 5–6 |
| 64–128 | 9–10 | 8–9 |
| 256–512 | 13–17 | 12–15 |
| ≈ 1024 | 26–38 | 26–30 |

**Noise model v3** (used by the codec since 2026-12-08): **σ² = 36 + 0.45·(v − 512)** in 16-bit units, the lower edge of the per-channel fits (36…49 + 0.45…0.55·x). In 12-bit DN that is σ ≈ 0.38 DN at black: the 12-bit linear cut (step 16) is already 2.3σ there, and the 10-bit cut (step 64) 4–9σ. That is why LOSSLESS10 bands in the shadows and why v2 STD/CMP/V30 (labelled 1.0/1.5/2.0σ) were really about 2.5–3.5σ / 3–6σ / 4–8σ.

**ISO noise models** [M] (2026-12-08, white walls and lens-cap clips at ISO 640 and 4000, temporal noise from frame pairs with each 8×8 block's mean change removed):

| Clip | ISO | Shot noise slope B (σ²/(v − 512)) | Dark σ |
|---|---|---|---|
| RAW132 (cinemascope wall) | 640 | 0.155 | |
| RAW127 (open gate) | 640 | 0.14–0.15 | |
| RAW126 (open gate wall) | 4000 | 0.98 | |
| RAW133 (cinemascope wall) | 4000 | 1.03 | |
| RAW124/125/130/131 (cap) | both | | 4.2–5.2 |

B follows the ISO over both native gain stages: **B ≈ ISO / 4000**. Recordings since then use **σ² = 25 + (ISO / 4000)·(v − 512)** with the ISO set in Lightbulb's RAW module (flag `NOISE_ISO`, §6.3.1). Model v3 (B = 0.45) matches about ISO 1800: at ISO 640 its steps were about 1.7× the intended k (k 1.25 behaved like 2.1σ), at ISO 4000 about 0.67× (bits spent on noise). Moving scenes cannot be measured this way, so the ISO cannot be read back from ordinary footage.

**Reading the camera's ISO** [M] (FW 3.7, Workbench memory snapshots at ISO 640 / 800 / 1000 / 4000 / 640, `tools/memsnap_diff.py`): 23 fixed bss words and 2 heap words hold the ISO as a plain number. The recorder reads the exposure state at **0x1_15CA_5EAC** and **0x1_15CA_5EB0** (the ISO twice), **0x1_15CA_B704** (again) and **0x1_15CA_5EC0** (its 1/6-stop index from ISO 40: 24 / 26 / 28 / 40), and trusts the ISO only when all four agree on a 1/3-stop value (`kern_inst_camera_iso`); otherwise the clip gets noise model v3. Next to 0x1_15CA_B704, 0x1_15CA_B6F0 bits 16–31 hold the gain above ISO 640 in stops × 256 (0 / 0x55 / 0xAB / 0x2AB). Not yet checked: Auto ISO, photo modes, other firmware.

Still needed [?]:
- per channel, and the ISOs between and beyond 640 / 4000 (the B = ISO/4000 rule is a fit to two points);
- black level per channel and its drift with temperature;
- measured from dark frames plus a flat field per ISO (procedure in §9).

### 3.5 Why the clips band [M]

Quantisation step ÷ noise σ at each level for the current curves (12-bit DN, noise from §3.4):

| 12-bit level | σ (DN) | LOG9 | LOG8 | LOG7 | LOG6 |
|---:|---:|---:|---:|---:|---:|
| 33 (black) | 1.15 | 0.9 | 1.7 | **3.5** | **6.9** |
| 64 | 2.71 | 0.7 | 1.5 | **3.0** | **5.9** |
| 100 | 3.78 | 0.5 | 1.1 | 2.1 | **4.2** |
| 300 | 7.28 | 0.5 | 1.1 | 2.2 | **4.4** |
| 500 | 9.58 | 0.8 | 1.7 | 1.7 | **3.3** |
| 1000 | 13.7 | 1.2 | 1.2 | 2.3 | **4.7** |
| 1500 | 16.9 | 0.9 | 1.9 | 1.9 | **3.8** |
| 3000 | 24.0 | 0.7 | 1.3 | 2.7 | **5.3** |

Steps above about 2 σ are no longer hidden by the noise and show as contours. Lowering noise in post (NR, downscaling) makes it worse. The fixed piecewise curves also spend bits unevenly: LOG8 goes from 1.1 σ to 1.9 σ steps depending on the level.

**Requirement:** the quantiser follows the noise (constant step/σ across the range), and the target step/σ is a recorded parameter. At lower ISOs the noise in DN is smaller, so the same curve bands more. Hence per-ISO tables.

### 3.6 Processing before the tap [?]

Each item decides what the DNG must describe and what Studio must correct:

| Item | Status |
|---|---|
| Bayer scaling filter (6K → 3K) | assumed [A]; kernel unknown (affects sharpness and aliasing) |
| Black clamp / offset (`P2MOFS = 0x200`) | known [F] |
| Per-channel gain | likely, from the blue noise [M]; values unknown |
| Lens shading / vignetting correction | unknown |
| Defective and PDAF pixel correction | unknown |
| RAW spatial NR (`pq_pro_b2b` ELF) | exists upstream; whether it is before the tap is unknown; zeroed at NR 0 in V-Log [F] B21 |
| Temporal NR (`TDNR0`) | in the YUV path, after the Bayer tap [A] |
| Lens distortion correction | unknown |

---

## 4. Data rates and budgets

### 4.1 Pixel rates (Mpx/s)

| Raster | Mpx/frame | 23.976 | 25 | 29.97 | 50 | 59.94 |
|---|---:|---:|---:|---:|---:|---:|
| 3K open gate 2984×1992 | 5.94 | 142.5 | 148.6 | 178.1 | 297.2 | 356.3 |
| 3K 16:9 2984×1678 | 5.01 | 120.1 | 125.2 | 150.1 | 250.4 | 300.1 |
| 3K 2.39:1 2984×1248 | 3.72 | 89.3 | 93.1 | 111.6 | 186.2 | 223.2 |
| 2K open gate 2008×1344 | 2.70 | 64.7 | 67.5 | 80.9 | 134.9 | 161.8 |
| 1080p crop 1920×1080 | 2.07 | 49.7 | 51.8 | 62.1 | 103.7 | 124.3 |

### 4.2 MB/s at 23.976p by bits per pixel

| Raster | 1.5 | 2.0 | 2.5 | 3.0 | 4.0 | 6.0 | 12 (packed) |
|---|---:|---:|---:|---:|---:|---:|---:|
| 3K open gate | 26.7 | 35.6 | 44.5 | 53.4 | 71.3 | 106.9 | 213.8 |
| 3K 16:9 | 22.5 | 30.0 | 37.5 | 45.0 | 60.0 | 90.0 | 180.1 |
| 3K 2.39:1 | 16.7 | 22.3 | 27.9 | 33.5 | 44.6 | 67.0 | 133.9 |
| 2K open gate | 12.1 | 16.2 | 20.2 | 24.3 | 32.4 | 48.5 | 97.1 |
| 1080p crop | 9.3 | 12.4 | 15.5 | 18.6 | 24.9 | 37.3 | 74.6 |

### 4.3 Bits per pixel each card allows (23.976p)

The rows use Panasonic's own card limits [F] (V30 25 MB/s, V60 50, V90 75), which already include margin, plus this V30 card's measured 4 MiB speed at 85%.

| Card | 3K OG | 3K 16:9 | 3K 2.39 | 2K OG | 1080p |
|---|---:|---:|---:|---:|---:|
| V30, 25 MB/s | **1.40** | 1.67 | 2.24 | 3.09 | 4.02 |
| this V30 card, 85% of 39.6 MB/s | 1.89 | 2.24 | 3.02 | 4.16 | 5.42 |
| V60, 50 MB/s | **2.81** | 3.33 | 4.48 | 6.18 | 8.05 |
| V90, 75 MB/s | **4.21** | 5.00 | 6.72 | 9.27 | 12.07 |

Read against §5.3:
- 3K open gate needs V60 for 1 σ quality and V90 for near-lossless.
- On V30 it is about 3 σ.
- 2K open gate and 1080p are lossless-capable on V60.

### 4.4 Storage path facts

| Fact | Value | Source |
|---|---|---|
| Write size matters | 64 KiB 15.5 → 4 MiB 39.6 MB/s on the same V30 card | [M] SDBENCH sweep |
| Sustained long write | 92 frames, 294 MB at 3K, SD wait 365 ms in total | [M] RAW002 |
| SD host | 2 slots, each UHS-I (SDR104 ≈ 100 MB/s) and UHS-II (HD312) blocks; negotiated mode in use unknown | [F] sdd.ko |
| Camera path ceiling | about 90–110 MB/s | [X] |
| File service | DFS opens only `/dev/sdd0` and `/dev/sdd1`; no USB-SSD sink on the S5 II | [F] SSD_RECORDING_FINAL_REPORT |
| USB-C SSD | DWC_usb31 xHCI, DMA straight from DDR; 3K OG 12-bit packed needs 214 MB/s at 23.976p, with no CPU; buffer and driver are the limits. See [USB_SSD_RAW_PIPE.md](USB_SSD_RAW_PIPE.md) | [F] / [X] |
| Visible extensions | `.BIN` proven visible; other extensions unproven | [F] |
| Durability | no fsync in the DFS ABI; close is the only commit | [F] |
| Card rule | Video Speed Class guarantees its speed only for sequential writes of whole recording units into free allocation units | [X] SD spec |
| File size limits | FAT32 4 GiB per file (current split 3.5 GiB); exFAT unlimited (one file per take) | [X] / [F] |

**Requirements:**
- Write in ≥ 4 MiB units at 4 MiB-aligned file offsets.
- Never rewrite earlier data during a take: no seeking back to patch headers mid-take.
- Keep at least 1 s of encoded frames buffered against card stalls. Panasonic's own recorder budgets 1.5 s [F].

### 4.5 CPU budget

| Raster @ rate | ns/px, 3 cores at 100% | at 60% (target) |
|---|---:|---:|
| 3K OG 23.976 | 21.1 | **12.6** |
| 3K OG 29.97 | 16.8 | 10.1 |
| 3K 16:9 23.976 | 25.0 | 15.0 |
| 3K 2.39 23.976 | 33.6 | 20.2 |
| 2K OG 23.976 | 46.4 | 27.8 |
| 1080p 23.976 | 60.3 | 36.2 |
| 1080p 59.94 | 24.1 | 14.5 |

The current scalar encoder (prediction + block bit packing + stats) runs at 10.4–11.7 ns/px on one core [M]. A better coder may cost 1.5–2× [A], so 3K OG 24p needs all three cores, and probably NEON.

CPU facts:
- The SoC is a Milbeaut M20V (SC2006): 4 × Cortex-A53, AArch64. Cores 0–2 run the T-Kernel SMP RTOS; core 3 runs Linux [F].
- Clock: 1.2 GHz is an assumption, never measured [A].
- FP/SIMD is enabled at boot, but the RTOS saves `q0..q31` on a context switch only for tasks whose TCB flag `+0x138` is set [F]. NEON is therefore allowed only in our own encoder tasks, created with the FPU attribute. The current build uses `-mgeneral-regs-only`.
- Stock tasks also run on these cores: live view, AF, audio, DFS, UI. The 60% target leaves them room.

### 4.6 Memory budget

| Use | Size | Source |
|---|---|---|
| Lightbulb frame pool | 76 MiB at `0x1_C8D6_0000` | [F] lantern_mem.h |
| Shared RTOS↔Linux video ring | 180 MiB at `0x4_C27E_0000`; the frame pool sits inside its idle part | [F] |
| One 3K 16-bit frame | 11.9 MB | – |
| One 3K frame at 2.8 bpp | 2.1 MB | – |

Stall tolerance = buffered encoded bytes ÷ data rate. For example, 40 MiB at 51 MB/s gives 0.82 s. Meeting 1.5 s at V60/V90 rates needs more memory, or fewer raw frames held [?].

---

## 5. Compression: what the measurements say [M]

Method: per-CFA-plane analysis of real frames (Appendix A). "Rice" is a real adaptive Golomb-Rice coder cost: it picks the best parameter per context, the way JPEG-LS does. "Entropy" is the lower bound an arithmetic or rANS coder approaches.

### 5.1 Lossless, 3K open gate test frame

| Coder | 16-bit tap | 12-bit (`>> 4`) | MB/s @ 3K OG 24p (12-bit) |
|---|---:|---:|---:|
| Current S5RV block DPCM (cross-block) | – | 5.67 bpp | 101.0 |
| Left neighbour, order-0 entropy | 8.42 | 4.48 | 79.8 |
| MED predictor + contexts, entropy | 8.06 | 4.12 | 73.4 |
| MED predictor + contexts, Rice | 8.20 | **4.23** | **75.4** |
| Cross-colour (G from G, R/B as colour difference) + MED + contexts | 8.21 | 4.24 | 75.6 |

- A JPEG-LS-style coder saves 25% over today's `LOSSLESS12`.
- Cross-colour prediction gains nothing: noise dominates and the channels' noise is independent.
- True 16-bit lossless costs 8.2 bpp. It is only useful for burst or archival modes.

### 5.2 A better coder on the existing curves

Test frame:

| Curve | Codes used | Current coder | MED + contexts, Rice | Entropy | MB/s @ 3K OG 24p (Rice) |
|---|---:|---:|---:|---:|---:|
| LOG9 | 452 | 4.66 | 3.67 | 3.55 | 65.4 |
| LOG8 | 242 | 3.73 | 2.74 | 2.62 | 48.8 |
| LOG7 | 128 | 3.01 | 1.94 | 1.80 | 34.6 |
| LOG6 | 64 | 2.33 | 1.49 | 1.14 | 26.5 |

The user's clips (one frame each; recorded with the old, non-cross-block coder):

| Clip | Recorded | MED + contexts, Rice | Entropy |
|---|---:|---:|---:|
| RAW022 3K OG LOG6 | 1.75 bpp | 1.30 | 0.67 |
| RAW023 3K OG LOG7 | 2.23 | 1.21 | 0.56 |
| RAW024 3K 2.39 LOG8 | 2.86 | 1.42 | 1.00 |
| RAW025 1080p LOG7 | 2.30 | 1.30 | 0.75 |

On dim, clean frames, Rice hits its floor of 1 bit per sample, while the entropy is 0.6–1.0. A run mode (JPEG-LS) or a rANS/tANS coder is required to get below 1 bpp in flat areas.

### 5.3 Noise-matched quantisation (the proposed quantiser)

Codes come from the variance-stabilising transform of the measured noise model, y = (2/g)·√(g·(x − 512) + σ₀²), quantised with step k·σ. Test frame:

| Step (× σ) | Codes over full range | Rice bpp | Entropy bpp | MB/s @ 3K OG 24p |
|---:|---:|---:|---:|---:|
| 0.50 | 562 | 3.77 | 3.64 | 67.2 |
| 0.75 | 375 | 3.21 | 3.08 | 57.2 |
| 1.00 | 281 | 2.84 | 2.70 | 50.6 |
| 1.50 | 188 | 2.30 | 2.19 | 41.0 |
| 2.00 | 141 | 1.98 | 1.86 | 35.3 |

- At about the same size as LOG8 (2.74 bpp), the noise-matched curve holds a constant 1 σ everywhere, where LOG8 goes up to 1.9 σ.
- At the size of LOG7, it holds 2 σ where LOG7 goes up to 3.5 σ.
- **Rate is predictable.** Pure noise quantised at k·σ costs about 2.05 + log₂(1/k) bits; prediction and texture added 0.65–0.8 bpp on the test frame. So the bitrate barely depends on ISO or exposure, mostly on scene detail. That makes card planning and rate control far easier than with fixed curves.

### 5.4 Conclusions for the codec

1. Quantise with a noise-matched table (per ISO and per channel) at a chosen k. Store the table in the file.
2. Use a LOCO-I/JPEG-LS-style predictor and context model, with a run mode or rANS for flat areas.
3. Keep a true lossless 12-bit mode. It is 4.2 bpp on noisy content: fits V90 at 3K, and V60 at 2K or 1080p.
4. Do not spend CPU on cross-colour or temporal prediction.
5. Transform coding (wavelet, like CineForm or BRAW) only wins below about 1.5 bpp, i.e. 3K OG on V30. It costs far more CPU. It is a candidate for a later "compact" mode if measurements show the CPU can afford it.

---

## 6. Codec requirements (S5RAW 2 codec)

### 6.1 Pipeline

1. **Input.** 16-bit tap words (or the hardware 12-bit packing if it proves equal after `>> 4`), black 512.
2. **Quantise.** A per-channel lookup table maps a 16-bit value to a code. The tables come from the noise model for the current ISO and k. For lossless 12-bit, the table is the identity on `>> 4`.
3. **Predict.** MED (median edge detector) on each CFA plane: four planes of 1492×996 at 3K.
4. **Model.** Context from the quantised local gradients (JPEG-LS uses 365 contexts; fewer is fine), with bias correction.
5. **Code.** Adaptive Golomb-Rice plus run mode (v2.0). rANS/tANS with static per-slice tables is an option (v2.1) if the CPU allows.
6. **Slices.** Independent horizontal bands of 16–64 rows, at least 24 per 3K frame, each with an offset, size and CRC in the frame header. Slices give parallel encoding (3 cores), parallel decoding (CPU threads or GPU) and contain damage.
7. **Escape.** A slice that would exceed its raw size is stored raw. Worst case = raw size + header.

### 6.2 Hard properties

- Integer only. Deterministic: same input, same bytes. No dynamic allocation. Bounded stack.
- Bit-exact reference decoders in C (camera tests and Studio) and Python (tools), with shared test vectors.
- Every code path has truncation and fuzz tests. A malformed slice decodes to an error, never out-of-bounds access.
- Encoder speed ≤ 12 ns/px per core at 3K OG 23.976p, measured on the camera with real frames. That leaves 3 cores at 60%.
- Decoder speed ≥ 150 Mpx/s on a 4-core laptop CPU (real-time 3K OG 24p playback in Studio).

### 6.3 Quality levels (user-facing)

As built (format v3, 2026-12-08). Steps are in σ of noise model v3. bpp measured on RAWTEST (dark, real 16-bit) and on two bright 3K OG scenes (RAW097/RAW094 LOSSLESS10 frames with the lost bits refilled by noise, so an overestimate). MB/s at 3K OG 23.976p = bpp × 17.8.

| Level | Step | bpp RAWTEST | bpp bright scenes | Use |
|---|---|---:|---:|---|
| 10-bit linear (LOSSLESS10) | px >> 6 | 1.68 | 2.4–2.7 | bands in the shadows |
| 12-bit linear (LL12) | px >> 4 | 2.87 | 3.9–4.3 | V90 |
| HQ | 1.0 σ | 3.59 | 3.9–4.3 | V90 |
| STD (AUTO default) | 1.25 σ | 3.29 | 3.6–4.0 | V60 at 3K OG, AUTO steps up when the card falls behind |
| CMP | 1.5 σ | 3.03 | 3.3–3.7 | V60 margin |
| V30 | 2.0 σ | 2.68 | 3.0–3.4 | V30 needs AUTO up to about 3σ at 3K OG |

AUTO ladder (milli-σ): 500 600 750 850 1000 1100 1250 1400 1500 1700 2000 2250 2500 2800 3200 3600.

### 6.3.1 Format v3 as built

- Slice flags `NOISE_V3` (1<<5), `BRICE` (1<<6) and `NOISE_ISO` (1<<7); older slices (BLK16, noise v1/v2) still decode.
- `NOISE_ISO` (replaces `NOISE_V3` when the RAW module's ISO is set): the payload starts with 4 bytes, `[0]` the model id (1 + the index of the ISO in the 1/3-stop series 50, 64, 80 … 204800, `s5r2_iso_steps`), `[1..3]` zero; the rows follow, still 4-byte aligned. The model is σ² = 25 + (ISO/4000)·(v − 512). Every slice carries it, so slices stay self-contained. Studio reads it from the first slice of a clip for the DNG ISO tags.
- Quantiser: one 16384-entry table per ladder step, indexed by v >> 2. Bin edges follow k·σ(v) exactly and are rounded to the 4-unit grid. Decode gives the bin middle in 16-bit units; at most 4096 codes (code_bits ≤ 12). Where a low ISO at small k would need more, the step grows by 1/8 until the codes fit (the header keeps the k asked for; encoder and decoder build the same bins).
- Coder: same-colour left prediction, residual zigzagged (no modulo). Per 16-sample block a nibble selects Rice k = 0..13, raw (code_bits + 1 bits per sample) or all-zero. k is the JPEG-LS choice from the block sum, which bounds a block's unary part to 48 bits. A Rice block writes all quotients in unary first, then the k low bits.
- Row: seeds (u32), payload length (u32), nibbles padded to 4 bytes, LSB-first 32-bit words.
- Speed (x86 host, scalar, no vectorisation): STD 2.4 ns/px vs 1.86 for v2 BLK16 (+30%); LOSSLESS10 1.7 vs 1.45. Camera v2 STD took 28–33 ms per 3K OG frame on 3 cores (budget 41.7 ms), so v3 needs a camera measurement (AVG_ENCODE_US in RAWnnn.TXT).
- Studio: frames carry their k into de-band and white level (curve key). 12-bit and 10-bit DNG export store a noise-matched curve (0.2σ and 0.8σ steps) with a LinearizationTable. dcraw reads them within 0.17σ (12-bit) and 0.4σ (10-bit) of the 16-bit export.

### 6.3.2 BRICE2 rows (2026-12-09)

Slices written from 2026-12-09 carry `BRICE` and `BLK16` together (`S5R2_SLICE_FLAGS_BRICE2`; that pair was never written before). BRICE slices still decode as before.

- Row: seeds (u32) with the row's predictor in bits 24..25, payload length (u32), then the payload (no nibble table).
- Each 16-sample block starts with its mode, coded against the previous block's mode (2 before the first block): `1` the same, `0 1 s` one more (s = 0) or one less (s = 1), `0 0 mmmm` any mode. The block follows as in BRICE (Rice k 0..13, 14 raw, 15 all zero; k is the JPEG-LS choice).
- Prediction (same colour; a = x − 2, b = two rows up, c = two rows up at x − 2): the first two rows of a slice use a, so slices stay self-contained. Below them the row's predictor: MED = clamp(a + b − c, min(a, b), max(a, b)) (LOCO-I), AVG = (a + b + 1) / 2, or LEFT = a.
- Measured on RAW139 (2.39:1 3K, 12-bit linear, ISO 640, 6 frames; x86 scalar clang -O3, encode time vs BRICE):

| Rows | LL12 bpp | MB/s at 2.39:1 24p | HQ bpp | Encode time |
|---|---:|---:|---:|---:|
| BRICE | 2.979 | 33.3 | 3.562 | 1.00 |
| BRICE2 LEFT | 2.840 | 31.7 | 3.454 | 1.05 |
| BRICE2 AVG | 2.754 | 30.8 | 3.383 | 1.33 |
| BRICE2 MED | 2.725 | 30.4 | 3.359 | 1.60 |

  A search of k − 1 .. k + 1 per block gained only 0.5%, and a green-diagonal predictor 2%. Neither is used.
- The recorder starts each STREAM take on LEFT, because the camera's frame loop already peaks at about 38 ms of 41.7 ms with BRICE at 2.39:1 24p. It steps up to AVG and then MED while the frame's work plus a third of its encode time, plus the HUD, stays under 70% of the frame period for 48 frames. A loop over 90% of the period steps down at once, and the take stays there. BURST encodes after the capture and uses MED. RAWnnn.TXT reports `PRED_FRAMES_MED/AVG/LEFT`.

### 6.3.3 12-bit lossless AUTO

`RAW_CODEC_AUTO | S5R2_LL12` (the RAW module's default since 2026-12-09) records LL12 while the card keeps up. When the card falls behind it records S5R2 HQ, starting at 1.0σ and stepping up the AUTO ladder, then returns to lossless after 64 calm frames. The fallback starts at HQ and not at 0.5σ: in the shadows a noise-matched step is finer than one 12-bit step, so 0.5σ is larger than lossless there. HQ at 1.0σ is only smaller in the bright scenes that overflow a card in the first place (RAW139, dim: LL12 2.73 bpp, HQ 3.36). Each frame carries its codec in the frame flags (LL12 or HQ), and RAWnnn.TXT reports `LOSSLESS_FRAMES` and the k range of the lossy frames.

The RAW module now offers only 12-bit lossless (AUTO or fixed) and S5R2 HQ/STD/CMP/V30 (AUTO from HQ or STD, or fixed). The legacy S5RV codecs still record through the API and still decode in Studio. A legacy choice saved in BULBCFG.TXT becomes 12-bit lossless AUTO.

### 6.4 Rate control

- **Input:** the card budget (from the card's speed class or a pre-take benchmark), buffer fill and the previous frames' sizes.
- **Control:** k per frame, changed in small steps (for example ±0.1 σ) so the quality never jumps visibly. This replaces today's LOG8 → LOG7 → LOG6 switches, which change banding from frame to frame.
- **Ceiling:** k_max set by the user. If the buffer would still overflow at k_max, the recorder warns and stops cleanly. It never drops frames silently.
- **Per-slice fallback:** if a frame's early slices overshoot, its later slices use a higher k. Each slice records its k.
- **Logging:** every frame records its k; the clip summary records min/mean/max k.

### 6.5 Acceptance tests

1. Bit-exact round trip for lossless on 100+ real frames (bright, dark, high ISO, foliage, test charts).
2. Lossy: maximum error ≤ k·σ/2 per sample (by construction); no visible banding after +2 EV in Resolve on a base-ISO gradient wall, with Studio's de-band off.
3. Rate: 3K OG 23.976p Standard on a V60 card for 30 minutes: 0 dropped frames, buffer never above 80%.
4. Speed: encoder time per frame p99 ≤ 60% of the frame period on 3 cores.

---

## 7. Container requirements

### 7.1 Structure

A sequence of tagged blocks, like Magic Lantern's MLV, which has proven this design in cameras for a decade [X]:

```
block := magic(4) | type(4) | size(u32) | timestamp(u64, CNTVCT 24 MHz) | header_crc(u32) | body
```

- **Block types:**
  - `CLIP` (clip metadata, once, and repeated in each split file);
  - `CURV` (quantiser tables);
  - `CALB` (calibration: black, white, matrices, noise profile);
  - `FRAM` (frame header + slice table + payload);
  - `AUDI` (PCM chunk);
  - `META` (per-frame or changed metadata: exposure, lens, white balance);
  - `GYRO` (motion samples);
  - `MARK` (user markers);
  - `CHKP` (checkpoint: mini-index of the last N frames + running timecode, about every second);
  - `INDX` (full index at the end);
  - `ENDC` (end, with final counts and CRC);
  - `PADD` (padding to the next 4 MiB write unit).
- Unknown block types are skipped by size, so old readers survive new blocks.
- Little-endian, 64-bit offsets, version per block type.

### 7.2 Write rules

- Blocks are packed into 4 MiB write units; frames may span units. Only `PADD` at a take's end leaves a partial unit.
- Nothing is rewritten during a take. Final counts go into `ENDC`/`INDX` at the end; a reader that finds no `ENDC` scans from the last `CHKP`.
- One file per take on exFAT; 3.5 GiB split files on FAT32. Each split file starts with `CLIP` and `CURV`, so it decodes alone.
- Names: `.BIN` stays (proven visible to DFS). The magic, not the extension, identifies the format. A stable clip ID (camera letter + reel + clip number, for example `A001C007`) is stored in `CLIP`, and Studio uses it on export.
- Exclusive create: never overwrite an existing take (already true in v1).

### 7.3 Recovery guarantee

- After any interruption, every frame whose 4 MiB unit was completely written decodes. Recovery rebuilds the index by scanning blocks: magic + header CRC + slice CRCs.
- A damaged slice affects only that slice. Studio conceals it (repeats the slice from the previous frame) and reports it.

### 7.4 Frame header (minimum)

| Field | Note |
|---|---|
| sequence | counts dropped frames too (gaps are visible) |
| capture timestamp | CNTVCT at frame end (PWF), 24 MHz |
| timecode | derived; stored so readers need no maths |
| flags | dropped-before, repeated, rate-control event, degraded |
| quantiser | table ID + k (×1000) |
| slice table | count, then per slice: offset, size, CRC-32, k |
| exposure stats | 16-bin histogram, clip count, peak (feeds the HUD and Studio) |

---

## 8. Metadata requirements

| Field | Level | Camera source | DNG / delivery tag | Status |
|---|---|---|---|---|
| Camera model, FW | clip | known | UniqueCameraModel (50708), Make/Model | done |
| Body serial | clip | RTOS | CameraSerialNumber (50735) | [?] find |
| Clip UUID, reel, clip name | clip | Lightbulb | ReelName (51081), CameraLabel (51105) | reel done |
| Start timecode, rate, drop-frame | clip/frame | stock TC generator (rec run / free run) | TimeCodes (51043) | today every clip starts at 00:00:00:00; stock TC [?] |
| Wall-clock start | clip | RTC | DateTimeOriginal | [?] find |
| Raster, active area, crop position on the sensor | clip | tap registers | ActiveArea (50829), DefaultCrop (50719/50720) | partly |
| Scaling (6K → 3K) / binning | clip | sensor mode table | stored in `CLIP` | [A] |
| Pixel aspect (anamorphic squeeze) | clip | user setting | DefaultScale (50718) | new |
| Frame rate (exact rational) | clip | stock mode | FrameRate (51044) | done; measure better |
| Shutter speed / angle | clip/frame | RTOS exposure state | ExposureTime | [?] find |
| ISO, gain stage | clip/frame | RTOS exposure state | ISO tags; chooses the noise table | read when recording starts (in every slice), see below; gain stage [?] |
| Aperture, focal length, focus distance | frame | lens communication | FNumber, FocalLength, TStop (51058) | [?] find |
| Lens model / serial | clip | lens communication | LensModel (EXIF 42036), LensInfo (50736) | [?] find |
| White balance as shot | clip/frame | RTOS (Kelvin / tint / gains) | AsShotNeutral (50728) | gains from the matrix today |
| Black level per channel | clip/frame | calibration + optical black if available | BlackLevel (50714) | single value today |
| White level | clip | calibration | WhiteLevel (50717) | done (per codec) |
| Quantiser table | clip | encoder | LinearizationTable (50712) | done for LOG codes |
| Noise profile | clip | calibration | NoiseProfile (51041) | new; helps raw denoisers |
| Colour matrices | clip | calibration | ColorMatrix1/2, ForwardMatrix1/2, CalibrationIlluminant1/2 | D65 done; A / forward [?] |
| Lens shading / distortion | clip | lens data or calibration | OpcodeList2/3 (GainMap, WarpRectilinear) | [?] whether already corrected |
| Sensor temperature | frame | RTOS | in `META`; black drift | [?] find |
| Gyro / accelerometer | stream ≥ 200 Hz | IBIS gyro | Gyroflow `.gcsv` | [?] find |
| IBIS / e-stab state | clip | RTOS | `META` | [?] find |
| Audio format, gain, source | clip | audio manager | BWF `bext` / iXML | 16-bit 2ch today |
| User markers, take notes | frame | buttons / Studio | `MARK`; EDL or XML markers | new |

---

## 9. Colour and calibration requirements

**Done:**
- Black 512.
- White = decoded value of the clip bin (63744–64512 by codec).
- ColorMatrix1 (D65) from LibRaw's DC-S5M2 data [X] (`10308,-4206,-783,-4088,12102,2229,-125,1051,5912`).
- Daylight and tungsten gains derived from it.
- Checked with dcraw.

**Needed:**
1. **Dark frames** (cap on, every ISO, 20 frames each, two temperatures): black level per channel, fixed-pattern noise (row/column), read noise per channel, hot pixel map.
2. **Flat fields** (evenly lit diffuser, 10 exposure steps from black to clip, every ISO): photon transfer curve, i.e. σ(x) per channel; linearity; exact clip point; the dual-gain switch point. Output: the noise tables in §6 and the NoiseProfile tag.
3. **Colour chart** (ColorChecker under daylight / D65 and tungsten / A): fit ColorMatrix2 (A) and both ForwardMatrices, and check LibRaw's matrix against this camera's tap. The tap is scaled and possibly gain-adjusted, so it may differ from stills [?]. Target: mean ΔE2000 ≤ 3 in Resolve.
4. **Lens shading** (flat field per lens at several apertures) if §3.6 shows it is not already corrected: OpcodeList2 GainMap.
5. **Matching:** V-Log / V-Gamut output in Studio matches the stock V-Log recording of the same scene (so RAW and H.265 / ProRes cameras intercut). Provide an ACES IDT path (camera → ACES AP0 via the forward matrix).
6. **Stability:** repeat dark frames after 30 minutes of recording (warm sensor). Black drift must stay within the per-frame black tolerance, or black is tracked per frame.

---

## 10. Post-production requirements

### 10.1 Delivery formats (Studio)

| Output | Status | Requirement |
|---|---|---|
| CinemaDNG 16-bit | done | baseline, opens everywhere |
| CinemaDNG 12-bit packed | done | exact for every codec but RAW16 |
| CinemaDNG 8-bit codes + LinearizationTable | done | exact for LOG codes; Resolve and Premiere untested [?] |
| CinemaDNG, lossless JPEG (LJ92, Compression 7) of the codes + LinearizationTable | new | smallest exact DNG; same as Magic Lantern's lossless DNG [X] |
| DNG 1.7 JPEG XL | later | supported by fewer applications so far [X] |
| Proxies (ProRes Proxy / H.264, same name, same timecode) | new | for offline editing and relinking in Resolve / Premiere / FCP |
| Desktop virtual folder of DNGs (FUSE / macFUSE / WinFsp) | later | no disk copies; not possible on Android |

### 10.2 Audio

- Broadcast WAV with a `bext` TimeReference matching the DNG start timecode [X EBU Tech 3285], plus an iXML scene/take/tape block.
- 24-bit when the capture path allows it [?]. 4 channels with the XLR adapter [?].
- Sync target: audio/video offset ≤ 1 ms, checked with a clap test.

### 10.3 Applications to verify

DaVinci Resolve (free and Studio), Premiere Pro, After Effects, Lightroom / ACR, Baselight / Scratch if available, RawTherapee or darktable for single frames, Gyroflow. FCP and Avid have no CinemaDNG support [X], so they get proxies or a transcode from Resolve.

Each needs: correct black and white, colour, frame rate, timecode, reel, audio sync, and 8 / 12 / LJ92 support.

### 10.4 Data handling

- On offload, hash each `.BIN` (xxHash64 or MD5) and write an ASC MHL file [X]. The per-slice CRCs inside prove frame integrity without the original card.
- The `.BIN` is the camera master and archive. DNG is derived and can be regenerated.

---

## 11. On-set and recorder requirements

| Requirement | Detail |
|---|---|
| Start latency | REC → first frame ≤ 0.5 s; record the latency |
| Stop | finishes the current frame, flushes, writes `ENDC`, closes in ≤ 1 s |
| HUD | frame rate, dropped count, buffer %, current k / quality, MB/s, card time left at the current rate, clip %, temperature |
| Exposure tools on RAW | raw histogram and clip warning (exists), false colour / zebra on raw values [?] |
| Card full | stops cleanly before the card is full (reserve ≥ 2 × write unit + index) |
| Card removal / battery pull | recovery per §7.3 |
| Thermal | 30 minutes at 3K OG 23.976p with no throttling or shutdown; log temperature |
| Power | measure battery draw with 3 encoder cores busy |
| Coexistence | stock UI, AF and live view stay responsive; audio has no gaps (`AUDIO_OVERFLOW_BLOCKS = 0`) |
| Card check | pre-take benchmark (4 MiB writes, sustained tail) sets the rate-control budget per card |

---

## 12. Current format (S5RV v1) and its gaps

What exists (`include/lantern_raw.h`, `kernel/kern_raw_codec.c`):
- a 64 B file header, a 32 B frame header and a 32 B end header, all CRC-32;
- interleaved 32 B audio chunks;
- codecs RAW16, RAW12P, LOSSLESS12, LOG6–9 DPCM, LOG8_RAW, HW12P;
- 16-pixel-block DPCM with cross-block prediction (`S5RV_FLAG_DPCM_XBLK`);
- per-frame codec (AUTO quality);
- 3-band encoding on 3 cores;
- 3.5 GiB split or one file per take.

Gaps that v2 must close:
1. The entropy coder (block maximum-k bit packing) is 25–50% larger than a context-adaptive coder (§5).
2. Fixed piecewise log curves are not matched to the noise, so they band (§3.5). The curve is implied by the codec ID, not stored.
3. The AUTO ladder changes quality in big steps between frames.
4. No exposure, lens, white balance, timecode, serial or temperature metadata in the file (some is in the `.TXT` sidecar).
5. No slice table: rows are independent, but a decoder cannot find them without decoding.
6. No index or checkpoints: opening a file means scanning it all.
7. Black level is a single value for all channels; the white level is hard-coded per codec in Studio.
8. The frame rate is measured from 2 V-blanks (too coarse).

Studio must keep reading v1 files.

---

## 13. Open questions and how to measure them

| # | Question | Method | Blocks |
|---|---|---|---|
| 1 | A53 clock and cycles per pixel | PMCCNTR_EL0 if enabled, otherwise a timed loop against CNTVCT | CPU budget |
| 2 | Can our tasks use NEON safely? | create encoder tasks with the FPU attribute; check the TCB flag `+0x138`; stress test with stock FP users | codec speed |
| 3 | Tap raster for every stock mode (6K, 5.8K, C4K, 4K, FHD, APS-C, high frame rates) | read `B2B0` / `SRO0` geometry in each mode; one frame each | mode list |
| 4 | Is the 3K raster scaled or binned, and with what filter? | shoot a resolution chart; compare with the 6K stock recording | sharpness, aliasing |
| 5 | Processing before the tap (gains, shading, defects, PDAF, NR) | flat field; dark frame; chart; compare with NR on and off | metadata, calibration |
| 6 | Noise model per ISO and channel; dual-gain switch; black drift | §9 steps 1–2 | quantiser tables |
| 7 | Exact sensor cadence and rolling-shutter time per mode | timestamp 1000 frames against the audio clock; flash or fast-pan test | timecode, metadata |
| 8 | Optical-black rows or columns available? | widen the P2M trim (`vstart` is 16 today) | per-frame black |
| 9 | Sustained card speed via DFS with 4 / 8 / 16 MiB writes over a full card; UHS-II negotiation; maximum stall | extend SDBENCH; V60 and V90 cards | rate control, buffers |
| 10 | Second slot: simultaneous writes (backup or striping) | dual-card benchmark | bandwidth |
| 11 | More DRAM for a stall buffer | memory map of the idle video ring during our recording | stall tolerance |
| 12 | Where the RTOS keeps ISO, shutter, aperture, focal length, focus distance, lens ID, WB, timecode, serial, temperature and gyro | read-only probes while changing each setting | metadata |
| 13 | Hardware help: P2M knee as companding curve, `IPU_COMP` buffer compressor, hardware 12-bit packing with crops | register experiments on the idle tap only | speed |
| 14 | 24-bit / 4-channel audio capture | audio manager probe with the XLR adapter | audio |
| 15 | Resolve / Premiere support for 8-bit + table and LJ92 DNG | test files | delivery |
| 16 | USB-C SSD: glue/PHY setup, VBUS switch, link speed, write speed, longest stall | [USB_SSD_RAW_PIPE.md](USB_SSD_RAW_PIPE.md) §8 | SSD modes |

---

## 14. Recommended design and order of work

**Decisions** (recommended; each rests on the measurements above):

1. Quantiser: noise-matched tables per ISO and channel, stored in the file. A lossless 12-bit mode stays.
2. Codec: MED prediction + context-adaptive Golomb-Rice with run mode (JPEG-LS style) in independent slices. rANS / tANS once the camera speed is measured.
3. Rate control: continuous k per frame and per slice with a leaky bucket against the card budget. No codec switching.
4. Container: MLV-style tagged blocks in 4 MiB write units, with checkpoints, an end index and self-contained split files.
5. Delivery: CinemaDNG (16 / 12 / 8 + table / LJ92), BWF audio, proxies, Gyroflow motion, an MHL on offload.

**Phases:**

| Phase | Work | Done when |
|---|---|---|
| 0 | Measurements §13 #1–9 | numbers in this document replace [?] / [A] |
| 1 | Test corpus (≥ 100 lossless 16-bit tap frames from varied scenes and ISOs); host reference codec in C and Python | §6.5 tests 1–2 pass on the host |
| 2 | Camera encoder (3 cores, NEON if allowed) + rate control | §6.5 tests 3–4 pass on V60 |
| 3 | Container v2 + metadata probes | recovery tests pass; metadata in the file |
| 4 | Studio: v2 decoder, LJ92 DNG, BWF, proxies, Gyroflow | the application matrix in §10.3 passes |
| 5 | Calibration (§9) | noise tables and matrices for every ISO; ΔE target met |
| 6 | Field test: 30-minute takes, card pulls, heat, mixed cards | §11 table passes |
| 7 (parallel) | USB-C SSD pipe: our own RTOS USB driver, "Uncompressed 12" and "Lossless 12" to SSD | [USB_SSD_RAW_PIPE.md](USB_SSD_RAW_PIPE.md) §7 passes |

---

## Appendix A: how the §3 and §5 numbers were measured

- **Frame:** `rawtest_3k_og.dng` (the first lossless tap frame, 2984×1992, 16-bit), read with `dcraw -D -4`. User clips: one decoded frame each from RAW022–025 (already quantised by LOG6/7/8).
- **Noise:** per CFA plane, r = p − (left + right)/2 on same-colour neighbours (var(r) = 1.5 σ² for white noise). Robust σ = 1.4826 · MAD / √1.5, in the 30% of pixels with the lowest vertical activity, binned by level.
- **Predictors:** MED (JPEG-LS) on each CFA plane; contexts are log₂ bins of |d − b| + |b − c| + |c − a|.
- **Entropy:** Σ over contexts of the order-0 entropy of the residuals.
- **Rice:** best k per context, cost 1 + k + (zigzag(r) >> k), escape capped at 1 + k + 32 bits.
- **Current-coder figures:** the S5RV block-16 DPCM cost model (`est.py`), cross-checked against the clips' recorded sizes.
- **Caveat:** these are one dark indoor frame (median 12-bit value 61) at an unknown ISO, plus four dim clips. Bright, detailed or base-ISO content will shift the lossless numbers upward. The noise-matched numbers should move less (§5.3). Phase 1's corpus replaces these figures.

## Appendix B: references

- Repository: `docs/S5II_TIMING_AND_PERF.md`, `research/DIRECT_RAW_SRO_SEN_MAP.md`, `s5ii_os/docs/raw/B21_LIVE_STRIDE1_STRIDE2_RESULTS.md`, `s5ii_os/docs/codec/SD_THROUGHPUT_VERDICT.md`, `s5ii_os/docs/codec/SSD_RECORDING_FINAL_REPORT.md`, `research/recorder_design/*`, `research/raw_encoder/*`, `s5ii_os/include/lantern_raw.h`.
- Adobe DNG Specification 1.4–1.7 (LinearizationTable, NoiseProfile, OpcodeLists, DefaultScale; JPEG XL in 1.7) and the CinemaDNG tags (TimeCodes, FrameRate, TStop, ReelName, CameraLabel).
- M. Weinberger, G. Seroussi, G. Sapiro, "The LOCO-I lossless image compression algorithm", IEEE TIP 2000 (JPEG-LS, ITU-T T.87).
- J. Duda, "Asymmetric numeral systems", arXiv:1311.2540; FSE / tANS: https://github.com/Cyan4973/FiniteStateEntropy
- Magic Lantern MLV format and MLV App: https://github.com/ilia3101/MLV-App
- GoPro CineForm SDK (wavelet RAW reference): https://github.com/gopro/cineform-sdk
- JPEG XS, ISO/IEC 21122 (2nd edition includes CFA / Bayer coding).
- LibRaw colour data (DC-S5M2 matrix): https://github.com/LibRaw/LibRaw/blob/master/src/tables/colordata.cpp
- Gyroflow: https://github.com/gyroflow/gyroflow
- ASC Media Hash List: https://github.com/ascmitc/mhl
- EBU Tech 3285 (Broadcast WAV), SMPTE ST 12-1 (timecode), SD Physical Layer Specification (Video Speed Class).

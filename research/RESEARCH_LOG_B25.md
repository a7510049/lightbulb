# Research log — B25: noise reduction and sharpening, checked against the dump

Continues [RESEARCH_LOG_B24.md](RESEARCH_LOG_B24.md). Date: 2026-12-04.
Source: the full memory dump `rtdump.bin` (2026-11-28), the firmware's own error strings, the repo's live reads and clip tests.

**How sure is it?** `[PROVEN]` read in the code · `[INFERRED]` follows from it · `[UNKNOWN]` open.

## Main findings

1. All 21 code changes of the noise reduction and sharpening patches match the stock instructions in the dump. The instructions they put in do what the patch says. `[PROVEN]`
2. The firmware writes the edge and chroma-suppression enable bits from two places. Lightbulb patched only one of them, so a pipeline setup (for example a mode change) could turn them back on. Four new one-instruction patches close this. `[PROVEN]` in the code, not tested on a camera.
3. Every movie-mode read of the 3DNR weight table goes through one instruction. Changing it gives every non-zero weight its maximum at any NR setting, without writing eep_fix. `[PROVEN]` in the code, not tested on a camera.
4. Three patch labels were wrong (below). `[PROVEN]`

## Function names

The firmware's error strings name each patched function:

| Address | Function | Register |
|---|---|---|
| `0x1_1DAB_EE70` | `IM_R2Y_Ctrl_Ynr` | `+0x2F00` |
| `0x1_1DAB_EFE0` | `IM_R2Y_Ctrl_Edge_NoiseReduction` | `+0x2F40` |
| `0x1_1DAB_F5B0`, `0x1_1DAB_FDC0`, `0x1_1DAC_05F0` | `IM_R2Y_Fr2y_IQ_Ctrl_High/Medium/LowEdge` (tuning) | `+0x2F80`, `3000`, `3080` |
| `0x1_1DAB_F0D0`, `0x1_1DAB_F8E0`, `0x1_1DAC_00F0` | `IM_R2Y_Ctrl_High/Medium/LowEdge` (setup) | same |
| `0x1_1DAC_0940` | `IM_R2Y_Ctrl_EdgeDotNoise` | `+0x3100` |
| `0x1_1DAC_0E50` | `IM_R2Y_Ctrl_CRefEdgeAdj` | `+0x3214` |
| `0x1_1DAC_1160` | `IM_R2Y_Ctrl_Color_NR` | `+0x3400` |
| `0x1_1DAC_4EB0` | `IM_R2Y_Fr2y_IQ_Ctrl_SkinLpf` | `+0x3300` |
| `0x1_1DAC_1640` | `IM_R2Y_Fr2y_IQ_Ctrl_Chroma_Suppress` (tuning) | `+0x3480` |
| `0x1_1DAC_1380` | `IM_R2Y_Ctrl_Chroma_Suppress` (setup) | `+0x3480` |
| `0x1_1DA6_9C20` | `IM_CNR_OTF_Ctrl_C` (live chroma NR) | |
| `0x1_1DA6_9880` | `IM_CNR_OFL_Ctrl_C` (offline chroma NR) | |
| `0x1_1DA6_1530` | `IM_3DNR_Set_Alpha` (only caller `ce_imgpipe_tdnr`, `0x1_1D4D_D160`) | |
| `0x1_1DA6_1240` | `IM_3DNR_Set_Spnr` | |

Callers: `pq_r2y.c` (`0x1_1D23_CC00`) calls the tuning functions. `ce_imgpipe_r2y_set_config` (`0x1_1D49_35F0`) calls the setup functions. YNR, EdgeNR, EdgeDotNoise, CRefEdgeAdj, Color_NR, SkinLpf, both chroma NR functions, SPNR and the 3DNR alpha each have a single writer. `[PROVEN]`

## Label fixes

| Patch | Was | Is |
|---|---|---|
| `r2y_lpf` | Softening filters (brightness, color) | Skin smoothing (`3300`) and R2Y color NR (`3400`) |
| `r2y_edge_detail` | Edge detail and curve | Edge dot-noise filter (`3100`) and color-reference edge adjust (`3214`) |
| `cnr_otf_c` | Post-R2Y chroma NR | Live (`OTF`) and offline (`OFL`) chroma NR: three sites each |

The ISP audit stages `5d` and `5e` are renamed the same way.

## New patches

| Site | Stock | Patched | Patch |
|---|---|---|---|
| `0x1_1DAB_F28C` high edge, setup | `0x33000222` `bfxil w2,w17,#0,#1` | `0x121F7842` `and w2,w2,#~1` | `r2y_edge` |
| `0x1_1DAB_FA9C` medium edge, setup | `0x33000222` | `0x121F7842` | `r2y_edge` |
| `0x1_1DAC_02B8` low edge, setup | `0x33000122` `bfxil w2,w9,#0,#1` | `0x121F7842` | `r2y_edge` |
| `0x1_1DAC_148C` chroma suppress, setup | `0x33000047` `bfxil w7,w2,#0,#1` | `0x121F78E7` `and w7,w7,#~1` | `r2y_csy` |
| `0x1_1D21_7654` 3DNR weight read (`pq_3dnr.c`) | `0x12001C00` `and w0,w0,#0xff` | `0x52800000` `mov w0,#0` | `tdnr_wght_max` (new) |

Stock words read from the dump, encodings checked with a disassembler. `[PROVEN]`

**3DNR weight.** The code at `0x1_1D21_7640` loads the table word, splits it into a high and a low byte, and scales the four weights at `x19+0x68`. With the low byte 0 it skips the division and uses `0xFFFFFFFF` as the factor. The result is clamped to `0x7FF`, so every non-zero weight becomes 2047. A zero weight stays 0. Every movie-mode case of the jump table at `0x1_1D21_9838` goes through `0x1_1D21_7650`. `[PROVEN]` That this equals B21's "max" test (least temporal blending, +6% frame-to-frame noise against stock) is `[INFERRED]`.

## Safety

- All five sites are in the camera program in RAM (`0x1_1CA3_9000` and up). It is loaded again at every start and is not one of B24's RAM copies that can be saved to flash. `[PROVEN]`
- The never-write range `0x1_0F81_0000` to `0x1_0F91_63FF` stays blocked. Tests in Lightbulb OS and Studio now check, for every 4-byte address in that range, that no write kind is allowed. They also check that no patch op lies in it. `[PROVEN]` in the tests.
- Studio and Lightbulb OS allow exactly the two new words outside existing windows (`0x1_1DAC_148C`, `0x1_1D21_7654`), not their neighbours. The three edge sites were already inside the `IM_R2Y` window.
- A battery pull undoes every change.

## Not covered by any patch

- In R2Y: `EdgeBlend`, `CRefEdgeTextureAdjCommon`, `GammaRand` (dither), `FgrEnable`.
- In chroma NR: purple-fringe correction and the `SPRD`/`SPRS` stages.
- Before demosaic: defect-pixel correction, PAS `FIR` and `LNR`.
- Demosaic interpolation mode, the resize filter (`RSZ`) of downscaled modes, the encoder.

Already off at V-Log, NR −5, Sharpness −5 (B21, live audit): RAW NR (B2B ELF), LTM detail, the demosaic high-pass filter, spatial NR, and the luma part of chroma NR. `[PROVEN]` from live reads.

Clip tests in the repo (4K, ISO 12800, V-Log): with all patches on, chroma noise is about 2× stock, luma noise within 3%, edges about 5% softer. `[PROVEN]` from the measurements.

## s5unlockv2 (S5, firmware 2.9)

Its six "Cinema Mode" patches change a tuning table number from `0x1D`/`0x1E` to `0x0B`, skip three checks so that table is accepted, and turn one conditional branch at `0x8651_4FBC` into an always-taken one (temporal NR off, per its README). It steers the S5's own tuning code. `[PROVEN]` from the patch bytes.

It is 32-bit Thumb code for different addresses and **must never be sent to an S5 II**. Both S5 firmware files in `reference/firmware` are encrypted, so the code around the patches was not read. `[PROVEN]`

## Closest to everything off

1. On the camera: V-Log, NR −5, Sharpness −5.
2. Lightbulb's all-off preset (now 10 patches), then change the recording mode or Photo Style once.
3. Probably: 1:1 modes such as 6K and 5.9K, so the resize filter is not used. `[INFERRED]`, the resize filter is not mapped.

Demosaic, defect-pixel correction and compression always stay on. RAW is the only fully unprocessed path.

## Open

- None of the five new patches has run on a camera. `[UNKNOWN]`
- Whether `0xFFFFFF` in `tdnr_alpha` means "100% current frame" or the opposite. A recording of a moving subject with the alpha at `0` would show it. `[UNKNOWN]`
- How often the tuning layer writes after a setup. Reading the edge registers right after stopping a recording would show whether the setup path turned them back on. `[UNKNOWN]`
- All register reads so far were taken in Service Mode while idle. USB reads time out during recording. `[UNKNOWN]`

## Tracing (same change)

- Lightbulb OS log lines carry the time since boot. Each patch change logs written, already-set, blocked and mismatched counts. A patch whose every value was blocked or not as expected stays at stock, and the menu shows the address and value found.
- Studio writes its activity log to `logs/studio.log`, logs each task's steps and duration, and every error can be copied.

## Recording modes: live view crash with 3K Open Gate 50/60p

- Reported on the camera: with Studio 2.2.0/2.3.0 data, 3K Open Gate 50/60p crashes the camera as soon as it is selected and live view starts. `[PROVEN]`
- The mode recorded clean at 59.94p in B23. After that test, three things changed: the tile row tables moved to other 66-byte slots, the menu names of the 4K 59.94p/50p entries were replaced, and the display aspect code was patched. `[PROVEN]` by diffing `mode_lab.py` v7 against v9.
- The new slots (`0x1_1DD1_2624`, `…2D9E`, `…3518`, `…3452`) hold row tables, but no pointer in the dump and no `adrp`/`add` pair in the code refers to them. The name strings sit in a fixed-stride table without pointers and only change text. Both are unlikely causes. `[INFERRED]`
- The display aspect patch changed `get_movie_aspect` (`0x1_1D06_1EE0`) and its caller at `0x1_1CF7_8234`/`…82A4` to return 3:2 (`0x200`) instead of 16:9 for every 16:9 quality, and XPan (`0x900`) for the XPan modes. Stock returns `0x200` only for the 24 to 30p 3:2 qualities (`0x138`–`0x13D`, `0x1F8`–`0x1F9`) and never returns `0x900`. 21 callers branch on the value, e.g. a separate 3:2 display layout at `0x1_1D27_F574`. So the patch put the camera into 3:2 at 48 to 120p and XPan display states it never has in stock. It was never tested and is the only change that touches live view. `[INFERRED]`
- Also tried on the camera with the same data: 6K XPan 50/60p and Full height 48p do not crash, and XPan live view is still stretched. `[PROVEN]` XPan 50/60p writes the same moved 6-row slot (`0x1_1DD1_3452`), the same tile entry pointer and the same two menu names as 3K Open Gate 50/60p, so those are ruled out. Its display patch (`0x900`) matches no case in the callers and changed nothing visible; the 3:2 value takes real 3:2 branches. `[INFERRED]`
- Removed from all modes and from the Studio, Lightbulb OS and `mode_lab.py` allow-lists. The live view data tables (`LV_ASPECT`, `LV_MATCH`, literal pools) stay as tested in B23, so live view looks stretched again; recordings are not. `[PROVEN]` for the change itself, not tested on a camera yet.

## Recording modes: XPan 50/60p with 3K Open Gate 50/60p does not stop recording

- Reported on the camera: with both modes on (Studio 2.3.1 data), XPan 50/60p keeps recording after Stop. `[PROVEN]`
- Both modes rebuild the same 4K 59.94p/50p entries (`0xB5`, `0xB6`) at different sizes. The merge gave XPan the 154 shared cells it disagrees on, but 18 cells only 3K Open Gate writes stayed: 8 code words that set the 4K picture width to 2880 (`0x1_1CE5_9E50`, `0x1_1D15_3D94`, `0x1_1D2A_CC34`, `0x1_1D2A_EA18`, …), the 2-column tile table (`[2, 45]` at `0x1_1DD1_2624`) and its pointer, and two crop pairs. XPan leaves those at stock because 3840 is the stock 4K width, so its encoder settings said 3840 while the scaler and tiles said 2880. A frame that never completes would keep the encoder from stopping. `[INFERRED]`
- Studio and Lightbulb OS showed this pair as a hard conflict but let both be on. Now 18 pairs among 12 modes exclude each other (same rule in Studio's `merge_modes`, `gen_modes.py` and `k_mode_excl` in Lightbulb OS; a Studio test keeps them equal). Not tested on a camera yet.

## Recording modes one at a time: clips from 2026-12-04 and 12-05

- Clips `PS529016`–`PS529025`, each mode on its own: 3K Open Gate 50/60p (2880×1920, 59.94p, about 201 Mbps, two clips), 6K XPan 50/60p (3840×1600, 59.94p, 203 Mbps), Full height 48p (2560×1920, 48p, 199 Mbps), full-frame 12-bit 4K 48p (3840×2160, 203 Mbps), 2K Open Gate 120p (1920×1280, 119.88p, 162 Mbps). All H.265 Main 10 4:2:0, square pixels, 24-bit PCM. A full decode gives no errors, no frame is missing, and every file is closed. `[PROVEN]`
- Not tested: 3K Open Gate 48p, the 50p entries, 2K Open Gate 100p.

## Full height 48p: the center strip is still there

- In every Full height clip on the card (`PS528964` 2 Dec to `PS529023` 5 Dec), the edges at x=1280 and x=1288 are 3 to 10× stronger than nearby columns. No other mode shows this. `[PROVEN]`
- Measured on `PS529023` (48 frames, vertical detail of each column): columns 1280–1287 match columns 1312–1319 (correlation 0.96–0.97, more than neighbouring columns at 0.91). Column 1279 matches column 1288 (0.855; neighbours 0.912, 9 px apart 0.709). So the right half starts 8 px late, and the gap holds a copy of the picture 32 px to the right (8 columns of the image are lost). The fire clip shows flames jumping at both edges of the strip. `[PROVEN]`
- The 5312-wide crop (half 1328, 16 px aligned) from v8 did not change it: the strip is the same before and after. `[PROVEN]`
- `0x1_1D2A_ED00` (where the mode puts 5312 → 2560) only hands sizes to callers that work out scale ratios (`in × 1024 / out`, e.g. `0x1_1D2A_F000`). It does not place the halves. `[INFERRED]` from the code.
- The encoder tile tables split stock 3.3K unevenly (`33KA` 1632 | 1696, `33KB` 1664 | 1664), and 3K Open Gate uses a split the 4K path never had (1440 | 1440) without a seam. So a tile split that differs from stock is not the cause by itself. `[INFERRED]`
- 106 code sites load or compare 3328, 2496, 3536 or 2656; the mode patches 10. 3K Open Gate also leaves most 4K sites at stock and is clean, so an unpatched site alone does not explain it. `[UNKNOWN]` which one places the right half.
- Next test on the camera: move the tile split of Full height to 1248 | 1312. If the strip moves to x=1248, it comes from the encoder side; if it stays at 1280, from the image pipe's halves.

## Patches and modes that can't be on together

- Byte by byte over Studio's catalogs: the 10 processing patches share no memory with any mode or other patch. Each patched code place exists once in the firmware (48 bytes around each matched once; `r2y_edge`'s two identical copies are both patched), so they also act in the extra modes. `[PROVEN]` for the data, `[INFERRED]` that the extra modes go through the same functions.
- Patch and mode with different values in the same cells (all whole cells, none live-view only): CinemaScope 4K 48/60p, second choice, with 3K Open Gate 48p, 3K Open Gate 50/60p, 6K XPan 50/60p; 6K CinemaScope with 6K XPan 24p; Open Gate Size with 3K Open Gate 24p. Patch with patch: 6K CinemaScope FAST and Sensor Lab choices 2–7 (sensor mode at `0x1_1EAD_A6C8`). Before, the mode won the shared cells and the patch still wrote the rest, like the XPan + Open Gate case. Now they exclude each other in Studio and Lightbulb OS (the OS works it out from its own patch data). `[PROVEN]` for the overlap.
- The "soft" rule (live view only) covered `0x1_1EAB_EF00`–`F1B0`, copied from the write window. From `0x1_1EAB_EFE0` that is the sensor crop table. 6K XPan 48p (5952×2208) and the Full HD-based modes (2K Open Gate 5952×3968, CinemaScope 5760×2304, UltraScope 5760×1920) share the full-frame 16:9 crops, so the loser recorded the other's crop. The soft range now ends at `0x1_1EAB_EFE0`: 4 more pairs, 22 in all. `[PROVEN]` for the overlap, not tested on a camera.

## 6K XPan 50/60p stops after a few seconds

- At 59.94p the recording ran for a few seconds, then the camera showed its message to switch it off and on. Reported from the camera on 2026-12-05; no clip or log from this test has been read yet. The earlier clip from 12-04/05 recorded and stopped cleanly. `[PROVEN]` that it happens, `[UNKNOWN]` how long a recording lasts and whether 50p does the same.
- It is the camera's own message, not a crash: the camera keeps running and records again after the power switch. So the firmware caught an error in the recording chain and stopped the recording itself. `[PROVEN]` from the camera.
- Probably not the card: the earlier XPan clip had 203 Mbps, the same as 3K Open Gate 60p on the same card (201 Mbps), and a card that is too slow gets the camera's card-speed message instead. `[INFERRED]`
- The mode reads the sensor at 6064×2360, no binning (sensor mode `0x0B`). At 59.94p that is about 858 million pixels per second. Stock 6K 29.97p reads 6064×4040, about 734 million; 3K Open Gate 60p bins 2×2 before the image pipe. So XPan 60p asks about 17% more of the image pipe than any stock mode. A pipe that falls behind slowly and fills its buffers would stop after seconds, not at once. `[INFERRED]`
- 50p is about 715 million pixels per second and 48p about 687 million, both below stock 6K. `[UNKNOWN]` until tested.
- The mode moves to Experimental in Studio and Lightbulb OS; its writes and its position in the mode order stay the same.
- Next test on the camera: 6K XPan 50p for a minute, then 48p. Keep the card's `DATA` logs and the clip.

## R2Y edge shadow words: the camera keeps rewriting them

- Studio reported `r2y_edge` as "did not read back correctly" (2026-12-05). The three shadow words at `0x1_17D1_A518` (high), `…A520` (low) and `…A528` (medium) are not only the enable bit. `[PROVEN]`
- Bit 0 is the enable. Only the two `bfxil` sites of each edge write it, the tuning path (`0x1_1DAB_F618` and its medium and low twins) and the setup path (`0x1_1DAB_F28C` and twins); `r2y_edge` patches all six. Found by following every load of a pointer to these words in `0x1_1DAB_2000`–`0x1_1DAC_8000`. `[PROVEN]`
- The rest changes with the camera's settings: bits 1 and 2 and the strength in byte 3 (both paths), byte 2 (four 2-bit fields, setup path), bits 0 and 1 of byte 1 (small setters at `0x1_1DAB_3370` to `…3500`). The words read `0x05110004`, `0x00110004`, `0x08110005` in the 11-28 dump and `0x05110005`, `0x00550005`, `0x08550005` in a backup from 12-03. `[PROVEN]`
- The other functions that load these pointers (`0x1_1DAC_23D4`, `0x1_1DAC_609C`, `0x1_1DAC_3E9C` and their twins) only read them. `[PROVEN]`
- Studio compared and restored the whole word. Any change by the camera between the write and the read-back counted as a failure, and Restore put back old values for the camera's own fields. Studio and Lightbulb OS now compare and restore only the bits a read-modify-write patch owns (bit 0 here). `[PROVEN]` by tests, not yet on the camera.

## 6K XPan files are stretched vertically

- Measured on clips where the camera did not move between modes (books, 2026-12-03 20:01–20:11; stove, 12-05 00:03–00:06). A region of one clip is searched in the other over size and over the ratio of horizontal to vertical scale. Ratio 1.000 means the same shape. `[PROVEN]`

| From | To | Match | Vertical scale | Horizontal / vertical |
|---|---|---|---|---|
| stock 4K 30p (9006) | stock 4K 30p (9007), control | 0.988 | 0.999 | 1.001 |
| stock 4K 30p (9006) | stock 6K Open Gate (9004), control | 0.967 | 1.557 | 1.001 |
| stock 4K 30p (9006) | 6K XPan 48p 3840×1600 (9009) | 0.990 | 1.133 | **0.889** |
| stock 6K Open Gate (9004) | 6K XPan 48p 3840×1600 (9009) | 0.968 | 0.726 | **0.891** |
| full-frame 12-bit 4K 48p (9024) | 6K XPan 60p 3840×1600 (9022) | 0.945 | 1.171 | **0.894** |
| full-frame 12-bit 4K 48p (9024) | Full height 48p (9023) | 0.954 | 0.704 | 1.026 |
| full-frame 12-bit 4K 48p (9024) | 2K Open Gate 120p (9025) | 0.931 | 0.439 | 0.988 |

- The camera scales the mode's crop-table size to the file size, separately in each direction. XPan writes a 5952×2208 crop (2.70:1) and records 3840×1600 (2.40:1): horizontal 3840/5952 = 0.645, vertical 1600/2208 = 0.725, ratio 0.890. Against stock 6K Open Gate the measured scales are 0.647 and 0.726. `[PROVEN]`
- So XPan files have the full sensor width, but the picture is 12% too tall. The 4096×1728 entry uses the same crop, ratio 0.879. `[INFERRED]` from the same rule; no clip with a still camera.
- B23's "the recordings are not stretched" and the mode descriptions' "unstretched" are wrong for XPan 48p and 50/60p.
- The other modes write a crop with the same shape as the file: 3K Open Gate and 2K Open Gate 5952×3968, Full height 5312×3984, full-frame 12-bit 4K 5952×3348, 3K CinemaScope 5760×2304, 3K UltraScope 5760×1920, XPan 24p 5952×2304 at 1:1. `[INFERRED]` correct; Full height and 2K Open Gate measured within 3% on the stove clips, CinemaScope and UltraScope not measured (no clips with a still camera).
- Existing XPan files can be fixed without re-encoding by marking the pixels 155:138 wide (3840×1600) or 837:736 (4096×1728), which displays 2.70:1: `ffmpeg -i IN.MOV -map 0:v -map 0:a -c copy -bsf:v hevc_metadata=sample_aspect_ratio=155/138 -aspect 5952:2208 OUT.MOV`.

## XPan 48p clips (`PS529050`–`PS529056`, 2026-12-06): UHD fixed, C4K hardcoded `4128×2176` crop found

- Measured on a planar drawn circle on the floor (controls 55/56: `W/H = 0.988` / `1.013`): `[PROVEN]`
  - Clip 50 (old `6k_xpan_48p`, `3840×1600`): `W/H = 0.927` (`-7.4%` H / `+8.0%` V, vertical stretch confirmed).
  - Clip 51 (`6k_xpan240_48p`, UHD `3840×1600`): `W/H = 0.972` (`-2.9%`, neutral — **fixed!**).
  - Clip 53 (`6k_xpan83_48p`, UHD `3840×1440`): `W/H = 1.022` (`+2.2%`, neutral — **fixed!**).
  - Clip 52 (`6k_xpan240_48p`, C4K `4096×1728`): `W/H = 1.270` (`+27.0%` horizontal stretch + ~1.4× zoom-in).
  - Clip 54 (`6k_xpan83_48p`, C4K `4096×1536`): `W/H = 1.340` (`+33.9%` horizontal stretch + ~1.4× zoom-in).
- **Root cause for C4K (`0x0094`) found in `rtdump.bin`:** the APS-C (`grp=5`) crop getter `0x1_1D2A_C3C0` (single caller `0x1_1D2A_CA88`) checks for C4K at `0x1_1D2A_C3E0..C3E8` and branches to hardcoded `0x1_1D2A_C41C: mov w0, #4128` / `0x1_1D2A_C424: mov w0, #2176`, completely bypassing `ISP_CROP[grp=5][4]` (`0x1_1EAB_F118`). `[PROVEN]`
  - `(4096/4128) / (1728/2176) = 1.250` (`+25%` H stretch, matches Clip 52's `+27%` + zoom-in).
  - `(4096/4128) / (1536/2176) = 1.406` (`+41%` H stretch, matches Clip 54's `+34%` ring / `+42%` cap + zoom-in).
- **Fix:** `_xpan48_ops` now also patches `0x1_1D2A_C41C` (`crop_c4k[0]`: `5456` for 2.40:1, `5952` for 8:3) and `0x1_1D2A_C424` (`crop_c4k[1]`: `2304` for 2.40:1, `2232` for 8:3).
- **Live-view aspect patch (`lv_aspect`) removed:** overriding `0x1_1D2A_E4F0/518` & `0x1_1D2A_AA2C` (`aspect_to_wh`) had little visible effect on the LCD live-view image (that path mainly drives frame/guide overlays, while the live-view compositor uses a separate path). Removed so there is no extra separate live-view patch to toggle. `[PROVEN]` from camera test.

## XPan 48p retest (`PS529057`–`PS529061`, 2026-12-06): all 4 variants confirmed neutral

- Top-down circular reference (black cap, 3-frame ellipse mean, plus faint floor-ring cross-check `1.015 / 1.011 / 1.011` on clips 58/59/61): `[PROVEN]`
  - Clip 57 (`5952×3968`, 6K Open Gate reference): `W/H = 0.9889` (`0.0%` baseline, unstretched within `1.1%`).
  - Clip 58 (`6k_xpan240_48p`, UHD `3840×1600`): `W/H = 0.9940` (`+0.5%` vs OG, neutral).
  - Clip 59 (`6k_xpan240_48p`, C4K `4096×1728`): `W/H = 0.9939` (`+0.5%` vs OG, fixed from `1.270`).
  - Clip 60 (`6k_xpan83_48p`, UHD `3840×1440`): `W/H = 0.9955` (`+0.7%` vs OG, neutral).
  - Clip 61 (`6k_xpan83_48p`, C4K `4096×1536`): `W/H = 0.9982` (`+0.9%` vs OG, fixed from `1.340`).
- Checked all 6 code references to `ISP_CROP` (`0x1_1EAB_EFE0`) in `rtdump.bin` (`0x1_1D2A_C438`, `D010`, `D4B8`, `D610`, `E640`, `E6D8`): only the APS-C C4K (`0x0094`) path at `0x1_1D2A_C41C`/`C424` bypassed the table for video recording. All other recording modes (`6k_xpan_24p`, `3k_og_*`, `full_height_48p`, `ff_12bit_48p`, `2k_og_*`, `3k_scope_hfr`, `3k_ultra_hfr`) read `ISP_CROP` directly with matching crop-to-file ratios. `[PROVEN]`
- Promoted `6k_xpan240_48p` and `6k_xpan83_48p` out of Experimental into Tested in Studio 2.4.0 / Lightbulb OS 1.7, and retired the obsolete 12%-stretched `6k_xpan_48p` and `6k_xpan_60p` from Studio/OS (`30` modes total). `6k_xpan240_60p` and `6k_xpan83_60p` stay in Experimental until 50p/59.94p stability is tested.

## True Live View candidates on `nightly` (2026-12-06, `rtdump.elf` + `s5unlockv2` comparison)

- Compared `s5unlockv2`'s working live-view letterboxing (`hook_lv` at `0x0679FA9A` on S5, remapping packed `(h<<16)|w` aspect `16:9`/`256:135` without touching `get_movie_aspect`) against S5 II FW 3.7 `rtdump.elf`: `[PROVEN]` in code, `[UNKNOWN]` on camera.
- Full S5 II live-view display plane chain:
  `0x1_1D37_5800` (aspect enum) -> `0x1_1D36_3B20` (maps enum to `(w,h)`, only 2 callers `0x1_1D25_53E0/524`, no `0x900` case: `0x600 -> 256:135` at `B5C/B64`, default `-> 16:9` at `BB4/BBC`) -> `0x1_1D25_07A0` -> `0x1_1D14_8720` (IPC to `img_ctrl_mon_sub.c`) -> `0x1_1D32_54E0` (`panel_calc_rect`, called 4× for LCD/EVF/HDMI) -> `0x1_1D32_5440` (`disp_letterbox_wrapper`, 10 live-view callers) -> `0x1_1D32_5370` (`calc_letterbox_rect`, computes centered letterbox/pillarbox plane rect from `x1=(panel_h<<32)|panel_w` and `x2=(content_h<<32)|content_w`).
- Bundled both candidates into `_lv_aspect_ops()` on `nightly` (applied automatically with each XPan / Open Gate / Scope mode; `get_movie_aspect` stays stock):
  1. `0x1_1D36_3B5C/64/B4/BC` (4 `code32` words): sets monitor-IPC `16:9` and `256:135` outputs to `(asp_w, asp_h)` / `(c4k_w, c4k_h)`.
  2. `0x1_1D32_5444..5474` (13 `code32` words in-place inside `disp_letterbox_wrapper`'s dead `{0,0}` check): remaps incoming `x2 == (9<<32)|16` and `(135<<32)|256` to the mode's aspect ratio before branching to `0x1_1D32_54B4` (`bl 0x11d325370`). Both ranges marked soft in `soft_cell()`.
- **Camera verification (`nightly 2.4.0.5`):** Confirmed working on real S5 II hardware — live view displays correct aspect ratio and off-aspect recordings decode cleanly. Promoted to `main` as **Studio 2.4.1 / Lightbulb OS 1.7.1**.

### 2026-12-06 — Direct Internal Bayer RAW (`IO_PRO` SEN/SRO/B2B Map + Workbench `4:RAW LAB`)
- Deprioritized ProRes RAW (`0x0158`) in favor of Direct Internal Bayer RAW (`SEN`/`SRO`/`B2B` → `P2M`/`PWCH` → DDR → SD).
- Verified exact FW 3.7 MMIO bases and offsets from embedded `dump_SEN_SENTOP`, `dump_SEN_P2M0`, `dump_SEN_PWCH0`, `dump_SRO_SROTOP`, `dump_SRO_P2M0`, `dump_SRO_PWCH0`, `dump_B2B_B2BTOP`, `IM_PRO_SROTOP_Ctrl` (`0x11DAACDC0`), and `IM_PRO_SENTOP_Ctrl` (`0x11DAA7888`) — documented in `research/DIRECT_RAW_SRO_SEN_MAP.md`.
- Fixed wrong `S5II_IMPRO_SROTOP_BASE` (`0x16800000` → verified `0x16100000`) in `s5ii_os/include/lantern_mem.h` and register offset bugs (`P2MCTL +0x08`, `PWCHTRG +0x00`) in `s5ii_os/tools/raw_lab.py`.
- Added on-camera **Workbench → `4:RAW LAB`** tab in Lightbulb OS with:
  1. **Gate G1 Read-Only RAW HW Probe (`\DATA\RAWPROBE.TXT`)** — full read-only snapshot of `IMX410`, `SENTOP`, `SRO0..2_TOP`, `B2B0..2_TOP`, all `SEN`/`SRO`/`B2B` `P2M`/`PWCH` channels, and `B2R_PIPE0..1`.
  2. **Gate G3 Sustained DFS SD Write Benchmark (`\DATA\SDBENCH.TXT`)** — streams 32 MiB of non-compressible pseudo-random data via `kern_broker` timed at 24 MHz `CNTVCT_EL0` (integer-only math, zero FP/NEON), reporting sustained MB/s, worst chunk stall ms, and 2K/3K 24p RAW feasibility verdicts.
- Added `raw_lab.py parse-probe <RAWPROBE.TXT>` and `raw_lab.py unpack-raw <frame.bin> --out <frame.dng>` offline converters.

## 3K binned readout: aliasing, not shifted colour planes (2026-12-09)

- Question: are the stair-stepped diagonals and the shimmer on fine detail (RAW100, the yellow crane, 2984×1248, LOSSLESS10) caused by 2×2 binning putting the colour samples at uneven positions? Plain averaging of same-colour pixels 2 apart would move G1, G2 and B by half an output pixel against R, and every debayer would zig-zag. `[PROVEN]` no.
- Sub-pixel registration of the four planes (frames 0, 60, 120, against G1, plane-sample units): G2 +0.500 / −0.500, B 0.000 / −0.500, R +0.56 / −0.06. That is the even Bayer grid; plain averaging would give G2 +0.25 / −0.25. The sensor's binning keeps the centres even (weighted binning or an equivalent). `[PROVEN]`
- No line skipping either: high- to mid-frequency energy of G1 is about the same vertically and horizontally (y/x 0.75–0.93). `[PROVEN]` for this clip.
- So it is aliasing: no optical low-pass filter, and the binning passes detail up to the Bayer limit (G1 power at 0.35–0.5 cycles/sample is about 10% of 0.1–0.2). It folds back as false diagonals, stair steps and false colour that move with the image. `[PROVEN]` from the spectra and the crops.
- Studio's answer is the export option **Anti-alias** (Off / Light / Strong, `s5rv_antialias`). It demosaics (Malvar–He–Cutler), low-passes luma just below the Bayer limit ([a, 1−2a, a], a = 0.125 / 0.25), smooths colour ratios (Gaussian σ 1), writes the same Bayer mosaic back, and keeps the original pixel where the detail is within the noise (flat areas and grain stay as recorded) and within 6 px of clipped pixels. On RAW100 the false colour on the crane and the wires is gone, and Light keeps most of the sharpness. It cannot remove aliasing that folded far down; a diffusion filter on the lens prevents it.

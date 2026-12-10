# Panasonic Lumix DC-S5 II (`MC8223`) — Firmware Research & Unlocking Dossier

*Compiled & Updated: November 27, 2026 (Consolidated from `s5-unlocker`, `lumix-g97-reverse`, `lumix-fullframe-reverse`, direct binary diffing of `S5m2_V37.bin` vs. `S5m2XV27.bin`, and the live native-Doom / memory-map / timing studies)*

---

## 1. Executive Summary

- **No public S5 II unlock exists yet**, and analyzing all three local repositories together with official `S5m2_V37.bin` (`MC8223`) and `S5m2XV27.bin` (`MC8223X`) firmware images establishes four major facts:
  1. **Exact Silicon & Dual-OS Architecture Proven (Full DTB Decompiled — `s5ii_dtb.dts`):** Although `.UPD` partition names on S5 II/S5 IIX/S9 no longer list `zimage`/`rootfs` separately, live DRAM inspection and dumping the complete 26,388-byte Device Tree proved the **L² Venus Engine** is a **Socionext Milbeaut M20V (`SC2006`)** (`socionext,sc2006`, board **`socionext,pvc04v-MC8223-2ND`**) with **quad-core ARM Cortex-A53 (AArch64)** running asymmetric multiprocessing (AMP):
     - **Cores 0–2 (`status = "disabled"` in Linux DTB):** **64-bit AArch64 T-Kernel SMP** RTOS (`VA 0x1_0F92_6000 .. 0x1_1464_E280` ~77.15 MB code/data, BSS `0x1_1464_E280 .. 0x1_17D3_47F0`, 66.35 MiB heap `0x1_17D3_4800 .. 0x1_1BF9_0500`, plus a secondary `17.7+ MB` application code region at `0x1_1CA3_9000 .. 0x1_1DB1_9000+` reached via linker veneers).
     - **Core 3 (`status = "okay"` in Linux DTB, `nr_cpu=1`, `nokaslr`, 160 MiB RAM `0x4_0370_0000`):** 64-bit AArch64 Linux (`0xFFFFFF80_xxxxxxxx`), complete with verified `zboot` stub (`0x1_0018_0000`), gzipped `Image.gz` (`0x1_0020_0000`, 5.37 MB), FDT `DTB` (`0x1_0129_0000`, `26,388 B`), `rootfs1` SquashFS (`0x1_012A_0000`, 3.38 MB, `/dev/mtdblock0`), and `rootfs2` SquashFS (`0x1_016A_0000`, 18.18 MB, `/dev/mtdblock1`) — all built Jan 22, 2026!
     - **On-chip accelerators & I/O confirmed in DTB:** CEVA XM6 Vision DSP (`0x1c000000`), VeriSilicon VIP CNN/NPU (`verisilicon,vip-device`), Synopsys DWC3 USB 3.1 DRD (`0x19880000`), eMMC 5.0 HS400 (`0x19810000`), SDHCI 3.0 (`0x19830000`), dual PCIe RC (`0x1b000000`/`0x1b400000`), 8× USIO UARTs (`0xe700000..0xe700070`; `serial1 = 0xe700070` @ `115200n8`), and a **180 MiB RTOS↔Linux shared video ring buffer** (`0x4_C27E_0000`)!
     - **On-flash storage is plaintext at rest:** `loader1` reads these segments directly from flash into LPDDR4 with no AES step; encryption applies only to `.UPD` update packages.
  2. **Empirical `S5m2_V37.bin` vs. `S5m2XV27.bin` diff proves 48/58 partitions are byte-for-byte identical plaintext:** Both images are exactly `179,207,168` bytes, compiled **1 minute apart** (`02/10 20:18` vs. `02/10 20:19`). `loader1`, `osddata` (18.6 MB of UI fonts/icons/strings), all 7 `hm_d_nw_*` networking shards, and every DSP/ISP co-processor module are **100% identical** between S5 II and S5 IIX. Only **10 partitions** differ (`program`, `compress_pr`, 6× `postboot*_r`, `eep_fix`, `osdover`).
  3. **Offline `.UPD` decryption is definitively closed:** `lumix-fullframe-reverse` proved across 6 models and 21 scripts that all body data partitions use AES-CTR-class encryption with per-model + per-partition subkeys, unique 12-byte nonces, zero plaintext leaks (`boot` is all `0xFF`, `loader2`/`loader3` are 0 bytes on S5 II), plus an **ECDSA P-256 signature** at `+0x220`.
  4. **CONFIRMED LIVE BREAKTHROUGH — MAIN LPDDR4 DRAM (>4 GiB) READABLE VIA `op 0x75` + FULL EL3 BOOTLOADER & MMU MAP RECOVERED ON S5 II FW 3.7 (`04DA:2370`):** Live testing on a physical **DC-S5 II (`MC8223`) running stock FW 3.7** confirmed:
     - Entry combo: **`PLAYBACK` + `AF ON` + Power ON** exposes `04DA:2370` (`ff/a0/b0`, endpoints `OUT 0x01`, `BULK-IN 0x81`, `INT-IN 0x82`).
     - Sustained high-speed reads with **zero G97 crash wall**: `0x5C` 1 KiB block reads at **~373 KiB/s** (`< 4 GiB`), and `0x35`/`0x75` 2-byte reads at **~398 cmd/s (~800 B/s)**.
     - **SoC & multi-OS architecture empirically identified:** Quad-core **Socionext Milbeaut AArch64 (ARM64)** SoC (`MILBEAUT`, `ddrphy_*`). Cores 0–2 run Panasonic's 64-bit RTOS (`VA 0x1_0000_0000+` cached LPDDR4 = `PA 0x4_0000_0000+`); Core 3 runs a 64-bit **AArch64 Linux kernel** (`0xFFFFFF80_xxxxxxxx`).
     - **4 GiB barrier broken via `op 0x75`:** While legacy `0x9B` and `0x5C` truncate to 32-bit `< 4 GiB`, **`op 0x75` directly reads main LPDDR4 DRAM above 4 GiB using `VA = 0x00000001_00000000 + 2 * index`** (up to 8 GiB!). Reading `idx = 0x07c93000` (`VA 0x1_0F92_6000`, EL1 RTOS entry) returned `a0 00` — the exact first halfword of `a0 00 38 d5` (`mrs x0, MPIDR_EL1`) seen in the SRAM copy at `0x0840cb90`!
  5. **CONFIRMED LIVE (2026-11-27) — VOLATILE CODE EXECUTION & NATIVE DOOM ON THE S5 II:** The temporary Service Mode `op 0x66` handler (`0x1_1FCF_02D0`) can be armed for one shot to jump into the 720-byte cave (`0x1_1FCF_0000..02CF`). A 496-byte Stage-1 loader DFS-loads `\DOOM.TXT` from SD into `0x1_C440_0000`, invalidates D/I-cache, switches to a dedicated 4 MiB stack, and runs a **native AArch64 `doomgeneric` port** at 720×480 CLUT8 on the Port-2 GR0 plane. The full 28,795,076-byte Freedoom WAD auto-loads over DFS; the stock buttons drive the game through a verified `TSK4302` hook (`0x1_1D0A_BA10`, stock word `0x97FFFCAC`); the center AF-focus overlay is hidden through the OSAL-safe DISP mailbox `0x1_1DA3_ED30` (`0x17→0x07`); and **`DISP+Q` exits cleanly and restores the stock OSD (`0x07→0x17`)**. Everything is volatile — a battery pull restores stock. This establishes a proven arbitrary-code-execution and full-screen homebrew path on the S5 II, achieved strictly without flash/EEPROM/boot-chain writes.
- **Unlock goals reality check (Internal RAW & XPAN vs. dormant RTOS features):**
  - **Dormant RTOS settings/modes** (e.g., recording-cap tweaks or any features compiled into the shared S5 II/IIX RTOS) are the closest match to a `s5-unlocker`-style **volatile RAM patch** — *if* the `04DA:2370` protocol responds and decrypted RAM can be read.
  - **Internal RAW video (to SD/SSD)** and **6K XPAN 48p/60p video** require **custom code execution**. The volatile DRAM code-loading path is now proven on the S5 II; the stock firmware has neither an internal RAW encoder nor a stock 6K 65:24 48p/60p mode. No SD boot hook has been found yet (T6/T12); the stock SD firmware updater is a separate, user-triggered flash path.
- **Scope:** interoperability and homebrew on FW 3.7. `0x9C` writes and S5 Mark I / G97 addresses do not match the S5 II.

---

## 2. Target Feature Feasibility Matrix (S5 II `MC8223`)

The S5 II (`MC8223`) and S5 IIX (`MC8223X`) share identical hardware (24.2 MP full-frame PDAF sensor, L² Venus Engine, active cooling fan, dual UHS-II SD slots, USB-C 10 Gbps) — now further backed by 48/58 identical firmware partitions.

| Target Feature | Status on Stock S5 II | Requires What Mechanism? | Feasibility Assessment |
| :--- | :--- | :--- | :--- |
| **External 12-bit HDMI RAW** (ProRes RAW / BRAW via Atomos/BM) | Stock external-recorder output | Stock recorder configuration | Not covered here. |
| **Recording / Thermal Timer Caps** (e.g., 30-min stop on 6K/29.97p in Standard thermal mode) | Stock software limit | **Volatile RAM patch** (return-value patch like S5M1 `0x868261B6`) | **High** — volatile code execution and the full DRAM map are now proven; the patch no longer depends on firmware dumpability. Hardware thermal shutdown must stay intact. |
| **65:24 XPAN Stills** | **Already built into stock S5 II** (Photo Aspect Ratio `65:24` with letterboxed framing + full 3:2 RAW) | None needed | **Already available.** |
| **6K XPAN Video (65:24 full-width 48p / 60p)** | Not in stock S5 II or S5 IIX (full-width 6K/4K capped at 30p; 60p forces APS-C crop) | **Custom code execution** (sensor vertical-crop readout registers + custom encoder setup) | **Medium (long-term).** The volatile code-execution entry is now proven, so this is a sensor-readout/encoder engineering task rather than an entry problem. Physically proven on the same 24.2 MP sensor in the S9 (reading ~2200 vertical lines instead of ~4000 cuts readout time enough for 48–60 fps), but unlikely to be a dormant stock menu entry. |
| **Internal RAW Video to SD / USB-SSD** (e.g., 3K 10/12-bit lossless compressed RAW) | Not in stock S5 II or S5 IIX (no stock internal RAW encoder) | **Custom code execution** (hooking ISP/DMA RAW buffer + custom software compressor + SD/SSD writer) | **Hardest (long-term).** Proven possible on the S9 by Magic Lumix; the S5 II's active fan + dual UHS-II slots + USB-SSD hardware make it an even better host now that a volatile L² code-execution entry is proven. The hard parts remain the ISP/DMA RAW tap, encoder, and writer. |
| **Dormant Video / Bitrate / Hardware Capabilities** (e.g., bitrate tuning, dormant menu modes in shared RTOS) | All UI assets (`osddata`), DSP modules, and network shards are identical between S5 II and S5 IIX; runtime differences live in `program`/`compress_pr`/`postboot*_r`/`eep_fix` | **Volatile RAM patch** (if dormant tables exist in S5 II RTOS) | **High to Medium** — live RAM inspection and volatile patching are now proven; the remaining work is identifying the dormant tables and their safe write contexts. |
| **Full-height uncropped 4K 60p / 6K 60p** | Not supported | **Hardware-limited** (sensor full-height readout speed ceiling) | **Not unlockable in software.** |

---

## 3. Direct Binary Analysis: `S5m2_V37.bin` (`MC8223`) vs. `S5m2XV27.bin` (`MC8223X`)

Directly parsing both local firmware images (`179,207,168` bytes each, `CRC32` verified, 58 partitions, exact 1:1 matching offsets and allocated sizes):

| Header Field | `S5m2_V37.bin` (S5 II) | `S5m2XV27.bin` (S5 IIX) | Meaning |
| :--- | :--- | :--- | :--- |
| Model ID (`+0x00C`) | `MC8223` | `MC8223X` | Outside CRC32 coverage (`0x200..EOF`) |
| Build Timestamp (`+0x024`, BCD) | `0x02102018` (`02/10 20:18`) | `0x02102019` (`02/10 20:19`) | Built **1 minute apart** from the same release batch |
| ECDSA P-256 Sig (`+0x220`) | Unique 64-byte `(r \|\| s)` | Unique 64-byte `(r \|\| s)` | Covers image; blocks offline firmware modification |
| Partition Table (`+0x2DC`) | 58 entries × 92 bytes (`0x5C`) | 58 entries × 92 bytes (`0x5C`) | Identical names, offsets, sizes, flags, and flash tags |

### Plaintext SHA-256 Diff Across All 58 Partitions (No Decryption Needed)
Because every entry's 32-byte digest at `+0x2C` is **`SHA-256(plaintext)`**, comparing stored digests across the two images reveals exact plaintext parity without breaking AES:

- **48 / 58 partitions have IDENTICAL plaintext SHA-256:**
  - `boot` (5,632 B — verified all `0xFF`, flash-erased placeholder) & `loader1` (131,072 B — **identical bootloader**)
  - `loader2`, `loader3`, `storage` (all 0 bytes on S5 II / S5 IIX)
  - **`osddata` (18,612,224 B — identical UI strings, fonts, and icons!)** — every S5 IIX UI asset already ships in S5 II firmware
  - **All 7 network/streaming shards** (`hm_d_nw_1st` through `hm_d_nw_7th`, 1,441,792 B each ≈ 10.1 MB total)
  - **All DSP / ISP / host co-processor modules** (`hm_c_ddr`, `hm_d_ddr`, `hr_c_prog`, `hr_d_prog`, `hr_c_ddr`, `dsp_kizu_c/d`, `dsp_eisldc_c/d`, `raw_kizu_c/d`)
  - `postboot2_r` (131 KB), `postboot4_r` (131 KB), `usbcharge`, `music`, `pzm_data`, `xtk`, `lut_data`/`lut2_data`, `grid_data`, `kizu_data`/`vkizu_data`, `wifi_info`/`wifi2_info`, `menu_save`, `history`, `lens_hist`, and EEPROM partitions `eep_ow_a/b`, `eep_adj`, `eep_act_a/b`, `eep_exp_a/b`.
- **ONLY 10 / 58 partitions differ in plaintext SHA-256** (every single one has **identical allocated size**, and `eep_fix` even shares the **exact same 31,232-byte** effective payload length before zero-padding):

| # | Partition | Allocated Size | Notes |
| :---: | :--- | ---: | :--- |
| 5 | **`program`** | 46,923,776 B (44.75 MiB) | Main RTOS firmware (3× larger than S5M1's ~15 MB) |
| 6 | **`compress_pr`** | 16,777,216 B (16.00 MiB) | Compressed program segment |
| 7, 12 | **`postboot1_r`** (×2) | 6,553,600 B / 6,160,384 B | Post-boot code modules (two groups) |
| 9, 13 | **`postboot3_r`** (×2) | 8,257,536 B / 13,893,632 B | Post-boot code modules |
| 11, 14 | **`postboot5_r`** (×2) | 1,835,008 B / 1,703,936 B | Post-boot code modules |
| 18 | **`eep_fix`** | 131,072 B (**31,232 B** non-zero in both) | **Fixed EEPROM defaults / model identity & feature config** |
| 26 | **`osdover`** | 16,252,928 B (15.50 MiB) | UI overlay/layout (likely model splash + menu definitions) |

### Resolved Technical Details from `lumix-fullframe-reverse`
- **Offset discrepancy resolved (`0x2DC` vs. `0x2EC`):** Each 92-byte entry begins at `0x2DC` (`+0x00..+0x0F` header/boot metadata, `+0x10..+0x1C` 13B name, `+0x1D..+0x1F` 3B flash block address tag, `+0x20..+0x2B` size/offset/flags, `+0x2C..+0x4B` plaintext SHA-256, `+0x4C..+0x57` 12B nonce). `lumix-g97-reverse/pana_unpack.py` used `0x2EC = 0x2DC + 0x10`, simply skipping entry 0's leading 16 bytes and shifting all field offsets by `-0x10`.
- **Flash block address tag (`+0x1D..+0x1F`):** The 3 bytes after the 13-byte partition name encode the flash address (`0x16xxxx` system area vs. `0x7Axxxx` data area, with bytes `[+0x1E..+0x1F]` incrementing in exact 64 KiB blocks matching each partition's size — explaining why `grid_data`/`vkizu_data`/`lut2_data` data starts align to `N×0x10000 + 0x7A00`).
- **Tooling note:** `lumix-fullframe-reverse/tools/pana_unpack.py` slices `self.data[p.offset:p.offset+p.size]` without adding `+0x200`, whereas `analysis/body/` scripts and `lumix-g97-reverse/pana_unpack.py` correctly use `file_offset = 0x200 + p.offset`.
- **Platform evolution (from `06-multi-model-comparison.md`):**
  - **Old platform (S1 / S1H / S5 / G97):** ~90–103 MB, dual-OS (embedded Linux `zboot`/`dtb`/`zimage`/`rootfs1..2` + 9–16 MB RTOS `program` + `apu0_*`).
  - **New L² platform (S5 II / S5 IIX / S9):** ~173–179 MB, **no Linux** (`zimage`/`rootfs` removed), unified in-house RTOS (`46.9 MB program` + `16.8 MB compress_pr` + `postboot*_r`) + `hm_*`/`hr_*`/`dsp_*` co-processor modules.
  - **S9 (`MC8259`, 172.9 MB, 55 parts) vs. S5 II (`MC8223`, 179.2 MB, 58 parts):** Same L² architecture; S9 merges `lut_data`+`lut2_data` into one 8,576 KB partition, drops `grid_data` and `music`, and adds `dsh_adj`.

---

## 4. Comparative Analysis of All Three Local Repositories

| Dimension | `s5-unlocker` | `lumix-g97-reverse` | `lumix-fullframe-reverse` |
| :--- | :--- | :--- | :--- |
| **Target Body** | DC-S5 Mark I (`MC801`, FW 2.9) | DC-G97 (`MC3241`, FW 1.12 / V1.3) | **DC-S5 II (`MC8223`), S5 IIX (`MC8223X`)**, S9, S5, S1, S1H + L-Mount lenses |
| **Platform / ISA** | Old platform · 32-bit ARM Thumb-1/2 | Old platform · 32-bit ARM Thumb-2 | **New L² RTOS platform** (body) + Cortex-M Thumb (`.plf` lenses) |
| **Static `.UPD` RE** | None (relied on prior RAM dump) | `pana_unpack.py` + `lumix_decrypt.py` (SHA-256 oracle) | **Exhaustive:** 21 scripts across 6 models; proved AES-CTR per-model/partition keys + ECDSA P-256 |
| **Service USB (`04DA:2370`)** | **Works (`PLAYBACK + AF/AE LOCK`)** · `0x9B`/`0x9C` volatile RAM patcher (19 halfwords, 13-anchor check, suspend-to-RAM persistence) | **Works (`DISP + AF/AE LOCK`)** · `0x9B`/`0x5C` 1 KiB block dumper, longevity tests (**crashes at ~40–75 cmds/session**) | **NEVER TESTED** |
| **MTP / PTP USB (`04DA:2382`)** | Not used | `lumix_usb_probe.py` & `ptp_pcap_decode.py` (dead end on G97 — no Tether mode) | **Tested on S5M2X via Windows WPD:** enumerated 3 vendor opcodes (`0x9102`, `0x9103`, `0x9104`); `0x9102` opened read context (256 KB buf, 0 B data); `0x9103`/`0x9104` untested |
| **Key Takeaway for S5 II** | Reusable **safety & patching architecture** (multi-anchor verify, read-back, Master ROM-in-RAM template for suspend survival, WebUSB/Android clients) | Reusable **Linux USB discovery & dumping toolkit** (`lumix_scan.py`, `lumix_try.py`, `lumix_native.py`, `lumix_usb_probe.py`, `ptp_pcap_decode.py`) | Definitive **S5 II/IIX container map**, **proof that static decryption is dead**, **MTP `0x9102`–`0x9104` baseline**, and **proof of S5 II ↔ IIX firmware parity** |

### Protocol Reference Summary (Both USB Attack Surfaces)

#### Surface 1 — Headless Service Dispatcher (`04DA:2370`, vendor class `ff/a0/b0`) — **CONFIRMED LIVE ON S5 II FW 3.7!**
- **Live Verification on DC-S5M2 (FW 3.7, Nov 24, 2026):**
  - **Entry combo confirmed:** Hold **`PLAYBACK` + `AF ON`** + Power **ON** *(same pattern as S5 Mark I; `DISP + AF ON` did not trigger `04DA:2370`)*.
  - `VID:PID = 04DA:2370`, `iProduct = DC-S5M2`, `bcdUSB = 2.10`, `bcdDevice = 1.00`, High Speed (480 Mbps).
  - `bNumConfigurations = 2` (Config 1: Bus Powered 500 mA; Config 2: Self Powered 0 mA), both exposing identical Interface 0: **`ff/a0/b0`** (`255/160/176`).
  - **S5 II Endpoints (shifted vs. G97/GX9!):** Bulk OUT **`0x01`** (512 B), Bulk IN **`0x81`** (512 B), Interrupt IN **`0x82`** (64 B).
  - **Protocol handshake, speed, & decrypted AArch64 RAM reads VERIFIED (`s5ii_usb_check.py`):**
    - `op 0x35`: `sel=0x10` did **200 / 200 reads OK in 0.50 s (`398.3 cmd/s`)** (all `0x0000`, zero crashes — no G97 ~40–75 read wall!). `--scan-sel` revealed `sel=0x21` returns factory EEPROM data (camera serial prefix in ASCII), `sel=0x00..0x42` (excluding `0x10`/`0x11`/`0x21`/`0x22`) returns a live ~100 Hz RTOS tick counter (`0x1310`→`0x1322`), and `sel=0x9e` hangs/times out.
    - `op 0x75`: **256 / 256 reads OK in 0.65 s (`395.5 cmd/s`)**, all `0xFFFF`.
    - `op 0x9B` & `op 0x5C` (**LIVE DECRYPTED AArch64 BOOTLOADER DUMPED AT 373.7 KiB/s!**):
      - `0x80000000` and `0x80208000` caused instant `[Errno 19]` USB disconnect (unmapped on L²).
      - **`0x00000000` and `0x08400000` are identical aliases** (on-chip boot SRAM): `+0x00` = `ldr x0, #0x08; br x0` → `0x08200000`; `+0x50..+0x90` = 64-bit pointers into `0x084002xx`.
      - **`0x08200000..0x0821FFFF` (128 KiB, `s5ii_08200000_256k.bin`):** Full decrypted **Socionext Milbeaut quad-core AArch64 EL3 bootloader** (`128/128` blocks in `0.39 s` = **`373.7 KiB/s`**; hit unmapped boundary at exact SRAM end `0x08220000`). Contains strings `MILBEAUT`, `ddrphy_quickboot start`, `ddrphy_fulltraining start`, `ddrphy_exit_retention start`.
      - **Hardware memory map & RTOS boot table recovered from `loader1` + `s5ii_08400000_64k.bin` (64 KiB dumped in 0.17 s at 369.4 KiB/s):**
        - `0x08200000..0x0821FFFF` (128 KiB): EL3 boot SRAM (`loader1`, `VBAR_EL3 = 0x0820C800`).
        - `0x08400000..0x0840FFFF` (64 KiB, aliased at `0x00000000`): Boot data/stack SRAM (`0x08400200` = **`0x00000004_0F926000`** main EL1 RTOS entry; `0x084001F0`/`0x084001F8` = **`0x00000004_00080C00`** Core 3 entry; `0x08400230` = `0x0840C974` boot-mode struct pointer; actual flash load table at `0x0840C990`; `0x0840D190`–`0x0840E190` = Core 0–3 EL3 stacks).
        - `0x0D150000` / `0x0DC00000` / `0x0DFF4000` / `0x11800000` / `0x14010000`: Milbeaut SoC MMIO peripherals.
        - **Complete Verified S5 II DRAM Segment Map (from `0x0840C990` boot table + live `--peek75` verification):**
          - **`0x1_0018_0000`** (`PA 0x4_0018_0000`, 302 KB): **AArch64 `zboot` / Linux EL2-EL1 stub** (`b +0x28; nop`, `mrs x1, CurrentEL`)
          - **`0x1_0020_0000`** (`PA 0x4_0020_0000`, 5.37 MB): **Gzipped AArch64 Linux Kernel `Image.gz`** (`1f 8b 08 08 ... "Image\0"`, built Jan 22, 2026)
          - **`0x1_0129_0000`** (`PA 0x4_0129_0000`, **26,388 B / `0x6714`**): **Complete Linux Device Tree Blob (`s5ii_dtb.bin` → `s5ii_dtb.dts`, 1,098 lines)** — dumped in a single session (`12,795` consecutive `op 0x75` reads with `--delay 0.005`, proving **no hard G97-style session cap**!). Key DTB facts:
            - Board/SoC: `socionext,pvc04v-MC8223-2ND` / `socionext,sc2006` (`milbeaut-m20v-2-ccu`), 4× `arm,cortex-a53` (`cpu@0..2` disabled for RTOS; `cpu@3` `okay` for Linux), `arm,psci-0.2`, `arm,gic-v3` (`0x0d000000`).
            - Linux `bootargs`: `rdinit=/sbin/finit root=/dev/mtdblock0 slram=slram0,0x4012A0000,+0x00400000,slram1,0x4016A0000,+0x02060000 rootwait nr_cpu=1 nokaslr loglevel=0 console=null` (`stdout-path = "serial1:115200n8"` → `usio_uart@e700070`).
            - Linux RAM (`memory@4,03700000`): `0x4_0370_0000`, size `160 MiB` (`0x0A00_0000`).
            - Shared IPC & media buffers (`shared_commem` / `snipcufs_rtos`, matching `loader1` `0x8200494`): `buf = 0x4_AC10_0000` (768 KB), `sync = 0x4_AC1C_0000`, **`video = 0x4_C27E_0000` (180 MiB)**, **`audio = 0x4_ACF0_8000` (1.5 MiB)**, IPCU mailboxes `0xc851000..0xc853000`.
            - Accelerators & I/O: CEVA XM6 DSP (`0x1c000000`, `0x1d000000`), VeriSilicon VIP CNN (`verisilicon,vip-device`), Synopsys DWC3 USB 3.1 DRD (`0x19880000`), eMMC 5.0 HS400 (`0x19810000`), SDHCI 3.0 (`0x19830000`, `okay`), dual PCIe RC (`0x1b000000`/`0x1b400000`).
          - **`0x1_012A_0000`** (`PA 0x4_012A_0000`, 3.38 MB, `slram0` 4 MiB): **SquashFS `rootfs1`** (`hsqs`, 982 inodes, 128 KB blocks, built Jan 22, 2026)
          - **`0x1_016A_0000`** (`PA 0x4_016A_0000`, 18.18 MB, `slram1` 32.375 MiB): **SquashFS `rootfs2`** (`hsqs`, 544 inodes, 128 KB blocks, built Jan 22, 2026)
          - **`0x1_0F92_6000 .. 0x1_1464_E280`** (`PA 0x4_0F92_6000+`, ~77.15 MB): **Main Panasonic 64-bit AArch64 RTOS** (`0x1_0F92_6000` EL1 boot stub, `0x1_0F93_6800` `VBAR_EL1`, `0x1_0F93_8020` → `b 0x1_0F98_8B90` C entry enabling FP/SIMD in `CPACR_EL1`).
          - **`0x1_0FBD_0000`**: **Live `TTBR0_EL1` L2 page table** (verified bit-for-bit against `0x0840CB90` builder!).
          - *Longevity verified:* `op 0x75` completed **12,795 consecutive reads in one session** with `--delay 0.005` + automatic retry (57 transient timeouts recovered cleanly, zero power-cycles required!).
        - **Exact EL1 MMU Virtual Memory Map decoded from `0x0840CB90..0x0840CFD8` (`TCR_EL1`: 64 KiB granule, 39-bit VA, `TTBR0_EL1 = 0x4_0FBD_0000`):**
          - `VA 0x00000000_00000000 .. 0x00000000_0FBBFFFF` → Identity (Device / boot SRAM `0x08200000`, `0x08400000`, Milbeaut MMIO)
          - `VA 0x00000000_0FBC0000 .. 0x00000000_0FBFFFFF` → Identity (**256 KiB Normal Cacheable SRAM below 4 GB**)
          - `VA 0x00000000_0FC00000 .. 0x00000000_FFFFFFFF` → Identity (Device-nGnRnE; unmapped bus → faults on read, explaining why `0x4F926000`/`0x80000000`/`0x8F926000`/`0xCF926000` all faulted!)
          - **`VA 0x00000001_00000000 .. 0x00000003_FFFFFFFF`** → **`PA 0x00000004_00000000+` (Cached LPDDR4 DRAM; `VA = PA - 0x3_0000_0000`)**
            - `VBAR_EL1 = 0x00000001_0F936800`, main EL1 RTOS C entry = **`0x00000001_0F938020`**, BSS = `0x1_1464_E280 .. 0x1_17D3_47F0`, Core 0–3 stacks = `0x1_1466_0000`..`0x1_1469_0000`.
          - **`VA 0x00000004_00000000 .. 0x0000000F_FFFFFFFF`** → **`PA 0x00000004_00000000+` (Uncached LPDDR4 DRAM mirror)**
          - **Asymmetric multi-OS discovery (from Core 2 vs. Core 3 EL3 stack frames):** Cores 0–2 run the Panasonic AArch64 RTOS (`0x1_0F98_F680`, making PSCI SMC `0x84000003`), while **Core 3 runs a 64-bit AArch64 Linux kernel** (`0xFFFFFF80_007C5470`, `0xFFFFFF80_08CD8000`, booted via `0x4_0008_0C00`)!
        - **4 GiB barrier solved (`op 0x75` vs. `0x9B` / `0x5C`):**
          - Legacy `op 0x9B` and `op 0x5C` truncate operands to 32-bit (`< 4 GiB`, reading `0x00000000`, `0x08200000`, `0x08400000`, and `0x0FBC0000` cleanly, while faulting on `0x10f926000` / `0x40f926000`).
          - **`op 0x75` directly reads main LPDDR4 DRAM above 4 GiB via `VA = 0x00000001_00000000 + 2 * index`** (~398 cmd/s = ~800 B/s, spanning up to 8 GiB, **100% verified via 64-byte peeks**):
            - `0x1_0F92_6000`: `a0 00 38 d5 00 04 40 92 ...` — exact byte-for-byte match to the EL1 startup routine (`mrs x0, MPIDR_EL1`) seen in `0x0840cb90`!
            - `0x1_0F93_8020`: `dc 42 01 14 ...` — live decrypted AArch64 RTOS C entry (`b 0x10f988b90` + `adrp`/`ldr`/`str` init).
            - **`0x1_016A_0000`**: `68 73 71 73 20 02 00 00 d0 8c 71 69 ...` — **`hsqs` SquashFS rootfs** (544 inodes, 128 KB blocks, timestamp `2026-01-22`, size `19,063,281 B`), proving Core 3 runs full AArch64 Linux!
            - `0x1_0008_0C00`: `0x00000004_03F6A328` (Core 3 jump address).
            - `0x1_0008_0100`: Boot info header (`0x0225C580` = 36.03 MB, `0x00E176AD` = 14.78 MB).
      - Sending `32768` bytes inside `cls=0x01` `0x5C` timed out (confirming `cls=0x01` is strictly 1 KiB per transfer).
    - *(Linux note: explicitly calling `claim_interface(0)` and reading multiples of `wMaxPacketSize=512` on EP `0x81` made it work cleanly on the first try; `lumix_try.py`'s unconditional `set_configuration()` + 1-byte reads errored out.)*
- Wire protocol opcodes (GX9 / S5 Mark I / G97 reference — mapping S5 II's live address space next):
  - Mandatory vendor control setup: `ctrl_transfer(0x40, 0, 0, 0)` before Bulk OUT; `ctrl_transfer(0x40, 0, 0, 1)` before **each** Bulk IN read (1-byte class read + full frame read).
  - Frame classes: `{0x08: 16, 0x01: 1030, 0x02: 32774, 0x03: 8198, 0x04: 4102, 0x05: 106, 0x10: 262}`.
  - Frame format: `[class][0x00][0xFF][op][operands...][sum(frame[1:L-2]) & 0xFF][0x00]`.
  - Opcodes: `0x9B` (2B RAM read, reply `0x36`), `0x5C` (1 KiB block read, class `0x01`, reply `0x05`; test `--bigread` for >1 KiB!), `0x9C` (2B RAM write, reply `0x00`/`0x01`), `0x75` (RAM-relative read), `0x35` (indexed settings read), `0x38` (area read).
  - **S5 II RAM-dump math:** Because S5 II `program` is **46.9 MB** (vs. G97's 9.4 MB), a 1 KiB `0x5C` dump needs **45,824 reads** — making dispatcher longevity and `--bigread` (e.g., 32 KiB class `0x02` frames = ~1,432 reads) make-or-break.
  - **Hazards:** Unanswered/half-read command hangs dispatcher (pull battery ~5s to reset); `op 0x70` and address `0x40000000` are known hazards; G97/S5M1 addresses do not match the S5 II.

#### Surface 2 — MTP / PTP Tether Vendor Protocol (`04DA:2382`, class `06/01/01`) — **CONFIRMED LIVE ON S5 II FW 3.7!**
- Verified live on DC-S5M2 FW 3.7 via [`s5ii_usb_check.py --ptp-list`](../s5ii_usb_check.py) (preserving active config + claiming interface 0; `OpenSession(1)` / `GetDeviceInfo` / `CloseSession` all returned `0x2001 OK`):
  - Descriptor: `04DA:2382` (`DC-S5M2`, `bcdUSB = 2.10`, `OUT 0x01`, `IN 0x81 mps=512`, `INT 0x82`), Vendor Extension ID **`0x0000001C`** (Panasonic, `ver = 100`).
  - **OperationsSupported (19 total, identical to S5 IIX):** **3 Panasonic vendor opcodes (`0x9102`, `0x9103`, `0x9104`)** + 16 standard PTP ops (`0x1001..0x100b`, `0x100f`, `0x1014..0x1016`, `0x101b`).
  - **EventsSupported (20 total):** **15 Panasonic vendor events** (`0xC101..0xC104`, `0xC106..0xC10A`, `0xC201..0xC205`, `0xC212`) + 5 standard events (`0x4004..0x4006`, `0x4008`, `0x400C`).
  - **DevicePropertiesSupported (1 total):** `0x5001` (`BatteryLevel` only — all camera controls tunnel through `0x9102`–`0x9104`, handled by Linux `usb_f_mtp.ko` + `/usr/pvc/bin/{usbd,ptpip}`).
  - **Hazards:** Always close sessions/transfer contexts cleanly (`0x1003 CloseSession`), otherwise MTP can lock up (`ERROR_BUSY`) until USB replug.

---

## 5. Step-by-Step Next Actions for Your Physical S5 II (Linux Host)

### Pre-Flight Notes
1. **Check and record your exact S5 II firmware version (*Menu → Setup → Version Disp.*).** Newer releases can close USB/service surfaces and Panasonic blocks downgrades.
2. **`0x9C` writes and `s5-unlocker`** use S5 Mark I addresses, which do not match the S5 II.
3. **`[ROM BACKUP]`** in Temporary Service Mode reads and writes the EEPROM calibration area. It has not been used.
4. **Physical button mapping:** On the S5 II, the rear thumb button equivalent to `AF/AE LOCK` on S5 Mark I / G97 is physically labeled **`AF ON`**.
5. **Recovery rule:** If any USB service probe hangs the camera, turn Power OFF and **pull the battery for ~5 seconds**.

---

### Step 1 (DONE): Offline `S5m2_V37.bin` vs. `S5m2XV27.bin` Comparison
Completed in Section 3 above — confirmed 48/58 identical partitions and isolated the 10 model-differentiated partitions.

---

### Step 2 (DONE!): `04DA:2370` (`ff/a0/b0`) & Wire Protocol Confirmed Live on S5 II FW 3.7!
- Verified descriptor: `04da:2370 DC-S5M2`, class `ff/a0/b0`, endpoints `OUT 0x01` / `BULK-IN 0x81` / `INT-IN 0x82`.
- Verified protocol: `s5ii_usb_check.py --op 0x35 --addr 0` completed a full `setup(0)/OUT/setup(1)/1B/setup(1)/16B` exchange in **3.8 ms** with valid checksum (`0800ff36...3500`, reply op `0x36`).

---

### Step 2 (DONE!): Full 128 KiB Milbeaut AArch64 EL3 Bootloader Dumped at 373.7 KiB/s!
- Dumped `0x08200000..0x0821FFFF` (`s5ii_08200000_256k.bin`, 128 KiB in 0.39 s, **373.7 KiB/s**, zero protocol crashes).
- Confirmed **quad-core Socionext Milbeaut AArch64** SoC (`MILBEAUT`, `ddrphy_*`) with physical DRAM at **`0x00000004_00000000+`** and the EL1 RTOS entry pointer stored at **`0x08400200`**.

---

### Step 3 (DONE!): Broke Through 4 GiB Into Main LPDDR4 DRAM via `op 0x75`!
Confirmed `op 0x75` reads `VA = 0x00000001_00000000 + 2 * index` straight out of main LPDDR4 DRAM (`0x1_0F92_6000` → `a0 00`, matching `mrs x0, MPIDR_EL1`), while `0x9B` and `0x5C` are 32-bit only (`< 4 GiB`).

---

### Step 4 (DONE!): Confirmed Live Decrypted AArch64 RTOS & SquashFS Linux Rootfs in DRAM!
- `0x1_0F92_6000`: Exact AArch64 EL1 startup code (`mrs x0, MPIDR_EL1`).
- `0x1_0F93_8020`: Live AArch64 RTOS C entry (`b 0x10f988b90`).
- `0x1_016A_0000`: Confirmed **`hsqs` SquashFS rootfs** (19.06 MB, built Jan 22, 2026) — proving Core 3 runs 64-bit AArch64 Linux!

---

### Step 5 (DONE!): Complete 26,388-Byte S5 II Device Tree Dumped & Decompiled (`s5ii_dtb.dts`)!
- Completed **12,795 consecutive `op 0x75` reads in a single session** (`26,388 / 26,388 B` in 216.5 s with `--delay 0.005`, 57 auto-recovered retries, **zero power-cycles needed**).
- Decompiled cleanly into 1,098-line `s5ii_dtb.dts`, revealing the complete **Socionext Milbeaut M20V (`SC2006`)** hardware map, Linux `bootargs`, `slram0`/`slram1` SquashFS mappings, 160 MiB Linux RAM, and 180 MiB RTOS↔Linux shared video buffer.

---

### Step 6 (DONE!): Fast `op 0x75` Tuning (306 B/s) & 32 KiB RTOS Startup Dumps — Identified as **64-bit AArch64 T-Kernel SMP**!
- **`op 0x75` throughput & reliability benchmarked (`s5ii_usb_check.py`):**
  - `--timeout 250 --delay 0.001`: **306 B/s** (`8,192 B` in `26.76 s`, `retries=3`, **100% byte-for-byte match** against `s5ii_dtb.bin` — **2.6× faster** than earlier `118 B/s`).
  - `--delay 0.002` / `0.003`: **259 B/s** (`16,384 B` in `63.31 s`, `retries=9`) and **228 B/s** (`16,384 B` in `72.00 s`, `retries=12`), completing both 16 KiB dumps in single sessions with zero power-cycles.
  - Zero-delay bursts stall the camera's USB endpoint after ~500–2,400 words for ~4–5 s until its internal command timeout clears; `s5ii_usb_check.py` now defaults `--dump75` to `--timeout 250 --delay 0.001 --retries 8` with a ~7.4 s progressive backoff and stale bulk-IN drain on retry.
- **Disassembly of `s5ii_rtos_vbar_16k.bin` (`0x1_0F93_6800..0x1_0F93_A7FF`) & `s5ii_rtos_main_16k.bin` (`0x1_0F98_8B80..0x1_0F98_CB7F`) confirmed the RTOS is TRON **T-Kernel SMP (AArch64)**:**
  - **Exact RTOS Version & `SYSCONF` Verified (`0x1_0F9D_6E98`):**
    - Boot banner (`0x1_0F9D_6F48`): **`SMP T-Kernel Version 1.00.01`** (`InitTask` at `0x1_0F9D_6EF0`, entry `0x1_0F98_8B70`, stack `8 KiB`; error strings `!ERROR! init_kernel`, `!ERROR! start_system`, `<< SYSTEM SHUTDOWN >>`).
    - `SYSCONF` text buffer pointer (`[0x1_17D2_6C78]`): **`0x1_0F9D_66C0`** (~2 KiB plain-text kernel config immediately preceding `0x1_0F9D_6E98`).
  - **Static RTOS Task Table Layout (`0x1_0F9C_FAE8`, `0x68` B/entry) & Core Affinity (`0x1_0FA5_39A8`, `0x10` B/entry):**
    - Each `0x68`-byte entry stores: `+0x00` name pointer, `+0x10` `tskatr` (`0x1041`), `+0x18` entry function VA (in the `0x1_1Dxx_xxxx` application region), `+0x20` default priority, `+0x28` stack size, `+0x58` 8-byte `dsname`, `+0x60` next task index (`-1` terminator).
    - Companion `0x10`-byte table at `0x1_0FA5_39A8` overrides priority (`+0x00`) and SMP CPU core affinity bitmask (`+0x08`: `0x01` = Core 0, `0x02` = Core 1, `0x04` = Core 2).
    - First verified tasks: `AUD_IN` (`0x1_1D3D_43B0`, prio 28, Core 2), `AUD_OUT` (`0x1_1D3D_7E80`, prio 28, Core 2), `UART_RX` (`0x1_1D4E_66C0`, prio 47, Core 0), followed by Milbeaut sensor/ISP pipeline tasks **`SEN_M`, `SEN_TOP`, `SEN_VD`, `SEN_HD`, `SRO0M`, `SRO1M`, `SRO0I`, `SRO1I`, `SRO0VD`, `SRO1VD`** (`SRO` = Socionext Milbeaut Sensor Read-Out pipelines 0 & 1, pinned to Core 2 at high priority `0x0D`–`0x18`).
    - Distance from `0x1_0F9C_FAE8` to string pool `0x1_0F9D_2EE0` is `0x33F8` (13,304 B → ≤ 127 total static RTOS tasks).
  - **Exception Vectors (`VBAR_EL1 = 0x1_0F93_6800`):** `EC == 0x15` (SVC) → `0x1_0F95_AE80`; IRQ → `0x1_0F95_B100`; faults/debug → `0x1_0F93_6C00`, which logs `(EC << 12) | 0x100 | (core << 10)` and `ELR_EL1` to `socionext,misctop-m20v` (`0x0D15_2200` / `0x0D15_2208`) before halting via `0x0D15_4024 |= 1`.
  - **Multi-Core Bring-up & BSP Config (`0x1_0F98_8B90` + `0x1_0F93_8030`):** Core 0 zeroes the 96-byte config struct (`0x1_17D2_8F80`), loads GICv3 (`GICD = 0x0D00_0000`, `GICR = 0x0D08_0000`, 448 IRQs `0x1C0`), sets the **66.35 MiB RTOS heap (`0x1_17D3_4800 .. 0x1_1BF9_0500`)**, releases Cores 1–2 via spin-barrier `[0x1_17D2_8FE0] = 1`, and enters scheduler `0x1_0F95_B310(0x1_0F9D_6EF0)`.
  - **`usermain()` (`0x1_0F93_8430`) & Static RTOS Object Tables (`0x1_0F93_81A0`):**
    - Semaphores (`0x28` B stride): `0x1_0F9C_C730` → IDs `0x1_172D_0FA0`
    - Event flags (`0x28` B stride): `0x1_0F9C_A368` → IDs `0x1_172D_0C00`
    - Mailboxes/queues (`0x28` B stride): `0x1_0F9C_BC88` → IDs `0x1_172D_0E90`
    - Pools/mutexes (`0x28` B stride): `0x1_0F9C_B418` → IDs `0x1_172D_0DB0`
    - **Static RTOS Tasks (`0x68` B stride):** **`0x1_0F9C_FAF0`** + companion stack/entry table (`0x10` B stride) at **`0x1_0FA5_39A8`** → IDs `0x1_172D_1560`, names `0x1_172D_1780`.
    - Publishes object IDs into module globals (`0x1_0F93_8580..0x1_0F93_A2DC`), configures the `6.75 MHz` (`54 MHz / 8`, reload `6749`) 1 ms Milbeaut reload timer (`0x0E00_00C0..0x0E00_00C8`), and saves the first 16 bytes of boot SRAM (`0x0840_0000`) to `0x1_16D2_B690`.
  - **Secondary Application Code Region (`0x1_1CA3_9000..0x1_1DB1_9000+`):** 76 AArch64 long-branch veneers (`0x1_0F93_6F94..0x1_0F93_7F80`) jump into a `17.7+ MB` code region above the RTOS heap (matching decompressed `compress_pr` / `postboot` camera application code).

---

### Step 7 (DONE!): Complete `SYSCONF` & All 127 Static RTOS Tasks Dumped (325–357 B/s)!
- Dumped `s5ii_sysconf.bin` (`2,048 B` @ `331 B/s`), `s5ii_tasks.bin` (`13,312 B` @ `325 B/s`), `s5ii_task_prio.bin` (`2,048 B` @ `357 B/s`), and `s5ii_task_names.bin` (`4,096 B` @ `332 B/s`) in 65 s total with zero stalls.
- **Confirmed `SYSCONF` (`0x1_0F9D_66C0`):**
  - `TSysPrNum = 4`, **`TKerPrNum = 3`** (explicitly confirming 3 Cortex-A53 cores for SMP T-Kernel and Core 3 for Linux!).
  - `TMaxTskId = 600`, `TMaxSemId = 1100`, `TMaxFlgId = 1500`, `TMaxMbxId = 350`, `TMaxMtxId = 1200`, `TMaxAlmId = 400`, `TTimPeriod = 1` (1 ms), `TRealMemEnd = 0xFFFFFFFFF`.
- **Exact SDK & Build Timestamp (`s5ii_task_names.bin`):**
  - Socionext Milbeaut SDK **`V03L00 2021/3/10`**, compiled **`Feb 10 2026 20:18:50`** (matches `S5m2_V37.bin` header BCD `0x02102018` to the minute!).
  - NoC / Image Engine Framework (`iefw:[addrconv]`, `lgn_mcuqos_api.c`) confirms dedicated hardware blocks including **`D_IM_NOC_BRIDGE_ID_ISP_IPU_COMP_IPU_DEC_M`** (ISP hardware IPU buffer compressor/decompressor) and **`D_IM_NOC_BRIDGE_ID_DSP_CNN_AXIMD2_M`** (CEVA DSP + VeriSilicon CNN AXI master).
- **Complete 127-Task Static Milbeaut M20V Hardware Pipeline Partitioning across Cores 0–2:**
  - **Core 2 (`0x04`) — Real-time Sensor, Early RAW/ISP & Audio:** `AUD_IN`/`AUD_OUT`, `SEN_M`/`SEN_TOP`/`SEN_VD`/`SEN_HD`, dual **`SRO0`/`SRO1`** (Sensor Read-Out), dual **`B2B0`/`B2B1`** (Bayer-to-Bayer), dual **`B2R0`/`B2R1`** (Bayer-to-RGB demosaic), `HDR`, **`LTM0/1`** + `LTMRB` + `LTMMA` (Local Tone Mapping), **`TDNR0/1`** (Temporal 3D NR), `IMTOPM`.
  - **Core 1 (`0x02`) — YCbCr, Chroma NR, Hardware Compression & Scaler:** dual **`R2Y0`/`R2Y1`**, **`CNOFL0..3`** + `CNOTF` (Chroma NR), **`IPU0..3`** (hardware buffer comp/decomp), **`RSZ`** (resizer), `IDLE1`.
  - **Core 0 (`0x01`) — System Control, IPCU & I/O:** **48 IPCU mailbox tasks** (`IPCUS0..23` @ `0x1_1D4D_FEE0`, `IPCUR0..23` @ `0x1_1D4D_FDB0` bridging RTOS↔Linux/DSP), `UART_RX` (`0x1_1D4E_66C0`, 32 KiB stack), `JPEG` (`0x1_1D4E_00C0`), `KEY` (`0x1_1D52_9340`), `IDLE0`.
  - Dynamic camera application tasks (up to `TMaxTskId = 600` — USB, SD/eMMC, video encoder, menu/UI, AF) are launched from Panasonic's main application startup entry **`0x1_1D16_1060`** (called at the end of `usermain()`).

---

### Step 8 (DONE!): Panasonic Main App Startup (`0x1_1D16_1060`), Live EEPROM Mirror (`0x1_0F81_0000`), & `postboot` Stubs Mapped!
- Dumped `s5ii_app_start_8k.bin` (`0x1_1D16_1060..0x1_1D16_305F`, `8,192 B` in `24.88 s`, `329 B/s`, `retries=3`) and verified `SEN_M` (`0x1_1D4B_E200`) & `SRO0M` (`0x1_1D4D_2AD0`) live AArch64 driver entry code.
- **Complete S5 II RTOS + App DRAM Layout Verified:**
  - **`0x1_0F81_0000` & `0x1_0F85_0000` (`~0x1_0F81_0000..0x1_0F86_FFFF+`):** **Live RAM mirror of camera EEPROM** right below the RTOS! Verified offsets accessed at startup: `0x1_0F82_F000` (`+0x1F000`, 32-bit power-on boot counter), `0x1_0F82_5C1A` / `0x1_0F82_5C26` / `0x1_0F82_261E` (boot/mode flags), `0x1_0F81_884E` (16-halfword calibration/config array), and `0x1_0F86_8800..+0x0E` (erased-EEPROM `0xFFFF` check).
  - **`0x1_1D16_1060` (Panasonic Main Startup Task):** Registers Milbeaut hardware/ISP channels, copies four 64 KiB ROM/flash blocks (`0x09F2_0000..0x09F5_FFFF`) into uncached DRAM (`0x4_000B_0000..0x4_000E_FFFF`), evaluates boot-mode flags (`0x1_1D16_9360`, `0x1_1D19_0AD0`, `0x1_1D19_0B40`), initializes core camera subsystems, and activates **62 dynamic Panasonic application tasks** (`bl 0x1_1CA3_6FC4` = `tk_sta_tsk`) using task ID globals at **`0x1_1E7D_12D8 .. 0x1_1E7D_20C0`**.
  - **`0x1_1EE9_9F00+` (`postboot` overlay region):** Trampoline wrappers at `0x1_1D16_2C10..0x1_1D16_2DD4` call a postboot-ready barrier (`0x1_1CE5_29C0`) before tail-branching into `0x1_1EE9_9F00..0x1_1EE9_B940+`.

---

### Step 9 (DONE!): All 308 Panasonic OSAL Application Tasks & Live EEPROM Counters Decoded!
- Verified live camera EEPROM mirror at `0x1_0F81_0000`: `+0x1F000` (`0x1_0F82_F000`) holds live 32-bit `PWRCNT`, `SHTCNT`, and `STBCNT` counters.
- Disassembled `0x1_0F94_3760` (`osal_cre_tsk`) and `0x1_1CA3_6FC4` → `0x1_0F94_3C10` (`osal_sta_tsk`), locating Panasonic's 308-task OSAL directory at **`0x1_0FAC_8FB8`** (`24` B/entry) and string pool at **`0x1_0FAB_D7C0..0x1_0FAC_0D48`**.
- Dumped `s5ii_tkernel_globals.bin` (`1.5 KiB` @ `372 B/s`), `s5ii_app_taskids.bin` (`4 KiB` @ `329 B/s`), `s5ii_osal_tasks.bin` (`7.4 KiB` @ `316 B/s`), and `s5ii_osal_names.bin` (`13.8 KiB` @ `340 B/s`):
  - **All 308 / 308** Panasonic OSAL application tasks (`TSK1001..TSK4308` → live SMP T-Kernel IDs `0x0100_0082..0x0100_01B5`) are created in Service Mode; byte `[3]` of each `TSK<mask><id>` name encodes its Cortex-A53 core affinity (`1` = Core 0, `2` = Core 1, `4` = Core 2).
  - Full Panasonic OSAL object inventory in `0x1_0FAB_D7C0..0x1_0FAC_0D48` (`1,713` objects): `503 SEM`, `311 TSK`, `285 DTQ`, `215 FLG`, `159 MTX`, `90 MPF`, `58 MBX`, `38 ALM`, `31 MPL`, `19 CYC`, `4 MBF`.
  - Confirmed `lumix-g97-reverse/lumix_usb_probe.py --list` fails on S5 II `04DA:2382` (`Errno 19`) because it calls `dev.set_configuration()` unconditionally without claiming the interface.

---

### Step 10 (DONE!): Complete Core 3 Linux Filesystem Tree Recovered (1,526 Files across `rootfs1` + `rootfs2`)!
- Dumped the two SquashFS 4.0 (LZO, `NOI`) metadata tails — `s5ii_rootfs2_meta.bin` (`35,712 B` @ `330 B/s`) and `s5ii_rootfs1_meta.bin` (`65,984 B` @ `324–351 B/s`) — reconstructed sparse `.sqsh` images, and extracted **every single file path, permission, symlink, and size** via `unsquashfs -ll` (`rc = 0` on both):
  - `s5ii_rootfs1_files.txt` — **984 entries** (`/`, mounted from `slram0`, `3.38 MiB`)
  - `s5ii_rootfs2_files.txt` — **544 entries** (mounted at `/mnt/rfs2` from `slram1`, `18.18 MiB`)
- **Confirmed Core 3 Linux Role (`Linux 4.19.124` AArch64, Yocto/glibc 2.27):**
  - **USB Stack (DWC3):** `dwc3.ko`, `dwc3-milbeaut.ko`, `xhci-plat-hcd.ko`, `libcomposite.ko`, `usb_f_mtp.ko`, `usb_f_fs.ko`, `usb_f_mass_storage.ko`, `usb_f_acm.ko`, `g_pvc_mass_storage.ko`, `cclogic.ko`, `usb_mem.ko`; daemons `/usr/pvc/bin/{usbd,ua,ua_p2,uha,ptpip}`, `/etc/init.d/usbgadget`; iPhone USB tethering (`usbmuxd`, `libimobiledevice`, `ifuse`, `ipheth.ko`, `rndis_host.ko`).
  - **Wi-Fi / Bluetooth / HTTP / Cloud Stack:** Qualcomm Atheros QCA `wlan.ko` (`7.2 MB`) + `qwlan30.bin` + `ar3k` BT, `hostapd`, `wpa_supplicant`, `lighttpd` + `/etc/www/cam.fcgi`, `dlna`, `frameio` (Camera-to-Cloud), `lvdp` (Live View), `/etc/rtsp/rtsp_uri_{video,audio}`.
  - **Direct RTOS ↔ Linux Hardware & IPC Bridges:**
    - `iefwcpuiccdrv.ko` (`/dev/icc0..15`) & `iefwcpuicsmdrv.ko` (`/dev/icsm`)
    - `/dev/snrtos0_0..snrtos2_7` (24 device nodes matching the 24 RTOS Core 0 `IPCUS0..23`/`IPCUR0..23` tasks!)
    - `sdd.ko` (`459 KB`, `/dev/sdd0..1`) + `sdhci-milbeaut.ko`, `pvc_eepromdrv.ko` (`/dev/pvc_eeprom`), `nvmd.ko` (`/dev/nvmd0`), `milbeaut-xdmac.ko` (`/dev/xdmac0..7`), `milbeaut_hdmac.ko` (`/dev/hdmac0..31`), `scullp.ko`, `/dev/exmem`, `/dev/mem`, `/usr/pvc/bin/{dfs,psm,picm,link,nwa,nws}`.
  - **Both S5 II and S5 IIX Full Menu XML Schemas Ship in `rootfs1`:**
    - `/etc/menuxml/MC8223_allmenu.xml` (`394,696 B`, `51.9 KB` LZO @ `0x1_0130_B5B7`)
    - `/etc/menuxml/MC8223X_allmenu.xml` (`455,470 B`, `59.4 KB` LZO @ `0x1_012F_CDB3`)
  - **Built-in Linux utilities present in stock firmware:** `bash`, `busybox`, `strace`, `devmem2`, `devmem3`, `i2c-tools`, `lspci`, `lsusb`, `openssl`, `curl`, `iperf3`, `mtd-utils`.

---

### Step 11 (DONE!): Extracted 47 `/etc/init.d/*` Scripts, `/etc/www/cam.fcgi`, & Both Full S5 II / S5 IIX Menu XML Schemas!
- Spliced `s5ii_rfs1_frag7.bin`, `s5ii_rfs1_frag9.bin`, and `s5ii_menuxml_lzo.bin` into our sparse `rootfs1.sqsh` and extracted **51 files with 100% clean LZO decompression**:
  - **All 47 `/etc/init.d/*` scripts (`hostname = mlb02`):**
    - **`/etc/init.d/usbgadget` proves USB Service Mode (`04DA:2370`) is a Linux `configfs` + `FunctionFS` (`UseFFS=1`, `usb_mem.ko`, `dwc3-milbeaut.ko hostmode=0`) gadget running on Core 3!** `create_configuration()` with `BusPower=1` produces the exact 2-configuration (`500 mA` / `0 mA`) descriptor observed on `04DA:2370`; every service command traverses Linux FunctionFS (`usbd`/`ua`) → `iefwcpuiccdrv.ko`/IPCU → SMP T-Kernel RTOS on Cores 0–2.
    - **`/etc/init.d/usbhoststart`:** Loads `xhci-plat-hcd.ko` + `dwc3-milbeaut.ko hostmode=1` for USB-C host/SSD mode.
    - **`/etc/init.d/{iccdrvstart,mediastart,netstart,usbdevstart}`:** Loads `iefwcpuiccdrv.ko`, `iefwcpuicsmdrv.ko`, `pvc_dfs_lock`, mounts `rootfs2` (`/dev/mtdblock1`) at `/mnt/rfs2`, and launches `/usr/pvc/bin/{dfs,net,usbd}`.
  - **`/etc/www/cam.fcgi` (`18,640 B` AArch64 ELF):** FastCGI bridge to `/tmp/unix_sockstream_psm_cgi` and `/dev/exmem`, serving `/cam.cgi`, `/media/gallery/info`, `/media/transfer/{notify,info}`, `/firmware/send`, `/admin/`, `/live/`.
  - **Complete Official Menu Diff — `MC8223_allmenu.xml` (S5 II, 394 KB) vs. `MC8223X_allmenu.xml` (S5 IIX, 455 KB):**
    - Across ~4,925 XML nodes, **0 functional nodes** are unique to S5 II; every extra node in S5 IIX is strictly the **86 additional video modes** (`105` → `191`: **ALL-Intra MOV 200–800 Mbps** + **Apple ProRes 422 / 422 HQ up to 5.8K 17:9 30p & C4K 60p @ 1.9 Gbps**) plus their format/compression/5.8K filter entries.
    - **Confirms homebrew scope:** `65:24` (`menu_item_id_asprat_65:24`) is stills-only in stock XML, and neither S5 II nor S5 IIX has stock internal RAW video or 6K 65:24 48p/60p video modes — confirming both require custom RTOS/ISP pipeline work rather than stock menu toggles.

---

### Step 12 (DONE!): Live `04DA:2382` (`PC(Tether)`) PTP/MTP DeviceInfo & Vendor Opcodes Confirmed on S5 II FW 3.7!
- [`s5ii_usb_check.py --ptp-list`](../s5ii_usb_check.py) succeeded on the first try (`OpenSession` / `GetDeviceInfo` / `CloseSession` = `0x2001 OK`, `233 B` DeviceInfo, `bcdUSB 2.10`, `OUT 0x01`, `IN 0x81`, `INT 0x82`).
- Confirmed exact 1:1 parity with S5 IIX: Panasonic Vendor Extension `0x0000001C`, **3 vendor opcodes (`0x9102`, `0x9103`, `0x9104`)**, **15 vendor events (`0xC101..0xC10A`, `0xC201..0xC205`, `0xC212`)**, and `0x5001` (`BatteryLevel`) as the sole standard device property.

---

### Step 13 (DONE!): Extracted & Disassembled Linux USB/IPC Stack (`usb_mem.ko`, `iefwcpuiccdrv.ko`, `usbd`, `ua`) + Milbeaut `SEN`/`SRO`/`IPU` ISP Drivers!
- **All 3 SquashFS LZO fragments decompressed cleanly (`rc=0`) into `extracted/`:**
  - `s5ii_rfs1_frag18.bin` (`33,004 B` LZO → `127,178 B`): **unstripped** AArch64 kernel modules `iefwcpuiccdrv.ko` (`30.9 KB`), `iefwcpuicsmdrv.ko` (`15.4 KB`), `usb_mem.ko` (`7.3 KB`), `pvc_eepromdrv.ko` (`11.6 KB`), `pvc_dfs_lock.ko` (`5.0 KB`), `pvc_pci_power.ko` (`14.5 KB`), plus `modules.dep`.
  - `s5ii_rfs2_frag78_usbd.bin` (`21,808 B` LZO → `44,096 B`): `usbd`.
  - `s5ii_rfs2_frag77_ua.bin` (`44,362 B` LZO → `111,992 B`): `ua` (`39.3 KB`), `ua_p2` (`62.4 KB`), `uha` (`10.3 KB`).
- **Complete Linux ↔ RTOS USB/IPC Architecture Proven:**
  - **`usb_mem.ko` (`/dev/usb_mem`, unstripped):** Minimal 2-ioctl physically contiguous kernel DMA allocator (`0x10000000` = `__kmalloc` returning physical address; `0x10000001` = `kfree(phys_to_virt(pa))`), used by `usbd` to share physical buffers zero-copy with Core 0 RTOS.
  - **`iefwcpuiccdrv.ko` (`/dev/icc*`, major `123`) & `iefwcpuicsmdrv.ko` (`/dev/icsm`, major `124`):** Built from `Linux_MC8223/pvcpf/root/usr/src/pf/cpu/driver/iefw_cpu_{icc,icsm}drv_linux.h`. Maps ICC shared ring RAM (`PA 0x4_0010_0000`, 8 KiB), ICSM control/pools (`PA 0x4_0010_2000..0x4_0010_4FFF`), cross-OS cache-coherent spinlock (`PA 0x4_0004_0280`, `dc ivac` + `ldxr`/`stxr` + `dc civac` + `wfe`), and ARM GICv3 (`PA 0x0D00_0000`, `0x140000` B) for cross-CPU hardware interrupts. 16-bit channel IDs encode destination core in top 2 bits (`0x0000`/`0x4000`/`0x8000`/`0xC000`) and channel `1..6` in low bits.
  - **`pvc_eepromdrv.ko` (bonus):** Reads a 4-pointer physical-address table at **`PA 0x4_0008_1000`** (`VA 0x1_0008_1000`) locating the live RAM mirrors of `ow` (`128 KiB`), `fix`, `adj` (`128 KiB`), and `temp` (`8 KiB`) EEPROM partitions.
  - **`ua` / `ua_p2` / `uha` vs. `usbd`:** `ua` and `ua_p2` are **USB Mass Storage (SD/XQD & P2 card reader)** agents (`/dev/g_ms`, `/dev/scullp0`, `libDFSLib.so`); `uha` is the USB Host Agent (`/dev/uhadev` ↔ `usbhoststart`). **`usbd`** is the actual `04DA:2370` / FunctionFS (`/tmp/ptp/ep*`) / CDC-ACM (`/dev/ttyGS`) / HID bridge: it opens **Core 3 ICC channel `0xC002`** and proxies raw USB transfers to **RTOS Core 0 ICC channel `0x0001`** (`CPU_Icc_Write(fd, 0x0001, ...)` + `/dev/usb_mem` + `pvc_mmap`). **`usbd` parses zero `04DA:2370` or PTP vendor opcodes** — the entire Service Mode & PTP vendor dispatcher runs inside Core 0 SMP T-Kernel RTOS (explaining why zero-delay `op 0x75` bursts stall for ~4–5 s across the USB → FunctionFS → `usbd` → ICC/GICv3 → RTOS round-trip).
- **Milbeaut M20V `iefw` ISP Driver Architecture Decoded (`s5ii_isp_sen_6k.bin`, `s5ii_isp_sro_6k.bin`, `s5ii_isp_ipu_4k.bin`):**
  - **Shared `iefw` Pipeline Node Graph (`0x1_1786_FB38`, stride `0x2D0` = 720 B/node):** All three ISP modules share one unified pipeline graph table linking upstream/downstream nodes (`+0x52` `upstream_id`), dual 16-byte image window/geometry descriptors (`+0x84`/`+0x94`), and per-block hardware parameter structs (`+0x28`).
  - **Full Source Debug Metadata Embedded:** Every task checks trace flags `[0x1_0FA6_F6B8]`/`[0x1_0FAB_21C0]` and calls `0x1_1CA3_6A4C` with literal-pool pointers to source filenames, function names, format strings (`0x1_1EAF_6600..0x1_1EB0_E200`), and exact line numbers (`SEN_M` L5402/5431, `SEN_HD` L6120, `SRO1HD` L6982, `IPUM0` L4910, `IPUI0` L5219).
  - **Exact Core Hardware Engine Entry Points Recovered (called by the thin task loops):**
    - **`SEN` (Sensor Interface, Core 2):** `SEN_M` → **`0x1_1D4B_A9C0`** (core SEN state machine/config); `SEN_TOP` → `0x1_1D4B_A270`; `SEN_VD` (8-ch mask `0x1111_1111`) → **`0x1_1D4B_8A70`**; post-`SEN_HD` (`0x1_1D4B_EB50`) propagates sensor timing/blanking sums (`+0x9E0..+0x9EC`) downstream.
    - **`SRO` (Sensor Read-Out Pipe 0/1, Core 2):** `SRO0M`/`SRO1M` → **`0x1_1D4C_1EE0`** (core SRO register/pipeline engine); `SRO0I`/`SRO1I` → `0x1_1D4C_D9C0` / `0x1_1D4C_DBC0` / `0x1_1D4C_E560` / `0x1_1D4C_9010`; `SRO0VD`/`SRO1VD` → `0x1_1D4C_E0A0`; `SRO0HD`/`SRO1HD` → `0x1_1D4C_E3D0`; post-`SRO1HD` (`0x1_1D4D_3BF0`) propagates 16-byte upstream image windows and validates pixel/buffer format enums (`0x12214`, `0x51214`, `0x12224`).
    - **`IPU` (Hardware Compressor/Decompressor, 4 pipes, Core 1):** `IPUM0..3` → **`0x1_1D45_CD00`** (core IPU config engine); `IPUI0..3` (mask `0x1F`) → **`0x1_1D45_C6B0`** (hardware completion/error IRQ handler).
  - **OSAL Veneers Identified (`0x1_1CA3_xxxx`):** `0x1_1CA3_77EC` = `osal_rcv_mbf`, `0x1_1CA3_697C` = `osal_wai_flg`, `0x1_1CA3_7374` = `osal_clr_flg`, `0x1_1CA3_6AFC` = `osal_ext_tsk`, `0x1_1CA3_6A4C` = `iefw` debug logger getter.

---

### Step 14 (DONE!): Traced Full `04DA:2370` RTOS Command Path, Mapped All 212 Opcodes (`0x00..0xD3`), & Unlocked 1,500 B/s `op 0x48` 64-Bit Readout!
- **End-to-End Live-Verified `04DA:2370` Packet Path (USB Host → Core 0 SMP T-Kernel):**
  - `usbd` (Core 3 Linux FunctionFS `/tmp/ptp/ep*` → ICC `0xC002→0x0001`) → `iefwcpuiccdrv.ko` fires **GICv3 SGI #15** (`0x0F00_0001`) → Core 0 dynamic ISR `[0x1_178B_1170] = 0x1_1D5F_C1D0` → ICC ch `0x0001` cb `0x1_1D12_7C10` → `0x1_1D3B_2010` → OSAL **`DTQ152` (`0x98`)** → **`TSK1156` (`0x1_1FD0_1980`)** Mode 4 (`0x1_1FCF_DF70..0x1_1FCF_F300`) → `0x1_1FCF_BD90` → OSAL **`DTQ151` (`0x97`)** → **`TSK1155` (`0x1_1FD0_1A20`)** → `0x1_1FCE_1C50` → Mode 4 handler **`0x1_1FCE_30F0`** (RX DMA `PA 0x4_2314_C000`, `0x8400` B; TX DMA `PA 0x4_2315_4400`; 31 B frames go to `"USBC"` Mass Storage, all other lengths go to `0x1_1FCF_2380`) → master opcode dispatcher **`0x1_1FCF_2230`**.
  - **Official 16-entry `CLASS_LEN[1..16]` table (`0x1_1FD7_6230`) & `build_reply()` (`0x1_1FCE_D3E0`):** `cls=0x01` (`1,030`), `0x02` (`32,774`), `0x03` (`8,198`), `0x04` (`4,102`), `0x05` (`106`), `0x06..0x0F` (`16`), `0x10` (`262`).
- **Complete 212-Opcode Audit (`0x00..0xD3`, jump table `s5ii_opcode_jtbl.bin` @ `0x1_1FD7_6120`):**
  - **114** unsupported (`0x1_1FCE_EED0`), **10** no-op `ret`, **38** async-forwarded via `0x1_1FCE_EF20` → `0x1_1D08_6120` (replies via `0x1_1FCE_D640`/`0x1_1FCE_D6E0` use only `cls=0x08`/`0x05`/`0x10`, max 262 B — zero >4 GiB bulk-read opcodes).
  - **`op 0x5C` (`0x1_1FCE_E920`, `cls=0x01` 1 KiB @ 373.7 KiB/s):** Panasonic left `start`/`end` strictly **32-bit** (`< 4 GiB` only).
  - **`op 0x3E` (`0x1_1FCE_D8F0`/`0x1_1FCE_DB10`, `cls=0x01` 1 KiB or `cls=0x03` 8 KiB):** hardcoded to EEPROM flash (`0x61a0000`/`0x61c0000`) & its `0x1_0F81_0000` mirror.
  - **`op 0x48` (`0x1_1FCE_E580`) — NEW FASTEST >4 GiB READ (`1,500 B/s`, 0 retries!):** Panasonic upgraded `op 0x48` to accept full **64-bit VAs** (`tx[4]=0` read, `tx[5]=3` 64-bit VA in `tx[6..13]`, 32-bit `ldr w3, [x1]`, replies `0x49` + 4 B). Note: `0x1_1FCE_E5C8` uses `sxtw` on `tx[9]<<24`, so bit 31 must be `0` (`0x1_0000_0000..0x1_7FFF_FFFF` & `0x4_0000_0000..0x4_7FFF_FFFF` — covering 100% of RTOS, Linux, DTB, and SquashFS). Added strictly read-only **`--peek48`** & **`--dump48`** (default `--timeout 80 --delay 0 --pace-every 64 --pace-ms 5`) to [`s5ii_usb_check.py`](../s5ii_usb_check.py) — **~6–8× faster** than `--dump75` (`1,500 B/s` vs. `190–260 B/s`).
  - **`op 0x75` (`0x1_1FCE_E320`):** confirmed to read 2 B from uncached `0x4_0000_0000 + u32(idx*2)` — remains the safe fallback for bit-31-set addresses (`0x1_8000_0000..0x1_FFFF_FFFF`).
  - **`op 0x70` (`0x1_1FCE_E270`):** confirmed to read `0x4000_0000 + idx*2` (unmapped on L² — explains why `0x70` froze).
  - **No `cls=0x02` (`32 KiB`) or `cls=0x04` (`4 KiB`) read opcode exists in stock S5 II FW 3.7:** those branches exist inside generic `build_reply()` (`0x1_1FCE_D3E0`), but zero opcodes invoke them.

---

### Step 15 (DONE!): Disassembled Milbeaut M20V Core ISP Engines (`SEN`, `SRO`, `IPU`) & Full `iefw` Debug Strings!
- Dumped 59 KiB via strictly read-only `--dump48 --delay 0.001` (`~680–727 B/s`, 0 stalls across all 5 runs): `s5ii_sen_core_16k.bin` (`0x1_1D4B_A270`), `s5ii_sro_core_16k.bin` (`0x1_1D4C_1EE0`), `s5ii_ipu_core_16k.bin` (`0x1_1D45_C6B0`), `s5ii_isp_sensro_str.bin` (`0x1_1EB0_C180`, 8.25 KiB), and `s5ii_isp_ipu_str.bin` (`0x1_1EAF_FE80`, 2.5 KiB).
- **Exact Socionext Milbeaut M20V `camera_element/imgpipe` Architecture Proven:**
  1. **`SEN` — `../camera_element/imgpipe/src/ce_imgpipe_sen.c` (Sensor Interface & Direct RAW DMA):**
     - `0x1_1D4B_A270`: **`ce_imgpipe_sen_pwch_process`** — Pixel Write Channel (`PWCH`) RAW-to-DRAM DMA IRQ handler (`PWF` frame-done, `PWEF` error, `PWXF` overflow).
     - `0x1_1D4B_A9C0`: **`ce_imgpipe_sen_main_process`** — dispatches sensor pipeline control via 23 Socionext **`IM_PRO_SEN*` / `IM_PRO_PWCH*` / `IM_PRO_LDIV*`** HAL functions at **`0x1_1DAA_8A60 .. 0x1_1DAA_C990`**.
     - `0x1_1D4B_B570 .. 0x1_1D4B_E200`: container/strip/PWCH setup (`LDIV` up to 4 horizontal strips with `h_pix`/`h_pix_ofst`/`addr_ofst`/`v_pix`, `BS` bit-depth packer, `w_addr={0x%08X, 0x%08X}` via `Sys_Addr_Get_Hw_Addr`) and callback registration into **`SensorCtrl` (`ce_senctrl`)** at **`0x1_1D4F_2CC0` (`SENTOP`), `0x1_1D4F_2E20` (`VD`), `0x1_1D4F_2ED0` (`HD`)**!
  2. **`SRO` — `../camera_element/imgpipe/src/ce_imgpipe_sro.c` (Dual Sensor Read-Out Pipes `SRO0`/`SRO1`):**
     - `0x1_1D4C_1EE0`: **`ce_imgpipe_sro_main_process`** + `ce_imgpipe_sro_set_start` + `ce_imgpipe_sro_update_strip_num`; `0x1_1D4C_2E70`: `ce_imgpipe_sro_start`; `0x1_1D4C_30D0`: `ce_imgpipe_sro_check_link` (validates SRO↔B2B `CAGSL`/`BY2RGB` links); `0x1_1D4C_3A60`: `ce_imgpipe_sro_set_config_fix`; `0x1_1D4C_3FD0`: `ce_imgpipe_sro_send_vdhd`; `0x1_1D4C_4300`: `ce_imgpipe_sro_start_ram` (RAM-to-RAM `PRCH`→`SRO`→`PWCH` + **`SDC`** defect/PDAF pixel correction + **`VRB`/`HRB`** vertical/horizontal resizers).
     - Calls 50 Socionext **`IM_PRO_SRO*`** hardware register HAL functions at **`0x1_1DAA_79C0 .. 0x1_1DAB_0CB0`**.
  3. **`IPU` — `../camera_element/imgpipe/src/ce_imgpipe_ipu.c` (4-Pipe Geometric Distortion / EIS Warp Engine — NOT a RAW compressor!):**
     - `0x1_1D45_C6B0`: **`ce_imgpipe_ipu_int_process`**; `0x1_1D45_CD00`: **`ce_imgpipe_ipu_main_process`**; `0x1_1D45_DD90`: macroblock warp grid builder (`transparent MB table`, `DceCreateContext` / `DceCalculateGrid` / `DceFreeContext` / `GF` bypass mode, 10-bit packed format, `Sys_Addr_IPU_SetNocDdr`).
     - Calls low-level `IM_IPU` / `DCE` hardware drivers at **`0x1_1DAE_4170 .. 0x1_1DAE_42B0`**.

---

### Step 16 (DONE!): Arbitrary 16-Bit LPDDR4 Write & Clean Restoration Proven via `op 0x76`!
- **Static handler mapping:** `op 0x76` dispatches through case `0x1_1FCF_2318` to **`0x1_1FCE_E3B0`**, which builds `PA = 0x4_0000_0000 + 2 * index` from `tx[4:8]` and stores the arbitrary `tx[8:10]` value with `strh`. It is the write companion to `op 0x75` and is distinct from the limited 64-bit write path in `op 0x48`.
- **Verified scratch selection:** `rootfs2` superblock reports `bytes_used = 0x122E1F1` (`PA 0x4_028CE1F1`). Zero alignment padding extends to `PA 0x4_028CF000`; the following page was uniformly `0xFFFF` through both `op 0x48` and `op 0x75` reads, consistent with erased flash padding. Cached VA = `0x1_028CF000`, index = `0x01467800`.
- **Experimental result:** a gated single-halfword write changed `0xFFFF` to `0xA55A`, returned ACK `0800ff01000000000000000000000000`, and read back correctly through both `op 0x76` and the independent `op 0x48` path. A second write restored `0xFFFF`, again confirmed through both paths.
- **Scope:** this proves arbitrary 16-bit physical writes and restoration on disposable padding. It does **not** yet prove cached-RTOS data coherence, safe code patching, or code execution. Added the separately gated [`s5ii_poke76.py`](../s5ii_poke76.py) tool with dry-run defaults and explicit index confirmation.

---

### Step 17 (NEXT DIRECTIONS)

1. **Cache-coherence research before any live-structure write:** live TTBR0 decoding confirms the RTOS LPDDR4 mapping is **Normal write-back, inner-shareable**: root descriptor `0x0000000400000721` for `VA 0x1_0F92_6000` has block type, `AttrIndx=0`, `SH=3`, `AF=1`; boot code sets `MAIR_EL1=0x0044_00FF`, so Attr0 is write-back read/write-allocate and Attr1 is non-cacheable. A scratch-only cache probe warmed the cached `op 0x48` path, wrote through `op 0x76`, and saw all eight immediate cached reads return the new value; however the USB/ICC round trip may evict the line, so this is **supporting evidence only, not proof of coherence**. Locate Core 0–2 cache clean/invalidate routines and test Cores 1–2 before any live-structure write. No `dc ivac`/`dc cvac`/`dc cvau`/`dc civac`/`ic ivau` instructions were found in the currently dumped code, including the 128 KiB T-Kernel/exception/scheduler window at `0x1_0F95_0000..0x1_0F96_FFFF`, which contains only `dsb`/`isb` barriers. This makes a generic cache API in the kernel core unlikely; the next feature target must have its owning core and cacheability identified before modification.
2. **S5 IIX backend trace:** extract `psm`/`picm`, trace S5 II versus S5 IIX menu selection, and follow one X-only ALL-I and one ProRes mode into RTOS quality/encoder tables before attempting any feature patch.
3. **Inspect `SensorCtrl` (`ce_senctrl`, `0x1_1D4F_2xxx`) & `IM_PRO` HAL (`0x1_1DAA_8A60 .. 0x1_1DAB_0CB0`):**
   - `ce_senctrl` (`0x1_1D4F_2000+`) controls the actual IMX410 sensor I2C/SPI readout modes (vertical line crop, frame rates, bit depth).
   - `IM_PRO_SENTOP`/`PWCH`/`LDIV` (`0x1_1DAA_A960+`) & `IM_PRO_SRO` (`0x1_1DAA_D040+`) contain the exact Milbeaut M20V hardware MMIO register base addresses and bitfields for RAW DMA readout.
4. **Inspect `ce_imgpipe_sen.c` lower functions (`0x1_1D4A_EC00 .. 0x1_1D4B_8A70`):** contains `ce_imgpipe_sen_set_config`, `ce_imgpipe_sen_update_addr` (`w_addr` RAW buffer setup), and `ce_imgpipe_sen_vd_process` (`0x1_1D4B_8A70`).
5. **Track Magic Lumix S9 (FW 2.1):** Because S9 (`MC8259`) shares this exact **Milbeaut M20V (`SC2006`) + SMP T-Kernel 1.00.01 / Linux `4.19.124` AMP** stack, public S9 homebrew research translates directly to the S5 II.

---

### Step 18 (DONE — Read-Only Verified): `eep_fix` Mirror, Async Handler Tables, `libpvc`/`nws`/`nwa` ICC Transport & Stock-Mode CGI Differential

- **1. Live `eep_fix` Pointer Table & Mirror Verified:**
  - `pvc_eepromdrv.ko` (`/dev/pvc_eeprom`, major `260`, ioctl `0xC0205E01` copies 32 B) reads 4× 64-bit physical addresses from **`PA 0x4_0008_1000`** (`VA 0x1_0008_1000`), and `libpvc_eeprom.so` (`pvc_eeprom_init`) `mmap`s all four areas directly into Linux userspace via `/dev/exmem` (halfword-indexed `off << 1`):
    - Area 0 (`ow`, 128 KiB): `PA 0x4_0F81_0000` (`VA 0x1_0F81_0000`, flash `0x061A_0000`, `sel=0x10`; `ow_b` @ `0x1_0F83_0000`, `sel=0x11`).
    - **Area 1 (`fix` = `eep_fix`, 128 KiB):** **`PA 0x4_0F87_0000`** (`VA 0x1_0F87_0000`, flash `0x0620_0000`, `sel=0x22`) — the only EEPROM partition differing between `S5m2_V37.bin` (`MC8223`) and `S5m2XV27.bin` (`MC8223X`) (`31,232 B` non-zero).
    - Area 2 (`adj`, 128 KiB): `PA 0x4_0F85_0000` (`VA 0x1_0F85_0000`, flash `0x061E_0000`, `sel=0x21`).
    - Area 3 (`temp`, 8 KiB): `PA 0x4_15D5_A1B0` (`VA 0x1_15D5_A1B0`, `sel=0x30`).
  - Live read-only peeks of `eep_fix` (`0x1_0F87_0000`) confirmed: `+0x00000..+0x0003F` = `0x00`; `+0x188C0` (`0x1_0F88_88C0`) = `00 00 07 00 00 00 ff ff 00 00 10 27 03 00 00 00` (boot `misctop` fields all `0`); `+0x1C000` = `"Panasonic"`, `+0x1C020` = `"DC-S5M2"`, `+0x1C040` = `"S5M2_"`, `+0x1C404` = `0x0001` (selects the 8 KiB `op 0x3E` handler).

- **2. Complete Stage A & Stage B Async Handler Tables Dumped & Decoded:**
  - **Stage A (`0x1_1FCE_EF20`, `usb_mnt_msc_middle.c`, `"USBMNT"` @ `0x1_1FD7_6270`):** Reached by 41 service opcodes (38 direct from `0x1_1FD7_6120` + `0x10`/`0x77` via `0x1_1FCF_2260` + `0x72` via `0x1_1FCF_22D0`). Allocates a 552 B (`0x228`) block from OSAL pool `18` (`[0x1_1E7D_2088]`) and indexes the 168-byte jump table **`0x1_1FD7_6058`** (`s5ii_async_fwd_jtbl.bin`, `op - 2 <= 0xA7`):
    - `0x1_1FCEF03C` (sets `0x1_0F81_B824 = 1`, `[msg+7]=2`): `0x61..0x6E` (14 opcodes).
    - `0x1_1FCEF110` (`[msg+7]=2`): `0x30, 0x32, 0x33, 0x40, 0x41, 0x42, 0x5D, 0x5F` (8 opcodes).
    - `0x1_1FCEF134` (alt target `[0x1_2236_D2FC]`): `0x10`.
    - `0x1_1FCEF198` (`[msg+7]=1`): 32 opcodes (`0x02, 0x08, 0x1F, 0x2A, 0x2C, 0x2D, 0x31, 0x37, 0x39, 0x3D, 0x44, 0x45, 0x4C, 0x4D, 0x53..0x58, 0x71, 0x72, 0x77, 0x78, 0x7B, 0x7F, 0x83, 0x8B, 0x95, 0xA0, 0xA1, 0xA9`); remaining 113 entries → `0x1_1FCE_EFB4` (unsupported/free).
  - **Stage B (`0x1_1D08_6120`, `evm_usbif.c` @ `0x1_1E75_9730`, registered via `0x1_1FCE_0ED0`):** Indexes the 52-entry `int16` jump table **`0x1_1E75_9698`** (`s5ii_async_cb_jtbl.bin`, `cmd 0x00..0x33`), dispatching into 33 blocks posting RTOS events to `TSK4267` (`[0x1_1E7D_20AC] = 267`, `0x0100_018C`) via `0x1_1CB6_5510` (or `0x1_1D08_8940` for `0x1030`, 16 B pool `[0x1_1E7D_1584]`):
    - `flag=1`: `0x01→0x1003`, `0x04/0x07→0x1000`, `0x32→0x10AB`, `0x33→0x10AC`.
    - `flag=0`: `0x09→0x101F`, `0x0D→0x102B`, `0x14→0x102C`, `0x0C→0x102D`, `0x0B→0x102F`(4 B), `0x0F→0x1030`(16 B), `0x11→0x1031`(4 B), `0x0A→0x1033`(4 B), `0x10→0x1034`, `0x0E→0x1035`, plus 19 events `0x11F202..0x11F214` (`0x08→0x11F203` copies 4 B).

- **3. Complete `libpvc` / `nws` / `nwa` / `libiefwcpu.so` Transport & Model-Config Chain Extracted & Verified:**
  - Dumped three SquashFS LZO fragments read-only with safe USB pacing (`--timeout 200 --delay 0.002 --pace-every 64 --pace-ms 5 --retries 8`, 0 hangs, clean LZO `rc=0`):
    - `s5ii_rfs1_frag27_libpvc.bin` (`43,868 B`) → `libnetutil.so`, `libpvc.so`, `libpvc_eeprom.so`.
    - `s5ii_rfs2_frag76_nws.bin` (`51,672 B`) → `nws`, `picm`, `ptpip`.
    - `s5ii_rfs1_frag26_nwa.bin` (`51,128 B`) → `nwa` (`18,912 B`), `libiefwcpu.so` (`14,216 B`).
  - **`libpvc.so`:** `pvc_convaddr_be2nw`/`nw2be` are no-ops (`ret` — RTOS DRAM and Linux `/dev/exmem` share identical 40-bit PAs `0x4_xxxx_xxxx`). Provides `/dev/exmem` `O_SYNC` `mmap`/`munmap`, dcache flush `ioctl(fd, 0x7003, {addr, size})`, and 22-byte Unix-socket event-filter registrations (`PVC_NetEvt_sendFilter`/`recvFilter`, `PVC_EvtFilter[0..6]`).
  - **`nws`:** Network supervisor connecting to `/tmp/unix_sockstream_nwa` (`client_id=0`), serving `/tmp/unix_sockstream_nws_{link,psm}`, and handling 4 supervisor commands (`0x5000` ready ACK, `0x5001` clock/timezone sync, `0x5002` network/module teardown + `/dev/mem` flag write, `0x500B` `/proc/meminfo`+`/proc/stat` telemetry). Does not link `libiefwcpu.so`.
  - **`nwa` + `libiefwcpu.so` + `iefwcpuiccdrv.ko` / `iefwcpuicsmdrv.ko`:**
    - `nwa` is the actual Linux ↔ RTOS network/control bridge: it opens **Core 3 Linux ICC channel `0xC001`** (`CPU_Icc_Open(0xC001)`) and sends to **Core 2 RTOS ICC channel `0x8001`** (`CPU_Icc_Write(fd, 0x8001, ...)` — distinct from `usbd` which bridges `0xC002 ↔ Core 0 0x0001`).
    - All control payloads are **512 bytes (`0x200`)** passed through **ICSM shared-memory pools** verified live via `--peek48`: **Pool 0 @ `PA 0x4_0010_3000`** (`8 × 512 B`, RTOS → Linux; live slots 0–1 held active `cmd=0x00012000` requests) and **Pool 1 @ `PA 0x4_0010_4000`** (`8 × 512 B`, Linux → RTOS; live slot 0 held `cmd=0x00012000` reply containing `"LUMIX"`), coordinated via 32-byte ICC descriptors (`{u16 pool, u64 pa, u32 len}`) over `PA 0x4_0010_0000` + GICv3 `PA 0x0D00_0000`.
    - `nwa` routes incoming RTOS events by `cmd >> 12` against each Unix client's 22-byte `PVC_EvtFilter` bitmap (`psm` registers `client_id=1`), and intercepts lifecycle commands directly: `0x500C` (`modprobe pvc_eepromdrv` + `/etc/init.d/mediastart`), `0x5009` (`/dev/exmem` write `0x11111111` + `freeze`), `0x500E` (`NET_EVT_LINUX_SUSPEND` → `mem` suspend + `0x500F` resume ACK), `0x3029`/`0x302A` (Wi-Fi dongle start/stop), and **`0x5004`** (model/platform boot config).
  - **Exact Source of `MC8223` vs. `MC8223X` Model Selection Proven:**
    - `nwa` does **not** link `libpvc_eeprom.so`. Instead, Core 2 RTOS sends the 512-byte **`0x5004`** packet over ICC `0x8001 → 0xC001`, which `nwa` (`0x40202c`) passes straight to **`NETUTIL_SetModelConfig(msg)`** (`libnetutil.so` @ `0x2968`), then starts `/etc/init.d/{netstart,usbdevstart,usbhostinit}` and replies `0x5010` (`type=2`).
    - Exact `0x5004` payload offsets written to `/tmp/NETUTIL_Config_*`: `+0x10` `ModelInfo` (`u8`), `+0x14` `UseLan` (`u8`), `+0x18` `UseWifi` (`u8`), `+0x1C` `Version` (`u16`), `+0x20` `Destination` (`u8`), `+0x24..+0x34` `RSSI_LVL0..4` (`u8[5]`), `+0x38` `VideoSystem` (`u8`), and **`+0x3C` `ModelNumber` (`u16`: `0x0157` = `MC8223` → `/etc/menuxml/MC8223_allmenu.xml`, `0x0160` = `MC8223X` → `/etc/menuxml/MC8223X_allmenu.xml`)**.

- **4. Stock-Mode CGI Differential Diagnosis:**
  - All three prior captures (`/tmp/camera_api/{capability,state,set_all_i}.xml`) returned `<camrply><result>err_critical</result></camrply>`.
  - In `/tmp/psm.dis`, the 72-byte RTOS→CGI status table at `0x47b738` maps **only RTOS status `0x13`** to CGI error `1` (`err_critical`), while validation/support errors map to `2` (`err_param`), `5` (`err_non_support`), and `12` (`err_reject`). Thus all three requests hit a session/precondition gate before any mode check ran (`set_all_i.xml` is **not** proof of RTOS ALL-I rejection).
  - **Read-only stock-mode differential procedure:** exit service mode into stock Wi-Fi/HTTP mode, establish a read-only session (`cam.cgi?mode=accctrl&type=req_acc&value=<uuid>` if required, then `mode=getinfo&type=capability`), and capture read-only `mode=getstate`, `mode=getinfo&type=allmenu`, and `mode=getinfo&type=curmenu` to verify `result=ok` and diff live XML against `MC8223_allmenu.xml` / `MC8223X_allmenu.xml`.

---

### Step 19 (DONE — Read-Only Verified): Core 2 RTOS `NwabTaskMain.c` (`0x8001` Bridge), `0x5004` Sender & Compiled-In `program` Model Header (`0x1_0F93_6000`)!

- **Complete RTOS ICC Channel Inventory (Live-Verified across `[0x1_1EB9_AFD0]` & `0x1_178B_2338`):**
  - Only **2 ICC channels** are registered across all 4 cores:
    - Core 0 (`ctx = 0x1_178B_2338`): ch 1 (`0x0001`, `usbd`) → `0x1_1D12_7C10`.
    - **Core 2 (`ctx = 0x1_178B_2D88`): ch 1 (`0x8001`, `nwa`) → `0x1_1CB6_97C0`** (dumped in `s5ii_core2_icc8001_8k.bin` & `s5ii_core2_nwa_8k.bin`).
- **Core 2 RTOS ↔ Linux Event Loop (`NwabTaskMain.c` @ `0x1_1CB6_7000..0x1_1CB6_AFFF`):**
  - `0x1_1CB6_97C0` invokes `[0x1_150C_D710] = 0x1_1CB6_98C0` → OSAL DTQ → RX task `0x1_1CB6_9CC0` → `[0x1_150C_D718] = 0x1_1CB6_7290` → `0x1_1CB6_7180`. TX task `0x1_1CB6_9BC0` dequeues outbound 512 B messages onto ICSM Pool 0 (`PA 0x4_0010_3000`) + ICC `0x8001 → 0xC001`.
  - Incoming Linux messages (other than `0x5000`/`0x5003`/`0x500D`/`0x500F`) fan out to the dynamic subscriber list at `[[0x1_150C_D500]] = 0x1_142B_8DA0`. In Service Mode, **3 subscribers** are registered (Wi-Fi/`psm` subscribers are inactive until stock mode):
    1. `0x1_1CB6_9D70` (`NwabTaskMain.c` — `0x2007..0x200C`, `0x13001..0x13004`)
    2. `0x1_1CF3_11F0` (`dfs_api_ex.c` — `0x12000`, 90-entry jump table @ `0x1_1E74_3A10`, RTOS ↔ `/usr/pvc/bin/dfs` SD/SSD filesystem proxy — explaining the live `0x12000` / `"LUMIX"` ICSM traffic)
    3. `0x1_1D1F_2850` (`linuxutil_openssl.c` — `cmd & 0x14000 != 0`)
- **`pvc_eepromdrv.ko` Table Writer Identified (`0x1_1CB6_7BD0` in `NwabTaskMain.c`):**
  - Translates `0x1_0F81_0000` (`ow`), `0x1_0F87_0000` (`fix`), `0x1_0F85_0000` (`adj`), `0x1_15D5_A1B0` (`temp`) via `va2pa` (`0x1_1D1E_8730`) and writes all four 64-bit PAs directly to **`PA 0x4_0008_1000`** immediately before sending `0x5004` (`0x1_1CB6_7D30`) or `0x500C` (`0x1_1CB6_7C50`).
- **Exact Origin of `ModelNumber = 0x0157` (`MC8223`) Proven — Compiled-In `program` Header, NOT `eep_fix`!**
  - `0x1_1CB6_7D30` (`NwabTaskMain.c`) constructs the 512-byte **`0x5004`** (`NET_EVT_MODEL_CONFIG`) packet sent to Linux `nwa` → `NETUTIL_SetModelConfig`:
    - `msg[+0x10]` (`ModelInfo`): hardcoded `0x41` (`'A'`).
    - `msg[+0x1C]` (`Version`): `*(u16*)0x1_0F93_6008` = **`0x0374`** (also cached at `PA 0x4_0128_FFFC`, `0x4_0169_FFFC`, `0x4_036F_FFFC` for warm-resume checks in `0x1_1CB6_7FC0`).
    - **`msg[+0x3C]` (`ModelNumber`): `*(u16*)0x1_0F93_601C` = `0x0157` (`MC8223` = DC-S5 II)**!
    - `msg[+0x20]` (`Destination`): read from `eep_ow` via `0x1_1D1E_CB10` (`0x1_0F82_5C26` = `0x0002`) and `0x1_1D1E_CB60` (`0x1_0F82_5C28` = `0x0131` → mapped to `0x06` via the 23-entry table at `0x1_1DB7_D4D0`).
  - Live read-only peek of **`0x1_0F93_6000..0x1_0F93_601F`** (`program + 0x10000`, immediately preceding `VBAR_EL1 = 0x1_0F93_6800`):
    - `+0x00`: `0x0374`, `+0x08`: `0x0374`, **`+0x18`: `0x02102018` (`18 20 10 02` — matches `S5m2_V37.bin`'s exact `.UPD` build timestamp `02/10 20:18` BCD!)**, **`+0x1C`: `0x0157` (`57 01`)**.
  - **Architectural takeaway:** Linux-side menu selection (`MC8223_allmenu.xml` vs. `MC8223X_allmenu.xml`) is driven by the compiled-in `program` header (`0x1_0F93_601C`), **not** `eep_fix`, whereas region/destination (`0x0131 → 0x06`) comes from `eep_ow` (`0x1_0F82_5C26/5C28`), and product strings / feature defaults live in `eep_fix` (`0x1_0F87_0000`).

---

### Step 20 (DONE — Read-Only Verified): `eep_fix` Upper Payload Catalog, `psm`→RTOS Video-Quality Wire Format & `ce_sensorctrl` / `IM_PRO_SEN` Hardware MMIO Bases!

- **1. `eep_fix` (`0x1_0F87_0000..0x1_0F88_FFFF`, 128 KiB) Layout & Upper 28 KiB Dump (`s5ii_eep_fix_18000_28k.bin`):**
  - 4 KiB stride scan across the full 128 KiB mirror confirmed non-zero data is sparsely distributed across `+0x04000..+0x1EFFF` (matching the `.UPD` diff's `31,232 B` total non-zero payload), while `+0x00000..+0x03FFF` and `+0x1F000..+0x1FFFF` are zero-filled.
  - Dumped `+0x18000..+0x1EFFF` (`28,672 B` @ `343 B/s`, 0 hangs):
    - `+0x188C0`: `misctop` boot config (`00 00 07 00 00 00 ff ff 00 00 10 27 03 00 00 00`).
    - `+0x18800..+0x1AF7F`: hardware / thermal / ISP / AF lookup tables.
    - `+0x1B000..+0x1B1FF`: IEEE-754 `float32` calibration/tuning table (`0.8, 0.25, 0.08, 3.0, 3.0, 0.0004, 0.7, 5.0, ...`).
    - `+0x1C000`: `"Panasonic"`, `+0x1C020`: `"DC-S5M2"`, `+0x1C040`: `"S5M2_"` (SSID/file prefix), `+0x1C0A0`: `0x270F` (`9999`), `+0x1C402`: `0x000C`, `+0x1C404`: `0x0001` (`op 0x3E` 8 KiB selector), `+0x1C41C`: `0x001E` (`30`).
    - `+0x1C800`: `"LUMIX"` (SD volume label); `+0x1C900`/`+0x1CC00`/`+0x1D040`/`+0x1E000`: numeric thresholds (`500`, `0x25/0x1A/0x12`, `8000/16000/3000`, `180`); `+0x1D080`: Frame.io Camera-to-Cloud device client ID string (baked into FW 3.7).
- **2. `psm` → Core 2 RTOS Video-Quality / Recording-Mode Wire Path:**
  - In `/tmp/psm.dis` (`0x475120..0x475138`), `"videoformat"` maps to setting ID **`0x5D`** (`93`) and `"videoquality"` maps to setting ID **`0xA1`** (`161`).
  - `0x427010` indexes the 179-entry recording-mode enum table (`s5ii_psm_modes.tsv`, `0x0012..0x0348` — covering ALL-I 800/600 Mbps `0x02F8..0x02FD` & `0x01E4..0x01E5`, 400 Mbps `0x00EE`/`0x032E`/`0x00F1`/`0x00F4`, and ProRes 5.8K `0x02FE..0x0305`, 3.3K `0x0306..0x030F`, C4K `0x029B..0x02A6`), formats `mode=setsetting&type=videoquality&value=%s`, converts to `(NetType, NetValue)` via `0x42bfa8`, and transmits a 512 B **`nwa` command `0x0002`** via `PsmReq_EvtSend` (`0x468e58`) over `/tmp/unix_sockstream_nwa` → `nwa` → Core 2 ICC `0xC001 → 0x8001` (`ICSM Pool 1`).
  - Because Service Mode (`04DA:2370`) only registers 3 Core 2 RTOS subscribers in `[[0x1_150C_D500]]` (`NwabTaskMain.c`, `dfs_api_ex.c`, `linuxutil_openssl.c`), the RTOS `psm`/remote-control subscriber for `0x0002` is only active in stock mode.
- **3. `ce_sensorctrl.c` (`0x1_1D4F_2000..0x1_1D4F_5FFF`), `ce_imgpipe_sen_vd_process` (`0x1_1D4B_8000..0x1_1D4B_9FFF`) & `IM_PRO` Hardware MMIO Register Map:**
  - Dumped `s5ii_impro_sen_8k.bin` (`0x1_1DAA_9100`), `s5ii_impro_pwch_ldiv_8k.bin` (`0x1_1DAA_B100`), `s5ii_impro_mmio_tbl_1k.bin` (`0x1_1EC7_17A0`), `s5ii_impro_p2m_pwch_reg_2k.bin` (`0x1_1DAA_4B00`), and `s5ii_sen_vd_8k.bin` (`0x1_1D4B_8000`).
  - **`ce_sensorctrl.c` (`/tmp/senctrl.dis` + strings `0x1_1EB8_1D00`/`0x1_1EB8_4B00`):** IMX410 readout uses **Sony SLVS-EC / SLVS-MI ComboPHY** (`CE_SensorCtrl_Ctrl_ComboPHY_{Pll_PowerDown,Bias,PI_Mixer,BitWidth,IF_1,IF_2,Deskew,PLL}`, `CE_SensorCtrl_Set_CB_{Top_SEN,Top_STAT,VD_SEN,HD_SEN}`, and trigger-stop guards `ce_senctrl_check_trg_stopped_{sen,sro}` across `SG`, `LVDS`, `SLVS-EC`, `SLVS-MI`, `MIPID`, `MPIMBRD`, `LINKMG`).
  - **Complete Milbeaut M20V `PRO` Hardware MMIO Base Map:**
    - **`0x1600_0000`**: `SENTOP` / `SLVS-EC` / `LVDS` / `MIPI` / `LDIV` / `P2M` / `PWCH` master MMIO block.
    - **`0x1600_0400`**: `SEN PHYCTL` (ComboPHY) MMIO block.
    - **`0x1600_4000 .. 0x1600_6700`** (40 channels × `0x100`, table @ `0x1_1EC7_17A0`, sub-table `0x1600_5800..0x1600_6700` @ `0x1_1EC7_1860`): per-channel `SEN OBD` / `OBT` / `P2M` / `PWCH` blocks.
    - **`0x1600_FE00` / `0x1600_FF00`**: `SEN` top IRQ & global status blocks (`0x1_1DAA_C990`/`C9F0`/`BFC0`).
    - **`0x1680_0000`**: `SRO` (Sensor Read-Out Pipe 0/1) MMIO base.
  - **Exact `PWCH` (RAW-to-DRAM DMA) & `P2M` (Pixel-to-Memory Packer/Cropper) Register Offsets (`s5ii_impro_p2m_pwch_reg_2k.dis`):**
    - **`PWCH` (`0x1_1DAA_4EE0..0x1_1DAA_50F0`):** `+0x00` `TRG` (`1`=start, 2-bit stop), `+0x04` `PAEN` (pause), `+0x08` `PWCHCTL`, `+0x0C` `PWAXCTL` (AXI burst/cache), `+0x10` `PWCHCTL2`, `+0x14` `PWLINE` (12-bit line trigger), `+0x18` `PWBFCTL` (multi-buffer), `+0x1C`/`+0x20` `PWINTENB`/`PWINTFLG` (bit 0 `PWF`, bit 4 `PWEF`, bit 8 `PWXF`), **`+0x40..+0x5F` (`PWSA0..3`, 4× 64-bit DMA `w_addr`, primary updated at `+0x40` by `0x1_1DAA_5050`)**, **`+0x60..+0x7F` (`PWSA4..7`, 4× 64-bit secondary ring)**, **`+0x80` (`PWLSIZE`, 32-bit line pitch)**, `+0x84` (2-bit mode).
    - **`P2M` (`0x1_1DAA_4B30..0x1_1DAA_4D0C`):** `+0x00` `TRG`, `+0x04` `PAEN`, `+0x08` `P2MCTL` (pack/bit-depth), `+0x0C` `P2MOFST` (15-bit), `+0x10` `P2MBS` (4-bit shift), `+0x14` `P2MCLIP` (16-bit), `+0x18` `P2MTYP`, `+0x50` `P2MVTRG` (14-bit V-start), `+0x54` `P2MHTRG` (14-bit H-start), `+0x58` `P2MVW` (16-bit V-height), `+0x5C` `P2MHW` (24-bit H-width), `+0x60`/`+0x64` (6-bit decimation), `+0x68`/`+0x70` (64-bit H/V valid bitmasks), `+0x78` enable.
  - **`ce_imgpipe_sen_vd_process` (`0x1_1D4B_8A70`, `s5ii_sen_vd_8k.dis`):** per-frame VD handler driving `Pause`, `PWCH` container allocation (`PWCH resource over`), and `IM_PRO_SEN_{P2M,PWCH,LDIV,BS,TOP}` (`0x1_1DAA_B8B0..C9F0`).
- **Operational Pacing Note (`s5ii_usb_check.py`):** `--peek48` defaults to `--delay 0`, so multi-dword `--peek48` (>64 B) without `--delay 0.002` can stall `EP 0x01` (`[Errno 110]`); always pass `--delay 0.002` on `--peek48` as well as `--dump48`.

---

### Step 21 (DONE — Read-Only Verified): Targeted 18-Region Batch Capture (`Priority 1–3`, 16,800 B, 0 Stalls)

- **Priority 1 (8 regions, `1,328 B`):**
  - `s5ii_p1_11db7d4d0_c0.bin` (`0x1_1DB7_D4D0`, `0xC0`): Complete 23-entry `eep_ow` destination lookup table (`0x0001→1`, `0x0100→2`, `0x010A→3`, `0x011B/0x0129→4`, `0x0107→5`, `0x0131/0x0102/0x0108/0x0109/0x0111/0x012A/0x012C/0x012D/0x012E→6`, `0x0130→7`, `0x0112→8`, `0x0106→9`, `0x0122→10`, `0x010B→11`, `0x0104→12`, `0x0105/0x0128→99`).
  - `s5ii_p1_11cb66f00_100.bin` / `.dis` (`0x1_1CB6_6F00`, `0x100`): `NwabTaskMain.c` public API veneers (`0x11cb66f00` subscribe → `0x11cb67390`, `0x11cb66f30` unsubscribe → `0x11cb67410`, `0x11cb66f60` send 512 B event → `0x11cb67500`).
  - `s5ii_p1_11cb65510_200.bin` / `.dis` (`0x1_1CB6_5510`, `0x200`): Generic RTOS OSAL event poster used by `evm_usbif.c` (`0x1_1D08_6120`) — allocates from MPF `[0x1_1CB6_5650]` via `0x1_1CA3_6DDC`, writes `{event_id, sub_id, len, ptr, flag}`, and sends via `0x1_1CA3_650C` with 10 ms-quantized timeout.
  - Live pointer/header snapshots: `s5ii_p1_1150cd500_20.bin`, `s5ii_p1_1150cd710_20.bin`, `s5ii_p1_1142b8da0_100.bin`, `s5ii_p1_10f936000_20.bin`, `s5ii_p1_10f825c20_10.bin`.
- **Priority 2 (6 regions, `5,584 B`):**
  - `s5ii_p2_11cf311f0_800.bin` / `.dis` & `s5ii_p2_11e743a10_2d0.bin`: Complete `dfs_api_ex.c` (`0x12000`) handler + 90-entry `int16` jump table (18 unique handler blocks `0x1_1CF3_12F0..0x1_1CF3_1520`) and neighboring module strings (`dfs_common.c`, `dfs_getcardinfo.c`, `dfs_task.c`, `dispcontrol.c`).
  - `s5ii_p2_11eb9afd0_200.bin` (`0x1_1EB9_AFD0`, `0x200`): Core 1–3 ICC context pointer table (`0x1_178B_2860`, `0x1_178B_2D88`, `0x1_178B_32B0`) + ISP parameter error strings (`NOT_BEGIN`, `NOT_INIT`, `PRM_E_*`).
  - `s5ii_p2_1178b2338_200.bin` (`0x1_178B_2338`, `0x200`): Live Core 0 ICC context showing active RX DMA `PA 0x4_2314_C000`, size `0x8400`.
  - `s5ii_p2_11fc16100_300.bin` / `.dis` (`0x1_1FC1_6100`, `0x300`): AArch64 long-branch veneer table (`adrp x16; add x16; br x16`) into T-Kernel (`0x1_0F94_4000..0x1_0F99_3FFF`).
  - `s5ii_p2_11d1ecb00_200.bin` / `.dis` (`0x1_1D1E_CB00`, `0x200`): Full `eep_ow` destination/region helper family (`0x11d1ecb10` flag, `0x11d1ecb30` setter `<= 0x137`, `0x11d1ecb60` normalized getter `0x15→0x109`/`0x11D→0x100`, `0x11d1ecba0` raw getter, `0x11d1ecbd0` region classifier).
- **Priority 3 (4 regions, `10,400 B`):**
  - `s5ii_p3_11daa8a60_1000.bin` / `.dis`, `s5ii_p3_11daa9a60_1000.bin`, `s5ii_p3_11daaaa60_6a0.bin`: Contiguous `IM_PRO_SEN` HAL coverage `0x1_1DAA_8A60..0x1_1DAA_B0FF` (confirming `0x1600_0000`/`0x1600_0400` MMIO bases across the full span).
  - `s5ii_p3_11d4d3b00_200.bin` / `.dis` (`0x1_1D4D_3B00`, `0x200`): `ce_imgpipe_sro.c` post-`SRO1HD` handler (lines `6982`/`6985`, calling `0x1_1D4C_E3D0`).

---

### Step 22 (DONE — Live Verified): Volatile Code Execution, Native Doom & Definitive Platform Studies (2026-11-27)

This step consolidates the live native-Doom milestone and the four offline studies completed in parallel: the definitive memory map (T9), boot/SD-autoload audit (T6/T12), timing/performance study (T8/T14), and display/camera-control feasibility study (T10/T11). All findings are volatile/read-only; no flash, EEPROM, calibration, or boot-chain writes were performed.

#### 22.1 One-Shot Service-Mode Execution Chain (`proven` live)

| Stage | Address / Artifact | Behavior |
| :--- | :--- | :--- |
| Trigger | `op 0x66` handler `0x1_1FCF_02D0` | Stock word `0xAA0003E4`; host arms a single branch (`0x17FFFF4C`), which self-restores the stock handler on entry. |
| Cave | `0x1_1FCF_0000..0x1FCF_02CF` (720 B) | Stage-1 loader `0x000..0x1EF` (496 B); `param0` at `0x200`; `\DOOM.TXT` path at `0x210`; DFS handle/bytes at `0x220/0x228`; saved registers `0x240..0x2AF`; status/marker `0x2B0..0x2C7`. The `TSK4302` trampoline at `0x270..0x28F` must be zero before arming. Lightbulb OS puts its display-commit trampoline (Display Probe) at `0x230..0x23F`, which the loader never uses. |
| GR plane commit | `0x1_1DA4_0A70` (set descriptor: pipe, plane 4 = GR0 / 8 = GR1, descriptor with the buffer address at `+0`), `0x1_1DA4_0BC0` (set address) | Called only from `0x1_1DA3_B7D0`/`0x1_1DA4_E950` and `0x1_1DA3_B7B4`/`0x1_1DA4_E964`. Per-pipe shadow `0x1_17CE_1F30` (`0x30` B: `+0` plane, `+8` address), committed descriptors `0x1_17CE_1D30` (`0x28` B). GR0 address register per pipe `0x1648_2440 + pipe × 0x4000`, holding the buffer VA − 4 GiB. |
| Loader | `s5ii_m6_doom_loader_payload.bin` | `DFS_Open/Read/Close` reads `\DOOM.TXT` in ≤512 KiB chunks into `0x1_C440_0000` (3 MiB cap), `dc ivac` + `ic iallu`, switches to `SP = 0x1_C4BF_FFF0`, calls `s5ii_main(size, param0)`, then resumes `op 0x66` at `0x1FCF_02D4`. |
| Payload | `DOOM.TXT` (363,024 B current) | Native AArch64 `doomgeneric`; linked at `0x1_C440_0000`; 64 MiB heap at `0x1_C4C00000`; 56 KiB log at `0x1_C8C00000`; telemetry at `0x1_C8C0F000`; keyring at `0x1_C8C0F100`. |
| WAD | `0x1_C27E_0000` (28,795,076 B) | Freedoom WAD, DFS-loaded or 28-chunk preloaded; cached reads with `dc ivac`; **never** read via `op 0x48` (bit-31 `sxtw` hazard). |
| Hook safety | Site A `0x1_1D0A_BA10` = `0x97FFFCAC`; Site B `0x1_1D0A_BB80` = `0x97F09EBC` | Install only if both stock words match; save/restore all touched callee-saved registers; auto-unhook on exit; trampoline zeroed. |

`launch_doom.py` wraps the workflow: dry-run by default, `--execute` required for a Class V run, stock-anchor verification, default `param0=0x0025012C` (BG task, `-warp 1 1`, OSAL GR1 hide, 300 s), `--duration 0` for untethered unlimited play, `--status`/`--log-tail` (Class R `op 0x75`), `--quit`, and `--recover`.

#### 22.2 Display, UI Suppression & Native Input (`proven` live)

- **Port-2 CLUT8 GR0:** triple buffers at `0x1_23B9_E000 / 0x1_23CC_E000 / 0x1_23DF_E000` (1280×960 pitch 1280, 720×480 visible). Doom renders 320×200 and scales 2.25×/2.4× into the full 720×480 window using cached blits (`0x1_` alias) + `dc cvac`.
- **GR1 OSD hide:** the center AF-focus box and the rest of the ARGB OSD live on the Pipe-1 GR1 plane (`0x1648_7440`, `0x4_25D2E100`, stride `0x1400`). They are hidden cleanly with the OSAL DISP mailbox API `0x1_1DA3_ED30(pipe=0, mask=0x07, NULL, NULL)` (`0x17 → 0x07`, clearing GR1 bit 4). Restore (`0x07 → 0x17`) runs from the `TSK4302` OSAL context on exit. **No raw DISP MMIO/latch from the raw Doom task** — the earlier bit-21 Z-order swap hard-crashed the camera.
- **Native buttons:** the `TSK4302` hook at `0x1_1D0A_BA10` saves `p[0..11]`, zeroes the K19 banks, calls the stock handler `0x1_1D0A_ACC0`, restores the banks, and returns 1. This keeps ACK/release state consistent, suppresses camera UI actions, and maps D-pad/AF-ON/Shutter/MENU/Q/PLAY/DISP into Doom.
- **Exit:** `DISP+Q` ends the game, stops the audio path if enabled, restores GR1, and returns to stock Service Mode. Verified live with the stock OSD fully restored.
- **Remaining input work (T2):** the analog joystick is exposed as **K19 Bank2 `p+0x20`** (`Left 0x01`, `Right 0x02`, `Up 0x04`, `Down 0x08`, `Press 0x10`), not the one-shot `0xEE000` payload. It is mapped and live-verified in E1M1; the front/rear/control dials remain to be scanned.

#### 22.3 Definitive Memory Map & USB Access Rules (T9 — `proven`)

- **MMU:** `TTBR0_EL1 = 0x4_0FBD_0000`, 64 KiB granule, `MAIR_EL1 = 0x0044_00FF` (Attr0 cached WB-RA-WA, Attr1 Device-nGnRnE, Attr2 Normal non-cacheable).
- **Cached DRAM:** `L2[8..31]` maps `VA 0x1_0000_0000..0x3_FFFF_FFFF` to `PA = VA + 0x3_0000_0000` (`0x4_...`), RWX, normal WB.
- **Uncached alias:** `L2[32..127]` maps `VA 0x4_0000_0000..0xF_FFFF_FFFF` to `PA = VA`, RWX, normal non-cacheable.
- **Canonical rule:** `VA_cached = PA − 0x3_0000_0000`; `VA_uncached = PA`. The 180 MiB shared video ring is `0x1_C27E_0000..0x1_CDBE_0000` (`PA 0x4_C27E_0000..`), idle in Service Mode.
- **`op 0x48`:** direct `ldr`, 4 B, bit 31 **must be 0** (the handler sign-extends with `sxtw`; a video-ring address crashes the camera). Start rounds down to `0x80`; fragile string pages need `--delay 0.002` and ≤1 KiB chunks.
- **`op 0x75`:** uncached `ldrh`, 2 B, indexed from `0x1_0000_0000`; **safe for the video ring** (`0x1_C8C0_xxxx`). Always pass the cached `0x1_...` VA.
- **`op 0x76`:** uncached `strh` (2 B) for volatile host→target writes; target must read via `0x4_...` or `dc ivac`; code patches also need `ic ialluis`.
- **`op 0x5C`/`0x9B`:** <4 GiB only; `op 0x9B`/`0x5C` truncate to 32 bits.

#### 22.4 Timing: `CNTVCT_EL0` Is 24.0 MHz, Not 27 MHz (T8 — CONFIRMED LIVE, runtime updated)

- `CNTFRQ_EL0` reads `0`; the DTB `genclk` is `27,000,000 Hz`, which is why the first Doom/EVTSCAN ports assumed 27 MHz.
- Two independent EVTSCAN datasets point to **`CNTVCT_EL0 ≈ 24.0 MHz`** (`uclk48xi_div2 = 48 MHz / 2`):
  - EVTSCAN v2 nominal 90 s finished at ~101.4 s wall clock; `90 × 27/24 = 101.25 s`.
  - EVTSCAN `0x11f003` VSYNC reported 14.81 ms vs. the real 59.94 Hz 16.67 ms; `0x11f10b` reported 44.67 ms vs. the real 20 Hz 50.00 ms. Both ratios are `24/27 = 0.8889`.
- **Confirmed live (2026-11-27):** a 60 s nominal BG run on the old 27 MHz build took **~67.5 s wall clock** with `elapsed_ms=60,135`; after setting `S5II_CNTVCT_HZ = 24,000,000` and `S5II_TICKS_PER_MS = 24,000` in `s5ii_runtime.h`, a 5 s sync run reported `5,157 ms` and a 10 s BG run reported `10,156 ms`. Final build `367,072 B`, SHA `fdbea99d…5d04`. Doom's time base and all CNTVCT-scaled durations are now exact.
- The T-Kernel 1 ms tick is independent (`0x0E00_00C0`, 6.75 MHz reload), and the ARM SP805 watchdog (`0x0C86_C000`) is disabled/unreferenced; no watchdog reset occurred in 180–300 s Doom runs.

#### 22.5 Boot Chain, SD Autoload & Firmware Integrity (T6/T12 — documentation only, `P` boundary)

- **No boot-time body-code autoload has been found yet on FW 3.7.** Audited: `loader1` (`0x0820_0000`), RTOS `usermain()`/`0x1_1D16_1060`, `/sbin/finit` + all 47 `/etc/init.d/*` scripts, all 1,528 files in `rootfs1`/`rootfs2`, and the 212 `04DA:2370` USB opcode handlers. `loader1`'s storage MMIO is the Cadence **NAND** controller at `0x1980_0000` (DTB `status = "disabled"`), not the SDHCI at `0x1983_0000` (Linux `mmc0`); no FAT/MBR/path strings and no SDHCI references appear in it. None of the audited surfaces reads an SD boot script or body-code binary at startup. **This is a negative finding across those surfaces, not a proof that the camera never uses SD at boot:** all 308 RTOS tasks, the daemon internals, the on-camera service menu, and a boot-time firmware-update probe remain untraced (see `S5II_BOOT_AND_SERVICE_STUDY.md` §6). The stock SD firmware updater exists but is user-triggered and writes flash.
- **`dfs` daemon audit (2026-11-27):** the 477,648-byte `/usr/pvc/bin/dfs` ELF was reconstructed from its four rootfs1 LZO blocks and audited. Its **only** `system()` call is the fixed `modprobe sdd debug_log_addr=… debug_log_size=…`; there are no `popen`/`exec*`/`fork` imports and no autorun/script/firmware strings. The Linux SD-serving daemon does **not** autoload from the card.
- **`0x1_0FA4_B26C` is a DFS transport selector, not an autoload flag:** `0` = Linux `/usr/pvc/bin/dfs` ICC proxy (`0x12000`); non-zero = native RTOS FAT fallback (`0x1_1CB3_xxxx`). It does not control boot or service-mode execution.
- **`.UPD`/`.BIN` updates are cryptographically closed:** CRC32 + ECDSA P-256 signature (`+0x220`) + per-partition AES-CTR-class encryption with model/partition subkeys and SHA-256 digests. As of now, all project changes are volatile.
- **Sole compliant path:** boot Temporary Service Mode (`PLAYBACK + AF ON + Power`), fire the one-shot volatile USB trigger, then unplug and play untethered. Battery pull restores 100% stock. This is the recommended T7 workflow.

#### 22.6 Audio (T13 — DONE: clean 2ch SFX, clean DISP+Q exit)

- **AUD_OUT / Audio Output Manager:** task `0x1_1D3D_7E80`; start wrapper `0x1_1DA5_5CF0(const cfg*, cb)`; stop `0x1_1DA5_63A0(out_id)`. Built-in speaker/HP is **AUD_OUT channel 0** (`out_id=0`). A live Panasonic playback peek at `0x1_0FA6_F808` showed ch0 `mode=0x10`, `bits=0x18` (24-bit), stereo, callback `0x1_1DA54420`, 208 blocks completed.
- **Config validation** (`0x1_1DA5_3D20`): `bits_enum` 1 = 16-bit / 2 = 24-bit; `num_blocks = total_buf_bytes / block_bytes` in `2..64`; `frames_per_block` must be a multiple of 256. The Doom ring is 48 kHz, 16-bit stereo, 8 × 1024-frame blocks (4096 B/block, 32 KiB total, 21.33 ms/block).
- **Callback chain (`proven`):** the worker `0x1_1D3D_B130` builds a 24-byte info struct at `sp+0x48` and calls the **manager wrapper `0x1_1DA5_4420(&info)`**. The wrapper extracts `info->buf`, accumulates `info->bytes` until `block_bytes`, then calls **our** registered callback with `x0 = pcm_buf` (`0x1_1DA5_4540: ldr x0,[x0]; blr x1`) — not `&info`:
  ```c
  typedef struct { uint32_t unit; uint32_t pad; void *buf; uint32_t bytes; uint32_t block_idx; } ce_aud_cb_info_t;
  ```
  The earlier build rejected the direct PCM pointer, so the ring stayed silent even though the manager and DMA ran. The current callback accepts direct `pcm_buf` (cached `0x1_` and uncached `0x4_` ring aliases) and falls back to `&info` for a direct AUD_OUT call.
- **Current build:** `DOOM.TXT` **363,152 B**, SHA-256 `e5a4c870e8c64557443621a8cb358d0b12e59dbfb287d44244027d91ebc2cc06` (0 undefined, 0 FP/NEON, 0 LSE; host test PASS). Audio remains opt-in behind `param0` bit 22 (`0x00400000`, `--audio`), off by default.
- **Status (2026-11-27 live):** **T13 is complete — clean Doom SFX and clean DISP+Q exit.** Final build `367,088 B`, SHA `661d8cd6…b46c`, `param0=0x0061003C`: 48 kHz, 24-bit, **2ch stereo on AUIF unit 0** (`mode=0`, 8,192 B blocks, 32 KiB ring). `F4B0 sp=1 pend=0`, `cur=1/0 act=1/0`, CRUS `0400=0080`, `cb=1341 bad=0`, exit `code=0`. Five fixes: (1) HDMAC physical `0x4_` alias + 128-byte alignment; (2) `vol=6` max DAC gain; (3) real yielding `osal_dly_tsk 0x1CA37064` +100 ms so TSK `0x98` dequeues `F4B0`; (4) SFX 24-bit samples left-justified (`int16 << 16`, lane [31:8]); (5) plain 2ch unit-0 instead of 4ch dual-unit (`mode=0x10`), which ticked despite a clean PCM ring. Log: `s5ii_aud_final_2ch_log.txt`. The final combined 24 MHz build `367,072 B` (SHA `fdbea99d…5d04`) re-verified the same audio path with a smooth 10 s tone.

#### 22.7 Display Compositor & Camera-Control Feasibility (T10/T11 — `proven` offline, live-confirmed where noted)

- **OSAL context rule:** Panasonic OSAL APIs call `osal_get_tid()` (`0x1_1CA3_635C`) and route replies through the 308-entry OSAL table (`0x1_0FAC_8FB8`). A raw `tk_cre_tsk` task is not in that table and will hang/fault. Safe contexts are: `op 0x66` (`TSK1155`, Core 0), `TSK4302` (`0x1_1D0A_BA10`, Core 2, 60 Hz+), and Core 3 Linux userspace (`psm`/`nwa`/`cam.cgi`, stock mode only).
- **GR1/AF overlay:** solved via `0x1_1DA3_ED30`; the ~2 Hz `0xFA` clear lives upstream in the UI drawing task (`0x1_1DA4_0A70` contains no memset), and is outrun by the cached Port-2 blit, so patching it is unnecessary and higher risk.
- **Callable APIs:** DFS (`0x1_1CF3_25D0/2880/2A40/2C10/2750`), DISP mask (`0x1_1DA3_ED30`), audio manager (`0x1_1DA5_5CF0/63A0`), OSAL event poster (`0x1_1CB6_5510` → `DTQ266` → `TSK4302` → `0x1_1CCD_3670`), and the stock-mode `psm` 512-byte `cmd=0x0002` `(NetType, NetValue)` wire path.
- **T11 probe plan (Class R, 0x80-aligned, ≤1 KiB):** `evm_usbif` router `0x1_1D08_57D0`; `TSK4302` forwarder `0x1_1CCD_3670`; `TSK2265/TSK4283` joystick/dial handlers `0x1_1D02_9C60/9F50`; `TSK4303` state handler `0x1_1D09_96C0`; live `PWCH`/`P2M` MMIO snapshot at `0x1600_5800`. These map the remaining setting/mode/joystick entry points without ISP writes.

#### 22.8 Current status snapshot

| Task | Status |
| :--- | :--- |
| T1 AF overlay / HUD | **DONE (live)** — GR1 hide via OSAL `0x1_1DA3_ED30`, stock OSD restored on `DISP+Q`. |
| T2 Joystick + dials | **Joystick DONE (live); dials pending** — K19 Bank2 `Left 0x01`, `Right 0x02`, `Up 0x04`, `Down 0x08`, `Press 0x10`; wired into the TSK4302 hook. |
| T3 REC + exit | `DISP+Q` **DONE**; REC weapon-cycle check pending. |
| T4 USB drop | Documented; harmless for untethered play. |
| T5 Auto-WAD | Implemented in `s5ii_main`; cold-boot timing check pending. |
| T6/T12 SD autoload | **DONE (docs, negative finding)** — no body-code autoload found yet; stock SD firmware update exists; audit gaps and falsification tests in §6 of `S5II_BOOT_AND_SERVICE_STUDY.md`. |
| T7 Launcher UX | **DONE (offline-tested)** — `launch_doom.py` + `usb_kbd.py` status/log/quit. |
| T8 Timing | **DONE (live confirmed 24 MHz; runtime updated 2026-11-27).** |
| T9 Memory map | **DONE** — full 8,192-entry TTBR0 L2, aliases, op rules. |
| T10 Compositor | **DONE** — GR1 solved; `0xFA` clear audited. |
| T11 Imaging/control | **DONE (feasibility + 5 Class R probes)**. |
| T13 Audio | **DONE (live)** — 2ch 48k/24b clean SFX, 24 MHz build `fdbea99d`; opt-in. |
| T14 Perf/thermal | **DONE** — blit/cache budget, ~50 fps, safe sustained settings. |

---

## 6. Further Reading & Local Toolkits
- [Magic Lumix — Panasonic S9 and GX80 officially hacked (EOSHD)](https://www.eoshd.com/comments/topic/90652-magic-lumix-panasonic-s9-and-gx80-officially-hacked/)
- Local repositories & firmware images in this workspace:
  - `lumix-fullframe-reverse/` — S5 II / S5 IIX / S9 `.UPD` container & crypto proofs, 6-model comparison, MTP `0x9102`–`0x9104` WPD notes
  - `lumix-g97-reverse/` — `04DA:2370` scanner, `lumix_try.py`, `0x5C` block dumper, PTP prober & PCAP decoder
  - `s5-unlocker/` — DC-S5 Mark I volatile RAM unlocker, multi-anchor safety blueprint, WebUSB / Android OTG / macOS C clients
  - `S5m2_V37.bin` & `S5m2XV27.bin` — Official S5 II (v3.7) & S5 IIX (v2.7) firmware images used for the 58-partition diff
- **Native-Doom / platform studies (2026-11-27):**
  - [`S5II_MEMORY_MAP.md`](S5II_MEMORY_MAP.md) — complete 8,192-entry `TTBR0_EL1` L2 decode, cached/uncached alias rule, video-ring layout, `op 0x48/75/76` rules (T9).
  - [`S5II_BOOT_AND_SERVICE_STUDY.md`](S5II_BOOT_AND_SERVICE_STUDY.md) — boot chain, `.UPD` ECDSA/AES integrity, zero SD-autoload verdict, `0x1_0FA4_B26C` audit (T6/T12).
  - [`S5II_TIMING_AND_PERF.md`](S5II_TIMING_AND_PERF.md) — `CNTVCT_EL0 ≈ 24 MHz` evidence, 1 ms T-Kernel tick, watchdog, blit/cache budget, sustained play (T8/T14).
  - [`S5II_CAMERA_CONTROL_STUDY.md`](S5II_CAMERA_CONTROL_STUDY.md) — OSAL context rule, GR1/`0xFA` compositor audit, callable APIs and Class R probes (T10/T11).
  - `NEON_TASKS.md` — task status matrix; [`T13_AUDIO_HANDOFF.md`](../research/audio/T13_AUDIO.md) — audio manager, callback ABI and final 2ch status.
  - [`native_doom_gr1hide_success.txt`](../doom/logs/native_doom_gr1hide_success.txt) — T1 live verification (AF box gone, `DISP+Q` restores OSD); [`native_doom_audio_cb_fix.txt`](../doom/logs/native_doom_audio_cb_fix.txt) — callback convention fix and counter plan.
  - [`s5ii_doom_plan.md`](../doom/s5ii_doom_plan.md) — canonical Doom port history; [`s5ii_doom/`](../doom/s5ii_doom/) — `launch_doom.py`, `usb_kbd.py`, `DOOM.TXT`, mixer and runtime.

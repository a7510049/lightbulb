# USB-C SSD as the RAW pipe: research

**Date:** 2026-12-07
**Question:** can Lightbulb write RAW to a USB-C SSD instead of the SD card, how fast, and what has to be built?
**Companion to:** [`S5RAW2_SPECS.md`](S5RAW2_SPECS.md). The source tags are the same: **[M]** measured, **[F]** firmware or register evidence, **[X]** external, **[A]** assumption, **[?]** unknown (listed in §8).

---

## 1. Answer

- **The hardware can do it.** The S5 II has a Synopsys DWC_usb31 dual-role controller with xHCI [F], on a USB 3.2 Gen 2 Type-C port [X]. The S5 IIX uses the same body and sensor [X] and almost certainly the same SoC [A]; 48 of the 58 firmware partitions are identical [F]. It writes up to **1.9 Gbps (≈ 238 MB/s)** to an SSD [X]. That is 2.2–2.6× the S5 II's SD ceiling (about 90–110 MB/s [X]).
- **The stock S5 II software cannot do it.** Its Linux file service (`dfs`) opens only the two SD slots [F]. The USB host stack exists, but it is used for tethering. No camera setting turns on an SSD sink.
- **So Lightbulb has to bring its own write path.** There are two options (§5):
  - **R:** a small polling xHCI + USB mass-storage driver on the RTOS cores, writing straight from our frame buffers.
  - **L:** a helper on the Linux core that uses Panasonic's own host stack.
- **Recommendation: path R.** We already run code on the RTOS. Path L needs Linux code execution, which we don't have yet. Path R costs almost no CPU per byte, and U-Boot's polling xHCI and mass-storage code is GPL-2.0+, so it can be reused in this GPL-2.0 project.
- **What an SSD changes for the format:**
  - **3K open gate 23.976/25p as plain 12-bit packed RAW:** 214–223 MB/s, inside the rate the IIX already sustains.
  - **No CPU work per pixel.** The tap's hardware 12-bit packing is already proven [F], so there's no encoder, no quantiser and no banding.
  - **Lossless 3K open gate:** 75–116 MB/s, on a drive that costs far less per GB than V90 cards [A].
  - **Direct offload:** the SSD plugs straight into the editing computer.
- **It doesn't replace the SD work.** Bring-up has real unknowns (§8): the USB glue and PHY setup, who switches VBUS, and how the Type-C orientation is handled. V60/V90 SD stays the near-term path, and the S5RAW 2 codec work still matters for SD and for long takes.

---

## 2. Hardware facts

| Fact | Value | Source |
|---|---|---|
| USB controller | `socionext,f_usb31drd_m20v` wrapper around `snps,dwc3` (DWC_usb31) at `0x1988_0000`, 64 KiB | [F] DTB `usb31@19880000` |
| Glue/PHY block | `reg-subsys` at `0x1BA6_0000`, 128 KiB; clock `apb_bus`; resets `reset` and `hif` | [F] DTB |
| Controller clocks | `ref`, `bus_early`, `suspend` | [F] DTB |
| Interrupt | GIC SPI `0xB9` (185), level; delivered to the Linux core | [F] DTB |
| Default role | `dr_mode = "peripheral"`; Linux switches it with `dwc3-milbeaut hostmode=1` | [F] DTB, `usbhoststart` |
| Speed cap | no `maximum-speed` property, so the IP maximum applies; port sold as USB 3.2 Gen 2 (10 Gbps) | [F] DTB / [X] Panasonic |
| DMA addressing | the `soc` bus `dma-ranges` maps `0x4_0000_0000` to itself, so the controller DMAs to CPU physical addresses directly, 64-bit | [F] DTB |
| DMA coherency | no `dma-coherent` property: caches must be cleaned before the controller reads, and invalidated after it writes | [F] DTB |
| Our buffers | frame pool VA `0x1_C8D6_0000` = PA `0x4_C8D6_0000`, 76 MiB, inside the shared video ring | [F] lantern_mem.h |
| Tap packing | hardware 12-bit packed output proven (P2MCTL `0x200`, PBSFT 4, PWDW 0) | [F] |
| Same body as the IIX | same body and sensor [X]; same SoC assumed [A]; 48 of 58 firmware partitions identical, all USB-related ones included [F] | [X] TechRadar / [F] SSD_RECORDING_FINAL_REPORT §6 |

---

## 3. Stock firmware: what exists and what is missing

| Layer | S5 II | Source |
|---|---|---|
| Linux host controller drivers | `xhci-plat-hcd.ko`, `dwc3.ko`, `dwc3-milbeaut.ko` in rootfs2 | [F] rootfs2 file list |
| Mass storage in the kernel | **built in:** `usb-storage`, `uas`, `scsi_mod`, `sd_mod`, `xhci-hcd`, `usbcore`, staging `exfat`, `vfat` | [F] `modules.builtin` from the live rootfs1 dump (2026-12-08) |
| When Linux holds the controller | `dwc3.ko` + `dwc3-milbeaut.ko` are modules: `usbgadget start` / `usbhoststart` load them, `usbgadget stop` / `usbhoststop` unload them. With nothing connected the controller is probably unbound [A] | [F] `/etc/init.d/usbgadget`, `usbhoststart` |
| Device nodes | `/dev/sda` exists as `b 8,0` | [F] |
| Host start | RTOS `USB_StartHost` / `M_SET_USB_HOST` → ICC `0xC003` → `uha` → `/etc/init.d/usbhoststart` | [F] |
| Why the host stack is there | USB tethering to a phone (`ipheth`, `rndis_host`, `libusbmuxd`), used for Frame.io upload since FW 3.0 | [F] / [X] |
| RTOS media type "USB-SSD" | the media selector `0x1_1D08_81E0` returns mode 3 when `+0x6BF5 == 1`; the recorder's >799 Mbps gate checks the same flag | [F] |
| RTOS strings | `(USB-SSD)`, `USB HOST`, `USB_PD`, `mov play … [slot0/slot1/ssd]` | [F] rtdump strings |
| **File service with a USB volume** | **absent:** `dfs` opens only `/dev/sdd0` and `/dev/sdd1` (`sdd.ko` = "V11 SD device driver") | [F] proven |
| Menu | no USB-SSD item, with an SSD plugged in | [M] user test 2026-11-28 |

How the IIX behaves, from Panasonic's documents (requirements the S5 II port is known to meet on that body):

| IIX behaviour | Source |
|---|---|
| SD is limited to 600 Mbps; anything above goes to the SSD | [X] Panasonic compatibility page |
| ProRes 422 HQ up to 1.9 Gbps to the SSD; above 60p cannot go to the SSD | [X] Panasonic S5IIX product pages and features article |
| The camera powers the SSD over the cable and drains the battery faster; some drives get "insufficient power" and don't run | [X] manual 0109 |
| No hubs, USB extension cables or adapters | [X] manual 0109 |
| `[USB-SSD] ON` turns off card recording, card playback, USB and streaming | [X] manual 0109 |
| Drives over 2 TB cannot be used; format in the camera first | [X] compatibility page |
| A hot SSD can slow down its writes | [X] compatibility page |
| Tested drives: Samsung T5, T7 Shield (camera FW ≥ 1.2), T9 (FW ≥ 1.5); SanDisk Extreme, Extreme PRO, PRO-BLADE TRANSPORT; Nextorage NX-P2SE; 500 GB–2 TB | [X] compatibility page |

The 2 TB limit matches the 2 TiB maximum of an MBR partition, and of 32-bit SCSI block addresses (`WRITE(10)`). The IIX probably uses one of the two [A]. Lightbulb should support GPT and `WRITE(16)` so the limit doesn't apply.

---

## 4. What an SSD unlocks

### 4.1 12-bit packed RAW, no compression (MB/s)

| Raster | 23.976 | 25 | 29.97 | 50 | 59.94 |
|---|---:|---:|---:|---:|---:|
| 3K open gate 2984×1992 | **213.8** | **222.9** | 267.2 | 445.8 | 534.4 |
| 3K 16:9 2984×1678 | 180.1 | 187.8 | 225.1 | 375.5 | 450.2 |
| 2K open gate 2008×1344 | 97.1 | 101.2 | 121.3 | **202.4** | 242.6 |
| 1080p crop | 74.6 | 77.8 | 93.2 | 155.5 | 186.4 |

Reading the table:
- **Bold:** inside the rate the IIX sustains to an SSD (237.5 MB/s) on the same chip [X].
- **Above it** (3K OG 29.97, 2K OG 59.94): plausible on a 10 Gbps link, but unproven.
- **50p and up at 3K:** beyond any USB 3.2 Gen 2 SSD path a camera has shown.
- Whether the tap even runs at 50/60p in 3K or 2K depends on the stock mode [?].

Lossless compression of 3K open gate at 23.976p:
- **4.23 bpp** (better coder, noisy test frame): **75.4 MB/s**.
- **5.67 bpp** (current block coder): **101 MB/s**.
- **About 6.5 bpp** (a busy scene) [A]: **116 MB/s**.

All three fit an SSD with room to spare. The CPU limit stays: compression needs all three cores at 24p (S5RAW2 §4.5). Plain 12-bit packed needs no CPU.

### 4.2 Recording time per drive (minutes)

| Drive | 75 MB/s | 101 MB/s | 214 MB/s | 267 MB/s |
|---|---:|---:|---:|---:|
| 1 TB | 221 | 165 | 78 | 62 |
| 2 TB | 442 | 330 | 156 | 125 |

For comparison, a 256 GB V90 card at 75 MB/s holds 57 min.

### 4.3 The real limit: how long a write stall we can ride out

Formula: buffered time = buffer ÷ data rate.

| Buffer | 75 MB/s | 101 MB/s | 214 MB/s | 267 MB/s |
|---|---:|---:|---:|---:|
| 76 MiB (today's frame pool) | 1.06 s | 0.79 s | **0.37 s** | **0.30 s** |
| 180 MiB (whole video ring, if the stock recorder is idle) [?] | 2.5 s | 1.9 s | 0.88 s | 0.71 s |

SSDs pause for garbage collection, cache flushes and heat. At uncompressed rates the pool holds well under half a second, so:
- the longest write stall of each drive must be measured (§7);
- more DRAM is a requirement for uncompressed 3K (S5RAW2 §13 #11).

---

## 5. Two ways to build the write path

### Path R: our own USB host driver on the RTOS cores (recommended)

The recorder task, or a dedicated task, drives the xHCI controller by polling. The controller DMAs straight from the frame pool to the SSD.

| Piece | Work | Size estimate [A] |
|---|---|---|
| Glue + PHY bring-up | replay what `dwc3-milbeaut.ko` does: clocks, `reset`/`hif` resets, `reg-subsys` PHY setup, Type-C lane orientation | small, once the module is recovered (§8 S0-1) |
| DWC3 host mode | core soft reset, `GCTL.PRTCAPDIR = host`, USB2/USB3 PHY config (`GUSB2PHYCFG`, `GUSB3PIPECTL`), the usual DWC3 errata bits | ~200 lines |
| xHCI | one device, control + 2 bulk endpoints; command, event and transfer rings; 64-bit contexts (`AC64`); polling, no interrupts | ~1500 lines |
| Mass storage | Bulk-Only Transport (BOT); SCSI `INQUIRY`, `TEST UNIT READY`, `READ CAPACITY(16)`, `READ/WRITE(16)`, `SYNCHRONIZE CACHE`; UAS later if BOT is too slow | ~500 lines |
| File system | read MBR/GPT; exFAT: find a contiguous free run, allocate the clip file once (`NoFatChain`), stream into it, finish the directory entry at stop | ~800 lines |
| Coexistence | claim the controller only while Linux has no USB driver bound; give it back after recording | small |

Why this path:
- **No Linux dependency.** Lightbulb already runs on the RTOS cores.
- **Zero copy.** Plain 12-bit frames go tap DMA → DDR → USB DMA, and the CPU never touches the pixels. An xHCI transfer can chain several buffers, so the frame header and the frame data don't need to be copied together.
- **Deterministic.** We control queue depth, write size and flush points.
- **Reusable code.** U-Boot already has a polling xHCI driver, DWC3 host setup and BOT mass storage, made for bare metal without interrupts [X]. U-Boot is GPL-2.0+, so we can reuse it in this GPL-2.0 project.

Risks:
- Glue/PHY setup is unknown until the module is recovered.
- Who switches VBUS and the Type-C source role is unknown (§8).
- Bring-up without a debugger. All USB traffic goes through code that also owns the frame buffers.

### Path L: a helper on the Linux core

The RTOS asks `uha` to run `usbhoststart`. Linux enumerates the SSD as `/dev/sda`. A helper process maps our frame pool through `/dev/exmem` and writes it to `/dev/sda`. `ptpip` and `nwa` use this kind of mapping already [F].

Why this path:
- It reuses Panasonic's tested host stack: PHY, xHCI, UAS, SCSI.
- Little low-level code.

Why it comes second:
- **No way to run our code on Linux yet.** The candidates are all unproven:
  - write a payload into Linux memory from the RTOS (the kernel is `nokaslr`, and its image is in RAM);
  - patch the RAM-backed squashfs (this only works for files whose blocks are not in the page cache yet);
  - the `/dev/exmem` request path (it maps memory but runs nothing).
- **CPU cost on the Linux core.** `/dev/exmem` mappings can't be used for `O_DIRECT`, so the helper must copy about 214 MB/s on a core that also runs `dfs` and networking.
- **Two operating systems in the data path.** A crash on the Linux core can take the whole take with it.
- **VBUS still has to come from the RTOS side.** `usbhoststart` doesn't switch power [F].

### Compared

| | Path R (RTOS driver) | Path L (Linux helper) |
|---|---|---|
| Needs Linux code execution | no | **yes (not available)** |
| CPU per byte | ~0 (DMA) | copy on the Linux core |
| New code | ~3–4k lines | ~1k lines + an exec primitive |
| Reuses Panasonic's tested USB stack | no | yes |
| Glue/PHY knowledge needed | yes | no |
| VBUS/role switching needed | yes | yes |
| Can also write proxies to SD at the same time | yes (DFS stays free) | yes |

---

## 6. Requirements for the SSD pipe

### 6.1 Data path
- Writes of **≥ 4 MiB**, sector-aligned. Each frame block is padded to 4 KiB. A 3K 12-bit frame is 8,916,192 B, which is not a multiple of 512, so it is padded to 8,916,992 B.
- **Keep the link busy.** BOT runs one SCSI command at a time, so the next command's descriptors are ready before the current one ends. With UAS, queue several commands.
- **BOT is fast enough for v1.** In Tom's Hardware's SSD test on a 5 Gbps link, BOT levelled off at about 315 MB/s [X]. That is above the 214–223 MB/s needed for 3K OG 24/25p.
- The pixels are never copied: transfer descriptors point at the tap buffers. Only the CPU-written headers need a cache clean.
- **Order of release:** a frame buffer goes back to the tap only after its write has completed (`CSW` status good).

### 6.2 Crash safety
- Use the S5RAW 2 container unchanged: tagged blocks, checkpoints, end index (S5RAW2 §7).
- `SYNCHRONIZE CACHE` at every checkpoint, about once a second. Pulling the cable cuts the SSD's power, and its own write cache dies with it.
- The clip file is allocated once at start, so a crash leaves a file of full allocated size with a stale valid length. Studio's recovery reads the checkpoints and the index.
- Allocation and directory entries are written only at start and at stop. Nothing on disk changes mid-take apart from data.

### 6.3 File system and drives
- exFAT on MBR or GPT; above 2 TB with GPT and 16-byte commands.
- A volume formatted on a computer is accepted. An optional "prepare drive" in camera writes a fresh exFAT with 1 MiB alignment and a large cluster size.
- One file per take. No 4 GiB splits needed on exFAT.
- Write to SD at the same time: metadata, proxies, a copy of the index.

### 6.4 Power, heat, safety
- VBUS is switched only through the stock firmware path, never by direct writes to the power controller.
- Before allowing SSD recording, check the battery: the IIX refuses some drives for lack of power [X]. The S5 II's `+0x6BF5` flag is already qualified by the battery [F].
- No hubs or extension cables. Start with Panasonic's tested drives.
- The HUD shows SSD temperature (SCSI log page or the bridge, if it reports it) and buffer fill. Stop cleanly before the buffer overflows.
- Everything stays in RAM: no flash, EEPROM or settings writes. Taking out the battery restores stock.

### 6.5 Quality modes this enables (add to S5RAW2 §6.3)
- **Uncompressed 12** (SSD only): 12-bit packed by the tap hardware, no CPU, no rate control.
- **Lossless 12** on SSD: the S5RAW 2 lossless mode without the card-budget limit.
- The noise-matched modes stay for SD.

---

## 7. SSD qualification (per drive model)

Third-party tests are thin and old:
- **Samsung T7 Touch:** fell to about 240 MB/s after 6 h of random-write stress [X StorageReview 2021].
- **SanDisk Extreme PRO (20 Gbps):** held about 1.79 GB/s over the same 6 h [X StorageReview 2021].
- **Samsung T7 Shield:** reported to have no cache-exhaustion cliff in a full-drive fill [X AnandTech, via search summary].

Every drive must therefore be tested in the camera:

| Test | Pass |
|---|---|
| 60 min constant-rate write at 1.25× the mode's rate (267 MB/s for 3K OG 24p), 4 MiB writes, full drive | no write ever slower than the buffer allows; p99.9 and maximum latency logged |
| The same test after the drive is 80% full | same |
| The same test hot (camera at its temperature warning) | same; drive temperature logged |
| Cable pull every 10 s for 50 cycles | every clip recovers up to the last checkpoint |
| Battery drain: 60 min with the SSD vs without | battery cost known for the UI |

---

## 8. Unknowns and the order to settle them

**S0: read-only, no USB traffic.**
1. **Built (2026-12-08): RAW > DIAG > LINUX DUMP.** It writes `\DATA\LXKERN.BIN`, `LXDTB.BIN`, `LXRFS1.BIN`, `LXRFS2.BIN` and the manifest `LXDUMP.TXT` (about 40 MB). On a computer, `python3 s5ii_os/tools/lxdump_check.py <card>/DATA --out <new folder>` checks sizes and CRC-32, unpacks the kernel and both file systems, and lists the USB files with SHA-256.
   What it is for: dump the RAM-backed **rootfs2** (18.18 MiB at PA `0x4_016A_0000`), the **Linux kernel** (`Image.gz` at PA `0x4_0020_0000`) and the **DTB** to SD with Lightbulb's dump tool. This recovers `dwc3-milbeaut.ko`, `dwc3.ko`, `xhci-plat-hcd.ko` and `uhadev.ko` (the old sparse image had holes), and shows whether `usb-storage`, `uas` and exFAT are built in. It answers the glue/PHY, orientation and Gen 2 questions.
2. Static: trace what turns VBUS on when tethering starts. Leads:
   - the `evm_UsbHost_ctrl` state machine (`0x1_1CF6_3D00`);
   - the `USB_PD` strings;
   - the sub-micon `sethosttrue` / `sethostfalse` commands (earlier read as diagnostic flags; they may be the power/role switch);
   - `M_SET_USB_POWERASSIST`.
3. Static: where Linux binds and unbinds the controller (`usbgadget`, `usbhoststop`), so Path R knows when it can claim it.

**S1: stock behaviour, no new USB code.**
4. With an SSD attached, start the stock tether host path. Use the menu if it starts host mode without a phone. Otherwise post `M_SET_USB_HOST`, as stock code does; that is a volatile RTOS write, so it needs its write class named under [`../status/RECOVERY.md`](../status/RECOVERY.md) first.
5. Observe:
   - does the SSD's activity light come on (VBUS)?
   - the RTOS host state words (`0x1_15D7_10F8/10FC`, `+0x6BF5`);
   - read-only xHCI `PORTSC`: link state U0, and speed Gen 1 or Gen 2.

   Read controller registers only while its clock is known to be on; a read of a gated block can hang the bus.

**S2: Path R bring-up.**
6. Stock host start for VBUS, then `usbhoststop` to unload Linux's drivers. Then our glue, DWC3 and xHCI init, then enumerate.
7. Read-only use of the drive: `INQUIRY`, `READ CAPACITY(16)`, read the MBR/GPT and the exFAT boot sector.
8. Writes only to a pre-allocated test file on a dedicated test SSD. Benchmark 1/4/16 MiB writes: MB/s, longest stall, CPU %.

**S3: recorder.**
9. "Uncompressed 12" and "Lossless 12" to SSD, plus the S5RAW 2 container with SSD flush rules.
10. Studio reads SSD clips directly (desktop; Android over USB OTG).

**S4: field.**
11. The §7 table for every recommended drive, plus 30-minute takes at 3K OG 24p.

| # | Unknown | Settled by |
|---|---|---|
| U1 | Glue/PHY init sequence and Type-C lane orientation | S0-1 |
| U2 | ~~Built-in `usb_storage` / `uas`~~ settled: built in [F]. Link Gen 1 or Gen 2: still open | S1-5 |
| U3 | VBUS / source role: which firmware path, how much current | S0-2, S1-4 |
| U4 | When Linux holds the controller: on demand through `usbgadget` / `usbhoststart` [F]; who calls `usbgadget` (probably `usbd`/`ua` in rootfs2) still open | S0-1, S0-3 |
| U5 | Real BOT write speed on this controller | S2-8 |
| U6 | Longest stall per drive; buffer needed | S2-8, §7 |
| U7 | More DRAM than 76 MiB for uncompressed 3K | S5RAW2 §13 #11 |
| U8 | Tap frame rate above 30p in each stock mode | S5RAW2 §13 #3 |

---

## 9. Not pursued

- **Flashing S5 IIX firmware onto the S5 II.** It would bring the IIX's SSD-capable `dfs`. But it is a permanent flash write with brick risk, the model data in `eep_fix` differs [F], and it would run Panasonic's recorder, not ours.
- **A raw block device with no file system.** Computers couldn't read the drive without our tool. Not professional.
- **HDMI RAW out** (paid DMW-SFU2 key) [X]. It already exists for external recorders (ProRes RAW / BRAW) at 5.9K, so it is not an internal-recording path.

---

## Sources

- Panasonic, DC-S5M2X manual, formatting the SSD: https://eww.pavc.panasonic.co.jp/dscoi/DC-S5M2X/html/DC-S5M2X_DVQP2992_eng/0108.html
- Panasonic, DC-S5M2X manual, notes about external SSDs: https://eww.pavc.panasonic.co.jp/dscoi/DC-S5M2X/html/DC-S5M2X_DVQP2992_eng/0109.html
- Panasonic, DC-S5M2X storage compatibility (2024-02-09): https://av.jpn.support.panasonic.com/support/global/cs/dsc/connect/sd/dc_s5m2x.html
- Panasonic, S5IIX features (1.9 Gbps ProRes 422 HQ, SSD resolutions, >60p not to SSD): https://www.panasonic.com/in/consumer/cameras-camcorders/camera-learn/article/lumix-s5iix-special-features/photographic-and-visual-expression-to-delight-creators.html
- Panasonic, S5II USB 3.2 Gen 2 Type-C: https://www.panasonic.com/au/consumer/lumix-cameras-video-cameras/lumix-s-series-full-frame-cameras-learn/article/lumix-s5ii-special-features/for-the-professionals-operability-and-reliability.html
- TechRadar, S5 II vs S5 IIX (same body): https://www.techradar.com/versus/panasonic-lumix-s5-ii-vs-s5-iix-key-differences-explained
- Panasonic, S5II / S5IIX firmware 3.0 (Frame.io over USB tethering): https://shop.panasonic.com/pages/lumix-firmware-update-april-2024
- Panasonic, DMW-SFU2 for DC-S5M2 (RAW over HDMI): https://av.jpn.support.panasonic.com/support/global/cs/dsc/download/ff/enhance/s5m2/index.html
- StorageReview, sustained portable SSD performance (2021): https://www.storagereview.com/review/the-best-portable-ssd-for-sustained-performance
- AnandTech, Samsung T7 Shield review: https://www.anandtech.com/show/17478/samsung-portable-ssd-t7-shield-review-flagship-pssd-gets-ip65-avatar/3
- Tom's Hardware, UASP vs BOT on USB 3.0: https://www.tomshardware.com/reviews/usb-3-uas-turbo,3215-6.html
- In-repo: [`../codec/SSD_RECORDING_FINAL_REPORT.md`](../codec/SSD_RECORDING_FINAL_REPORT.md), [`../codec/USB_HOST_LINUX_STACK_REPORT.md`](../codec/USB_HOST_LINUX_STACK_REPORT.md), [`../codec/SD_THROUGHPUT_VERDICT.md`](../codec/SD_THROUGHPUT_VERDICT.md), [`../boot/GATE0_NORMAL_MODE_AUDIT.md`](../boot/GATE0_NORMAL_MODE_AUDIT.md), `archive/s5iiresearch/s5ii_dtb.dts`

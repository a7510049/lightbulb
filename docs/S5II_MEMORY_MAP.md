# S5 II (`MC8223`, FW 3.7) — Definitive Memory Map & Access Rules (T9)

**Classification:** Class O (offline synthesis of proven live dumps: `s5ii_ttbr0_l2_64k.bin`, `s5ii_dtb.dts`, `s5ii_08200000_256k.bin`, `s5ii_08400000_64k.bin`, `s5ii_firmware_research.md`, `s5ii_doom_plan.md`).  
**SoC:** Socionext Milbeaut M20V (`SC2006`), quad-core Cortex-A53 (Cores 0–2: SMP T-Kernel `1.00.01`; Core 3: Linux `4.19.124` AArch64).

---

## 1. RTOS EL1 MMU Configuration (`proven`)

Decoded directly from `s5ii_08400000_64k.bin` (`0x0840CB90..0x0840CFD8`) and live 64 KiB dump `s5ii_ttbr0_l2_64k.bin` (`VA 0x1_0FBD_0000`, `PA 0x4_0FBD_0000`):

- **Granule:** 64 KiB (`L2` entry = 512 MiB; `L3` entry = 64 KiB; `8,192` L2 entries cover 4 TiB VA).
- **`TTBR0_EL1`:** `0x00000004_0FBD_0000`
- **`MAIR_EL1`:** `0x0044_00FF`:
  - `AttrIndx = 0` (`0xFF`): Normal Memory, Inner/Outer Write-Back Read/Write-Allocate (**Cached**)
  - `AttrIndx = 1` (`0x00`): Device-nGnRnE (**MMIO**)
  - `AttrIndx = 2` (`0x44`): Normal Memory, Inner/Outer Non-Cacheable (**Uncached DRAM alias**)

### Complete `TTBR0_EL1` L2 Table (`8,192` entries, `proven`)

| L2 Range | CPU VA Range | Type | Descriptor (first) | Target PA / Next Table | Attr / Cache | SH | AP | Exec (`PXN`/`UXN`) | Role |
| :--- | :--- | :--- | :--- | :--- | :--- | :---: | :---: | :---: | :--- |
| `L2[0]` | `0x0000_0000 .. 0x1FFF_FFFF` | `TABLE64K` | `0x000000040fbe0003` | L3 @ `PA 0x4_0FBE_0000` | Per-64K page | — | — | — | Boot SRAM (`0x0820/0x0840`), 256 KiB cacheable SRAM (`0x0FBC0000..0x0FBFFFFF`), Milbeaut MMIO (`0x0C8x..0x1DFF_FFFF`) |
| `L2[1..7]` | `0x2000_0000 .. 0xFFFF_FFFF` | `BLOCK512M` | `0x0040000020000705` | `PA = VA` (`0x2000_0000..`) | `Attr1` Device-nGnRnE | `3` | `0` | `PXN=0, UXN=1` | Unmapped bus / PCIe / high MMIO (reads to unpopulated addresses bus-fault!) |
| **`L2[8..31]`** | **`0x1_0000_0000 .. 0x3_FFFF_FFFF`** | **`BLOCK512M`** | **`0x0000000400000721`** | **`PA = VA + 0x3_0000_0000`** (`0x4_0000_0000 .. 0x6_FFFF_FFFF`, 12 GiB) | **`Attr0` Normal WB-RA-WA (Cached)** | `3` | `0` | **`RWX`** (`0/0`) | **Primary cached LPDDR4 DRAM** (Linux, RTOS, heap, DISP surfaces, 180 MiB video ring in `L2[14]`) |
| **`L2[32..127]`** | **`0x4_0000_0000 .. 0xF_FFFF_FFFF`** | **`BLOCK512M`** | **`0x0000000400000729`** | **`PA = VA`** (`0x4_0000_0000 .. 0xF_FFFF_FFFF`, 48 GiB) | **`Attr2` Normal Non-Cacheable** | `3` | `0` | **`RWX`** (`0/0`) | **Primary uncached LPDDR4 alias** (`L2[38]` = uncached video ring `0x4_C000_0000..0x4_DFFF_FFFF`) |
| `L2[128..8191]` | `0x10_0000_0000 .. 0x3FF_FFFF_FFFF` | `TABLE64K` | `0x00000004103e0003` | L3 @ `PA 0x4_103E_0000 .. 0x4_2FBD_0000` (64 KiB stride) | Per-64K page | — | — | — | Extended 40-bit VA space (NoC/addrconv aliases) |

**Canonical Alias Rule (`proven`):**  
For every LPDDR4 address in the physical DRAM window (`PA 0x4_0000_0000 .. 0x6_FFFF_FFFF`):
- `VA_cached   = PA - 0x3_0000_0000` (`L2[8..31]`, WB-RA-WA, RWX)
- `VA_uncached = PA` (`L2[32..127]`, Normal Non-Cacheable, RWX)
- **Physical DRAM note:** While the MMU maps 12 GiB of VA space (`L2[8..31]`), physical LPDDR4 is populated in the lower few GiB (confirmed up through `PA 0x4_CE00_0000+` = ~3.2+ GiB); never read arbitrary high addresses outside proven regions.

---

## 2. Complete Physical & Virtual Address Map (`proven`)

### 2.1 Below 4 GiB (`L2[0]`, SRAM & Peripherals)

| VA (= PA) | Size | Cache / Attr | Owner / Description |
| :--- | ---: | :--- | :--- |
| `0x0000_0000 .. 0x0000_FFFF` | 64 KiB | SRAM alias | Mirror of `0x0840_0000` boot SRAM |
| `0x0820_0000 .. 0x0821_FFFF` | 128 KiB | Boot SRAM | EL3 bootloader `loader1` (`VBAR_EL3 = 0x0820_C800`, `s5ii_08200000_256k.bin`) |
| `0x0840_0000 .. 0x0840_FFFF` | 64 KiB | Boot SRAM | Boot data/stacks, load table `0x0840_C990` (0xC974 is the boot-mode struct pointer), EL1 RTOS entry ptr `@0x0840_0200` |
| `0x0C85_1000 .. 0x0C85_3FFF` | 12 KiB | Device | IPCU hardware mailboxes |
| `0x0C86_C000 .. 0x0C86_CFFF` | 4 KiB | Device | ARM SP805 Watchdog (`status = "disabled"` in Linux DTB) |
| `0x0D00_0000 .. 0x0D13_FFFF` | 1.25 MiB | Device | ARM GICv3 (`GICD 0x0D00_0000`, `GICR 0x0D08_0000`, 448 IRQs) |
| `0x0D15_1000 .. 0x0D15_4FFF` | 16 KiB | Device | Main Milbeaut GPIO PDR (`26 × 4 B`), `misctop` (`0x0D15_2200/4024`) |
| `0x0DFF_B000` | 4 KiB | Device | PMC always-on GPIO PDR (`8` ports) |
| `0x0E00_00A0 / 0x0E00_00C0` | 4 KiB | Device | Milbeaut 32-bit reload timers (`0x0E00_00C0` = 1 ms T-Kernel tick @ 6.75 MHz) |
| `0x0E00_1000 .. 0x0E00_1BFF` | 3 KiB | Device | Milbeaut 64-bit timers (`timer64_0..2`) |
| `0x0E00_4000` | 4 KiB | Device | 6× quadrature rotary-encoder up/down counters (stride `0x20`) |
| `0x0E70_0000 .. 0x0E70_007F` | 128 B | Device | 8× USIO UARTs (`serial1 = 0x0E70_0070` @ `115200n8`) |
| `0x0FBC_0000 .. 0x0FBF_FFFF` | 256 KiB | Cached SRAM | Normal cacheable on-chip SRAM below 4 GiB |
| `0x1600_0000 .. 0x1600_FFFF` | 64 KiB | Device | `IM_PRO` SEN (`SENTOP`, `ComboPHY @+0x400`, `P2M 0x1600_6800+`, `PWCH 0x1600_7000+`, IRQs `+0xFE00/FF00`) |
| `0x1648_0000 .. 0x1648_BFFF` | 48 KiB | Device | **`IM_DISP` controller** (pipe stride `0x4000`; Pipe 1 = `0x1648_4000`, blend `0x1648_5480`, GR0 `0x1648_6440`, GR1 `0x1648_7440`) |
| `0x1664_0000` | 64 KiB | Device | NoC YComp/YDecomp bridge |
| `0x1680_0000` | 64 KiB | Device | `IM_PRO` SRO (Sensor Read-Out Pipe 0/1) |
| `0x1981_0000 / 0x1983_0000 / 0x1988_0000` | — | Device | eMMC 5.0 HS400, SDHCI 3.0, Synopsys DWC3 USB 3.1 DRD |
| `0x1C00_0000 / 0x1D00_0000` | — | Device | CEVA XM6 Vision DSP |

### 2.2 Main LPDDR4 DRAM (`L2[8..14]` cached `0x1_...` ↔ `L2[32..38]` uncached `0x4_...`)

| Cached VA (`0x1_...`) | Uncached VA / PA (`0x4_...`) | Size | Owner & Contents | Safe to Write? |
| :--- | :--- | ---: | :--- | :---: |
| `0x1_0004_0280` | `0x4_0004_0280` | 64 B | Cross-OS ICC hardware spinlock (`iefwcpuiccdrv.ko`) | **NO** |
| `0x1_0008_0100 .. 0x1_0008_101F` | `0x4_0008_0100 .. 0x4_0008_101F` | 4 KiB | Boot info header, Core 3 entry (`+0xC00`), `pvc_eepromdrv` 4×PA table (`+0x1000`) | **NO** |
| `0x1_0010_0000 .. 0x1_0010_4FFF` | `0x4_0010_0000 .. 0x4_0010_4FFF` | 20 KiB | ICC rings (`0x0000`), ICSM ctrl (`0x2000`), Pool 0 RTOS→Linux (`0x3000`), Pool 1 Linux→RTOS (`0x4000`) | **NO** |
| `0x1_0018_0000 .. 0x1_0128_FFFF` | `0x4_0018_0000 .. 0x4_0128_FFFF` | 17.06 MiB | Linux `zboot` (`0x180000`) + gzipped `Image.gz` (`0x200000`, 5.37 MiB) | **NO** |
| `0x1_0129_0000 .. 0x1_0129_6713` | `0x4_0129_0000 .. 0x4_0129_6713` | 26,388 B | Linux FDT Device Tree Blob (`s5ii_dtb.bin`) | **NO** |
| `0x1_012A_0000 .. 0x1_0169_FFFF` | `0x4_012A_0000 .. 0x4_0169_FFFF` | 4.00 MiB | Linux `slram0` (`rootfs1` SquashFS, 3.38 MiB used) | **NO** |
| `0x1_016A_0000 .. 0x1_036F_FFFF` | `0x4_016A_0000 .. 0x4_036F_FFFF` | 32.375 MiB | Linux `slram1` (`rootfs2` SquashFS, 18.18 MiB used; `0x1_028CF000` is unused `0xFF` padding) | **NO** (except tested padding) |
| `0x1_0370_0000 .. 0x1_0D6F_FFFF` | `0x4_0370_0000 .. 0x4_0D6F_FFFF` | 160 MiB | Core 3 Linux kernel & userspace RAM (`memory@4,03700000`) | **NO** |
| `0x1_0F81_0000 .. 0x1_0F88_FFFF` | `0x4_0F81_0000 .. 0x4_0F88_FFFF` | 512 KiB | Live EEPROM RAM mirrors: `ow` (`0x0F81`), `ow_b` (`0x0F83`), `adj` (`0x0F85`), `fix` (`0x0F87`) | **NO** |
| `0x1_0F92_6000 .. 0x1_1464_E27F` | `0x4_0F92_6000 .. 0x4_1464_E27F` | 77.15 MiB | Main SMP T-Kernel RTOS (`program` header `0x0F93_6000`, `VBAR_EL1` `0x0F93_6800`, kernel, OSAL dir `0x0FAC_8FB8`, `TTBR0` `0x0FBD_0000` & L3 `0x0FBE_0000`) | **NO** |
| `0x1_1464_E280 .. 0x1_17D3_47EF` | `0x4_1464_E280 .. 0x4_17D3_47EF` | 54.90 MiB | RTOS BSS, Core 0–3 stacks, DISP plane tables (`0x17CE_18C0/1D30/1F30`), DFS tables (`0x15D4_8A38`) | **NO** |
| `0x1_17D3_4800 .. 0x1_1BF9_04FF` | `0x4_17D3_4800 .. 0x4_1BF9_04FF` | 66.35 MiB | RTOS dynamic heap | **NO** |
| `0x1_1CA3_9000 .. 0x1_1FCD_FFFF` | `0x4_1CA3_9000 .. 0x4_1FCD_FFFF` | ~50.6 MiB | Secondary RTOS app code (`compress_pr` / `postboot` `0x1EE9_9F00+`, DISP/AUD/ISP/DFS/TSK4302) | **ONLY verified project hook `0x1_1D0A_BA10` (with stock check + auto-restore)** |
| **`0x1_1FCF_0000 .. 0x1_1FCF_02CF`** | **`0x4_1FCF_0000 .. 0x4_1FCF_02CF`** | **720 B** | **Zero cave** (Stage-1 loader `0x000..0x1EF`, params/saves/trampoline `0x200..0x2CF`; `0x230..0x23F` display-commit trampoline of the Display Probe, `0x270..0x27F` TSK4302 trampoline) | **YES** |
| `0x1_1FCF_02D0` | `0x4_1FCF_02D0` | 4 B | Live `op 0x66` handler entry (stock `0xAA0003E4`; armed branch `0x17FFFF4C`, self-restored on entry) | **1-word trigger** |
| `0x1_1FCF_0400 .. 0x1_1FD7_FFFF` | `0x4_1FCF_0400 .. 0x4_1FD7_FFFF` | ~576 KiB | **LIVE SERVICE HANDLERS & USB MASTER DISPATCHER (`0x1_1FCF_2230`)** | **NO** (live code; writes can crash the USB link) |
| `0x1_2314_C000 .. 0x1_2315_C7FF` | `0x4_2314_C000 .. 0x4_2315_C7FF` | 66 KiB | Core 0 USB Mode 4 RX/TX DMA buffers | **NO** |
| `0x1_23B9_E000 .. 0x1_23F2_DFFF` | `0x4_23B9_E000 .. 0x4_23F2_DFFF` | 3.56 MiB | **Port-2 GR0 CLUT8 triple buffers A/B/C** (`3 × 0x13_0000`, `1280×960` pitch 1280, `720×480` visible) | **YES (Doom display blit via `0x1_` + `dc cvac`)** |
| `0x1_23F2_E000 .. 0x1_2405_DFFF` | `0x4_23F2_E000 .. 0x4_2405_DFFF` | 1.19 MiB | Compositor-recycled buffer slot (overwrites scratch!) | **NO (Do not store telemetry/keyring here)** |
| `0x1_25D2_E100+` | `0x4_25D2_E100+` | ~5+ MiB | Pipe-1 GR1 32-bit ARGB OSD framebuffer (`0x1648_7440`, stride `0x1400 = 5120`) | **NO (Hide via OSAL `0x1_1DA3_ED30` instead)** |
| `0x1_543D_2000 .. 0x1_59FF_FFFF` | `0x4_543D_2000 .. 0x4_59FF_FFFF` | ~92 MiB | Compressed `YComp` live-view video pipeline surfaces | **NO** |
| `0x1_AC00_0008 .. 0x1_AC1F_FFFF` | `0x4_AC00_0008 .. 0x4_AC1F_FFFF` | 2 MiB | `shared_commem` table (`0x4_AC00_0008..40`), `buf` (`0x4_AC10_0000`, 768 KiB), `sync` (`0x4_AC1C_0000`) | **NO** |
| `0x1_ACF0_8000 .. 0x1_AD08_7FFF` | `0x4_ACF0_8000 .. 0x4_ACF0_8000+1.5M` | 1.50 MiB | `shared_commem` Linux↔RTOS audio pool (idle/unused in Service Mode) | **Reserved** |
| **`0x1_C27E_0000 .. 0x1_CDBE_0000`** | **`0x4_C27E_0000 .. 0x4_CDBE_0000`** | **180 MiB** | **Shared video ring (`L2[14]` / `L2[38]`), unused (`0xFF`) in Service Mode — PRIMARY SAFE PAYLOAD SCRATCH** | **YES (Volatile scratch)** |

---

## 3. Definitive 180 MiB Shared Video Ring Layout (`0x1_C27E_0000 .. 0x1_CDBE_0000`)

In Service Mode (`04DA:2370`), the Linux video recorder is inactive and the entire 180 MiB `shared_commem` video ring (`PA 0x4_C27E_0000`, size `0x0B40_0000`) is idle (`0xFF`). Both `L2[14]` (`0x1_C000_0000..0x1_DFFF_FFFF`) and `L2[38]` (`0x4_C000_0000..0x4_DFFF_FFFF`) map it as full RWX DRAM.

### Active Doom / Payload Partitioning (`proven` live)

| Cached VA (`0x1_...`) | Uncached VA / PA (`0x4_...`) | Size | Allocation | Access Rule |
| :--- | :--- | ---: | :--- | :--- |
| `0x1_C27E_0000 .. 0x1_C435_5F03` | `0x4_C27E_0000 .. 0x4_C435_5F03` | 28.0 MiB (`28,795,076 B`) | `FREEDOOM.WAD` (DFS-loaded or 28-chunk preloaded) | CPU cached read after `dc ivac`; **never** `op 0x48` |
| `0x1_C440_0000 .. 0x1_C47F_FFFF` | `0x4_C440_0000 .. 0x4_C47F_FFFF` | 4.0 MiB (cap 3 MiB in loader) | Executable payload binary (`\DOOM.TXT`, 363,024 B current) | DFS-loaded, `dc ivac` + `ic iallu` before jump |
| `0x1_C480_0000 .. 0x1_C4BF_FFFF` | `0x4_C480_0000 .. 0x4_C4BF_FFFF` | 4.0 MiB | Dedicated payload stack (`SP = 0x1_C4BF_FFF0`) | Cached RW |
| `0x1_C4C0_0000 .. 0x1_C8BF_FFFF` | `0x4_C4C0_0000 .. 0x4_C8BF_FFFF` | 64.0 MiB | Payload heap (`s5ii_libc` bump/zone allocator) | Cached RW |
| `0x1_C8C0_0000 .. 0x1_C8C0_DFFF` | `0x4_C8C0_0000 .. 0x4_C8C0_DFFF` | 56 KiB | ASCII ring log (`S5II_LOG_UNCACHED`) | Target writes via `0x4_`; host reads via **`op 0x75`** (`0x1_C8C0_0000`) |
| `0x1_C8C0_F000 .. 0x1_C8C0_F0FF` | `0x4_C8C0_F000 .. 0x4_C8C0_F0FF` | 256 B | `s5ii_telemetry_t` (`56 B` active) | Target writes via `0x4_`; host reads via **`op 0x75`** (`0x1_C8C0_F000`) |
| `0x1_C8C0_F100 .. 0x1_C8C0_F1FF` | `0x4_C8C0_F100 .. 0x4_C8C0_F1FF` | 256 B | `s5ii_keyring_t` (USB keyboard + clean-exit mailbox) | Host writes via **`op 0x76`** (`0x1_C8C0_F100`); target reads/writes via `0x4_` |
| `0x1_C8C1_0000 .. 0x1_CDBE_0000` | `0x4_C8C1_0000 .. 0x4_CDBE_0000` | ~79.9 MiB | Unallocated high-ring headroom | Empirical; test before relying on addresses above `0x1_C8C1_0000` |

Lightbulb OS uses this headroom (see `s5ii_os/include/lantern_mem.h`): display back buffer `0x1_C8C5_0000`, RAW frame pool `0x1_C8D6_0000 .. 0x1_CD96_0000`, and the private GR0 scanout buffer of the own-GR0 experiment `0x1_CD96_0000 .. 0x1_CDA9_0000` (one stock-sized Port-2 buffer).

### Why Earlier Notes Mentioned a "~28 MiB Ring Limit" (`proven` resolution)

1. **`op 0x48` bit-31 `sxtw` bug (`0x1_1FCE_E5C8`):** The stock `op 0x48` 64-bit address assembler sign-extends `tx[9] << 24` with `sxtw`, corrupting any VA whose **bit 31 is `1`** (`0x1_8000_0000..0x1_FFFF_FFFF` and `0x4_8000_0000..0x4_FFFF_FFFF`). Because `0x1_C27E_0000` has bit 31 = `1`, **every `op 0x48` read of the video ring turns into a sign-extended fault address (`0xFFFF_FFFF_C27E_0000`) and crashes the camera immediately!**
2. **DFS DMA & CPU access above +28 MiB:** Once the `op 0x48` crash and cave-overwrite bugs were fixed, DFS loading into `0x1_C440_0000` (`+28.1 MiB`), stack at `0x1_C4BF_FFF0` (`+36 MiB`), 64 MiB heap up to `0x1_C8BF_FFFF` (`+100 MiB`), and `op 0x75`/`op 0x76` telemetry/keyring at `0x1_C8C0_F000` (`+100.1 MiB`) all ran **100% reliably** in live Freedoom and EVTSCAN sessions.

---

## 4. USB Protocol Access & Cache Coherence Rules (`proven`)

| Mechanism | Supported VA Range | Physical Access | Width | Alignment / Quirks |
| :--- | :--- | :--- | :---: | :--- |
| **`op 0x48`** (`--peek48` / `--dump48`) | `0x0_0000_0000 .. 0x0_7FFF_FFFF`, `0x1_0000_0000 .. 0x1_7FFF_FFFF`, `0x4_0000_0000 .. 0x4_7FFF_FFFF` | Direct `ldr w3, [va]` (cached for `0x1_`, uncached for `0x4_`) | 4 B | **Bit 31 MUST be `0`** (NEVER use on video ring `0x1_C...`/`0x4_C...`!). Start address rounds down to **`0x80`**. Use `--delay 0.002` and `<= 1 KiB` chunks on fragile string pages (`0x1_1EAE_4F00+`). |
| **`op 0x75`** (`--peek75` / `--dump75`) | `0x1_0000_0000 .. 0x1_FFFF_FFFF` (via `idx = (va - 0x1_0000_0000) / 2`) | **Uncached** `ldrh` at `PA = 0x4_0000_0000 + u32(idx * 2)` | 2 B | **Safe for video ring (`0x1_C8C0_xxxx`)!** Always pass cached `0x1_...` VA; passing `0x4_...` overflows the 32-bit index. |
| **`op 0x76`** (`s5ii_poke76.py`) | `0x1_0000_0000 .. 0x1_FFFF_FFFF` (via `idx = (va - 0x1_0000_0000) / 2`) | **Uncached** `strh` at `PA = 0x4_0000_0000 + u32(idx * 2)` | 2 B | Always pass cached `0x1_...` VA. Bypasses CPU D-cache & I-cache; target code MUST read via `0x4_...` or execute `dc ivac` / `ic ialluis`. |
| **`op 0x5C` / `0x9B`** | `< 4 GiB` only (`0x0820_0000`, `0x0840_0000`, `0x0FBC_0000`) | 32-bit truncated VA | 1 KiB / 2 B | Faults on `>= 4 GiB` addresses. |

### Mandatory Cache Maintenance Rules (SMP Cores 0–2)

1. **Host `op 0x76` → Target data:** Read from `0x4_...` uncached alias, OR execute `dc ivac` over the 64 B lines before reading via `0x1_...`.
2. **Host `op 0x76` / DFS → Target code:** Execute `dc ivac` over `[base, base+len)`, then `dsb ish; ic ialluis; dsb ish; isb` (use **`ic ialluis`**, inner-shareable broadcast, whenever Core 1 or Core 2 will execute patched code — e.g., `TSK4302` hook on Core 2!).
3. **Target CPU cached writes → Hardware DMA (DISP / Audio):** Write via cached `0x1_...` alias, then clean with `dc cvac` over every 64 B line + `dsb ish`.
4. **Uncached `0x4_...` stores in payloads:** Never use `stp` on Device-nGnRnE surfaces; on `0x4_1FCF_xxxx` cave markers, single 32/64-bit `str` is proven safe.

# Lightbulb OS and tools

The program that runs on the camera, the USB tools, and the research reports for the Panasonic DC-S5M2 (`MC8223`, firmware 3.7).

Current stage: B25, Lightbulb OS v1.8. It has 23 patches and 31 extra recording modes, and blocks writes to the settings the camera can save permanently. It records RAW video to the SD card: 12-bit lossless S5RAW 2 ([spec](docs/raw/S5RAW2_SPECS.md)), 3K 2.39:1 at 24p. The menu starts in the Monochrome theme.

![Lightbulb OS home menu](docs/screenshots/home.png)

For the overall status, start with the [main README](../README.md). The research logs B1 to B24 are listed in [research](../research/README.md).

## Layout

| Path | Contents |
| :--- | :--- |
| `kernel/` | The core of Lightbulb OS: tasks, display, input, scanner, measuring tools, patches (`kern_patches.c`), recording modes (`kern_modes.c`) |
| `modules/` | Modules it can load: RAW video, Doom, inspector, settings, workbench, display probe, scanner |
| `include/` | Headers and the service table |
| `runtime/` | AArch64 start code (`crt0`) and `lantern_libc` |
| `shell/` | Home screen |
| `loader/` | The 512-byte first-stage loader |
| `host_test/` | Tests that run on a computer |
| `patches/` | Source of the ProRes RAW, gate and PWCH test programs |
| `dump_tool/` | Copies camera memory to the SD card |
| `tools/` | Build, USB and PTP tools, checkers and measuring scripts |
| `docs/` | Research reports by topic. List: [`docs/README.md`](docs/README.md) |
| `build/` | Build output |
| `evidence/` | Measurements from the camera, by date |
| `runs/` | Records of Doom runs |
| `Makefile` | Build, tests, safety audit, patches and S5RAW |

Generated files are not in git. Build with:

```bash
make -C s5ii_os            # Lightbulb OS, tests and safety audit
make -C s5ii_os scan-test  # scanner test
make -C s5ii_os s5raw-test # S5RAW writer test
```

Screenshots of the camera menus (as in `docs/screenshots/`) come from the host test:

```bash
LB_FB_DUMP_DIR=/tmp/fb ./s5ii_os/build/lantern_host_test doom/freedoom1.wad   # run from the repo root
python3 s5ii_os/tools/fb2png.py s5ii_os/include/s5ii_clut_opaque.h /tmp/fb/*.raw
python3 s5ii_os/tools/fb2png.py --bg frame.jpg s5ii_os/include/s5ii_clut_opaque.h /tmp/fb/raw_live.raw  # live view picture behind
```

The `tour_*` screens (home, tools, patch tabs, settings) are only drawn when `LB_FB_DUMP_DIR` is set.

The Makefile expects Doom in `../doom/s5ii_doom`, `../doom/generic/doomgeneric` and `../doom/freedoom1.wad`.

## Main reports

- [`docs/status/B12_T1A_LIVE_LOG.md`](docs/status/B12_T1A_LIVE_LOG.md): last 5.7K RAW try, and what the camera recorded instead.
- [`docs/status/PRORES_RAW_PATCH_STATUS.md`](docs/status/PRORES_RAW_PATCH_STATUS.md): status of the seven-word patch, corrected in B12.
- [`docs/status/FINAL_VERDICT_2026-11-28.md`](docs/status/FINAL_VERDICT_2026-11-28.md): conclusions on RAW, SSD recording and boot hooks.
- [`docs/raw/INTERNAL_RAW_SD_BUILD_PLAN.md`](docs/raw/INTERNAL_RAW_SD_BUILD_PLAN.md): plan for a separate RAW recorder, and its safety limits.
- [`docs/raw/XPAN_RAW_FINAL_REPORT.md`](docs/raw/XPAN_RAW_FINAL_REPORT.md): map of PWCH, P2M and LDIV, and where RAW data could be taken.
- [`docs/raw/B15_LIVE_MEASUREMENT_TOOLS.md`](docs/raw/B15_LIVE_MEASUREMENT_TOOLS.md): read-only tools for comparing noise reduction and sharpening, and for surveying hardware registers.
- [`docs/raw/B15_OFFLINE_TRACE.md`](docs/raw/B15_OFFLINE_TRACE.md): who calls the R2Y step, and what the evidence on CNR and IPU can't show.
- [`docs/boot/GATE0_NORMAL_MODE_AUDIT.md`](docs/boot/GATE0_NORMAL_MODE_AUDIT.md): what stays loaded in normal mode, and the `/dev/exmem` candidate.
- [`../docs/KEY_ADDRESSES.md`](../docs/KEY_ADDRESSES.md): confirmed addresses.
- [`../research/RESEARCH_LOG.md`](../research/RESEARCH_LOG.md): stages B1 to B15. Recording modes and safety: [B23](../research/RESEARCH_LOG_B23.md) and [B24](../research/RESEARCH_LOG_B24.md).

## Sound Preview

Copy a PCM WAV file to `DATA/SHUTTER.WAV` on the SD card. Use 48 kHz, signed
16-bit PCM, mono, up to one second. Enable **Doom Sound** in **Settings** to
allow speaker playback and use **Doom Volume** to set the volume. Open
**Tools → Sound Preview** on the camera and press **SET** to play it. Press
**Q** to stop and return home. The module reads the file on each play and uses
the existing speaker service. This is a standalone preview. The stock shutter
sound and capture behavior are unaffected.

## Safety

Experiments change only working memory and the code cave. Taking the battery out undoes them.
Never write to `0x1_0F81_0000` to `0x1_0F91_63FF`: the camera can save these copies of its settings permanently. See [research log B24](../research/RESEARCH_LOG_B24.md).
The B13 test card is kept unchanged.

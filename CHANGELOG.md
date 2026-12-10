# Changelog

## Studio 2.5.0, OS 1.8

**RAW video recorded in the camera**
- *RAW VIDEO* on the camera records the sensor's Bayer data to the SD card in S5RAW 2: 12-bit lossless or noise-matched compression, with sound in the clip, timecode, histogram and frame lines. 3K 2.39:1 holds 24p; full 3:2 Open Gate reaches 15 to 22 fps.
- AUTO codecs fall back to compressed frames when the card can't keep up; a card speed test shows which codecs a card holds.
- The report (`RAWnnn.TXT`) counts dropped frames from the frame times, so frames skipped while the recorder was busy show up too. The HUD marks a take that lost frames.
- The red REC button starts and stops RAW recording (*Settings → REC Button* learns it if needed).
- Studio's RAW tab plays clips with sound, grades them and exports CinemaDNG (lossless LJ92 or uncompressed) that keeps real time; the virtual CinemaDNG drive serves clips to DaVinci Resolve without exporting.

**Recording modes**
- 3K CinemaScope 100/120p records at about 150 Mbps instead of about 100: the encoder's bit budget now gets the real picture size per pipe. The same fix applies to 3K UltraScope, 2K Open Gate 120p and the 2400×1600 mode.
- New: 3K CinemaScope 100/120p over 3 encoder pipes, like stock 4K 60p. Tested at 119.88p.
- Picking the 4:2:2 entry while a size-changing mode is on no longer records a broken green file.
- Playing 3K at 120p on a computer needs hardware decoding; VLC smears without it.

**Studio and the camera menu**
- Monochrome is the default look on the camera and in Studio.
- Windows setup program, besides the single-file exe.
- Android: SD cards, phone layout, sound.

## OS 1.7.2

**Safe clean-unload by default (boot hook disabled)**
- Disabled the exit `AF-ON + DISP` boot hook in Lightbulb OS so exiting (including *Exit to Record* and `RIG_CMD_QUIT`) never leaves a hook armed in `TSK4302` or code cave `0x1_1FCF_0000`.
- Hardened shutdown to unconditionally restore `TSK4302` Site A (`0x97FFFCAC`) and Site B (`0x97F09EBC`), restore `op 0x66` (`0xAA0003E4`), zero trampoline `0x1_1FCF_0270`, scrub stale boot-hook magic, and flush SMP I-cache.
- Legacy `keep_boot_hook=1` entries in saved `\DATA\BULBCFG.TXT` files are safely ignored.

## Studio 2.4.1, OS 1.7.1

**True Live View aspect ratio for non-16:9 recording modes** ([B25](research/RESEARCH_LOG_B25.md))
- Fixed stretched live view across all custom off-aspect modes (Open Gate 3:2, Full Height 4:3, 6K XPan 2.40:1 & 8:3, CinemaScope 2.37:1, UltraScope 2.67:1) in both Lightbulb Studio and Lightbulb OS.
- Bundled two live-view display-aspect hooks directly with each non-16:9 mode (`0x1_1D36_3B20` aspect-entry override and in-place `0x1_1D32_5444..5474` `disp_letterbox_wrapper` remap), verified on camera in nightly `2.4.0.5` alongside unstretched off-aspect recordings.

## Studio 2.4.0, OS 1.7

**True-proportion 6K XPan 48p modes promoted to Tested** ([B25](research/RESEARCH_LOG_B25.md))
- **6K XPan 2.40:1 crop, 48p** (`3840×1600` & `4096×1728`, cropping `5536×2304` / `5456×2304`, ~93% sensor width) and **6K XPan full width 8:3, 48p** (`3840×1440` & `4096×1536`, full `5952×2232` sensor width) are verified on camera within `< 1%` of 6K Open Gate proportions and move from Experimental to Tested in Studio and Lightbulb OS.
- Fixed C4K (`4096`, `0x0094`) XPan 48p zoom/stretch: firmware `0x1_1D2A_C3C0` bypassed `ISP_CROP[grp=5][4]` with hardcoded `4128×2176` (`0x1_1D2A_C41C`/`C424`). Patching those two instructions fixed C4K `W/H` from `1.270`/`1.340` to `0.994`/`0.998`.
- Retired the old 12%-stretched `6k_xpan_48p` and `6k_xpan_60p` modes from Studio and Lightbulb OS (now 30 extra recording modes). **6K XPan 2.40:1 crop, 50/60p** and **6K XPan full width 8:3, 50/60p** replace `6k_xpan_60p` in Experimental (same verified crop math; 59.94p pixel-rate caveat still applies, 50p untested).
- Saved configs referencing removed mode IDs are safely ignored on load.

**Nightly prereleases**
- Added a `nightly` branch release workflow publishing prerelease builds (`BULB.TXT` + Linux/Windows/Android Studio) for testing fixes before `main` releases.

## Studio 2.3.4, OS 1.6.2

**Sharpening (R2Y edge) no longer fails its read-back** ([B25](research/RESEARCH_LOG_B25.md))
- "ALL 3 OFF" clears bit 0 of three words the camera also uses for its own settings: flags, a strength and more. The camera rewrites those other bits whenever it sets up the image pipe, so Studio's whole-word read-back often failed even though the patch worked.
- Studio and Lightbulb OS now check and restore only the bits a patch owns. Going back to stock puts back the enable bit and keeps the camera's current values for the rest, instead of values from when the backup was made.

## Studio 2.3.3, OS 1.6.1

**6K XPan 50/60p moves to Experimental** ([B25](research/RESEARCH_LOG_B25.md))
- At 59.94p a recording ran a few seconds, then the camera asked to be switched off and on. The earlier test clip had recorded and stopped cleanly.
- Probably more than the image pipe can take: the mode reads 6064×2360 pixels at 59.94p, about 858 million a second, 17% more than stock 6K 30p. 50p (about 715 million) and 48p stay below that; neither is tested yet.
- Its id, writes and place in the mode order stay the same, so saved choices and a camera set up by Studio 2.3.2 still match.

**Website** at [loredcast.github.io/lightbulb](https://loredcast.github.io/lightbulb/): install guide, use, quirks and docs, built from `site/`. With a Liberapay donate button, also in the README and on GitHub's Sponsor button.

## Studio 2.3.2, OS 1.6

**Recording modes that can't be on together** (not tested on a camera yet)
- 6K XPan 50/60p together with 3K Open Gate 50/60p kept recording after Stop. Both rebuild the 4K 59.94p/50p entries at different sizes. Studio and Lightbulb OS let both be on: XPan won the shared settings, but 3K Open Gate still set the 4K picture width to 2880 and the tile columns, while XPan's encoder settings expected 3840.
- Such modes can no longer be on together, in Studio and in Lightbulb OS. Switching one on switches the other off and says so. Apply, Save to SD card and the camera refuse a set that has both, before anything is written.
- 12 modes are affected, mostly the 4K-based ones (XPan 48p and 50/60p, 3K Open Gate 48p and 50/60p, full-frame 12-bit 48p) and the Full HD-based ones (2K Open Gate, 3K CinemaScope and UltraScope). Full height 48p, All-Intra and ProRes go with everything.
- 6K XPan 48p and the Full HD-based modes (2K Open Gate, 3K CinemaScope, UltraScope) could be on together. They need different full-frame 16:9 sensor crops, and the one that lost recorded the other's crop. The sensor crop table no longer counts as a live view setting; only the live view cells do.
- Patches too: a patch that changes the same camera settings as a mode, or as another patch, to other values can't be on with it. In Studio, picking one switches the other off and the list says so; in Lightbulb OS the menu shows which one went off. Affected: CinemaScope 4K 48/60p (2.37:1) with 3K Open Gate 48p, 3K Open Gate 50/60p and 6K XPan 50/60p; 6K CinemaScope with 6K XPan 24p; Open Gate Size with 3K Open Gate 24p; 6K CinemaScope FAST with Sensor Lab (except its first choice). Before, the mode won the shared settings and the patch still wrote the rest.
- The processing patches (noise reduction and sharpening) share nothing with the modes or other patches. They change the code that sets the image pipe's registers, and each place exists once in the firmware, so they also act in the extra modes.

**Recording modes tested on the camera, one at a time** ([B25](research/RESEARCH_LOG_B25.md))
- 3K Open Gate 50/60p (2880×1920, 59.94p), 6K XPan 50/60p (3840×1600, 59.94p), Full height 48p (2560×1920), full-frame 12-bit 4K 48p and 2K Open Gate 120p (1920×1280, 119.88p) record and stop. Every frame decodes, no frame is missing.
- Full height 48p still has an 8-pixel strip at x=1280 to 1287, in every clip since 2 December. It repeats the picture 32 pixels to its right, and the right half sits 8 pixels too far right. Its description said it was fixed; it now says it isn't.

## Studio 2.3.1, OS 1.5

**Recording modes: live view crash fixed** ([B25](research/RESEARCH_LOG_B25.md)) (the fix is not tested on a camera yet)
- 3K Open Gate 50/60p crashed the camera when selected, in live view. Studio 2.2.0 and Lightbulb OS 1.4 added an untested patch to the display aspect code for all Open Gate and XPan modes. It is removed again, and the camera can no longer be patched there.
- 6K XPan 50/60p and Full height 48p did not crash. XPan live view stayed stretched with that patch, so it did not help.
- Live view in the Open Gate and XPan modes looks stretched, as in the tested versions. Recordings are not stretched.

**Lightbulb OS 1.5: processing patches** from Studio 2.3.0 (B25): sharpening and color suppression also off in the pipeline setup code, and the new 3DNR Weight Max (code). Not tested on a camera.

**Lightbulb OS: easier to trace**
- Log lines start with the time since boot, e.g. `[   12.345]`. A full log says so instead of stopping silently.
- Each patch change logs how many values were written, already set, blocked or not as expected.
- A patch that could not be applied stays at stock. The menu shows why in red, with the address and the value found. Before, it showed as on.
- A start screen shows while settings and patches load from the card. A saved patch that fails at boot shows on Home.
- Module starts log how long they took.

## Studio 2.3.0

**Studio: faster USB patching** (not tested on a camera yet)
- Applying a small patch takes about 0.2 s instead of 1.1 s, a recording mode about 10 s instead of 25 s (emulated camera, with the measured 1 in 700 USB timeouts).
- Memory reads below bit 31 use op `0x48` on the uncached alias: 4 bytes per command instead of 2. Addresses with bit 31 set still use op `0x75`.
- A USB command times out after 500 ms instead of 2 s. After a timeout, a block write sends that halfword again and carries on instead of starting the block over.
- The 496-byte camera program is read back in full after it is uploaded and once per USB connection, not before every apply. The list of writes is still read back in full before each run; a halfword that comes back wrong is written again, one that stays wrong stops the run.
- Stock values are read once and compared with the known firmware value; a value that matches nothing is read again. Only cells with no known value are read twice.
- Only code and read-modify-write cells are read before they are written. Every write is read back once, restores in Apply too.
- Values that are already set are not staged again, so adding a recording mode to one that is on takes about 9 s instead of 35 s.
- Model, firmware and noise tables are checked once per USB connection.
- On Windows, the pauses between USB commands are timed exactly. Before, they could take 15 ms instead of 1-2 ms.

**Processing patches** ([B25](research/RESEARCH_LOG_B25.md)): in Studio now, in Lightbulb OS from 1.5
- Sharpening and color suppression are now also switched off in the pipeline setup code. Before, a mode change could turn them back on. Not tested on a camera.
- New, experimental: **3DNR Weight Max (code)**. One instruction gives every temporal NR weight its maximum at any NR setting. It replaces the removed eep_fix patch and writes only code in RAM. Not tested on a camera.
- Three labels were wrong: "Softening Filters" is skin smoothing and R2Y color NR; "Edge Detail and Curve" is the edge dot-noise filter and color-reference edge adjust; "Post-R2Y Chroma NR" also covers offline chroma NR. The ISP audit uses the new names too.
- The all-off preset now covers 10 patches. Tests check that no patch and no allowed address touches the RAM copies the camera can save (0x1_0F81_0000 to 0x1_0F91_63FF).

**Studio: easier to trace**
- The activity log is also written to `logs/studio.log` in the app's data folder, with date and milliseconds. "Copy log" and "Show log file" are above the list; a click on a line copies it.
- Each task logs its start, each new step, and how long it took. A failure names the step it failed in.
- Failures have a Copy button with time, task, last step, duration and full error. Results, camera log and card log can be copied too.
- Long tasks show how long they have been running. If a step takes more than 8 seconds, it says so and whether Cancel is safe.
- The first camera check shows which step it is on.
- `mode_lab.py verify-nr` no longer checks the removed eep_fix patches and checks the new code sites.

## Studio 2.2.0, OS 1.4

**Lightbulb OS 1.4**
- New **Experimental** tab in Camera Patches.
- 28 extra recording modes, All-Intra and ProRes included. They add up and can be saved to the SD card.
- **Removed for safety:** temporal noise reduction weight and blend floor, and the RAW noise filter. They changed a copy of the fixed settings that the camera can save permanently.
- All-off preset now turns 9 processing steps off. New are spatial noise reduction, color suppression, softening filters, edge detail and curve.
- 5.9K/6K time limit can be taken away (experimental).
- The demosaic high-pass patch is gone; the filter is already 0.

**Studio**
- Downloads Lightbulb OS from GitHub by itself.
- Finds its own updates. Release builds can install them.
- 28 extra recording modes, applied like `mode_lab.py`. Picked modes add up.
- All-Intra (Full HD to C4K, 200 to 800 Mbps) and ProRes (Full HD, C4K, 3.3K) as experimental modes.
- Recording modes can be saved to the SD card; Lightbulb OS 1.4 switches them on.
- One button sets all noise reduction and sharpening to off.
- Patches has a Tested and an Experimental page. Demo mode is off at first start.
- Patch data and the camera program are read back in full before they run.
- Backups are read twice and compared with known stock values. Restore keeps a value's backup until it reads back correctly.
- After a USB timeout, the reply queue is emptied and known values are checked.
- The start hook stays on until the battery is out, so a second patch no longer fails.
- Progress for each step. SD cards are found and removed more reliably.
- None of these USB changes has been tested on a camera yet.
- The processing audit reads the right registers and shows 12 stages.

**Recording modes**
- Fixed: 3K CinemaScope and UltraScope used a sensor mode without 120p timing. Not tested again yet.
- Fixed: missing sensor timing for 2K Open Gate 100p, 6K XPan 24p and 3K Open Gate 24p. Not tested yet.
- Removed: 3K Open Gate 100p, which has no sensor timing.
- Changed, not tested: live view shape for Open Gate and XPan, and the crop of the 4:3 48p mode (strip in the middle).

**Tools**
- New: `s5ii_os/dump_tool` copies camera memory to the SD card. Run once on a camera; the file hasn't been compared yet.

## Studio 2.1.1, OS 1.3
- **Studio:** Linux, Windows and Android apps. Android app is 1.9 MB, down from 14 MB; fixed a crash on touch.
- **Lightbulb OS:** 20 patches, module menu, on-camera settings, Doom.
- **Research:** all notes and measurements up to stage B22.

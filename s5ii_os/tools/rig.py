#!/usr/bin/env python3
"""
Lumix Lightbulb OS v0.4 — Fast Host Control & Telemetry CLI (tools/rig.py)

Behavior:
  - DRY-RUN by default (zero USB writes). Pass --execute for live Class V runs.
  - Everything is volatile as of now.
  - Verifies stock words at op-0x66 handler (0x1_1FCF02D0) and TSK4302 hook sites
    (0x1_1D0A_BA10, 0x1_1D0A_BB80) before arming.
  - Uses op 0x75 / op 0x76 for high-ring status/log/cmd access.  Preflight
    anchors use three proven 4-byte op-0x48 reads (fewer transfers than 0x75).
  - Cave upload is paced with the proven write_block() path and an 8 s USB
    transfer timeout; zero-delay uploads were unreliable on this link.

Boot Optimizations (v0.4):
  - --warm skips re-uploading the 496 B cave loader only when the BULB path
    marker at cave+0x210 proves the BULB loader is resident.
  - The 1.5 s timeout applies only to the op-0x66 trigger reply, not uploads.

SD Card Layout:
  \\BULB.TXT             <- s5ii_os/build/BULB.TXT
  \\GAMES\\FREEDOOM.WAD  <- Freedoom Phase 1 IWAD (also checks .TXT & SD root)
  \\DATA\\               <- Workbench exports (\\DATA\\PWCHnn.TXT; falls back to root)
"""

from __future__ import annotations

import argparse
import struct
import sys
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT))

# param0 bits (must match include/lantern_mem.h)
PARAM_DUR_MASK      = 0x0000FFFF
PARAM_DOOM_WARP     = 1 << 16
PARAM_BG_MODE       = 1 << 18
PARAM_NO_SUPPRESS   = 1 << 19
PARAM_NO_NATIVE_KEY = 1 << 20
PARAM_HIDE_GR1      = 1 << 21
PARAM_AUDIO_ENABLE  = 1 << 22
PARAM_AUTOLAUNCH_WB = 1 << 24
PARAM_AUTOLAUNCH_DM = 1 << 25

# Proven MC8223 FW 3.7 stock anchor addresses
HANDLER_VA          = 0x1_1FCF02D0
HANDLER_STOCK       = 0xAA0003E4
TSK4302_SITE_A_VA   = 0x1_1D0A_BA10
TSK4302_SITE_A_OK   = 0x97FFFCAC
TSK4302_SITE_A_HOOK = 0x94B11218  # bl 0x1_1FCF_0270 (armed AF-ON+DISP SD boot hook)
TSK4302_SITE_B_VA   = 0x1_1D0A_BB80
TSK4302_SITE_B_OK   = 0x97F09EBC
CAVE_PARAM0_VA      = 0x1_1FCF0200

# High-ring cached VAs (read via op 0x75, written via op 0x76)
LOG_VA              = 0x1_C8C0_0000
STATUS_VA           = 0x1_C8C0_F000
STATUS_SIZE         = 152
CMD_VA              = 0x1_C8C0_F100

CMD_MAGIC           = 0x52494721  # "RIG!"

CMD_MAP = {
    "mod.list":           1,
    "mod.launch":         2,
    "mod.stop":           3,
    "job.list":           4,
    "job.result":         5,
    "key":                6,
    "inject.export_fail": 7,
    "inject.missing_reg": 8,
    "recipe.run_sd":      9,
    "recipe.run_buf":     10,
    "frame.probe":        11,
    "recovery.audit":     12,
    "dump.stop":          13,
    "quit":               99,
}

LOADER_BIN = REPO_ROOT / "s5ii_os" / "build" / "lantern_loader_payload.bin"


def open_cam(timeout_ms: int = 8000):
    from s5ii_usb_check import S5IIReadOnly
    return S5IIReadOnly(timeout=timeout_ms)


def write_block_fast(cam, va: int, data: bytes, pace_ms: float = 2.0) -> None:
    """Conservative paced op 0x76 block upload (2.0 ms/word default for reliable S5 II boot)."""
    from s5ii_poke76 import index_from_va, write16
    if len(data) & 1:
        data = data + b"\x00"
    base = index_from_va(va)
    delay_s = max(0.0, pace_ms / 1000.0)
    for off in range(0, len(data), 2):
        value = int.from_bytes(data[off:off + 2], "little")
        index = base + off // 2
        last: Exception | None = None
        for attempt in range(4):
            try:
                write16(cam, index, value)
                last = None
                break
            except Exception as exc:
                last = exc
                try:
                    cam.ep_in.read(cam.mps, timeout=20)
                except Exception:
                    pass
                time.sleep(0.05 * (attempt + 1))
        if last is not None:
            raise last
        if delay_s > 0:
            time.sleep(delay_s)


def read75_bytes(cam, va: int, length: int) -> bytes:
    import s5ii_m5_fbscan as fb
    return fb.read_bytes75(cam, va, length)


def write76_u32(cam, va: int, val: int) -> None:
    write_block_fast(cam, va, struct.pack("<I", val & 0xFFFFFFFF))


def decode_status(raw: bytes) -> dict[str, int]:
    if len(raw) < STATUS_SIZE:
        raw = raw + b"\x00" * (STATUS_SIZE - len(raw))
    fields = struct.unpack("<18Ii13I2Q2I", raw[:STATUS_SIZE])
    names = [
        "magic", "heartbeat", "uptime_ms", "active_mod_id", "active_mod_state",
        "active_jobs", "total_jobs", "dataset_count", "log_len", "loaded_size",
        "param0", "shell_tskid", "kheap_used", "doom_arena_peak", "gr1_hidden",
        "tsk4302_hooked", "audio_active", "last_cmd_seq", "last_cmd_rc",
        "exit_code", "anchor_audit_ok", "doom_launches", "wb_exports", "err_count",
        "recipe_runs", "last_frame_status", "home_active_ms", "home_idle_ms",
        "audio_cb_hits", "runtime_degraded",
        "dump_active", "dump_chunks", "dump_bytes", "dump_total",
        "dump_errors", "dump_eta_ms",
    ]
    return dict(zip(names, fields))


def cmd_boot(args: argparse.Namespace) -> int:
    dur = max(0, min(3600, int(args.duration)))
    use_bg = not bool(getattr(args, "blocking", False))
    p0 = dur & PARAM_DUR_MASK
    if not args.no_warp:
        p0 |= PARAM_DOOM_WARP
    if use_bg:
        p0 |= PARAM_BG_MODE
    if args.no_suppress:
        p0 |= PARAM_NO_SUPPRESS
    if args.no_native_key:
        p0 |= PARAM_NO_NATIVE_KEY
    if not args.no_hide_gr1:
        p0 |= PARAM_HIDE_GR1
    if not args.no_audio:
        p0 |= PARAM_AUDIO_ENABLE
    if args.autolaunch == "workbench":
        p0 |= PARAM_AUTOLAUNCH_WB
    elif args.autolaunch == "doom":
        p0 |= PARAM_AUTOLAUNCH_DM

    mode = (
        "BG-OSAL (default: Power-Switch safe, USB-live, TSK4302 DFS/GR1/Audio)"
        if use_bg else
        "BLOCKING-OSAL (holds op 0x66 open; exit Lightbulb OS before Power Switch)"
    )
    print("Lumix Lightbulb OS v1.8 boot plan:")
    print(f"  SD binary: \\BULB.TXT")
    print(f"  Loader:    {LOADER_BIN} ({LOADER_BIN.stat().st_size if LOADER_BIN.exists() else 'MISSING'} B)")
    print(f"  Mode:      {mode}{' [WARM]' if args.warm else ''}")
    print(f"  param0:    0x{p0:08x} (dur={'unlimited' if dur == 0 else f'{dur}s'}, "
          f"GR1_hide={not args.no_hide_gr1}, audio={not args.no_audio})")
    if not args.execute:
        print("DRY-RUN: pass --execute to arm and boot on live camera 04DA:2370.")
        return 0

    if not LOADER_BIN.exists():
        raise SystemExit(f"ERROR: loader missing: {LOADER_BIN} (run `make -C s5ii_os` first)")

    import s5ii_m5_fbscan as fb
    t0 = time.time()
    # Keep a normal 8 s USB transfer timeout for preflight/upload; only the
    # op-0x66 trigger reply uses the short timeout below.
    cam = open_cam(timeout_ms=8000)
    try:
        # Proven v0.1 preflight: three 4-byte op-0x48 anchor reads.
        w_h = fb.read32(cam, HANDLER_VA)
        w_a = fb.read32(cam, TSK4302_SITE_A_VA)
        w_b = fb.read32(cam, TSK4302_SITE_B_VA)
        print(f"Anchors: op66=0x{w_h:08x} siteA=0x{w_a:08x} siteB=0x{w_b:08x}")
        if w_h == HANDLER_STOCK and w_a == TSK4302_SITE_A_HOOK and w_b == TSK4302_SITE_B_OK:
            print("Detected armed volatile AF-ON+DISP boot hook; disarming siteA before USB boot...")
            fb.write_block(cam, TSK4302_SITE_A_VA, struct.pack("<I", TSK4302_SITE_A_OK))
            fb.write_block(cam, 0x1_1FCF0270, b"\x00" * 16)
            w_a = fb.read32(cam, TSK4302_SITE_A_VA)
        if w_h != HANDLER_STOCK or w_a != TSK4302_SITE_A_OK or w_b != TSK4302_SITE_B_OK:
            raise SystemExit("ABORT: anchor mismatch! Power-cycle camera into clean Service Mode.")

        time.sleep(0.05)  # let the service link settle after the probes
        loader_bytes = LOADER_BIN.read_bytes()
        skip_upload = False
        if args.warm:
            first4 = fb.read32(cam, fb.PAYLOAD_VA)
            exp4 = int.from_bytes(loader_bytes[:4], "little")
            path4 = fb.read32(cam, fb.PAYLOAD_VA + 0x210)
            exp_path4 = int.from_bytes(b"\\BUL", "little")
            if first4 == exp4 and path4 == exp_path4:
                skip_upload = True
                print("Warm boot: BULB loader already resident in cave, skipping 496 B upload.")

        if not skip_upload:
            fb.write_block(cam, fb.PAYLOAD_VA, loader_bytes)
        fb.write_block(cam, CAVE_PARAM0_VA, struct.pack("<Q", p0))
        fb.write_block(cam, 0x1_1FCF02C0, struct.pack("<I", 0))
        fb.arm_branch(cam)
        print(f"Armed in {time.time() - t0:.2f}s; triggering op 0x66...")
        old_timeout = cam.timeout
        cam.timeout = 4000 if use_bg else 1500
        rcls = None
        try:
            rcls, _body = fb.trigger(cam)
        except Exception as exc:
            print(f"Boot triggered ({time.time() - t0:.2f}s; op 0x66 active on camera: {type(exc).__name__}).")
        finally:
            cam.timeout = old_timeout

        if rcls is None and not use_bg:
            print(f"Boot succeeded ({time.time() - t0:.2f}s; op 0x66 active in BLOCKING-OSAL loop).")
        elif rcls is not None:
            try:
                diag = read75_bytes(cam, 0x1_1FCF02B0, 24)
                open_rc, _p1, read_rc, _p2, close_rc, _p3, nbytes, done_magic, main_rc = struct.unpack(
                    "<HHHHHHIII", diag
                )
                print(f"  Stage-1 diag @0x1_1FCF02B0: done=0x{done_magic:08x} "
                      f"dfs_open=0x{open_rc:04x} dfs_read=0x{read_rc:04x} "
                      f"dfs_close=0x{close_rc:04x} bytes={nbytes} main_rc=0x{main_rc:08x}")
                is_valid_tid = (0 < main_rc < 0xE000) or (0x01000000 <= main_rc < 0x02000000)
                if done_magic != 0x44444444:
                    print("  DIAG: Stage-1 loader did not reach done (0x44444444).")
                elif open_rc != 0:
                    print("  DIAG: DFS_Open('\\BULB.TXT') failed! Copy build/BULB.TXT to SD Slot 1 root.")
                elif nbytes == 0:
                    print("  DIAG: \\BULB.TXT read returned 0 bytes! Check SD card.")
                elif use_bg and is_valid_tid:
                    print(f"Boot succeeded in BG-OSAL ({time.time() - t0:.2f}s; "
                          f"loaded={nbytes} B, shell_tskid=0x{main_rc:08x}, USB-live, Power-Switch safe).")
                elif not use_bg:
                    print(f"  WARNING: \\BULB.TXT loaded ({nbytes} B) and lantern_main() exited early "
                          f"with rc=0x{main_rc:08x}.")
                else:
                    print(f"  WARNING: lantern_main() returned error rc=0x{main_rc:08x}.")
            except Exception as dexc:
                print(f"  (Could not read Stage-1 diag @0x1_1FCF02B0: {dexc})")
    finally:
        try:
            cam.close()
        except Exception:
            pass
    return 0


def cmd_status(args: argparse.Namespace) -> int:
    print(f"Read status page @0x{STATUS_VA:09x} ({STATUS_SIZE} B via op 0x75)")
    if not args.execute:
        print("DRY-RUN: pass --execute to read live status page.")
        return 0
    cam = open_cam()
    try:
        st = decode_status(read75_bytes(cam, STATUS_VA, STATUS_SIZE))
        magic_str = {0x4C424F01: "RUNNING", 0x4C424F02: "CLEAN_EXIT", 0x4C424FEE: "ERROR"}.get(
            st["magic"], f"0x{st['magic']:08x}")
        print(f"Status: {magic_str} | hb={st['heartbeat']} | uptime={st['uptime_ms']}ms | "
              f"mod={st['active_mod_id']}(st={st['active_mod_state']})")
        print(f"  jobs={st['total_jobs']} (active={st['active_jobs']}) | datasets={st['dataset_count']} | "
              f"exports={st['wb_exports']} | doom_runs={st['doom_launches']}")
        print(f"  GR1_hide={st['gr1_hidden']} | TSK4302={st['tsk4302_hooked']} | "
              f"audio={st['audio_active']} | anchors={st['anchor_audit_ok']} | log={st['log_len']}B")
        if st["dump_active"] or st["dump_total"] or st["dump_chunks"] or st["dump_errors"]:
            pct = (100.0 * st["dump_bytes"] / st["dump_total"]) if st["dump_total"] else 0.0
            dstate = "ACTIVE" if st["dump_active"] else "IDLE"
            print(f"  dump={dstate} | chunks={st['dump_chunks']} | "
                  f"bytes={st['dump_bytes']}/{st['dump_total']} ({pct:.1f}%) | "
                  f"errors={st['dump_errors']} | eta={st['dump_eta_ms']}ms")
    finally:
        cam.close()
    return 0


def cmd_log(args: argparse.Namespace) -> int:
    print(f"Read log ring @0x{LOG_VA:09x} (tail {args.tail} B via op 0x75)")
    if not args.execute:
        print("DRY-RUN: pass --execute to read live log ring.")
        return 0
    cam = open_cam()
    try:
        st = decode_status(read75_bytes(cam, STATUS_VA, STATUS_SIZE))
        n = min(st["log_len"], 0xE000)
        start = max(0, n - args.tail)
        data = read75_bytes(cam, LOG_VA + start, n - start)
        print(data.decode("ascii", errors="replace"))
    finally:
        cam.close()
    return 0


def send_rig_cmd(args: argparse.Namespace, cmd_name: str, arg0: int, arg1: int) -> int:
    cid = CMD_MAP[cmd_name]
    print(f"RIG! cmd '{cmd_name}' (id={cid}, arg0={arg0}, arg1={arg1}) -> 0x{CMD_VA:09x}")
    if not args.execute:
        print("DRY-RUN: pass --execute to send live command.")
        return 0
    cam = open_cam()
    try:
        hdr = read75_bytes(cam, CMD_VA, 16)
        magic, cur_seq, ack_seq, _ = struct.unpack("<4I", hdr)
        next_seq = (cur_seq + 1) & 0xFFFFFFFF
        if next_seq == 0:
            next_seq = 1
        write76_u32(cam, CMD_VA + 0x0C, cid)
        write76_u32(cam, CMD_VA + 0x10, arg0)
        write76_u32(cam, CMD_VA + 0x14, arg1)
        if magic != CMD_MAGIC:
            write76_u32(cam, CMD_VA + 0x00, CMD_MAGIC)
        write76_u32(cam, CMD_VA + 0x04, next_seq)

        t0 = time.time()
        while time.time() - t0 < 5.0:
            resp = read75_bytes(cam, CMD_VA, 32)
            _, _, ack, _, _, _, rrc, rlen = struct.unpack("<6IiI", resp)
            if ack == next_seq:
                body = read75_bytes(cam, CMD_VA + 0x20, min(rlen, 512)) if rlen else b""
                print(f"ACK seq={ack} rc={rrc}:")
                if body:
                    print(body.decode("ascii", errors="replace"))
                return 0 if rrc == 0 else 1
            time.sleep(0.05)
        print("TIMEOUT waiting for RIG! ACK.")
        return 1
    finally:
        cam.close()


def main() -> int:
    ap = argparse.ArgumentParser(description="Lumix Lightbulb OS v0.4 Host Rig CLI (dry-run by default)")
    sub = ap.add_subparsers(dest="subcmd", required=True)

    p_boot = sub.add_parser("boot", help="Load and boot \\BULB.TXT via Stage-1 cave loader")
    p_boot.add_argument("--execute", action="store_true")
    p_boot.add_argument("--warm", action="store_true", help="Skip cave upload if loader already resident (<50 ms)")
    p_boot.add_argument("--bg", action="store_true", help="(Default) Return immediately to op 0x66 (Power-Switch safe & USB-live)")
    p_boot.add_argument("--blocking", action="store_true", help="Hold op 0x66 open (legacy blocking OSAL broker)")
    p_boot.add_argument("--duration", type=int, default=0, help="Auto-shutdown timer in sec (0=unlimited)")
    p_boot.add_argument("--no-hide-gr1", action="store_true")
    p_boot.add_argument("--no-audio", action="store_true")
    p_boot.add_argument("--no-warp", action="store_true")
    p_boot.add_argument("--no-suppress", action="store_true")
    p_boot.add_argument("--no-native-key", action="store_true")
    p_boot.add_argument("--autolaunch", choices=["none", "workbench", "doom"], default="none")

    p_st = sub.add_parser("status", help="Read live status page via op 0x75")
    p_st.add_argument("--execute", action="store_true")

    p_log = sub.add_parser("log", help="Read live ASCII log ring via op 0x75")
    p_log.add_argument("--execute", action="store_true")
    p_log.add_argument("--tail", type=int, default=2048)

    p_cmd = sub.add_parser("cmd", help="Send a RIG! command via op 0x76")
    p_cmd.add_argument("name", choices=sorted(CMD_MAP.keys()))
    p_cmd.add_argument("arg0", nargs="?", type=lambda s: int(s, 0), default=0)
    p_cmd.add_argument("arg1", nargs="?", type=lambda s: int(s, 0), default=0)
    p_cmd.add_argument("--execute", action="store_true")

    p_quit = sub.add_parser("quit", help="Request ordered shutdown via RIG! quit")
    p_quit.add_argument("--execute", action="store_true")

    args = ap.parse_args()
    if args.subcmd == "boot":
        return cmd_boot(args)
    if args.subcmd == "status":
        return cmd_status(args)
    if args.subcmd == "log":
        return cmd_log(args)
    if args.subcmd == "cmd":
        return send_rig_cmd(args, args.name, args.arg0, args.arg1)
    if args.subcmd == "quit":
        return send_rig_cmd(args, "quit", 0, 0)
    return 0


if __name__ == "__main__":
    sys.exit(main())

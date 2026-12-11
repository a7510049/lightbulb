#!/usr/bin/env python3
"""Observe S5 II capture events without issuing camera capture or write commands."""

import argparse
from datetime import datetime, timezone
import errno
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time


PHASES = (
    ("idle", "請保持相機待機，不要按快門。"),
    ("half_press", "半按快門對焦，然後放開。"),
    ("single", "單拍模式下按相機快門一次。"),
    ("burst", "連拍模式下短按快門，拍攝數張。"),
)
PHOTO_SUFFIXES = {".rw2", ".jpg", ".jpeg", ".hif", ".heif"}


class Report:
    def __init__(self, stream, source):
        self.stream = stream
        self.source = source
        self.started = time.monotonic()

    def log(self, kind, **fields):
        row = {
            "source": self.source,
            "kind": kind,
            "utc": datetime.now(timezone.utc).isoformat(timespec="milliseconds"),
            "elapsed_ms": round((time.monotonic() - self.started) * 1000),
            **fields,
        }
        print(json.dumps(row, ensure_ascii=False), file=self.stream, flush=True)


def record_ptp_line(report, phase, line):
    line = line.strip()
    if not line:
        return
    token = line.split(maxsplit=1)[0]
    if token in {"CAPTURECOMPLETE", "FILEADDED", "FOLDERADDED", "FILECHANGED", "UNKNOWN"}:
        report.log("camera_event", phase=phase, event=token, text=line)
    else:
        report.log("client_message", phase=phase, text=line)
        print(line, flush=True)


def wait_ptp(report, phase, seconds, executable, port):
    # A PTY gives gphoto2 line-buffered output so observations are timestamped
    # while the camera is active. This is only used on POSIX systems.
    import pty
    import select

    command = [executable]
    if port:
        command.extend(["--port", port])
    command.append(f"--wait-event={seconds}s")
    master, slave = pty.openpty()
    process = None
    try:
        try:
            process = subprocess.Popen(
                command, stdin=subprocess.DEVNULL, stdout=slave, stderr=slave,
                env={**os.environ, "LC_ALL": "C"},
            )
        finally:
            os.close(slave)

        deadline = time.monotonic() + seconds + 15
        pending = b""
        while time.monotonic() < deadline:
            if not select.select([master], [], [], 0.2)[0]:
                continue
            try:
                chunk = os.read(master, 8192)
            except OSError as exc:
                if exc.errno != errno.EIO:  # Linux PTYs report end-of-file as EIO.
                    raise
                break
            if not chunk:
                break
            lines = (pending + chunk).split(b"\n")
            pending = lines.pop()
            for line in lines:
                record_ptp_line(report, phase, line.decode("utf-8", errors="replace"))
        else:
            raise TimeoutError("gphoto2 逾時，請確認相機連線。")
        if pending:
            record_ptp_line(report, phase, pending.decode("utf-8", errors="replace"))
        code = process.wait(timeout=2)
        if code:
            raise RuntimeError(f"gphoto2 結束代碼 {code}。")
    finally:
        os.close(master)
        if process is not None and process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def photo_names(folder):
    return {
        path.name for path in folder.iterdir()
        if path.suffix.lower() in PHOTO_SUFFIXES and path.is_file()
    }


def wait_folder(report, phase, seconds, folder):
    seen = photo_names(folder)
    print("開始觀察資料夾。請執行本階段的相機操作。", flush=True)
    deadline = time.monotonic() + seconds
    while True:
        names = photo_names(folder)
        for name in sorted(names - seen):
            report.log("host_file_seen", phase=phase, file=name)
            print(f"  {name}", flush=True)
        seen.update(names)
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            return
        time.sleep(min(0.1, remaining))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--ptp", action="store_true", help="Watch camera events with gphoto2 (Linux/macOS)")
    source.add_argument("--folder", type=Path, help="Watch the local LUMIX Tether destination folder")
    parser.add_argument("--port", help="Optional gphoto2 USB port for selecting one camera")
    parser.add_argument("--seconds", type=int, default=20, help="Seconds per phase (default: 20)")
    parser.add_argument("--output", type=Path, required=True, help="Path to a new JSONL report")
    args = parser.parse_args()

    if not 1 <= args.seconds <= 120:
        parser.error("--seconds must be between 1 and 120")
    if args.port and not args.ptp:
        parser.error("--port requires --ptp")
    if args.folder and not args.folder.is_dir():
        parser.error("--folder must be an existing directory")
    executable = None
    if args.ptp:
        if os.name != "posix":
            parser.error("PTP mode requires Linux or macOS. Use --folder with LUMIX Tether on Windows.")
        executable = shutil.which("gphoto2")
        if not executable:
            parser.error("gphoto2 was not found. Install it or use --folder.")

    try:
        with args.output.open("x", encoding="utf-8") as stream:
            report = Report(stream, "gphoto2_ptp" if args.ptp else "tether_folder")
            report.log("run_start", schema=1, seconds_per_phase=args.seconds)
            phase = None
            try:
                for phase, instructions in PHASES:
                    print(f"\n[{phase}] {instructions}", flush=True)
                    if args.ptp:
                        print("請等到 gphoto2 顯示 Waiting for… 再操作相機。", flush=True)
                    input("按 Enter 開始本階段：")
                    report.log("phase_start", phase=phase)
                    if args.ptp:
                        wait_ptp(report, phase, args.seconds, executable, args.port)
                    else:
                        wait_folder(report, phase, args.seconds, args.folder)
                    report.log("phase_end", phase=phase)
            except (OSError, RuntimeError, ValueError, subprocess.SubprocessError, EOFError, KeyboardInterrupt) as exc:
                report.log("run_incomplete", phase=phase, error=str(exc) or type(exc).__name__)
                raise
            report.log("run_complete")
    except (OSError, RuntimeError, subprocess.SubprocessError, EOFError) as exc:
        print(f"紀錄未完成：{exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\n已停止紀錄。", file=sys.stderr)
        return 130

    print(f"紀錄已儲存：{args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

# tools

Standalone live USB/PTP scripts. The three core transport modules stay at the
repository root:

- `../s5ii_usb_check.py`
- `../s5ii_poke76.py`
- `../s5ii_m5_fbscan.py`

Run a script from the repository root, for example:

```bash
python3 tools/s5ii_ptp_quality_read.py
python3 tools/s5ii_m5_xref.py
```

Scripts that touch the camera are read-only unless their own help says
otherwise. The current camera write/apply tools live under
`s5ii_os/tools/` because they are tied to a specific stage and verifier.

## Historical payloads

The M5 scripts default to payload/backup filenames in the current directory.
The actual payloads and backups are in `../research/firmware/m5/`; pass
`--payload` and `--backup` explicitly if a default does not resolve.

## S5 II 拍照事件診斷

`s5ii_capture_events.py` 將待機、半按、單拍、連拍四階段寫入同一份 JSONL
報告。直接觀察相機事件時，工具只呼叫 gphoto2 的 `--wait-event`，
不會遙控拍照、下載照片或修改相機設定。

### Linux / macOS：USB 事件

先把 S5 II 設為 **PC（Tether）** USB 模式，關閉其他使用相機的程式。
安裝 gphoto2 後可先執行 `gphoto2 --auto-detect` 確認相機能被辨識。

```bash
python3 tools/s5ii_capture_events.py --ptp --output s5ii-events.jsonl
```

依畫面提示按 Enter，等 gphoto2 顯示 `Waiting for…` 再操作。若接了多台
相機，用 `--port` 指定 `gphoto2 --auto-detect` 顯示的 USB 埠。
每階段預設 20 秒，可用 `--seconds` 調整。

### Windows：觀察 LUMIX Tether 的儲存資料夾

先在 LUMIX Tether 設定將相片傳到電腦上的資料夾。雙擊
[`s5ii_capture_events_win.cmd`](s5ii_capture_events_win.cmd)，選取該資料夾，
依繁中提示完成四個階段。報告預設存到桌面，檔名為
`S5II-capture-日期時間.jsonl`。這個版本使用 Windows 內建的 PowerShell，
無須安裝 Python 或以系統管理員執行。

已安裝 Python 的使用者也可執行：

```powershell
py -3 tools/s5ii_capture_events.py --folder "C:\Photos\Tether" --output s5ii-tether.jsonl
```

此模式只記錄新出現的照片檔名與時間，沒有直接觀察 USB 相機事件。
RAW+JPEG 可能為一次曝光留下兩個檔案，檔案數不等於曝光次數。

每階段先切好單拍或連拍，再按 Enter。若上一階段的照片仍在傳輸，請等傳完再開始下一階段。
完成後提供 JSONL 報告，並註明韌體版本、快門模式和是否使用 RAW+JPEG。
報告時間是電腦收到事件或看見檔案的時間。工具不會覆寫既有報告。

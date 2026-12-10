# Lightbulb Studio 2.5.0

專為 Lumix S5 II（MC8223，韌體 3.7）上的 Lightbulb OS 1.8 打造的電腦與手機應用程式。

採用 C++20、Dear ImGui、SDL3 與 OpenGL 開發。以 Linux（Wayland）為主要開發環境，Windows 10/11、macOS（Apple Silicon）與 Android 各自只需對應一份平台實作檔即可支援。支援繁體中文與英文介面即時切換（Windows 預設繁體中文並自動載入微軟正黑體）。

![SD 記憶卡分頁](docs/screenshots/sd.png)

## 功能總覽

共分為五個主要分頁：

| 分頁 | 主要功能 |
|---|---|
| SD 記憶卡 | 選取記憶卡、安裝或更新 `BULB.TXT` 並驗證、檢查記憶卡版本是否為最新，以及安全退出記憶卡；亦可從原始碼重新編譯 `BULB.TXT`。 |
| 相機 | 查看相機狀態、啟動 Lightbulb（支援熱啟動與模擬檢查）、在相機上開啟模組（修補選單、工作台、設定、毀滅戰士）、返回錄影模式並保留修補、停止模組或結束 Lightbulb。 |
| 系統診斷 | 檢視相機記憶體日誌、SD 卡日誌、ISP 影像處理檢測、底層詳細資訊，以及一鍵匯出支援封包。 |
| 修補項目 | 收錄所有 23 項 Lightbulb OS 修補與 31 種額外錄影模式，區分為「已驗證」與「實驗性」頁面。支援一鍵關閉全部降噪與銳化、立即套用至相機（直到拔出電池）或儲存至 SD 卡（`DATA/BULBCFG.TXT`）。選項旁會顯示相機目前狀態，並提供寫入預覽、從相機讀取、從記憶卡載入與還原原廠值功能。 |
| RAW | 從 SD 卡或 .BIN 檔案播放 RAW 與音訊、調整曝光與白平衡、查看錄影報告，並匯出 CinemaDNG。可匯出完整片段、裁切範圍或批次處理。Windows 可使用 WinFsp 將片段掛載為虛擬 CinemaDNG 資料夾。 |

RAW 匯出支援 16、12 或 10 位元無損 LJ92。舊版 LOG 片段可保留 8 位元 LOG 資料。可選擇附上 WAV、填補掉格、寫入拍攝 ISO，以及啟用反鋸齒以減少偽色。

設定變更皆會即時生效：
- **介面語言**：可於「設定 → 外觀」即時切換 **繁體中文** 或 **English**（Windows 預設繁體中文並自動透過系統 Fonts 資料夾合併微軟正黑體 `msjh.ttc` / `msjhbd.ttc`）。
- **中文字型**：三端共用相同的 Studio 介面譯文。Windows 和 Linux 優先使用系統中文字型。Android 與缺少可用中文字型的桌面系統會使用內建的 Lightbulb TC。
- **強調色溫**：可從暖橘色（1800 K）經純白（6500 K）微調至冷藍色（10000 K）。
- **開發者選項**：Python 路徑、USB 輔助工具與自訂 `BULB.TXT` 路徑皆集中於「開發者選項」。
- **快捷鍵**：`Ctrl+Q` 結束程式、`Ctrl+1`～`Ctrl+5` 切換分頁、`Ctrl+,` 開啟設定、`Esc` 關閉對話框。

展示模式（位於「設定」，首次啟動預設關閉）會模擬一台相機與一張 SD 記憶卡，無須實際硬體即可體驗完整操作。若要操作實機，請關閉展示模式（如需自編韌體再指定您的 `lightbulb` 專案資料夾）。

### 舊版功能對應表

| 舊版 Tauri 指令 | 新版對應位置 |
|---|---|
| `get_catalog` | 內建 `assets/catalog/patches.json`（由舊版 bridge 生成） |
| `usb_status` | 「相機」分頁，以及「修補項目」分頁中的即時狀態 |
| `apply_patches`（含模擬檢查） | 修補項目 → 套用 / 預覽變更 |
| `restore_all_stock` | 修補項目 → 將相機還原為原廠值 |
| `boot_lightbulb`（模擬檢查、熱啟動） | 相機 → 啟動 Lightbulb / 僅檢查而不啟動 / 熱啟動 |
| `send_rig_cmd`（unload-rec、quit、audit、launch ×4、stop） | 「相機」分頁按鈕；相機端檢測位於「系統診斷 → 詳細資訊」 |
| `read_ram_logs` | 系統診斷 → 相機日誌 |
| `list_sd_cards`（含手動路徑） | 「SD 記憶卡」分頁（自動偵測或「選擇資料夾」） |
| `deploy_bulb_to_sd` | SD 記憶卡 → 安裝 / 更新 Lightbulb |
| `read_sd_config` / `write_sd_config` | SD 記憶卡 → 記憶卡中儲存的設定；修補項目 → 儲存至 / 從記憶卡載入 |
| `list_sd_logs` / `read_sd_log` | 系統診斷 → 記憶卡日誌 |
| `export_support_bundle` | 系統診斷 → 匯出支援封包 |
| `rebuild_firmware` | SD 記憶卡 → 從原始碼重新編譯 |

單元測試會將 Studio 與舊版 Python bridge 逐一比對：`tests/data/golden_apply.json` 記錄了舊版 bridge 的輸出，針對 41 個獨立修補選項與全部套用（共 42 組案例），Studio 必須送出完全相同的 USB 寫入位址、數值與順序，並承襲所有安全寫入範圍、程式碼原廠檢查與還原順序。

## 安全性與可靠性

- **SD 卡安全更新**：先寫入暫存檔 `BULB.NEW`、強制同步寫入記憶卡並讀回比對 SHA-256；確認無誤後才將舊檔備份為 `BULB.BAK` 並原子替換為新檔，最後再驗證一次。任何失敗或取消都會完整保留原本的 `BULB.TXT`，且寫入前會先檢查剩餘空間與防寫開關。
- **保留未知記憶卡設定**：Studio 不認識的設定鍵（例如 `keep_boot_hook`）會在更新 `BULBCFG.TXT` 時完整保留，舊檔亦會備份為 `BULBCFG.BAK`。
- **寫入前自動備份原廠值**：寫入前會先讀取原始數值、與已知的韌體 3.7 原廠值比對並備份；若不符合預期會再讀一次，仍不符則拒絕寫入。少數無已知原廠值的位址會讀取兩次並要求結果一致。
- **執行前驗證相機端程式與寫入清單**：每次執行前都會讀回整個寫入清單並補寫異常的半字（若仍異常則中止）。496 位元組的執行程式上傳後會完整讀回驗證，並在每次 USB 連線驗證一次；程式本身也會再次檢查位址合法性。啟動掛鉤會保持啟用直到拔出電池，避免後續套用被忽略。
- **還原後讀回驗證**：每個還原的數值都會讀回確認，未相符的項目會留在備份檔中直到成功還原。舊版備份中位於 `0x10F870000`～`0x10F8B0000` 的紀錄仍可還原，但禁止新增寫入該區段。
- **寫入驗證**：每次寫入皆會讀回驗證，若不符將立即回報；程式碼與讀改寫（RMW）位址寫入前亦會先行讀取。
- 部分機制仍在完善中，透過 USB 套用修補前請先閱讀[已知問題](../README.md#已知問題)。
- **清楚的錯誤訊息**：例如直接顯示「韌體非 3.7」，而非僅顯示十六進位代碼。
- **介面不卡頓**：USB、磁碟與輔助工具皆在背景執行緒依序運作，並提供進度條、取消按鈕（SD 安裝）與底部狀態列。輔助程式設有逾時保護（啟動 45 秒、RIG 30 秒、編譯 180 秒），卡住的 USB 輔助工具會自動重啟。
- **完整日誌**：活動紀錄面板會保存操作歷程，並一併收錄於支援封包中。
- **安全退出**：Linux 使用 udisks、macOS 使用 `diskutil`、Windows 執行磁碟區卸載，更新完成即可安心拔卡。

## 響應式視窗排版

介面可自動縮放適應至最小 360 × 480 視窗（手機螢幕尺寸）：

- **寬版（640 px 以上）**：單行標題列、完整標籤、4 欄模組卡片、記憶卡日誌並排顯示。
- **窄版（小於 640 px）**：分頁移至第二行、相機狀態縮為圓點搭配提示、修補下拉選單移至說明下方、模組卡片與相機資訊改為 2 欄。
- **精簡版（小於 470 px）**：使用精簡標籤、單欄模組、全寬套用按鈕、記憶卡路徑僅於提示中顯示，設定視窗亦更緊湊。
- 按鈕與長文字皆會自動換行，底部狀態文字會自動截斷避免蓋到按鈕。
- 視窗高度不足時，「設定」視窗會固定底部的「完成」按鈕並捲動表單內容。
- Windows 與 macOS 拖曳縮放視窗時會即時重繪，不會出現畫面拉伸。

380、560、900 與 1600 px 寬度的畫面截圖位於 `docs/screenshots/`，`phone.png` 展示了 380 px 下的四個畫面。

## 自動更新

Studio 會在啟動時及每 6 小時向 GitHub 檢查新版本（可於設定關閉）：

- **Lightbulb OS**：自動下載最新版 `BULB.TXT`（若未手動指定檔案或自行編譯，即優先採用），但僅會在您點擊「安裝」或「更新」時才寫入 SD 卡。
- **Studio**：有新版本時頂部會顯示通知列。官方發行版可自動更新（Windows 與 Linux 直接替換執行檔，Android 會先詢問）；自行編譯版本僅開啟下載頁面。
- 所有下載檔案皆須通過 GitHub 提供的 SHA-256 校驗，不符則不做任何變更。
- Linux 使用 `curl` 或 `wget` 下載；macOS 目前尚未提供自動更新建置。

## Studio 與相機的通訊方式

以 `rig.py`、`b22_isp_pipeline_audit.py` 與 `s5ii_m5_fbscan.py` 為參考實作：

- **Lightbulb OS 指令直通 USB**：Studio 直接寫入位於 `0x1_C8C0F100` 的 `RIG!` 信箱並等待最多 5 秒回應，啟動模組、停止與結束皆不需依賴 Python。
- **支援兩種狀態頁格式**：自動識別現行格式（`0x4C424F01` 執行中、`…02` 正常結束、`…EE` 錯誤）與舊版 `LTRN` 格式，讀取心跳、運行時間、模組狀態、錯誤數與日誌結尾。
- **返回錄影模式**：送出指令 99（`QUIT`）搭配數值 1，保留修補並啟用 `AF-ON + DISP` 快捷重啟。
- **原生 USB（libusb，免 Python）**：`src/core/s5_protocol.cpp` 完整移植自 `s5ii_usb_check.py`、`s5ii_poke76.py` 與 `s5ii_m5_fbscan.py`，具備逾時重試、斷線即時中止與位址安全檢查；USB 層實作於 `src/platform/usb/usb_libusb.cpp`。
- **與 Python 工具逐位元組比對驗證**：`tests/data/s5_reference.json` 記錄了原始 Python 工具對模擬相機送出的每個封包，C++ 實作須送出完全一致的封包順序與內容。
- **Python 備援模式**：若原生 USB 遇到異常，可於設定勾選「改用 Python USB 輔助工具」，免重新編譯即可切換至 `helper/lb_usb_helper.py`。
- 若有設定 Lightbulb 專案資料夾，啟動 Lightbulb 與 ISP 檢測會呼叫 `rig.py` 與 `b22_isp_pipeline_audit.py`（執行期間自動釋放並於完成後重新開啟 USB）；未設定時則直接使用內建 C++ 實作。

### 各作業系統的 USB 權限設定

| 作業系統 | 必要設定 |
|---|---|
| Linux | 安裝 `libusb-1.0` 並套用下方 udev 規則檔（免 root）。 |
| macOS | `brew install libusb`，無須額外驅動程式。 |
| Windows | 使用 Zadig 為 `04DA:2370` 安裝一次 WinUSB 驅動程式（與 pyusb 相同）。 |
| Android | 無須設定，系統詢問 USB 權限時按下允許即可。 |

未安裝 libusb（或指定 `-DLB_NATIVE_USB=OFF`）時仍可建置，Studio 會自動改用 Python USB 輔助工具。

## 建置方式

### Linux（Wayland 或 X11）

```bash
# Fedora
sudo dnf install cmake ninja-build gcc-c++ SDL3-devel mesa-libGL-devel libusb1-devel
# Arch
sudo pacman -S cmake ninja sdl3 libusb
# Ubuntu 25.04+ / Debian trixie
sudo apt install cmake ninja-build g++ libsdl3-dev libgl-dev libusb-1.0-0-dev pkg-config
# 尚未收錄 SDL3 套件的舊系統可直接建置，CMake 會自動下載 SDL3 3.4.22
# （另需安裝：libwayland-dev libxkbcommon-dev wayland-protocols libegl-dev libdecor-0-dev）

cmake --preset release
cmake --build --preset release
./build/release/lightbulb-studio          # 加上 --demo 可啟用展示模式
ctest --preset debug                      # 需先執行：cmake --preset debug && cmake --build --preset debug
```

預設優先使用 Wayland，不支援時回退至 X11；若需強制使用 X11 可設定 `SDL_VIDEO_DRIVER=x11`。

若要連接實機，請安裝一次 udev 規則：

```bash
sudo cp packaging/linux/70-lumix-s5ii.rules /etc/udev/rules.d/
sudo udevadm control --reload   # 重新插拔相機
```

安裝至目前使用者目錄：`cmake --install build/release --prefix ~/.local`（同步安裝 USB 輔助工具與 `.desktop` 啟動檔）。

### Windows 10/11

`lightbulb-studio.exe` 為單一獨立執行檔，啟動後預設顯示繁體中文介面並自動載入 Windows 內建的微軟正黑體（`msjh.ttc` / `msjhbd.ttc`）。相機需使用 Zadig 為 `04DA:2370` 安裝一次 WinUSB 驅動程式。在 Linux 上使用 [llvm-mingw](https://github.com/mstorsjo/llvm-mingw/releases) 交叉編譯：

```bash
cmake -S . -B build/win -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/mingw.cmake -DLB_MINGW=/path/to/llvm-mingw
cmake --build build/win
```

已於 Wine 環境通過所有核心單元測試。

### macOS（Apple Silicon）

執行 `brew install cmake ninja sdl3 libusb pkg-config`，接著使用與 Linux 相同的 CMake 指令建置。平台層（`src/platform/macos`）已撰寫完成，尚未於實機建置測試。

### Android（9 以上）

產出 `dist/lightbulb-studio.apk`（arm64；其他架構可設定 `LB_ABIS`）。建置指令：`ANDROID_SDK=... ANDROID_NDK=... packaging/android/build.sh`，會以 `~/.local/share/lightbulb-studio/android-signing.keystore` 簽署（請妥善保留金鑰以便日後升級）。

- **SD 記憶卡**：Android 預設限制記憶卡根目錄存取，因此 Studio 會請求「所有檔案存取權」；若外接讀卡機仍未出現，可手動選取根目錄。
- **相機**：透過 USB-C 連接並允許權限，啟動 Lightbulb 與 ISP 檢測皆使用內建版本。

## 免 Python 啟動 Lightbulb

若已設定 Lightbulb 專案資料夾，將呼叫 `rig.py` 與檢測腳本；未設定（或於 Android 上）則由 `src/core/native_boot.cpp` 執行相同流程，並透過 `tests/data/boot_reference.json`（由 `tools/gen_boot_reference.py` 產生）驗證每個 USB 封包與腳本完全一致。載入程式複本位於 `assets/loader/`。

## 專案結構

```
src/core/        純 C++ 核心（無 UI、無作業系統呼叫），所有可測試邏輯皆位於此
  catalog        修補項目清單（由內建 JSON 載入）
  modes          額外錄影模式（源自 mode_lab.py）與互斥合併邏輯
  camera_modes   一次寫入錄影模式設定
  guardrails     允許寫入的記憶體位址白名單（與 kern_patches.c 同步）
  transport.h    Link 介面：記憶體讀寫、啟動、指令、檢測
  mock_transport 展示模式與測試用模擬相機
  s5_protocol    S5 II 工程模式 USB 協定
  native_usb_link 原生 USB 連線（預設）
  helper_transport 透過 helper/lb_usb_helper.py（備援）與 rig.py 連線
  camera         狀態查詢、套用、還原、日誌與返回錄影模式
  sd_card        記憶卡偵測、安全安裝與日誌讀取
  bulbcfg        讀取、合併與寫入 BULBCFG.TXT
  jobs           單一背景工作執行緒，結果回傳至 UI 執行緒
src/platform/    唯一包含作業系統相依程式碼的目錄（linux, macos, windows, android, posix, usb）
src/ui/          Dear ImGui 介面：暗色主題、元件、i18n 多語系與各分頁
helper/          選用的 Python USB 輔助工具（備援）
tools/gen_catalog.py       從舊版 Python bridge 產生修補清單與測試資料
tools/gen_s5_reference.py  產生逐位元組 USB 測試基準
tests/           核心單元測試
```

設定檔位於 `~/.config/lightbulb-studio/settings.json`（Windows 為 `%APPDATA%\lightbulb-studio\settings.json`）；原廠數值備份、匯出封包與展示用記憶卡位於資料目錄。首次連接相機時會自動匯入舊版的 `.live_usb_patch_backup.json`，確保還原功能相容舊版修補。

## 命令列參數

```
lightbulb-studio [--demo] [--tab sd|camera|patches|raw|diagnostics]
                 [--screenshot out.png --size 1180x860 --scale 1.0]   # 繪製單一畫面為 PNG 後結束
```

### 更新內建繁中字型

新增繁中介面用字後，使用 Python 的 `fonttools` 套件重新產生內建字型。以下命令從 Studio 目錄執行，來源需為靜態 Noto Sans CJK TC 字型：

```bash
python3 tools/gen_cjk_font.py /usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc --face 3
```

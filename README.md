# Lightbulb

Lightbulb 是 **Panasonic Lumix S5 II（DC-S5M2，韌體 3.7）** 的開源錄影擴充與研究專案。**Lightbulb OS 1.8** 可將 12 位元無損 RAW 影片直接錄到 SD 卡，並提供全感光元件錄影模式、較高位元率及降噪與銳化設定。**Lightbulb Studio 2.5.0** 可播放 RAW 影片、調色及匯出 CinemaDNG，並支援繁體中文介面。

<a href="https://liberapay.com/lored/donate"><img alt="使用 Liberapay 贊助" src="https://liberapay.com/assets/widgets/donate.svg" height="24"></a>
<a href="https://liberapay.com/lored/"><img alt="Liberapay 贊助者" src="https://img.shields.io/liberapay/patrons/lored.svg?logo=liberapay" height="24"></a>

**安裝指南、使用說明與已知狀況：[loredcast.github.io/lightbulb](https://loredcast.github.io/lightbulb/)**（原始碼位於 [`site/`](site/)）。

![Lightbulb Studio](studio/docs/screenshots/patches.png)

| 元件 | 說明 |
|---|---|
| [Lightbulb OS](s5ii_os/) | 執行於相機端的小型程式：修補項目、設定、測試工具與 Doom |
| [Lightbulb Studio](studio/) | 支援 Linux、Windows（預設繁體中文介面）與 Android 的應用程式，負責安裝、啟動與控制 |
| [Research](research/) | 針對相機的研究紀錄，包含失敗的測試案例 |
| [Tools](tools/) | 透過 USB 與相機通訊的 Python 腳本 |

> [!WARNING]
> 實驗性專案。僅適用於韌體 3.7：其他任何韌體版本與機型的記憶體位址皆不相同。
> 所有變更在拔出電池 5 秒後應會自動清除，僅關閉電源開關並不足以清除。
> 程式當機可能會導致錄影檔案損毀，請參閱[故障排除與復原說明](s5ii_os/docs/status/RECOVERY.md)。

> [!CAUTION]
> 這些功能皆運作於 RAM 中，理論上拔出電池即可完全復原；然而作者無法百分之百保證永遠不會對任何裝置造成任何損害。若您對此感到不安、不了解其運作原理，或您的工作高度依賴這台相機，請等待更多測試結果，或避免對您昂貴的相機進行實驗性修改！

## 目前可用功能

| 功能 | 狀態 |
|---|---|
| 在相機上執行自訂程式碼（直到拔出電池為止） | 可用 |
| 選單、按鍵、音效、SD 記憶卡存取與 Doom | 可用 |
| 400+ Mbps All-Intra 錄影 | 已實測 C4K 29.97p |
| 關閉機內降噪與銳化 | 大致可用，但需以高流量錄影才能明顯看出差異 |
| 全感光元件錄影：3K Open Gate 60p、2K Open Gate 120p 等 | 可用（[清單](#額外錄影模式)）。已校正即時預覽與錄製檔案的長寬比 |
| 更多 All-Intra 解析度、更高位元率、解除 5.9K/6K 錄影時間限制 | 尚未完整測試（[清單](#所有修補項目)） |
| 相機內錄 RAW 影片 | 已可將 12 位元無損 RAW 錄至 SD 卡。3K CinemaScope 23.98p 已實測。詳見 [RAW 影片](#raw-影片)。 |
| 拔出電池後依然保留安裝狀態 | 規劃中 |

更多細節請參閱[研究筆記](research/README.md)。

## 功能特色

Lightbulb OS（相機端）：
- 疊加於即時預覽之上的選單，支援主題、半透明背景與一鍵隱藏
- 修補項目、錄影模式與設定可儲存於 SD 卡並在啟動時自動載入
- 未經完整實測的項目集中於「實驗性」分頁
- 即時檢視感光元件模式與影像處理狀態
- 暫存器、時序與記憶體檢測工具
- 揚聲器音效、完整按鍵支援與 Doom
- 內錄 S5RAW 2，支援音訊、時間碼、直方圖、構圖線與 SD 卡速度測試

Lightbulb Studio（Linux、Windows、Android）：
- 將 Lightbulb 安裝至 SD 記憶卡並逐位元組驗證
- 透過 USB 啟動 Lightbulb，並即時切換各項修補
- 透過 USB 直接套用額外錄影模式，或儲存至記憶卡
- 一鍵關閉所有機內降噪與銳化
- 播放 RAW 片段與音訊、調整曝光與白平衡，並批次匯出供 DaVinci Resolve 使用的 CinemaDNG
- 自動從 GitHub 下載新版 Lightbulb OS 並檢查程式更新
- 將所有修補還原為原廠值，且每次寫入皆會讀回驗證
- 顯示各步驟進度與完整活動日誌
- 支援免接相機的「展示模式」
- 支援繁體中文與英文介面即時切換（Windows 預設繁體中文並自動載入微軟正黑體）

## RAW 影片

![相機 RAW 即時預覽](s5ii_os/docs/screenshots/raw_live.jpg)

在相機的 RAW 錄影頁面，片段會以 S5RAW 2 格式儲存為 `DATA/RAWnnn.BIN`，並附上 `.TXT` 報告與 `.LOG` 日誌。Studio 可播放含音訊的片段，並匯出無損 LJ92 或未壓縮 CinemaDNG。早期 S5RV 格式的片段也可播放和匯出。詳見 [S5RAW 2 格式規格](s5ii_os/docs/raw/S5RAW2_SPECS.md)。

| 編解碼 | 行為 |
|---|---|
| 12 位元無損 AUTO（預設） | 優先無損寫入。SD 卡跟不上時改用 HQ，並在報告中記錄數量。 |
| 12 位元無損 | 每格保留完整資料。SD 卡跟不上時會掉格。 |
| AUTO HQ、AUTO STD | 依寫入速度調整壓縮程度。 |
| HQ、STD、CMP、V30 | 固定壓縮等級。 |

- **3K 2.39:1（2984×1248）**於相機 24p 設定下可穩定錄製 23.98p。30p 可能掉格。
- **完整 3:2 Open Gate（2984×1992）**約 15～22 fps，視 SD 卡寫入速度而定。
- 每張卡可先執行 SD 卡速度測試，確認能持續寫入的編解碼等級。
- 紅色 REC 鍵用於開始或停止錄影。若按鍵無法辨識，可在「設定 → 錄影按鍵」學習。

![Studio RAW 分頁](studio/docs/screenshots/raw.png)

## 所有修補項目

可在相機上或 Studio 中選取，第一個選項一律為原廠預設值。
「已驗證」代表已在實機測試過；其餘項目則位於相機與 Studio 的「實驗性」分頁。

### 降噪與銳化
在 Studio 中點擊一鍵按鈕，或在相機上選擇 *Master Preset*，即可一次關閉下列所有處理。

| 修補項目 | 原廠以外的選項 | 狀態 |
|---|---|---|
| 時間軸降噪 Alpha（3DNR Alpha） | 僅使用當前影格（0% 拖影） | 已驗證 |
| 亮度降噪（R2Y Luma NR） | 關閉 | 已驗證 |
| 邊緣平滑（EdgeNR） | 關閉 | 已驗證 |
| 色度降噪（即時 + 離線） | 關閉 | 已驗證 |
| 銳化（高 / 中 / 低頻） | 全部關閉 | 已驗證（B25 初始化路徑部分尚未實測） |
| 空間降噪（Spatial NR） | 關閉 | 未實測 |
| 暗部與亮部色彩抑制 | 關閉 | 未實測 |
| 柔膚濾鏡與 R2Y 色彩降噪 | 關閉 | 未實測 |
| 邊緣點狀雜訊濾波與參考色邊緣微調 | 關閉 | 未實測 |
| 時間軸降噪權重（程式碼修補） | 任何降噪設定下皆為最大權重 | 未實測 |

上述項目皆僅修改位於 RAM 中的相機程式指令，不會寫入相機會儲存至快閃記憶體的設定複本（[B24](research/RESEARCH_LOG_B24.md)、[B25](research/RESEARCH_LOG_B25.md)）。

### 解析度、位元率與錄影時長（尚未完整測試）
| 修補項目 | 原廠預設 | 可選項目 |
|---|---|---|
| 6K CinemaScope（取代 5.9K） | 5888×3312 | 5952×2512 (2.37:1)，或搭配快速讀出 |
| CinemaScope 4K 48/60p（全寬讀出） | APS-C 4K | 4096×1728、3840×1600 |
| Open Gate 解析度 (3:2) | 5952×3968 | 5376×3584、4608×3072、4224×2816、2880×1920 |
| 額外 MOV 選單模式 | 無 | True 24p、48p、3.3K 60p 與 Full HD 120p；或 4K 120p |
| 6K Open Gate 位元率 | 200 Mbps | 300、150、100 |
| 3.84K Open Gate 位元率 | 50 Mbps | 200、150、100 |
| 5.9K 與 6K CinemaScope 位元率 | 200 Mbps | 300、100 |
| 6K 17:9 位元率 | 200 Mbps | 300、100 |
| 4K 與 C4K 位元率（24 至 30p） | 150 Mbps | 200、300 |
| 4K 與 C4K 位元率（48 至 60p） | 200 Mbps | 300 |
| 所有 300 Mbps 模式 | 300 Mbps | 400（需使用 V90 記憶卡或 USB 外接硬碟） |
| 5.9K 與 6K 錄影時間限制（25/30p） | 30 分鐘 | 無限制（機身可能會較熱） |
| 感光元件實驗室：取代全片幅 6K 讀出 | 6064×4040 | 2.57:1 6K、4.52:1 6K、3:2 3K、2.63:1 120p、3.18:1 3K、3:2 APS-C 4.1K、3:1 條狀 |

## 額外錄影模式

可於 Studio、相機端，或使用 `s5ii_os/tools/mode_lab.py` 開啟。
模式可同時疊加：每開啟一項即會加入 MOV 錄影品質清單。部分模式因共用相同相機設定而無法同時開啟（例如 6K XPan 50/60p 與 3K Open Gate 50/60p），在 Studio 或 Lightbulb OS 中開啟其中一項時會自動關閉另一項。以下三項錄影修補亦同：CinemaScope 4K 48/60p (2.37:1) 與 3K Open Gate 48p/50/60p 及 6K XPan 50/60p 互斥；6K CinemaScope 與 6K XPan 24p 互斥；Open Gate 解析度與 3K Open Gate 24p 互斥。影像處理修補（降噪與銳化）則可與所有模式同時使用。

### 全感光元件模式
10-bit H.265 4:2:0。在這些模式下即時預覽畫面可能會被拉伸，但實際錄製的影片檔案比例正常。

| 模式 | 解析度與幀率 | 狀態 |
|---|---|---|
| 全高度 4:3 | 2560×1920，48/50p | 48p 可錄影，但畫面中央仍有 8 像素寬的條紋 |
| 6K XPan | 3840×1600，50/60p | 60p 錄製數秒後相機會要求重開機；50p 尚未實測 |
| 3K Open Gate | 2880×1920，50/60p | 已於 60p 實測 |
| 3K Open Gate | 2880×1920，48p | 已實測 |
| 全片幅 12-bit 4K | 3840×2160，48p | 已實測 |
| 2K Open Gate | 1920×1280，100/120p | 已於 120p 實測 |
| 6K XPan | 3840×1600 與 4096×1728，48p | 未實測 |
| 6K XPan | 5952×2304，24p | 未實測 |
| 3K Open Gate | 2880×1920，24p | 未實測 |
| 3K CinemaScope | 2880×1152，100/120p | 119.88p 已實測，約 150 Mbps。 |
| 3K CinemaScope（三條編碼管線） | 2880×1152，100/120p | 119.88p 已實測，約 150 Mbps。 |
| 3K UltraScope | 2880×960，100/120p | 未實測 |
| 2K Open Gate | 1920×1280，50/60p | 未實測 |
| 2K Open Gate | 1920×1280，50/60p | 未實測 |
| XPan 感光元件基準 | 4K，48p | 未實測（對照比較用） |

在電腦上播放 100/120p 影片時，請啟用硬體解碼。僅使用軟體解碼時，播放器可能跟不上並出現殘影。

### All-Intra（尚未完整測試）
10-bit H.264 4:2:2，每一影格皆獨立完整壓縮儲存。

| 解析度 | 幀率 | Mbps |
|---|---|---|
| Full HD | 23.98 至 59.94p | 200 |
| Full HD | 100、119.88p | 400 |
| 4K、C4K、3.3K 4:3 | 23.98 至 29.97p | 400 |
| 4K、C4K | 47.95 至 59.94p | 600 或 800 |
| 3.3K 4:3 | 47.95 至 50p | 600 或 800 |

600 Mbps 以上需使用 V90 記憶卡；超過 720 Mbps 已高於 V90 記憶卡的保證寫入速度。
更多細節請參閱[研究日誌 B23](research/RESEARCH_LOG_B23.md)。

## 已知問題

| 問題 | 可能發生的狀況 |
|---|---|
| 套用修補緩慢或卡住 | USB 連線容易逾時，透過 Studio 套用修補速度仍較慢，直接在相機端套用較快 |
| 還原前未再次驗證舊備份 | 錯誤的舊數值可能被寫入固定設定中 |
| Lightbulb OS 執行中進行還原不會刷新處理器快取 | 舊程式碼可能仍會繼續執行，但備份已被刪除 |
| `b19_tdnr_scale_test.py` 與 `b20_tdnr_floor_probe.py` 仍會寫入固定設定 | 請勿加上 `--execute` 執行它們 |
| 相機端程式接受大範圍位址，遇到錯誤位址會中途停止 | 可能只有部分變更生效，其餘未套用 |
| USB 間隔僅 1 至 2 ms（8 ms 搭配重試較穩定） | 較容易發生逾時 |
| 還原時會靜默略過被封鎖的數值 | 部分數值可能維持修改狀態 |

重新插拔相機 USB 連線可解決多數逾時問題。

## 快速上手

沒有相機時：開啟 Lightbulb Studio，在「設定」中開啟「展示模式」，即可使用模擬相機與 SD 卡試用所有功能。

使用實機時：
1. 從 Releases 頁面（或 GitHub Actions 成品）下載 Lightbulb Studio。
2. Studio 會自動下載 Lightbulb OS，請將其安裝到 SD 記憶卡。
3. 將記憶卡插回相機，並以工程模式開機（開機時同時按住 **播放鍵 + AF-ON**，待相機畫面訊息消失，詳見[開機與工程模式研究](docs/S5II_BOOT_AND_SERVICE_STUDY.md)）。接上 USB 線後點擊 **啟動 Lightbulb**。

在 Windows 上使用需為相機安裝 WinUSB 驅動程式；在 Linux 上則需安裝 udev 規則檔。詳見 [Studio 說明文件](studio/README.md#各作業系統的-usb-權限設定)。

## 從原始碼建置

```bash
scripts/get_freedoom.sh        # 下載免費遊戲資料供測試使用
make -C s5ii_os all            # 建置 s5ii_os/build/BULB.TXT 並執行安全檢查

cd studio && cmake --preset release && cmake --build --preset release
```

每次推送至 `main` 或建立 Pull Request 時，GitHub Actions 都會自動建置並測試所有平台。詳見 [CONTRIBUTING.md](CONTRIBUTING.md)。

## 本儲存庫未包含的內容

Panasonic 原廠韌體、完整記憶體傾印、反組譯清單、選單檔案與實拍錄影檔——這些檔案受版權保護、體積過大或屬私人資料。
部分早期筆記可能會提及這些檔案，某些研究腳本亦需使用從您自己相機傾印出的資料。

## 贊助支持

Lightbulb 為免費開源專案。若對您有所幫助，歡迎透過 [Liberapay](https://liberapay.com/lored/donate) 支持原作者。

## 授權條款

採用 [GPL-2.0-or-later](LICENSE) 授權（因 Lightbulb OS 包含 Doom）。第三方元件授權請見 [THIRD_PARTY.md](THIRD_PARTY.md)。
本專案與 Panasonic 無任何關聯，僅供研究用途。

#include "ui/i18n.h"

#include <atomic>
#include <unordered_map>
#include <vector>

namespace lb::ui {

namespace {

#ifdef _WIN32
std::atomic<Lang> g_lang{Lang::ZhTw};
#else
std::atomic<Lang> g_lang{Lang::En};
#endif

struct PatchZh {
  const char* name;
  const char* desc;
  std::vector<const char*> choices;
};

struct ModeZh {
  const char* name;
  const char* desc;
  const char* stock_impact;
};

const std::unordered_map<std::string, PatchZh>& patch_zh_table() {
  static const std::unordered_map<std::string, PatchZh> kTable = {
      {"tdnr_alpha",
       {"3DNR 時間軸降噪 Alpha 100% 即時停用 (軟體)",
        "IM_3DNR_Set_Alpha -> ALPHASEL=1、VAL=0xFFFFFF（真正 0% 拖影）",
        {"原廠預設 (自動)", "真正 0% 降噪 (0xFFFFFF)"}}},
      {"r2y_ynr",
       {"R2Y 亮度降噪 (軟體旁路)",
        "軟體旁路：IM_R2Y_Ctrl_Ynr -> YNREN=0（PCLK 安全，零 MMIO）",
        {"原廠預設 (啟用)", "已停用 (軟體關閉)"}}},
      {"r2y_edgenr_cnr",
       {"R2Y 邊緣降噪 (軟體旁路)",
        "軟體旁路：IM_R2Y_Ctrl_EdgeNR -> EDGENREN=0（PCLK 安全）",
        {"原廠預設 (啟用)", "已停用 (軟體關閉)"}}},
      {"cnr_otf_c",
       {"色度降噪 (即時 + 離線)",
        "關閉 IM_CNR_OTF_Ctrl_C 與 IM_CNR_OFL_Ctrl_C 色度降噪",
        {"原廠預設 (啟用)", "已停用 (軟體關閉)"}}},
      {"tdnr_spnr",
       {"空間降噪 (Spatial NR)",
        "關閉 3DNR 區塊內的第二組空間雜訊濾波器（雙單元皆關）",
        {"原廠預設 (啟用)", "已停用 (軟體關閉)"}}},
      {"r2y_csy",
       {"色彩抑制 (Color Suppression)",
        "原廠會在暗部與亮部淡化色彩；關閉後可保留原始色彩",
        {"原廠預設 (啟用)", "已停用 (軟體關閉)"}}},
      {"r2y_lpf",
       {"柔膚濾鏡 + 色彩降噪",
        "在所有設定下停用柔膚濾鏡與 R2Y 色彩降噪",
        {"原廠預設 (自動)", "已停用 (軟體關閉)"}}},
      {"tdnr_wght_max",
       {"3DNR 最大權重 (程式碼)",
        "在任何降噪設定下將時間軸混合降至最低（程式碼修補，非 eep_fix）",
        {"原廠預設 (依 NR 設定)", "最大權重 (0x7FF)"}}},
      {"r2y_edge",
       {"R2Y 銳化 高/中/低頻 (軟體)",
        "軟體旁路：於 IM_R2Y 內部停用高/中/低頻邊緣銳化（零 MMIO）",
        {"原廠預設 (啟用)", "三段全關 (軟體)"}}},
      {"r2y_edge_detail",
       {"邊緣點狀雜訊 + 參考色邊緣微調",
        "關閉邊緣點狀雜訊濾波器與色彩參考邊緣調整",
        {"原廠預設 (啟用)", "已停用 (軟體關閉)"}}},
      {"rec_cs6k",
       {"6K CinemaScope (取代 5.9K)",
        "將 5.9K 取代為 5952x2512 2.37:1 CS6K（可選 15ms 0x0B 快速讀出 + 選單標籤）",
        {"原廠預設 (5.9K 16:9)", "CS6K 5952x2512 (2.37:1)", "CS6K 15ms 快速讀出 (0x0B)"}}},
      {"rec_cs4k_60p",
       {"CinemaScope 4K 48/60p",
        "全寬 6064x2360 (0x0B) 48/60p：CS4K 4096x1728 或 UHD 3840x1600",
        {"原廠預設 (APS-C 4K60)", "CS4K 4096x1728 (全片幅)", "UHD 3840x1600 (全片幅)"}}},
      {"rec_og_size",
       {"Open Gate 解析度 (3:2)",
        "超採樣 3:2 Open Gate（同步修改 DESC + TILE + MOVZ + 選單標籤）",
        {"原廠預設 (6K 5952x3968)", "5.4K (5376x3584)", "4.6K (4608x3072)", "4.2K (4224x2816)",
         "2.88K (2880x1920)"}}},
      {"rec_extra_menu",
       {"額外 MOV 選單模式",
        "在 NTSC MOV 選單中加入 True 24p/48p/3.3K60/FHD120 或 4K120（實驗性）",
        {"原廠預設 (NTSC MOV)", "+24p/48p/3.3K60/120p", "+4K120/C4K120 (實驗性)"}}},
      {"rec_6k_og_br",
       {"6K Open Gate 位元率",
        "5952x3968 3:2（全幀率）：300M 高畫質、150M 均衡或 100M 輕量 + 選單同步",
        {"原廠預設 (200M)", "300M 高畫質 (+50%)", "150M 均衡 (-25%)", "100M 輕量 (-50%)"}}},
      {"rec_384k_og_br",
       {"3.84K Open Gate 200M",
        "將 MP4 Lite 3840x2560 3:2 從 50M 提升至最高 200M 高畫質（4 倍）+ 選單同步",
        {"原廠預設 (50M Lite)", "200M 高畫質 (4.0x)", "150M 中等 (3.0x)", "100M 省空間 (2.0x)"}}},
      {"rec_59k_br",
       {"5.9K / CS6K 位元率",
        "5.9K 與 CS6K (24-30p)：300M 高畫質 (+50%) 或 100M 輕量 + 選單同步",
        {"原廠預設 (200M)", "300M 高畫質 (+50%)", "100M 輕量 (-50%)"}}},
      {"rec_6k_dci_br",
       {"6K 17:9 DCI 位元率",
        "5952x3136 17:9 DCI (24-30p)：300M 高畫質 (+50%) 或 100M 輕量 + 選單同步",
        {"原廠預設 (200M)", "300M 高畫質 (+50%)", "100M 輕量 (-50%)"}}},
      {"rec_4k24_br",
       {"4K / C4K 24-30p 位元率",
        "將 4K 與 C4K 10-bit 4:2:2 24-30p 由 150M 提升至 200M / 300M + 選單同步",
        {"原廠預設 (150M)", "200M 高畫質 (+33%)", "300M 最高 (2.0x)"}}},
      {"rec_4k60_br",
       {"4K / C4K 48-60p 位元率",
        "將 4K 與 C4K 48/50/60p LongGOP 由 200M 提升至 300M (+50%) + 選單同步",
        {"原廠預設 (200M)", "300M 高畫質 (+50%)"}}},
      {"rec_300m_turbo",
       {"300M -> 400M 極速上限",
        "將所有 300M 模式升級為 400 Mbps（需 V90 SD 卡或 USB-SSD）+ 選單同步",
        {"原廠預設 (300M 上限)", "400M 極速 (V90/SSD)"}}},
      {"rec_time_limit",
       {"5.9K / 6K 錄影時間限制",
        "原廠 5.9K 與 6K 在 25/30p 下滿 30 分鐘會自動停止錄影；解除後機身可能較熱",
        {"原廠預設 (30 分鐘)", "解除限制 (同 4K)"}}},
      {"rec_sensor_lab",
       {"IMX410 感光元件實驗室",
        "將全片幅 6K 讀出 (0x01/0A) 切換為高速或超寬畫幅的 IMX410 讀出模式",
        {"原廠預設 (6064x4040)", "2.57:1 6K 寬銀幕 15ms", "4.52:1 6K 全景 8ms",
         "3:2 高速 3K OG 10ms", "2.63:1 120p 寬銀幕 5ms", "3.18:1 超寬 3K 4ms",
         "3:2 APS-C 4.1K OG", "3:1 條狀 2020x672"}}},
  };
  return kTable;
}

const std::unordered_map<std::string, ModeZh>& mode_zh_table() {
  static const std::unordered_map<std::string, ModeZh> kTable = {
      {"6k_xpan240_48p",
       {"6K XPan 2.40:1 裁切，48p",
        "已於 48p 實測 3840×1600 與 4096×1728。錄製畫面的比例為 2.40:1，使用約 93% 的感光元件寬度。",
        "啟用時可能影響原本的 4K／C4K 錄影。MOV 選單會以此模式取代共用項目的 4:2:2 項目，該項目曾錄得綠色畫面。"}},
      {"6k_xpan83_48p",
       {"全寬 6K XPan 8:3，48p",
        "已於 48p 實測 3840×1440 與 4096×1536。使用感光元件的完整寬度，錄製比例為 8:3。",
        "啟用時可能影響原本的 4K／C4K 錄影。MOV 選單會以此模式取代共用項目的 4:2:2 項目，該項目曾錄得綠色畫面。"}},
      {"6k_xpan240_60p",
       {"6K XPan 2.40:1 裁切，50/60p",
        "以約 93% 的感光元件寬度錄製 3840×1600。50/60p 尚未實測。舊版 59.94p 模式曾在數秒後停止，建議先試 50p。",
        "啟用時可能影響原本的 4K 錄影。MOV 選單會以此模式取代共用項目的 4:2:2 項目，該項目曾錄得綠色畫面。"}},
      {"6k_xpan83_60p",
       {"全寬 6K XPan 8:3，50/60p",
        "以感光元件的完整寬度錄製 3840×1440。50/60p 尚未實測。舊版 59.94p 模式曾在數秒後停止，建議先試 50p。",
        "啟用時可能影響原本的 4K 錄影。MOV 選單會以此模式取代共用項目的 4:2:2 項目，該項目曾錄得綠色畫面。"}},
      {"3k_scope_hfr_3p",
       {"3K CinemaScope 三條編碼管線，100/120p",
        "119.88p 已實測，可錄製完整 2880×1152，約 150 Mbps。與原廠 4K 60p 一樣使用三條編碼管線。電腦播放需啟用硬體解碼。100p 尚未實測。",
        "啟用時可能影響原本的 Full HD 錄影。MOV 選單會以此模式取代共用項目的 4:2:2 項目，該項目曾錄得綠色畫面。"}},
      {"full_height_48p",
       {"全高度 4:3",
        "已於 48p 實測：完整感光元件高度 4:3。畫面中央仍有 8 像素寬的條紋（x=1280 至 1287），會重複右側 32 像素處的影像，右半部並向右偏移 8 像素。",
        "與 3.3K 共用尺寸代碼：開啟此模式時，原本的 3.3K 4:3 錄影可能會失敗。"}},
      {"3k_og_60p",
       {"3K Open Gate，50/60p",
        "已於 59.94p 實測：使用完整感光元件的 3:2 畫面，已校正即時預覽與錄製檔案的長寬比。",
        "與 4K 共用尺寸代碼：開啟此模式時，原本的 4K 錄影可能會失敗。"}},
      {"3k_og_48p",
       {"3K Open Gate，48p",
        "已於 48p 實測：使用完整感光元件的 3:2 畫面，已校正即時預覽與錄製檔案的長寬比。",
        "與 4K 共用尺寸代碼：開啟此模式時，原本的 4K 錄影可能會失敗。"}},
      {"ff_12bit_48p",
       {"全片幅 4K，48p (12-bit 感光元件)",
        "已於 48p 實測（H.265 4:2:0）。",
        ""}},
      {"2k_og_120p",
       {"2K Open Gate，100/120p",
        "已於 119.88p 實測。已校正即時預覽與錄製檔案的長寬比。100p 已補齊感光元件時序但尚未實測。",
        "與 Full HD 共用尺寸代碼：開啟此模式時，原本的 Full HD 錄影可能會失敗。"}},
      {"sensor_xpan_48p",
       {"XPan 感光元件基準測試，48p",
        "僅更改感光元件讀出模式，供對照比較用。",
        ""}},
      {"6k_xpan_24p",
       {"6K XPan，24p",
        "原本缺少的 24p 感光元件時序現已補上。",
        "與 5.9K 共用尺寸代碼：開啟此模式時，原本的 5.9K 錄影可能會失敗。"}},
      {"3k_og_24p",
       {"3K Open Gate，24p",
        "原本缺少的 24p 感光元件時序現已補上。",
        "與 6K Open Gate 共用尺寸代碼：開啟此模式時，原本的 6K Open Gate 錄影可能會失敗。"}},
      {"3k_scope_hfr",
       {"3K CinemaScope，100/120p",
        "119.88p 已實測，錄製完整 2880×1152，約 150 Mbps。相機端可順暢播放。電腦播放需啟用硬體解碼。100p 尚未實測。",
        "與 Full HD 共用尺寸代碼：開啟此模式時，原本的 Full HD 錄影可能會失敗。"}},
      {"3k_ultra_hfr",
       {"3K UltraScope，100/120p",
        "與 3K CinemaScope 採用相同修正，尚未實測。",
        "與 Full HD 共用尺寸代碼：開啟此模式時，原本的 Full HD 錄影可能會失敗。"}},
      {"2k_og_60p",
       {"2K Open Gate，50/60p",
        "",
        "與 Full HD 共用尺寸代碼：開啟此模式時，原本的 Full HD 錄影可能會失敗。"}},
      {"alli_fhd_200",
       {"All-Intra Full HD，200 Mbps", "", ""}},
      {"alli_fhd_hfr",
       {"All-Intra Full HD 100/120p，400 Mbps",
        "使用原廠 Full HD 100/120p 感光元件模式。",
        ""}},
      {"alli_4k_400",
       {"All-Intra 4K，400 Mbps", "", ""}},
      {"alli_c4k_400",
       {"All-Intra C4K，400 Mbps",
        "早期曾以另一種方式成功錄製過一次 29.97p。",
        ""}},
      {"alli_33k_400",
       {"All-Intra 3.3K 4:3，400 Mbps", "", ""}},
      {"alli_4k_600",
       {"All-Intra 4K 48-60p，600 Mbps",
        "約 75 MB/s：需要 V90 記憶卡。",
        ""}},
      {"alli_c4k_600",
       {"All-Intra C4K 48-60p，600 Mbps",
        "約 75 MB/s：需要 V90 記憶卡。",
        ""}},
      {"alli_33k_600",
       {"All-Intra 3.3K 4:3 48/50p，600 Mbps",
        "約 75 MB/s：需要 V90 記憶卡。",
        ""}},
      {"alli_800",
       {"All-Intra 4K / C4K / 3.3K 48-60p，800 Mbps",
        "約 100 MB/s，已超出 V90 保證寫入速度。已提高相機的 800 Mbps 檢查上限。",
        ""}},
      {"prores_fhd",
       {"ProRes 422 與 422 HQ，Full HD",
        "早期曾以另一種方式測試錄製過 29.97p。",
        ""}},
      {"prores_c4k",
       {"ProRes 422，C4K",
        "65 至 81 MB/s：需要 V90 記憶卡。已提高相機對 ProRes 的解析度檢查上限。",
        ""}},
      {"prores_33k",
       {"ProRes 422，3.3K 4:3",
        "61 至 76 MB/s：需要 V90 記憶卡。已提高相機對 ProRes 的解析度檢查上限。",
        ""}},
      {"prores_33k_hq",
       {"ProRes 422 HQ，3.3K 4:3，24p",
        "約 91 MB/s，接近 V90 極限。已提高相機對 ProRes 的解析度檢查上限。",
        ""}},
      {"prores_c4k_hq",
       {"ProRes 422 HQ，C4K，24p",
        "約 97 MB/s，已超出 V90 保證寫入速度。已提高相機對 ProRes 的解析度檢查上限。",
        ""}},
      {"prores_max",
       {"ProRes 422 HQ，超過 800 Mbps",
        "101 至 122 MB/s，對一般 SD 卡可能過快。已提高相機對 ProRes 的解析度檢查上限。",
        ""}},
  };
  return kTable;
}

}  // namespace

Lang current_lang() { return g_lang.load(std::memory_order_relaxed); }
void set_lang(Lang l) { g_lang.store(l, std::memory_order_relaxed); }
bool is_zh() { return current_lang() == Lang::ZhTw; }

Lang lang_from_code(const std::string& code) {
  if (code == "zh-TW" || code == "zh_TW" || code == "zh" || code == "zh-Hant") return Lang::ZhTw;
  return Lang::En;
}

const char* lang_code(Lang l) { return l == Lang::ZhTw ? "zh-TW" : "en"; }

const char* tr_patch_group(const std::string& g) {
  if (g == "NR OFF") return tr("NOISE REDUCTION", "降噪設定");
  if (g == "SHARP OFF") return tr("SHARPENING", "銳化設定");
  if (g == "REC MODES") return tr("SIZES AND BITRATES", "解析度與位元率");
  if (g == "SENSOR LAB") return tr("SENSOR LAB", "感光元件實驗室");
  return g.c_str();
}

std::string tr_patch_name(const std::string& id, const std::string& fallback) {
  if (!is_zh()) return fallback;
  auto& t = patch_zh_table();
  auto it = t.find(id);
  return (it != t.end() && it->second.name && it->second.name[0]) ? std::string(it->second.name) : fallback;
}

std::string tr_patch_desc(const std::string& id, const std::string& fallback) {
  if (!is_zh()) return fallback;
  auto& t = patch_zh_table();
  auto it = t.find(id);
  return (it != t.end() && it->second.desc && it->second.desc[0]) ? std::string(it->second.desc) : fallback;
}

std::string tr_patch_choice(const std::string& id, int choice_idx, const std::string& fallback) {
  if (!is_zh() || choice_idx < 0) return fallback;
  auto& t = patch_zh_table();
  auto it = t.find(id);
  if (it != t.end() && size_t(choice_idx) < it->second.choices.size() && it->second.choices[choice_idx])
    return it->second.choices[choice_idx];
  return fallback;
}

const char* tr_mode_group(const std::string& g) {
  if (g == "RECORDING MODES") return tr("RECORDING MODES", "錄影模式");
  if (g == "ALL-INTRA") return tr("ALL-INTRA", "ALL-INTRA 幀內編碼");
  if (g == "PRORES") return tr("PRORES", "PRORES");
  return g.c_str();
}

std::string tr_mode_name(const std::string& id, const std::string& fallback) {
  if (!is_zh()) return fallback;
  auto& t = mode_zh_table();
  auto it = t.find(id);
  return (it != t.end() && it->second.name && it->second.name[0]) ? std::string(it->second.name) : fallback;
}

std::string tr_mode_desc(const std::string& id, const std::string& fallback) {
  if (!is_zh() || fallback.empty()) return fallback;
  auto& t = mode_zh_table();
  auto it = t.find(id);
  return (it != t.end() && it->second.desc && it->second.desc[0]) ? std::string(it->second.desc) : fallback;
}

std::string tr_mode_impact(const std::string& id, const std::string& fallback) {
  if (!is_zh() || fallback.empty()) return fallback;
  auto& t = mode_zh_table();
  auto it = t.find(id);
  return (it != t.end() && it->second.stock_impact && it->second.stock_impact[0]) ? std::string(it->second.stock_impact) : fallback;
}

}  // namespace lb::ui

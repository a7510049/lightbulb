#include "core/mock_transport.h"

#include <cstring>

#include "core/camera_consts.h"
#include "core/guardrails.h"
#include "core/modes.h"

namespace lb {

using namespace fw;

constexpr uint32_t HEVC_BR_50M = 0x1DC227F8, HEVC_BR_150M = 0x1DC22718, HEVC_BR_200M = 0x1DC22768;

const char* rig_action_name(RigAction a) {
  switch (a) {
    case RigAction::Quit: return "quit";
    case RigAction::Audit: return "audit";
    case RigAction::LaunchPatches: return "launch-patches";
    case RigAction::LaunchWorkbench: return "launch-workbench";
    case RigAction::LaunchDoom: return "launch-doom";
    case RigAction::LaunchSettings: return "launch-settings";
    case RigAction::StopModule: return "stop-mod";
  }
  return "?";
}

Result<uint16_t> Link::read16(uint64_t va) {
  auto w = read32(va & ~3ull);
  if (!w) return err(w.error());
  return uint16_t((*w >> ((va & 2) ? 16 : 0)) & 0xFFFF);
}

Status Link::write16(uint64_t va, uint16_t val) {
  uint64_t aligned = va & ~3ull;
  auto cur = read32(aligned);
  if (!cur) return err(cur.error());
  uint32_t nxt = (va & 2) ? ((*cur & 0x0000FFFFu) | (uint32_t(val) << 16)) : ((*cur & 0xFFFF0000u) | val);
  return write32(aligned, nxt);
}

Status Link::write_block(uint64_t va, const std::vector<uint8_t>& d, const ByteProgress& progress) {
  for (size_t i = 0; i + 4 <= d.size(); i += 4) {
    LB_TRY(write32(va + i, uint32_t(d[i]) | uint32_t(d[i + 1]) << 8 | uint32_t(d[i + 2]) << 16 | uint32_t(d[i + 3]) << 24));
    if (progress) progress(i + 4, d.size());
  }
  return {};
}

// What mode_lab's guarded V8 commit program does on the camera.
Status MockLink::run_op66() {
  constexpr uint64_t S = 0x1C8C04000;
  constexpr uint64_t HI = 0x100000000;
  if (*read32(OP66_VA) != 0x17FFFF4C || *read32(S) != 0x50415436) return err("The simulated camera has no commit program");
  uint32_t ops = *read32(S + 4), copies = *read32(S + 12);
  mem_[S] = 0;  // consume magic immediately
  auto fail = [&](uint32_t applied) -> Status {
    mem_[S + 8] = 0x50414536;  // "PAE6"
    mem_[S + 12] = applied;
    return {};
  };
  auto addr_ok = [](uint32_t a, bool half) -> bool {
    if (!half && (a & 3u) != 0) return false;
    return (a >= 0x028CF000u && a < 0x028D2000u) ||
           (a >= 0x0F9FEF00u && a < 0x0FA54000u) ||
           (a >= 0x172B0000u && a < 0x17D1B000u) ||
           (a >= 0x1CB4A000u && a < 0x1FA00000u);
  };
  if (copies > 16 || ops > 2048) return fail(0);
  uint64_t p = S + 16;
  for (uint32_t i = 0; i < copies; ++i, p += 12) {
    uint32_t dst = *read32(p), src = *read32(p + 4), n = *read32(p + 8);
    if (n == 0 || n > 0x1000 || ((dst | n) & 3u) != 0 || dst < 0x028CF000u || dst + n < dst || dst + n > 0x028D2000u)
      return fail(0);
    for (uint32_t off = 0; off < n; off += 4) mem_[HI + dst + off] = *read32(HI + src + off);
  }
  for (uint32_t i = 0; i < ops; ++i, p += 8) {
    uint32_t raw = *read32(p), v = *read32(p + 4);
    bool half = (raw & 1u) != 0;
    uint32_t a = raw & ~1u;
    if (!addr_ok(a, half)) return fail(i);
    if (half) (void)write16(HI + a, uint16_t(v));
    else (void)write32(HI + a, v);
  }
  // V8 NEVER unarms OP66_VA (keeps hook armed until battery pull to prevent ARM64 I-cache poison).
  mem_[S + 8] = 0x50414F36;
  mem_[S + 12] = ops;
  return {};
}

MockLink::MockLink() {
  mem_ = {
      {MODEL_VA, MODEL_EXPECTED},
      {FW_VA, FW_LOW16_EXPECTED},
      {TDNR_NR10_VA & ~3ull, (uint32_t(TDNR_NR10_STOCK) << 16) | 0xA080},
      {OP66_VA, OP66_STOCK},
      {SITEA_VA, SITEA_STOCK},
      {SITEB_VA, SITEB_STOCK},
      {IMX410_MODE_PTR_VA, uint32_t((IMX410_MODES_BASE_VA + 0xC0) & 0xFFFFFFFF)},
      {IMX410_MODE_PTR_VA + 4, 1},
      {BTN_DIAG_BASE_UNCACHED + 0x04 - kUncachedDelta, BOOT_MAGIC},
      {BTN_DIAG_BASE_UNCACHED + 0x08 - kUncachedDelta, 142},
      {0x10F883E7C, 0x80808080},
      {0x10F881BD8, 0},
      {0x11DA61544, 0x39400023}, {0x11DA61570, 0x39400C21}, {0x11DA61574, 0x33101C22},
      {0x11DABEEC8, 0x33000443}, {0x11DABF048, 0x33000062},
      {0x11DA69C78, 0x33000002}, {0x11DA69C94, 0x33000062}, {0x11DA69CA4, 0x33000062},
      {0x11DA698E4, 0x33000003}, {0x11DA69908, 0x33000062}, {0x11DA69918, 0x33000062},
      {0x10F883E54, 0x08800080}, {0x11DA61254, 0x39400022}, {0x11DA6126C, 0x39400422}, {0x11DAC1698, 0x33000062},
      {0x11DAC4F44, 0xB9330002}, {0x11DAC11D4, 0xB9340002}, {0x11DAC09B8, 0xB9310003}, {0x11DAC0ECC, 0xB9321402},
      {0x11CF7F9B4, 0x1A801294},
      {0x11DABF618, 0x330000C2}, {0x11DABFE28, 0x330000C2}, {0x11DAC0654, 0x330000A2},
      {0x11DABF28C, 0x33000222}, {0x11DABFA9C, 0x33000222}, {0x11DAC02B8, 0x33000122},
      {0x11DAC148C, 0x33000047}, {0x11D217654, 0x12001C00},
      {0x11CE5A05C, 0x5282E000}, {0x11CE5A064, 0x52819E00}, {0x11D153C98, 0x5282E000},
      {0x11D153CA0, 0x52819E00}, {0x11D2AEA2C, 0x5282E000}, {0x11D2AEA34, 0x52819E00},
      {0x11CE5A084, 0x5282E800}, {0x11CE5A08C, 0x5281F000}, {0x11D153CD4, 0x5282E800},
      {0x11D153CDC, 0x5281F000},
      {0x11DD08858, 0x1DC3ED88}, {0x11EADA788, 0x1EADA530}, {0x11DC3F80C, 5952},
      {0x10FA00718, 0x010100FD},
      {0x11DD087C0, HEVC_BR_200M}, {0x11DD0A0C8, HEVC_BR_50M}, {0x11DD08850, HEVC_BR_200M},
      {0x11DD09DE0, HEVC_BR_200M}, {0x11DD083B8, HEVC_BR_150M}, {0x11DD08358, HEVC_BR_200M},
      {0x11DC227D0, 300000000}, {0x11EADA6C8, 0x1EAD9570},
      {0x11CB4AA68, 0x0FA00338}, {0x11CB4AA6C, 1}, {0x11CB4AA30, 0x0FA00808}, {0x11CB4AA34, 1},
      {0x11D001B00, 0x1E7570E0}, {0x11D001B04, 1}, {0x11D001D50, 0x1E7570E0}, {0x11D001D54, 1},
      {0x11D001AF0, 0x1E757230}, {0x11D001AF4, 1}, {0x11D001D40, 0x1E757230}, {0x11D001D44, 1},
      {0x11CB4A9F8, 0x0FA000C8}, {0x11CB4A9FC, 1}, {0x11D001AF8, 0x1E757060}, {0x11D001AFC, 1},
      {0x11D001D48, 0x1E757060}, {0x11D001D4C, 1},
  };
  for (auto& c : builtin_modes().cells)
    if (c.kind == OpKind::Code32) mem_.try_emplace(c.addr, c.stock);
}

Result<uint32_t> MockLink::read32(uint64_t va) {
  if (auto it = mem_.find(va); it != mem_.end()) return it->second;
  uint64_t cached = (va >= 0x400000000ull && va < 0x500000000ull) ? va - kUncachedDelta : va;
  if (auto it = mem_.find(cached); it != mem_.end()) return it->second;
  return 0u;
}

Result<std::vector<uint8_t>> MockLink::read_bytes(uint64_t va, size_t len) {
  if (va == LOG_RING_UNCACHED) {
    std::string msg =
        "=== Lightbulb OS v1.8 (MC8223-FW3.7) DEMO LOG ===\n"
        "AUDIT: op66=0xaa0003e4 siteA=0x97fffcac siteB=0x97f09ebc -> PASS\n"
        "PATCH: precompiled patches registered\n";
    if (os_running_) msg += "BOOT: BG-OSAL up, RIG! mailbox ready\n";
    std::vector<uint8_t> out(std::max(len, msg.size() + 1), 0);
    std::memcpy(out.data(), msg.data(), msg.size());
    out.resize(len);
    return out;
  }
  std::vector<uint8_t> out;
  out.reserve(len + 4);
  for (size_t off = 0; off < len; off += 4) {
    uint32_t w = *read32(va + off);
    for (int b = 0; b < 4; ++b) out.push_back(uint8_t(w >> (8 * b)));
  }
  out.resize(len);
  return out;
}

Status MockLink::write32(uint64_t va, uint32_t val) {
  uint64_t cached = (va >= 0x400000000ull && va < 0x500000000ull) ? va - kUncachedDelta : va;
  mem_[cached] = val;
  writes_.emplace_back(va, val);
  return {};
}

Result<ToolOutput> MockLink::boot(bool dry_run, bool warm) {
  if (!dry_run) new_epoch();
  ToolOutput o;
  o.ok = true;
  o.command = std::string("rig.py boot") + (dry_run ? "" : " --execute") + (warm ? " --warm" : "");
  if (dry_run) {
    o.out = "[DEMO] Dry run: preconditions OK, BULB.TXT would be booted in BG-OSAL mode.";
    return o;
  }
  os_running_ = true;
  mem_[SITEA_VA] = 0x94000000;  // hook installed
  mem_[STATUS_PAGE_UNCACHED - kUncachedDelta] = STATUS_RUNNING;
  mem_[BTN_DIAG_BASE_UNCACHED + 0x04 - kUncachedDelta] = 0;
  mem_[BTN_DIAG_BASE_UNCACHED + 0x04] = 0;
  mem_[STATUS_PAGE_UNCACHED + 8] = (uptime_ms_ += 4200);  // rig.py layout: uptime @ +8
  mem_[STATUS_PAGE_UNCACHED + 4] = 1;                      // heartbeat
  o.out = "[DEMO] Lightbulb OS v1.8 BG-OSAL booted cleanly.";
  return o;
}

Result<ToolOutput> MockLink::rig(RigAction a) {
  new_epoch();
  ToolOutput o;
  o.ok = true;
  o.command = std::string("rig.py ") + rig_action_name(a);
  if (a == RigAction::Quit) {
    os_running_ = false;
    mem_[SITEA_VA] = SITEA_STOCK;
    mem_[STATUS_PAGE_UNCACHED - kUncachedDelta] = STATUS_CLEAN_EXIT;
  } else if (!os_running_) {
    o.ok = false;
    o.err = "Lightbulb OS is not running. Start it first.";
    return o;
  }
  o.out = std::string("[DEMO] RIG! ") + rig_action_name(a) + " acknowledged";
  return o;
}

Result<ToolOutput> MockLink::isp_audit(std::string& raw) {
  raw = R"JSON({"stages":[
{"id":"1_B2B_ELF","name":"PRO/B2B RAW Spatial ELF NR","active":false,"detail":"elf_en=0x0"},
{"id":"2_B2R_HPF","name":"B2R Demosaic High-Pass Filter","active":false,"detail":"ctl=0x0"},
{"id":"3_LTM","name":"LTM Local Tone Mapping / HF","active":false,"detail":"hf=0x0"},
{"id":"4a_TDNR_TEMP","name":"TDNR0 3D Temporal NR","active":false,"detail":"Wght0=2047 ALPHASEL=1 ALPHAVAL=0xFFFFFF"},
{"id":"4b_TDNR_SPNR","name":"TDNR0 Spatial NR (SPNR0/1)","active":false,"detail":"SPNR0EN=0x0 SPNR1EN=0x0"},
{"id":"5a_R2Y_YNR","name":"R2Y Luma Noise Reduction","active":false,"detail":"ctl=0x0"},
{"id":"5b_R2Y_EDGENR","name":"R2Y Edge Noise Reduction","active":false,"detail":"ctl=0x0"},
{"id":"5c_R2Y_EDGE","name":"R2Y Sharpening (High/Med/Low)","active":false,"detail":"H=0 M=0 L=0"},
{"id":"5d_R2Y_EDGEDETAIL","name":"R2Y Edge Dot-Noise & CRef Edge Adj","active":false,"detail":"ctl=0x0"},
{"id":"5e_R2Y_LPF","name":"R2Y Skin LPF & Color NR","active":false,"detail":"SLPF=0 CLPF=0"},
{"id":"5f_R2Y_COLORSUP","name":"R2Y Color Suppression","active":false,"detail":"ctl=0x0"},
{"id":"6_CNR_OTF","name":"Post-R2Y OTF Chroma & Luma NR","active":false,"detail":"OTF_C=0 OTF_Y=0"}]})JSON";
  ToolOutput o;
  o.ok = true;
  o.command = "b22_isp_pipeline_audit.py audit (demo)";
  o.out = "[DEMO] 0 of 12 ISP stages active";
  return o;
}

}  // namespace lb

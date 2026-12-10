#include "core/camera.h"

#include <chrono>
#include <cstdio>
#include <thread>
#include <fstream>
#include <set>
#include <sstream>

#include "core/camera_consts.h"
#include "core/guardrails.h"
#include "core/log.h"
#include "core/shutdown.h"
#include "nlohmann/json.hpp"
#include "platform/platform.h"

namespace lb {

namespace fs = std::filesystem;
using namespace fw;
using nlohmann::json;

#define LB_READ(var, expr)                 \
  auto var##_r = (expr);                   \
  if (!var##_r) return err(var##_r.error()); \
  auto var = *var##_r

static uint32_t le32(const std::vector<uint8_t>& b, size_t off) {
  if (off + 4 > b.size()) return 0;
  return uint32_t(b[off]) | uint32_t(b[off + 1]) << 8 | uint32_t(b[off + 2]) << 16 | uint32_t(b[off + 3]) << 24;
}

// The bits a read-modify-write op owns in its cell: what it clears and what it sets. The firmware
// keeps changing the rest (the R2Y edge shadow words also hold flags and a strength the camera
// rewrites with its settings), so only these bits are restored and compared on read-back.
static uint32_t op_owned_bits(const PatchOp& op) {
  if (op.kind != OpKind::Dram32Rmw && op.kind != OpKind::Mmio32Rmw) return 0xFFFFFFFFu;
  uint32_t m = op.clear_mask | op.val;
  return m ? m : 0xFFFFFFFFu;
}

// The bits any read-modify-write op of `only` (or of the whole catalog) owns in one cell.
static uint32_t cell_owned_bits(const Catalog& cat, OpKind kind, uint64_t addr, const Patch* only = nullptr) {
  if (kind != OpKind::Dram32Rmw && kind != OpKind::Mmio32Rmw) return 0xFFFFFFFFu;
  uint32_t m = 0;
  for (auto& p : cat.patches) {
    if (only && &p != only) continue;
    for (size_t c = 1; c < p.choices.size(); ++c)
      for (auto& op : p.choices[c].ops)
        for (int k = 0; k < op.count; ++k)
          if (op.kind == kind && op.addr + uint64_t(k) * op.effective_stride() == addr) m |= op_owned_bits(op);
  }
  return m ? m : 0xFFFFFFFFu;
}

std::string Preconditions::explain() const {
  if (ok) return "Lumix S5 II on firmware 3.7, stock noise tables: ready.";
  std::string s;
  if (model != MODEL_EXPECTED) s += "This is not a Lumix S5 II (model " + hex(model, 4) + "). ";
  if (fw16 != FW_LOW16_EXPECTED) s += "Firmware is not 3.7 (" + hex(fw16, 4) + "). Lightbulb OS v1.8 only supports FW 3.7. ";
  if (nr10 != TDNR_NR10_STOCK) s += "Noise tables are not stock (" + hex(nr10, 4) + "); power-cycle the camera. ";
  return s;
}

std::pair<int, std::string> imx410_label(uint64_t mode_ptr) {
  static const std::map<int, std::string> names = {
      {0, "6K 6064x4040 14b"},           {1, "6K 6064x4040 1x1"},
      {4, "6K 6064x1342 (4.52:1 Pano)"}, {5, "2K 2020x1342 3x3"},
      {10, "2K 2020x672 (3:1 Strip)"},   {11, "3K 3032x1708 2x2"},
      {12, "3K 3032x2012 (3:2 Fast OG)"}, {13, "3K 3032x952 (3.18:1 Ultra)"},
      {14, "3K 3032x1152 (120p Scope)"}, {20, "6K 6064x2360 (2.57:1 Scope 15ms)"},
      {21, "4K 4160x2772 (APS-C 3:2)"},  {22, "4K 4160x2320 (APS-C 16:9)"},
  };
  if (mode_ptr >= IMX410_MODES_BASE_VA && mode_ptr < IMX410_MODES_BASE_VA + 24 * 0xC0) {
    uint64_t rel = mode_ptr - IMX410_MODES_BASE_VA;
    if (rel % 0xC0 == 0) {
      int idx = int(rel / 0xC0);
      auto it = names.find(idx);
      return {idx, it != names.end() ? it->second : "Mode #" + std::to_string(idx)};
    }
  }
  return {-1, "UNKNOWN"};
}

// ------------------------------------------------------------------ backup store
std::string BackupStore::key(OpKind k, uint64_t addr) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "%s:0x%09llx", kind_name(k), static_cast<unsigned long long>(addr));
  return buf;
}

Status BackupStore::load() {
  cells_.clear();
  std::error_code ec;
  if (path_.empty() || !fs::exists(path_, ec)) return {};
  try {
    std::ifstream f(path_);
    json j = json::parse(f);
    for (auto& [k, v] : j.at("cells").items()) cells_[k] = v.get<uint32_t>();
  } catch (const std::exception& e) {
    return err("Backup file " + path_.string() + " is unreadable (" + e.what() +
               "). It was left untouched; restore-to-stock may be incomplete.");
  }
  return {};
}

Status BackupStore::save() const {
  if (path_.empty()) return {};
  json j;
  j["cells"] = json::object();
  for (auto& [k, v] : cells_) j["cells"][k] = v;
  std::error_code ec;
  fs::create_directories(path_.parent_path(), ec);
  fs::path tmp = path_;
  tmp += ".tmp";
  {
    std::ofstream f(tmp, std::ios::trunc);
    if (!f) return err("Cannot write backup " + tmp.string());
    f << j.dump(2);
    if (!f.flush()) return err("Cannot write backup " + tmp.string());
  }
  LB_TRY(platform::sync_file(tmp));
  return platform::atomic_replace(tmp, path_);
}

// ------------------------------------------------------------------ camera
Camera::Camera(std::unique_ptr<Link> link, fs::path backup_path)
    : link_(std::move(link)), backup_(link_->is_mock() ? fs::path{} : std::move(backup_path)), cat_(builtin_catalog()) {
  if (auto s = backup_.load(); !s) log_warn(s.error());
}

Result<uint32_t> Camera::read_cell(OpKind k, uint64_t addr) {
  if (is16(k)) {
    auto r = link_->read16(addr);
    if (!r) return err(r.error());
    return uint32_t(*r);
  }
  return link_->read32(addr);
}

Status Camera::write_cell(OpKind k, uint64_t addr, uint32_t v) {
  return is16(k) ? link_->write16(addr, uint16_t(v)) : link_->write32(addr, v);
}

Status Camera::write_cell_from(OpKind k, uint64_t addr, uint32_t cur, uint32_t v) {
  if (cur == v) return {};  // already holds the value; the read-back still checks it
  return is16(k) ? link_->write16(addr, uint16_t(v)) : link_->write32_changed(addr, cur, v);
}

Result<Preconditions> Camera::check_preconditions() {
  // Model, firmware and noise tables do not change within a USB session: a passed check holds
  // until the link's epoch changes (replug, battery pull, boot).
  if (pre_ok_ && pre_epoch_ == link_->epoch()) return *pre_ok_;
  Preconditions p;
  LB_READ(model, link_->read16(MODEL_VA));
  LB_READ(fw, link_->read32(FW_VA));
  LB_READ(nr10, link_->read16(TDNR_NR10_VA));
  p.model = model;
  p.fw16 = uint16_t(fw & 0xFFFF);
  p.nr10 = nr10;
  p.ok = p.model == MODEL_EXPECTED && p.fw16 == FW_LOW16_EXPECTED && p.nr10 == TDNR_NR10_STOCK;
  if (p.ok) {
    pre_ok_ = p;
    pre_epoch_ = link_->epoch();
  }
  return p;
}

Result<CameraStatus> Camera::status() {
  CameraStatus s;
  s.mock = link_->is_mock();
  s.link_name = link_->describe();
  LB_READ(pre, check_preconditions());
  s.pre = pre;
  LB_READ(op66, link_->read32(OP66_VA));
  LB_READ(sitea, link_->read32(SITEA_VA));
  LB_READ(siteb, link_->read32(SITEB_VA));
  s.op66 = op66; s.sitea = sitea; s.siteb = siteb;
  s.op66_stock = op66 == OP66_STOCK;
  s.sitea_stock = sitea == SITEA_STOCK;
  s.siteb_stock = siteb == SITEB_STOCK;

  // Fast status probe: read only the 4-byte status magic first. When the camera is in
  // clean stock Service Mode (siteA stock + magic == 0), skip reading 148 B of empty status
  // page + 52 B of boot/stage1 diagnostics (saves ~100 USB op 0x75 transfers per poll!).
  LB_READ(magic_bytes, link_->read_bytes(STATUS_PAGE_UNCACHED, 4));
  s.status_magic = le32(magic_bytes, 0);
  bool known_rig = s.status_magic == STATUS_RUNNING || s.status_magic == STATUS_CLEAN_EXIT || s.status_magic == STATUS_ERROR;
  bool any_os_info = known_rig || s.status_magic == STATUS_MAGIC;

  if (!s.sitea_stock || any_os_info) {
    LB_READ(btn, link_->read_bytes(BTN_DIAG_BASE_UNCACHED, 28));
    for (int i = 0; i < 7; ++i) s.btn[i] = le32(btn, 4 * i);
    s.boot_hook_armed = s.btn[1] == BOOT_MAGIC && !s.sitea_stock;

    LB_READ(s1, link_->read_bytes(STAGE1_DIAG_BASE_UNCACHED, 24));
    for (int i = 0; i < 6; ++i) s.stage1[i] = le32(s1, 4 * i);
  }

  if (any_os_info) {
    LB_READ(st, link_->read_bytes(STATUS_PAGE_UNCACHED, 152));
    s.status_magic = le32(st, 0);
    if (known_rig) {
      // rig.py decode_status() layout ("<18Ii13I2Q2I")
      s.heartbeat = le32(st, 4);
      s.uptime_ms = le32(st, 8);
      s.active_mod_id = le32(st, 12);
      s.active_mod_state = le32(st, 16);
      s.log_len = le32(st, 32);
      s.loaded_size = le32(st, 36);
      s.last_cmd_rc = int32_t(le32(st, 72));
      s.err_count = le32(st, 92);
      s.os_state = s.status_magic == STATUS_RUNNING ? CameraStatus::OsState::Running
                 : s.status_magic == STATUS_CLEAN_EXIT ? CameraStatus::OsState::CleanExit
                                                       : CameraStatus::OsState::Error;
      // Match kern_main.c:1435: DRAM can retain stale STATUS_RUNNING across a power cycle
      // while siteA reverts to stock.
      s.os_running = (s.os_state == CameraStatus::OsState::Running) && !s.sitea_stock && !s.boot_hook_armed;
    } else {
      // Legacy layout as read by the old Studio bridge
      s.os_running = s.status_magic == STATUS_MAGIC && !s.sitea_stock && s.btn[1] != BOOT_MAGIC;
      s.os_state = s.os_running ? CameraStatus::OsState::Running : CameraStatus::OsState::NotLoaded;
      s.heartbeat = le32(st, 8);
      s.uptime_ms = le32(st, 12);
      s.active_mod_id = le32(st, 16);
      s.log_len = le32(st, 36);
      s.loaded_size = le32(st, 40);
    }
  } else {
    s.os_running = false;
    s.os_state = CameraStatus::OsState::NotLoaded;
  }

  LB_READ(lo, link_->read32(IMX410_MODE_PTR_VA));
  LB_READ(hi, link_->read32(IMX410_MODE_PTR_VA + 4));
  s.imx_ptr = (uint64_t(hi) << 32) | lo;
  auto [idx, lbl] = imx410_label(s.imx_ptr);
  s.imx_idx = idx;
  s.imx_label = lbl;

  for (auto& p : cat_.patches) {
    LB_READ(v, read_cell(p.probe_kind, p.probe_addr));
    int matched = 0;
    for (size_t i = 0; i < p.choices.size(); ++i)
      if (p.choices[i].probe_val == v) { matched = int(i); break; }
    s.patch_states[p.id] = matched;
  }
  LB_TRY(read_modes(s));
  return s;
}

Result<ApplyReport> Camera::apply(const Selections& sel, bool dry_run, const StepProgress& progress) {
  auto prog = [&](const std::string& s, float f) { if (progress) progress(s, f); };
  prog("Checking camera identity", 0.02f);
  LB_READ(pre, check_preconditions());
  if (!pre.ok) return err("Camera check failed. " + pre.explain());

  ApplyReport rep;
  rep.dry_run = dry_run;
  // Use the one-step op 0x66 commit stub (dc cvac + ic ialluis across all cores) for CODE32
  // and cached R2Y .bss shadows whenever the camera is in clean Service Mode without Lightbulb OS.
  uint32_t commit_state[2] = {0, 0};  // {word0, handler}, handed to the commit below
  bool can_stub_flush = !dry_run && check_modes_possible(&commit_state[0], &commit_state[1]).ok();
  auto is_bss_shadow = [](OpKind k, uint64_t a) {
    return (k == OpKind::Dram32 || k == OpKind::Dram32Rmw) && a >= 0x117D1A510ull && a < 0x117D1A538ull;
  };

  // Pre-count work items and snapshot any not-yet-backed-up cells once before writing anything.
  struct BackupCandidate {
    OpKind kind;
    uint64_t addr;
    std::optional<uint32_t> known_stock;
    std::set<uint32_t> known_patched;
  };
  size_t total_cells = 0;
  std::vector<BackupCandidate> to_backup;
  std::map<std::string, size_t> backup_idx;
  for (auto& [pid, choice] : sel) {
    const Patch* p = cat_.find(pid);
    if (!p || choice < 0 || choice >= int(p->choices.size())) continue;
    if (choice == 0) {
      std::set<std::pair<int, uint64_t>> cells;
      for (size_t c = 1; c < p->choices.size(); ++c)
        for (auto& op : p->choices[c].ops)
          for (int k = 0; k < op.count; ++k) cells.insert({int(op.kind), op.addr + uint64_t(k) * op.effective_stride()});
      total_cells += cells.size();
    } else {
      for (auto& op : p->choices[choice].ops) {
        total_cells += size_t(op.count);
        if (!dry_run) {
          for (int k = 0; k < op.count; ++k) {
            uint64_t addr = op.addr + uint64_t(k) * op.effective_stride();
            if (!addr_allowed(op.kind, addr)) continue;
            auto key = BackupStore::key(op.kind, addr);
            if (backup_.has(key)) continue;
            auto [it, inserted] = backup_idx.emplace(key, to_backup.size());
            if (inserted) to_backup.push_back({op.kind, addr, op.stock, {}});
            auto& cand = to_backup[it->second];
            if (!cand.known_stock && op.stock) cand.known_stock = op.stock;
            // Collect every known non-stock value across all patches and modes so an already-patched
            // cell (from a prior session or a stacked mode) is never mistaken for "stock".
            for (auto& ap : cat_.patches)
              for (size_t c = 1; c < ap.choices.size(); ++c)
                for (auto& cop : ap.choices[c].ops)
                  for (int ck = 0; ck < cop.count; ++ck)
                    if (cop.kind == op.kind && cop.addr + uint64_t(ck) * cop.effective_stride() == addr) {
                      cand.known_patched.insert(cop.val);
                      if (!cand.known_stock && cop.stock) cand.known_stock = cop.stock;
                    }
            auto& mcat = builtin_modes();
            if (auto* mc = mcat.cell(op.kind, addr)) {
              if (!cand.known_stock) cand.known_stock = mc->stock;
              for (auto& m : mcat.modes)
                for (auto& [ci, mv] : m.ops)
                  if (mcat.cells[ci].kind == op.kind && mcat.cells[ci].addr == addr) cand.known_patched.insert(mv);
            }
          }
        }
      }
    }
  }

  // Read every cell to back up once, compare it with the known stock/patched values, and persist
  // ALL stock originals in ONE atomic save BEFORE touching camera memory. Only a value that
  // matches nothing is read again (a late USB reply looks the same), and only a cell with no
  // known stock value to compare against is read twice.
  // These reads also serve as the pre-write read below: code only changes when we write it.
  std::map<std::string, uint32_t> just_read;
  if (!dry_run && !to_backup.empty()) {
    for (size_t i = 0; i < to_backup.size(); ++i) {
      auto& cand = to_backup[i];
      if ((i & 3) == 0 || i + 1 == to_backup.size())
        prog("Verifying stock values (" + std::to_string(i + 1) + "/" + std::to_string(to_backup.size()) + ")",
             0.04f + 0.16f * float(i + 1) / float(to_backup.size()));
      const bool checkable = cand.known_stock && !link_->is_mock();
      auto expected = [&](uint32_t v) { return v == *cand.known_stock || cand.known_patched.count(v) != 0; };
      LB_READ(r1, read_cell(cand.kind, cand.addr));
      uint32_t got = r1;
      if (!checkable || !expected(got)) {
        LB_READ(r2, read_cell(cand.kind, cand.addr));
        if (!checkable && r1 != r2)
          return err("Unstable USB read at " + hex(cand.addr, 9) + " while backing up stock value (" +
                     hex(r1) + " vs " + hex(r2) + "). Nothing was written.");
        got = r2;
      }
      uint32_t stock_val = got;
      if (checkable) {
        // Unexpected value (neither known FW 3.7 stock nor any known patch/mode value): refuse to guess.
        if (!expected(got))
          return err("Unexpected memory value at " + hex(cand.addr, 9) + " (got " + hex(got) + ", expected stock " +
                     hex(*cand.known_stock) + "). Nothing was written.");
        // Stock, or a known patched/mode value: either way save the true FW 3.7 stock value.
        stock_val = *cand.known_stock;
      }
      just_read[BackupStore::key(cand.kind, cand.addr)] = got;
      backup_.put(BackupStore::key(cand.kind, cand.addr), stock_val);
    }
    prog("Saving stock backup", 0.21f);
    if (auto s = backup_.save(); !s)
      return err("Could not save the stock-value backup, nothing was written: " + s.error());
  }

  std::vector<StubWrite> stub_writes;
  struct VerifyItem { std::string pid; OpKind kind; uint64_t addr; uint32_t mask; };
  std::vector<VerifyItem> stub_verify;
  size_t done_cells = 0;
  const float work_lo = to_backup.empty() ? 0.05f : 0.22f;
  const float work_hi = 0.72f;

  for (auto& [pid, choice] : sel) {
    const Patch* p = cat_.find(pid);
    if (!p) { rep.skipped.push_back("unknown patch " + pid); continue; }
    if (choice < 0 || choice >= int(p->choices.size())) {
      rep.skipped.push_back("invalid choice " + std::to_string(choice) + " for " + pid);
      continue;
    }

    if (choice == 0) {
      // Back to stock: restore every cell any non-stock choice of this patch touches.
      std::set<std::pair<int, uint64_t>> cells;
      for (size_t c = 1; c < p->choices.size(); ++c)
        for (auto& op : p->choices[c].ops)
          for (int k = 0; k < op.count; ++k) cells.insert({int(op.kind), op.addr + uint64_t(k) * op.effective_stride()});
      // Match the original's sort order (kind name, then address).
      std::vector<std::pair<std::string, uint64_t>> ordered;
      for (auto& [k, a] : cells) ordered.push_back({kind_name(OpKind(k)), a});
      std::sort(ordered.begin(), ordered.end());
      for (auto& [kname, addr] : ordered) {
        ++done_cells;
        if (total_cells > 0 && ((done_cells & 3) == 1 || done_cells == total_cells))
          prog("Restoring " + p->name + " (" + std::to_string(done_cells) + "/" + std::to_string(total_cells) + ")",
               work_lo + (work_hi - work_lo) * float(done_cells) / float(total_cells));
        OpKind kind = *parse_kind(kname);
        auto key = BackupStore::key(kind, addr);
        if (!backup_.has(key)) continue;
        uint32_t orig = backup_.cells().at(key);
        if (kind == OpKind::Code32) rep.has_code_writes = true;
        // A read-modify-write cell gets back only the bits this patch owns; the camera's own bits stay.
        const uint32_t mask = cell_owned_bits(cat_, kind, addr, p);
        uint32_t val = orig;
        if (!dry_run) {
          if (mask != 0xFFFFFFFFu) {
            LB_READ(now, read_cell(kind, addr));
            val = (now & ~mask) | (orig & mask);
          }
          if (can_stub_flush && (kind == OpKind::Code32 || is_bss_shadow(kind, addr))) {
            stub_writes.push_back({addr, val, false});
            stub_verify.push_back({pid, kind, addr, mask});
          } else {
            if (auto w = write_cell(kind, addr, val); !w) return err("Restore failed at " + hex(addr, 9) + ": " + w.error());
            auto rb = read_cell(kind, addr);
            if (!rb || (*rb & mask) != (val & mask)) rep.verify_failed.push_back(pid + " @" + hex(addr, 9));
          }
        }
        rep.ops.push_back({pid, "restore", kind, addr, 0, val});
      }
      continue;
    }

    for (auto& op : p->choices[choice].ops) {
      for (int k = 0; k < op.count; ++k) {
        ++done_cells;
        if (total_cells > 0 && ((done_cells & 3) == 1 || done_cells == total_cells))
          prog((dry_run ? "Checking " : "Applying ") + p->name + " (" + std::to_string(done_cells) + "/" + std::to_string(total_cells) + ")",
               work_lo + (work_hi - work_lo) * float(done_cells) / float(total_cells));
        uint64_t addr = op.addr + uint64_t(k) * op.effective_stride();
        if (!addr_allowed(op.kind, addr)) {
          rep.skipped.push_back(std::string("guardrail blocked ") + kind_name(op.kind) + " @" + hex(addr, 9));
          continue;
        }
        // Code is read before it is written (it must be stock or ours), RMW cells for the bits
        // they keep, and every cell for a preview. Other cells are simply written and read back.
        const bool rmw = op.kind == OpKind::Dram32Rmw || op.kind == OpKind::Mmio32Rmw;
        auto known = just_read.find(BackupStore::key(op.kind, addr));
        std::optional<uint32_t> now;
        if (known != just_read.end() && !rmw) now = known->second;
        if (!now && (dry_run || rmw || op.kind == OpKind::Code32)) {
          LB_READ(fresh, read_cell(op.kind, addr));
          now = fresh;
        }
        const uint32_t cur = now.value_or(0);
        if (op.kind == OpKind::Code32 && op.stock && cur != *op.stock && cur != op.val) {
          bool other_choice = false;
          for (size_t c = 1; c < p->choices.size() && !other_choice; ++c)
            for (auto& cop : p->choices[c].ops)
              if (cop.kind == OpKind::Code32 && cop.addr == addr && cop.val == cur) other_choice = true;
          if (!other_choice) {
            rep.skipped.push_back("CODE32 mismatch @" + hex(addr, 9) + " cur=" + hex(cur) + " exp=" + hex(*op.stock));
            continue;
          }
        }
        uint32_t tgt = (op.kind == OpKind::Dram32Rmw || op.kind == OpKind::Mmio32Rmw) ? ((cur & ~op.clear_mask) | op.val) : op.val;
        if (op.kind == OpKind::Code32) rep.has_code_writes = true;
        const uint32_t mask = op_owned_bits(op);
        if (!dry_run) {
          if (can_stub_flush && (op.kind == OpKind::Code32 || is_bss_shadow(op.kind, addr))) {
            stub_writes.push_back({addr, tgt, false});
            stub_verify.push_back({pid, op.kind, addr, mask});
          } else {
            if (auto w = now ? write_cell_from(op.kind, addr, cur, tgt) : write_cell(op.kind, addr, tgt); !w)
              return err("Write failed at " + hex(addr, 9) + " (" + pid + "): " + w.error() +
                         ". Earlier writes are kept; use Restore stock to undo them.");
            if (known != just_read.end()) just_read.erase(known);  // changed now: read it again next time
            auto rb = read_cell(op.kind, addr);
            if (!rb || (*rb & mask) != (tgt & mask)) rep.verify_failed.push_back(pid + " @" + hex(addr, 9));
          }
        }
        rep.ops.push_back({pid, "write", op.kind, addr, cur, tgt});
      }
    }
  }

  if (!dry_run && !stub_writes.empty()) {
    // CRITICAL: Keep HANDLER_BRANCH armed (unarm_after = false) across apply() calls!
    // Unarming restores OP66_STOCK at 0x11FCF02D0 and jumps to 0x11FCF02D4 in the SAME
    // 64-byte ARM64 I-cache line, poisoning I-cache so the next op 0x76 re-arm is ignored!
    // COMMIT_STUB is a transparent passthrough whenever STAGE lacks STAGE_MAGIC.
    auto sub = [&](const std::string& s, float f) {
      prog(s, work_hi + (0.90f - work_hi) * std::clamp(f, 0.f, 1.f));
    };
    LB_TRY(commit_stub_writes(stub_writes, /*unarm_after=*/false, sub, commit_state));
    rep.caches_flushed = true;
    for (size_t i = 0; i < stub_writes.size(); ++i) {
      auto& v = stub_verify[i];
      if ((i & 3) == 0 || i + 1 == stub_writes.size())
        prog("Verifying writes (" + std::to_string(i + 1) + "/" + std::to_string(stub_writes.size()) + ")",
             0.90f + 0.09f * float(i + 1) / float(stub_writes.size()));
      auto rb = read_cell(v.kind, stub_writes[i].addr);
      if (!rb || (*rb & v.mask) != (stub_writes[i].val & v.mask))
        rep.verify_failed.push_back(v.pid + " @" + hex(stub_writes[i].addr, 9));
    }
  }
  prog("Done", 1.0f);
  return rep;
}

Result<int> Camera::restore_all(bool dry_run, const StepProgress& progress) {
  auto prog = [&](const std::string& s, float f) { if (progress) progress(s, f); };
  struct RestoreEntry {
    std::string key;
    OpKind kind;
    uint64_t addr;
    uint32_t orig;
    uint32_t mask;  // the bits to put back; a read-modify-write cell keeps the camera's own bits
  };
  std::vector<RestoreEntry> entries;
  for (auto& [key, orig] : backup_.cells()) {
    auto colon = key.find(':');
    auto kind = parse_kind(key.substr(0, colon));
    if (!kind) continue;
    uint64_t addr = std::stoull(key.substr(colon + 1), nullptr, 16);
    // Still allow restoring previously backed-up legacy cells (e.g. 0x10F88xxxx) even though new writes are blocked!
    if (!restore_addr_allowed(*kind, addr)) continue;
    entries.push_back({key, *kind, addr, orig, cell_owned_bits(cat_, *kind, addr)});
  }
  if (dry_run) return int(entries.size());

  std::vector<StubWrite> stub_writes;
  uint32_t commit_state[2] = {0, 0};  // {word0, handler}, handed to the commit below
  bool can_stub_flush = check_modes_possible(&commit_state[0], &commit_state[1]).ok();
  auto is_bss_shadow = [](OpKind k, uint64_t a) {
    return (k == OpKind::Dram32 || k == OpKind::Dram32Rmw) && a >= 0x117D1A510ull && a < 0x117D1A538ull;
  };

  int written = 0;
  const size_t total = entries.size();
  for (size_t i = 0; i < total; ++i) {
    auto& e = entries[i];
    uint32_t val = e.orig;
    if (e.mask != 0xFFFFFFFFu) {
      auto now = read_cell(e.kind, e.addr);
      if (!now)
        return err("Restore stopped at " + hex(e.addr, 9) + ": " + now.error() + " (" + std::to_string(written) +
                   " cells written so far; backup kept intact)");
      val = (*now & ~e.mask) | (e.orig & e.mask);
    }
    bool use_stub = can_stub_flush && (e.kind == OpKind::Code32 || is_bss_shadow(e.kind, e.addr));
    if (use_stub) {
      stub_writes.push_back({e.addr, val, false});
    } else {
      if (total > 0 && ((i & 3) == 0 || i + 1 == total))
        prog("Restoring cells (" + std::to_string(i + 1) + "/" + std::to_string(total) + ")",
             0.05f + 0.45f * float(i + 1) / float(total));
      if (auto w = write_cell(e.kind, e.addr, val); !w)
        return err("Restore stopped at " + hex(e.addr, 9) + ": " + w.error() + " (" + std::to_string(written) +
                   " cells written so far; backup kept intact)");
    }
    ++written;
  }
  if (!stub_writes.empty()) {
    // Keep OP66_VA armed (unarm_after = false) until battery pull so Restore -> Apply never hits I-cache poison!
    auto sub = [&](const std::string& s, float f) { prog(s, 0.50f + 0.25f * std::clamp(f, 0.f, 1.f)); };
    LB_TRY(commit_stub_writes(stub_writes, /*unarm_after=*/false, sub, commit_state));
  }

  // Read back EVERY SINGLE restored cell before removing it from backup_.
  // Keep any unverified cells in backup_ so a failed/partial restore never loses stock originals!
  std::vector<std::string> verified_keys;
  std::vector<std::string> failed_cells;
  for (size_t i = 0; i < total; ++i) {
    auto& e = entries[i];
    if (total > 0 && ((i & 3) == 0 || i + 1 == total))
      prog("Verifying restored cells (" + std::to_string(i + 1) + "/" + std::to_string(total) + ")",
           0.76f + 0.21f * float(i + 1) / float(total));
    auto rb = read_cell(e.kind, e.addr);
    if (rb && (*rb & e.mask) == (e.orig & e.mask)) {
      verified_keys.push_back(e.key);
    } else {
      std::string detail = rb ? ("got " + hex(*rb) + ", exp " + hex(e.orig)) : rb.error();
      failed_cells.push_back(hex(e.addr, 9) + " (" + detail + ")");
    }
  }

  for (auto& k : verified_keys) backup_.erase(k);
  prog("Updating backup", 0.98f);
  LB_TRY(backup_.save());

  if (!failed_cells.empty()) {
    return err("Restore verification failed on " + std::to_string(failed_cells.size()) + " of " +
               std::to_string(total) + " cells (e.g. " + failed_cells[0] +
               "). Those cells were KEPT in the backup; retry Restore stock or pull the battery.");
  }
  prog("Restored", 1.0f);
  return int(verified_keys.size());
}

Result<LogsReport> Camera::read_logs(const StepProgress& progress) {
  auto prog = [&](const std::string& s, float f) { if (progress) progress(s, f); };
  LogsReport r;
  prog("Reading status header", 0.05f);
  LB_READ(st, link_->read_bytes(STATUS_PAGE_UNCACHED, 152));
  uint32_t magic = le32(st, 0);
  bool rig_layout = magic == STATUS_RUNNING || magic == STATUS_CLEAN_EXIT || magic == STATUS_ERROR;
  uint32_t log_len = std::min(le32(st, rig_layout ? 32 : 36), LOG_RING_SIZE);
  if (link_->is_mock() && log_len == 0) log_len = 256;
  // op 0x75 moves 2 bytes per USB request, so read the tail like rig.py does (4 KB) in chunks for live progress.
  size_t n = log_len > 0 ? log_len : 4096;
  size_t start = n > 4096 ? n - 4096 : 0;
  size_t read_len = std::max<size_t>(256, n - start);
  std::vector<uint8_t> raw;
  raw.reserve(read_len);
  constexpr size_t kChunk = 256;
  for (size_t off = 0; off < read_len; off += kChunk) {
    size_t want = std::min(kChunk, read_len - off);
    LB_READ(part, link_->read_bytes(LOG_RING_UNCACHED + start + off, want));
    raw.insert(raw.end(), part.begin(), part.end());
    prog("Reading camera log (" + std::to_string(raw.size()) + " / " + std::to_string(read_len) + " B)",
         0.10f + 0.80f * float(raw.size()) / float(read_len));
    if (std::find(part.begin(), part.end(), uint8_t(0)) != part.end()) break;
  }
  auto nul = std::find(raw.begin(), raw.end(), uint8_t(0));
  r.ram_log.assign(raw.begin(), nul);
  prog("Reading boot diagnostics", 0.94f);
  LB_READ(btn, link_->read_bytes(BTN_DIAG_BASE_UNCACHED, 28));
  for (int i = 0; i < 7; ++i) r.btn[i] = le32(btn, 4 * i);
  LB_READ(s1, link_->read_bytes(STAGE1_DIAG_BASE_UNCACHED, 24));
  for (int i = 0; i < 6; ++i) r.stage1[i] = le32(s1, 4 * i);
  prog("Done", 1.0f);
  return r;
}

Result<Camera::RigReply> Camera::rig_command(uint32_t cid, uint32_t arg0, uint32_t arg1) {
  LB_READ(hdr, link_->read_bytes(RIG_CMD_VA, 16));
  uint32_t magic = le32(hdr, 0), cur_seq = le32(hdr, 4);
  uint32_t seq = cur_seq + 1;
  if (seq == 0) seq = 1;
  LB_TRY(link_->write32(RIG_CMD_VA + 0x0C, cid));
  LB_TRY(link_->write32(RIG_CMD_VA + 0x10, arg0));
  LB_TRY(link_->write32(RIG_CMD_VA + 0x14, arg1));
  if (magic != RIG_CMD_MAGIC) LB_TRY(link_->write32(RIG_CMD_VA + 0x00, RIG_CMD_MAGIC));
  LB_TRY(link_->write32(RIG_CMD_VA + 0x04, seq));  // doorbell last

  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!stopping() && std::chrono::steady_clock::now() < deadline) {
    LB_READ(resp, link_->read_bytes(RIG_CMD_VA, 32));
    if (le32(resp, 8) == seq) {
      RigReply r;
      r.seq = seq;
      r.rc = int32_t(le32(resp, 0x18));
      uint32_t rlen = std::min<uint32_t>(le32(resp, 0x1C), 512);
      if (rlen) {
        LB_READ(body, link_->read_bytes(RIG_CMD_VA + 0x20, rlen));
        r.body.assign(body.begin(), body.end());
        r.body = r.body.substr(0, r.body.find('\0'));
      }
      return r;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return err("No answer from Lightbulb OS within 5 s (command " + std::to_string(cid) +
             "). Is Lightbulb running on the camera?");
}

Result<ToolOutput> Camera::rig(RigAction a) {
  if (link_->is_mock()) return link_->rig(a);
  uint32_t cid = 0, arg0 = 0;
  switch (a) {
    case RigAction::Quit: cid = RIG_QUIT; break;
    case RigAction::Audit: cid = RIG_RECOVERY_AUDIT; break;
    case RigAction::LaunchPatches: cid = RIG_MOD_LAUNCH; arg0 = 4; break;
    case RigAction::LaunchWorkbench: cid = RIG_MOD_LAUNCH; arg0 = 0; break;
    case RigAction::LaunchDoom: cid = RIG_MOD_LAUNCH; arg0 = 2; break;
    case RigAction::LaunchSettings: cid = RIG_MOD_LAUNCH; arg0 = 3; break;
    case RigAction::StopModule: cid = RIG_MOD_STOP; break;
  }
  ToolOutput o;
  o.command = std::string("RIG! ") + rig_action_name(a) + " (id " + std::to_string(cid) + ", arg0 " + std::to_string(arg0) + ")";
  auto r = rig_command(cid, arg0, 0);
  if (!r) return err(r.error());
  o.exit_code = r->rc;
  o.ok = r->rc == 0;
  o.out = "ACK seq " + std::to_string(r->seq) + ", rc " + std::to_string(r->rc) + (r->body.empty() ? "" : "\n" + r->body);
  if (!o.ok) o.err = "Lightbulb OS answered rc " + std::to_string(r->rc) + (r->body.empty() ? "" : ": " + r->body);
  return o;
}

Result<uint32_t> Camera::unload_to_rec() {
  if (link_->is_mock()) {
    (void)link_->rig(RigAction::Quit);
    return 1u;
  }
  auto r = rig_command(RIG_CMD_QUIT, 1, 0);  // keep patches + arm AF-ON + DISP
  if (!r) return err(r.error());
  if (r->rc != 0)
    return err("Lightbulb OS rejected 'back to REC' (rc " + std::to_string(r->rc) + ")" +
               (r->body.empty() ? "" : ": " + r->body));
  return r->seq;
}

}  // namespace lb

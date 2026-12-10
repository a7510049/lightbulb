// Applies recording modes exactly like s5ii_os/tools/mode_lab.py: all changes are staged in
// memory, then a small program on the camera writes them in one go and flushes the caches.
// A marker next to the menu tables says which modes are on.
#include <set>

#include "core/camera.h"
#include "core/camera_consts.h"
#include "core/guardrails.h"
#include "core/log.h"

namespace lb {

using namespace fw;

namespace {

// Menu tables & Studio marker live in verified static unused slram1 padding (0x1028CF000+,
// completely outside the 180 MiB video ring 0x1C27E0000..0x1CDBE0000).
constexpr uint64_t CAVE = 0x11FCF0000, STAGE = 0x1C8C04000, MARKER = 0x1028D0F00;
constexpr uint32_t STUB_WORD0 = 0xD28AC710, HANDLER_BRANCH = 0x17FFFF4C;
constexpr uint32_t STAGE_MAGIC = 0x50415436, STAGE_DONE = 0x50414F36, STAGE_DONE_ERR = 0x50414536;
constexpr uint32_t MARK_MAGIC = 0x314D424C;  // "LBM1"
constexpr size_t MAX_OPS = 1800;

struct MenuTable {  // order: kRowsListNtsc ... kRowsWhite24
  uint64_t stock, ring, limit;
  uint32_t bytes;
  std::vector<uint64_t> ptrs;
  bool ui;
  bool always;  // moved even without new entries, so the first pointer tells that modes are on
};
const std::vector<MenuTable>& tables() {
  static const std::vector<MenuTable> t = {
      {0x10FA00338, 0x1028CF000, 0x1028CFA00, 0x4C0, {0x11CB4AA68}, true, true},
      {0x11E7570E0, 0x1028CFA00, 0x1028D0000, 332, {0x11D001B00, 0x11D001D50}, false, true},
      {0x10FA00808, 0x1028D0000, 0x1028D0A00, 0x2A0, {0x11CB4AA30}, true, true},
      {0x11E757230, 0x1028D0A00, MARKER, 212, {0x11D001AF0, 0x11D001D40}, false, true},
      {0x10FA000C8, 0x1028D1000, 0x1028D1A00, 0x260, {0x11CB4A9F8}, true, false},
      {0x11E757060, 0x1028D1A00, 0x1028D2000, 124, {0x11D001AF8, 0x11D001D48}, false, false},
  };
  return t;
}

struct W { uint64_t addr; uint32_t val; bool half; };

void put32(std::vector<uint8_t>& b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i)));
}

// Reads back every byte of a staged buffer or program before op 0x66 may run. With `repair`,
// halfwords that read back wrong are written again and checked again (up to 3 rounds), so one
// write lost to a USB timeout does not throw away the whole upload.
Status verify_bytes(Link& link, uint64_t va, const std::vector<uint8_t>& want, const std::string& label,
                    float p0, float p1, const StepProgress& progress, bool repair = false) {
  constexpr size_t kChunk = 64;
  std::vector<size_t> bad;  // byte offsets of halfwords that differ
  auto mismatch = [&](size_t off) {
    return err("Readback mismatch while " + label + " at " + hex(va + off, 9) + " (byte " + std::to_string(off) +
               " of " + std::to_string(want.size()) + ")");
  };
  for (size_t off = 0; off < want.size(); off += kChunk) {
    size_t n = std::min(kChunk, want.size() - off);
    auto got = link.read_bytes(va + off, n);
    if (!got) return err("Readback failed while " + label + " at " + hex(va + off, 9) + ": " + got.error());
    if (got->size() != n)
      return err("Short readback while " + label + " at " + hex(va + off, 9));
    for (size_t i = 0; i < n; ++i) {
      if ((*got)[i] == want[off + i]) continue;
      if (!repair) return mismatch(off + i);
      size_t h = (off + i) & ~size_t(1);
      if (bad.empty() || bad.back() != h) bad.push_back(h);
    }
    if (progress) {
      size_t done = off + n;
      progress(label + " (" + std::to_string(done) + " / " + std::to_string(want.size()) + " B)",
               p0 + (p1 - p0) * float(done) / float(std::max<size_t>(1, want.size())));
    }
  }
  auto half = [&](size_t h) { return uint16_t(want[h] | (h + 1 < want.size() ? want[h + 1] : 0) << 8); };
  for (int round = 0; round < 3 && !bad.empty(); ++round) {
    if (progress) progress(label + ": writing " + std::to_string(bad.size()) + " halfwords again", p1);
    std::vector<size_t> still;
    for (size_t h : bad) {
      LB_TRY(link.write16(va + h, half(h)));
      auto r = link.read16(va + h);
      if (!r) return err("Readback failed while " + label + " at " + hex(va + h, 9) + ": " + r.error());
      if (*r != half(h)) still.push_back(h);
    }
    bad.swap(still);
  }
  if (!bad.empty()) return mismatch(bad.front());
  return {};
}

uint32_t mask_of(const ModeCatalog& cat, const ModeSet& ids) {
  uint32_t m = 0;
  for (size_t i = 0; i < cat.modes.size() && i < 32; ++i)
    if (ids.count(cat.modes[i].id)) m |= 1u << i;
  return m;
}

// Changes when the generated catalog changes, so marks from another Studio version count as unknown.
uint32_t catalog_id(const ModeCatalog& cat) {
  uint32_t h = 2166136261u;
  auto mix = [&](uint32_t v) { h = (h ^ v) * 16777619u; };
  for (auto& m : cat.modes) {
    for (char c : m.id) mix(uint8_t(c));
    for (auto& [i, v] : m.ops) { mix(uint32_t(cat.cells[i].addr)); mix(v); }
    for (int t = 0; t < kMenuTables; ++t)
      for (auto q : m.rows[t]) mix(uint32_t(t) << 16 | q);
    for (auto& sw : m.swaps) { mix(uint32_t(sw.table) << 16 | sw.offset); mix(sw.word); }
  }
  return h;
}

}  // namespace

Status Camera::read_modes(CameraStatus& s) {
  auto& cat = builtin_modes();
  auto& t = tables()[0];
  auto lo = link_->read32(t.ptrs[0]);
  if (!lo) return err(lo.error());
  s.modes_active = *lo == uint32_t(t.ring);
  s.modes_known = true;
  s.modes.clear();
  if (!s.modes_active) return {};
  uint32_t w[4];
  for (int i = 0; i < 4; ++i) {
    auto r = link_->read32(MARKER + 4 * i);
    if (!r) return err(r.error());
    w[i] = *r;
  }
  s.modes_known = w[0] == MARK_MAGIC && w[1] == ~w[2] && w[3] == catalog_id(cat);
  if (!s.modes_known) return {};
  for (size_t i = 0; i < cat.modes.size() && i < 32; ++i)
    if (w[1] >> i & 1) s.modes.insert(cat.modes[i].id);
  // mode_lab.py rewrites the same menu table without touching the marker: compare the entries too.
  auto qids = merge_modes(cat, s.modes).rows[kRowsListNtsc];
  for (size_t i = 0; i <= qids.size() && s.modes_known; ++i) {
    auto r = link_->read32(t.ring + t.bytes + i * 16);
    if (!r) return err(r.error());
    s.modes_known = *r == (i < qids.size() ? 0x01010000u | qids[i] : 0xFFFFu);
  }
  if (!s.modes_known) s.modes.clear();
  return {};
}

Status Camera::check_modes_possible(uint32_t* word0_out, uint32_t* handler_out) {
  auto rd = [&](uint64_t va, uint32_t& out) -> Status {
    auto r = link_->read32(va);
    if (!r) return err(r.error());
    out = *r;
    return {};
  };
  uint32_t site_a = 0, word0 = 0, handler = 0;
  LB_TRY(rd(SITEA_VA, site_a));
  LB_TRY(rd(CAVE, word0));
  LB_TRY(rd(OP66_VA, handler));
  if (site_a != SITEA_STOCK)
    return err("Lightbulb OS is running or armed. Recording modes need a freshly started camera: take the battery out for 5 seconds, "
               "then connect in Service Mode without starting Lightbulb.");
  if (handler != OP66_STOCK && handler != HANDLER_BRANCH) return err("The camera is in an unknown state. Take the battery out for 5 seconds.");
  if (word0 != 0 && word0 != STUB_WORD0)
    return err("Another program is in the camera's memory (Lightbulb was started before). Take the battery out for 5 seconds, then set the modes first.");
  if (word0 == 0 && handler != OP66_STOCK) return err("The camera is in an unknown state. Take the battery out for 5 seconds.");
  if (word0_out) *word0_out = word0;
  if (handler_out) *handler_out = handler;
  return {};
}

Result<int> Camera::set_modes(const ModeSet& ids, const Selections& patches, bool dry_run,
                              bool unarm_when_empty, const StepProgress& progress) {
  auto prog = [&](const std::string& s, float f) { if (progress) progress(s, f); };
  auto& cat = builtin_modes();
  if (auto e = selection_conflict_error(cat_, cat, patches, ids); !e.empty()) return err(e);
  prog("Checking camera state", 0.02f);
  auto pre = check_preconditions();
  if (!pre) return err(pre.error());
  if (!pre->ok) return err("Camera check failed. " + pre->explain());
  CameraStatus now;
  LB_TRY(read_modes(now));
  if (!now.modes_active && ids.empty()) return 0;

  // Cells to write: those of the picked modes, and those to give back.
  auto merged = merge_modes(cat, ids);
  std::set<int> touch;
  for (auto& [i, v] : merged.cells) touch.insert(i);
  if (now.modes_active && !now.modes_known)
    for (int i = 0; i < int(cat.cells.size()); ++i) touch.insert(i);
  else
    for (auto& [i, v] : merge_modes(cat, now.modes).cells) touch.insert(i);

  std::map<std::pair<bool, uint64_t>, uint32_t> patched;  // what the ordinary patches want
  std::map<uint64_t, std::set<uint32_t>> known;           // values a code cell may hold
  for (auto& p : cat_.patches) {
    int on = 0;
    for (auto& [id, c] : patches)
      if (id == p.id) on = c;
    for (int c = 0; c < int(p.choices.size()); ++c)
      for (auto& op : p.choices[c].ops)
        for (int k = 0; k < op.count; ++k) {
          uint64_t a = op.addr + uint64_t(k) * op.effective_stride();
          if (op.kind == OpKind::Code32) known[a].insert(op.val);
          if (c == on && c > 0) patched[{is16(op.kind), a}] = op.val;
        }
  }
  for (auto& m : cat.modes)
    for (auto& [i, v] : m.ops)
      if (cat.cells[i].kind == OpKind::Code32) known[cat.cells[i].addr].insert(v);

  std::vector<W> writes;
  std::map<int, uint32_t> target;  // touched cell -> the value it gets
  for (int i : touch) {
    auto& c = cat.cells[i];
    if (!addr_allowed(c.kind, c.addr)) return err("Blocked address " + hex(c.addr, 9) + " in a recording mode");
    uint32_t v = c.stock;
    if (auto m = merged.cells.find(i); m != merged.cells.end()) v = m->second;
    else if (auto p = patched.find({is16(c.kind), c.addr}); p != patched.end()) v = p->second;
    writes.push_back({c.addr, v, is16(c.kind)});
    target[i] = v;
  }

  // Recording menu: copy the stock tables and add our entries, or point back at the stock tables.
  std::vector<uint8_t> copies;
  uint32_t n_copies = 0;
  for (size_t ti = 0; ti < tables().size(); ++ti) {
    auto& t = tables()[ti];
    auto& rows = merged.rows[ti];
    bool moved = !ids.empty() && (t.always || !rows.empty());
    uint64_t target = moved ? t.ring : t.stock;
    if (moved) {
      put32(copies, uint32_t(t.ring));
      put32(copies, uint32_t(t.stock));
      put32(copies, t.bytes);
      ++n_copies;
      uint64_t a = t.ring + t.bytes;
      auto add = [&](uint32_t v) { writes.push_back({a, v, false}); a += 4; };
      for (auto q : rows) {
        if (t.ui) { add(0x01010000u | q); add(0); add(0); add(0); }
        else add(q | uint32_t(0x8000 | q) << 16);
      }
      if (t.ui) { add(0xFFFF); add(0); add(0); add(0); }
      else add(0xFFFFFFFF);
      if (a > t.limit) return err("Too many recording modes for the camera menu");
      // After the copy (the stub copies before it writes): 4:2:2 twins point at the mode's entry.
      for (auto& sw : merged.swaps)
        if (sw.table == int(ti) && sw.offset < t.bytes) writes.push_back({t.ring + sw.offset, sw.word, false});
    }
    for (auto p : t.ptrs) {
      writes.push_back({p, uint32_t(target), false});
      writes.push_back({p + 4, uint32_t(target >> 32), false});
    }
  }
  uint32_t mask = mask_of(cat, ids);
  writes.push_back({MARKER, ids.empty() ? 0 : MARK_MAGIC, false});
  writes.push_back({MARKER + 4, mask, false});
  writes.push_back({MARKER + 8, ~mask, false});
  writes.push_back({MARKER + 12, catalog_id(cat), false});
  for (auto& w : writes)
    if (!w.half && (w.addr >= 0x1C8C00000 || (w.addr >= 0x1028CF000 && w.addr < 0x1028D2000)) &&
        !addr_allowed(OpKind::Dram32, w.addr))
      return err("Blocked address " + hex(w.addr, 9));
  if (writes.size() > MAX_OPS) return err("Too many changes for one step (" + std::to_string(writes.size()) + ")");
  if (dry_run) return int(writes.size());

  // Nothing is written unless the camera is in a state we know.
  auto rd = [&](uint64_t va, uint32_t& out) -> Status {
    auto r = link_->read32(va);
    if (!r) return err(r.error());
    out = *r;
    return {};
  };
  uint32_t word0 = 0, handler = 0;
  LB_TRY(check_modes_possible(&word0, &handler));
  // What the camera holds right now at entries that may already have their value. A staged op
  // costs 8 bytes of op 0x76 writes and op 0x75 readback (8 commands); a read costs 1.
  std::map<std::pair<uint64_t, bool>, uint32_t> holds;  // (addr, 16-bit) -> value
  auto read_into = [&](uint64_t a, bool half) -> Status {
    if (half) {
      auto r = link_->read16(a);
      if (!r) return err(r.error());
      holds[{a, true}] = *r;
    } else {
      uint32_t v = 0;
      LB_TRY(rd(a, v));
      holds[{a, false}] = v;
    }
    return {};
  };
  // Menu pointers: checked to be stock before the menu is first moved; otherwise their hi word
  // never changes and the lo word usually doesn't.
  for (auto& t : tables())
    for (auto p : t.ptrs) {
      LB_TRY(read_into(p, false));
      LB_TRY(read_into(p + 4, false));
      uint64_t cur = uint64_t(holds[{p + 4, false}]) << 32 | holds[{p, false}];
      if (!now.modes_active && cur != t.stock) return err("The camera's recording menu isn't stock at " + hex(p, 9));
    }
  size_t code_total = 0;
  for (int i : touch)
    if (cat.cells[i].kind == OpKind::Code32) ++code_total;
  size_t code_checked = 0;
  for (int i : touch) {
    auto& c = cat.cells[i];
    if (c.kind != OpKind::Code32) continue;
    ++code_checked;
    if (code_total > 0 && ((code_checked & 3) == 1 || code_checked == code_total))
      prog("Checking code anchors (" + std::to_string(code_checked) + "/" + std::to_string(code_total) + ")",
           0.05f + 0.07f * float(code_checked) / float(code_total));
    LB_TRY(read_into(c.addr, false));
    uint32_t cur = holds[{c.addr, false}];
    if (cur != c.stock && !known[c.addr].count(cur))
      return err("Unexpected code at " + hex(c.addr, 9) + " (" + hex(cur) + "). Nothing was changed.");
  }
  // Other cells are read only where they most likely hold their value already: set by a mode
  // that stays on, or left stock (or as a patch that stays on set it) and staying that way.
  auto before = merge_modes(cat, now.modes).cells;  // empty when the modes on the camera are unknown
  std::vector<int> likely;
  for (int i : touch) {
    auto& c = cat.cells[i];
    if (c.kind == OpKind::Code32) continue;
    uint32_t was = c.stock;
    if (auto m = before.find(i); m != before.end()) was = m->second;
    else if (auto p = patched.find({is16(c.kind), c.addr}); p != patched.end()) was = p->second;
    if (was == target[i]) likely.push_back(i);
  }
  for (size_t k = 0; k < likely.size(); ++k) {
    auto& c = cat.cells[likely[k]];
    if ((k & 15) == 0 || k + 1 == likely.size())
      prog("Checking current values (" + std::to_string(k + 1) + "/" + std::to_string(likely.size()) + ")",
           0.12f + 0.06f * float(k + 1) / float(likely.size()));
    LB_TRY(read_into(c.addr, is16(c.kind)));
  }
  // Entries that already hold their value need no stage entry. The stub still ends every
  // commit with ic ialluis, and every staged code cell is read back after the commit.
  std::set<uint64_t> unchanged;  // code not staged, so not read back afterwards either
  std::erase_if(writes, [&](const W& w) {
    auto it = holds.find({w.addr, w.half});
    bool same = it != holds.end() && it->second == w.val;
    if (same && !w.half) unchanged.insert(w.addr);
    return same;
  });

  LB_TRY(ready_commit_program(word0, handler, 0.18f, 0.37f, progress));

  (void)unarm_when_empty;  // Keep OP66_VA armed until battery pull to avoid ARM64 I-cache poison.
  std::vector<uint8_t> buf;
  put32(buf, STAGE_MAGIC);
  put32(buf, uint32_t(writes.size()));
  put32(buf, 0);
  put32(buf, n_copies);
  buf.insert(buf.end(), copies.begin(), copies.end());
  for (auto& w : writes) {
    put32(buf, uint32_t(w.addr) | (w.half ? 1 : 0));
    put32(buf, w.val);
  }
  LB_TRY(run_stage(buf, writes.size(), "mode writes", "the recording modes", ". Take the battery out for 5 seconds.",
                   0.38f, 0.85f, progress));
  prog("Verifying mode state", 0.86f);
  CameraStatus after;
  LB_TRY(read_modes(after));
  if (after.modes_active == ids.empty() || !after.modes_known || after.modes != ids)
    return err("The recording modes did not read back correctly. Take the battery out for 5 seconds.");
  size_t code_verified = 0;
  for (int i : touch) {
    auto& c = cat.cells[i];
    if (c.kind != OpKind::Code32) continue;
    ++code_verified;
    if (unchanged.count(c.addr)) continue;
    if (code_total > 0 && ((code_verified & 3) == 1 || code_verified == code_total))
      prog("Verifying code (" + std::to_string(code_verified) + "/" + std::to_string(code_total) + ")",
           0.88f + 0.11f * float(code_verified) / float(code_total));
    uint32_t cur = 0;
    LB_TRY(rd(c.addr, cur));
    auto m = merged.cells.find(i);
    auto p = patched.find({false, c.addr});
    if (cur != (m != merged.cells.end() ? m->second : p != patched.end() ? p->second : c.stock))
      return err("A change did not read back correctly at " + hex(c.addr, 9) + ". Take the battery out for 5 seconds.");
  }
  prog("Modes applied", 1.0f);
  return int(writes.size());
}

// Puts the commit program in the cave and arms op 0x66. Every byte is read back after an upload,
// and once per link epoch (USB session) when it was already there; check_modes_possible still
// checks its first word every time.
Status Camera::ready_commit_program(uint32_t word0, uint32_t handler, float p0, float p1,
                                    const StepProgress& progress) {
  auto prog = [&](const std::string& s, float f) { if (progress) progress(s, f); };
  auto& cat = builtin_modes();
  const float mid = p0 + (p1 - p0) * 0.6f;
  bool uploaded = false;
  if (word0 == 0) {
    stub_ok_ = false;
    LB_TRY(link_->write_block(CAVE, cat.stub, [&](size_t done, size_t total) {
      if ((done & 15) == 0 || done == total)
        prog("Uploading commit stub (" + std::to_string(done) + " / " + std::to_string(total) + " B)",
             p0 + (mid - p0) * float(done) / float(std::max<size_t>(1, total)));
    }));
    uploaded = true;
  }
  if (!stub_ok_ || stub_epoch_ != link_->epoch()) {
    // Only a program that has never run is patched in place: one that ran may be in the I-cache.
    uint64_t ep = link_->epoch();
    LB_TRY(verify_bytes(*link_, CAVE, cat.stub, "Verifying commit stub", uploaded ? mid : p0, p1, progress,
                        /*repair=*/uploaded));
    stub_ok_ = true;
    stub_epoch_ = ep;
  }
  if (handler != HANDLER_BRANCH) {
    prog("Arming commit handler", p1);
    LB_TRY(link_->write32(OP66_VA, HANDLER_BRANCH));
    auto h = link_->read32(OP66_VA);
    if (!h) return err(h.error());
    if (*h != HANDLER_BRANCH) return err("Could not prepare the camera. Nothing was changed.");
  }
  return {};
}

// Writes the stage, reads every byte back (writing halfwords that came back wrong again), runs
// op 0x66 and checks the program's report.
Status Camera::run_stage(const std::vector<uint8_t>& buf, size_t n_ops, const std::string& staged,
                         const std::string& what, const std::string& if_failed, float p0, float p1,
                         const StepProgress& progress) {
  auto prog = [&](const std::string& s, float f) { if (progress) progress(s, f); };
  const float mid = p0 + (p1 - p0) * 0.55f, run_at = p0 + (p1 - p0) * 0.92f;
  LB_TRY(link_->write_block(STAGE, buf, [&](size_t done, size_t total) {
    if ((done & 31) == 0 || done == total)
      prog("Staging " + staged + " (" + std::to_string(done) + " / " + std::to_string(total) + " B)",
           p0 + (mid - p0) * float(done) / float(std::max<size_t>(1, total)));
  }));
  // Every byte of the address/value list is checked before op 0x66 runs.
  if (auto v = verify_bytes(*link_, STAGE, buf, "Verifying stage buffer", mid, run_at, progress, /*repair=*/true); !v) {
    (void)link_->write32(STAGE, 0);  // disarm magic so nothing can execute
    return err(v.error() + ". Aborted before running op 0x66; nothing was applied.");
  }
  prog("Committing " + std::to_string(n_ops) + " writes & flushing caches", run_at);
  const bool stub_was_ok = stub_ok_;
  stub_ok_ = false;  // until the program reports back
  auto run = link_->run_op66();  // the answer may get lost; the report below decides
  auto rd = [&](uint64_t va, uint32_t& out) -> Status {
    auto r = link_->read32(va);
    if (!r) return err(r.error());
    out = *r;
    return {};
  };
  // The program writes DONE only after its last op, so the applied count is read only on failure.
  uint32_t done = 0, applied = uint32_t(n_ops);
  LB_TRY(rd(STAGE + 8, done));
  if (done != STAGE_DONE) LB_TRY(rd(STAGE + 12, applied));
  if (done == STAGE_DONE_ERR)
    return err("The camera commit stub rejected an out-of-range address (PAE6, " + std::to_string(applied) + " of " +
               std::to_string(n_ops) + ")" + if_failed);
  if (done != STAGE_DONE || applied != n_ops)
    return err("The camera did not confirm " + what + " (" + hex(done) + ", " + std::to_string(applied) + " of " +
               std::to_string(n_ops) + ")" + (run ? "" : ": " + run.error()) + if_failed);
  stub_ok_ = stub_was_ok;  // still tied to the epoch it was read back in
  return {};
}

Status Camera::commit_stub_writes(const std::vector<StubWrite>& writes, bool unarm_after,
                                  const StepProgress& progress, const uint32_t* checked) {
  auto prog = [&](const std::string& s, float f) { if (progress) progress(s, f); };
  if (writes.empty()) return {};
  if (writes.size() > MAX_OPS) return err("Too many changes for one commit step");
  prog("Preparing cache-flush stub", 0.05f);
  uint32_t word0 = 0, handler = 0;
  if (checked) {  // the caller ran check_modes_possible in this operation
    word0 = checked[0];
    handler = checked[1];
  } else {
    LB_TRY(check_modes_possible(&word0, &handler));
  }
  LB_TRY(ready_commit_program(word0, handler, 0.08f, 0.38f, progress));
  (void)unarm_after;  // Keep OP66_VA armed until battery pull to avoid ARM64 I-cache poison.
  std::vector<uint8_t> buf;
  put32(buf, STAGE_MAGIC);
  put32(buf, uint32_t(writes.size()));
  put32(buf, 0);
  put32(buf, 0);
  for (auto& w : writes) {
    put32(buf, uint32_t(w.addr) | (w.half ? 1 : 0));
    put32(buf, w.val);
  }
  LB_TRY(run_stage(buf, writes.size(), "code patch", "the code commit", ".", 0.40f, 0.98f, progress));
  prog("Caches flushed", 1.0f);
  return {};
}

}  // namespace lb

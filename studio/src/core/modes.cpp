#include "core/modes.h"

#include <algorithm>
#include <stdexcept>

#include "lb_assets.h"
#include "nlohmann/json.hpp"

namespace lb {

using nlohmann::json;

const RecMode* ModeCatalog::find(const std::string& id) const {
  for (auto& m : modes)
    if (m.id == id) return &m;
  return nullptr;
}

const ModeCell* ModeCatalog::cell(OpKind k, uint64_t addr) const {
  for (auto& c : cells)
    if (c.addr == addr && is16(c.kind) == is16(k)) return &c;
  return nullptr;
}

Result<ModeCatalog> parse_modes(const std::string& text) {
  try {
    json j = json::parse(text);
    ModeCatalog c;
    std::string hexs = j.at("stub");
    for (size_t i = 0; i + 1 < hexs.size(); i += 2) c.stub.push_back(uint8_t(std::stoul(hexs.substr(i, 2), nullptr, 16)));
    for (auto& jc : j.at("cells")) {
      auto k = parse_kind(jc.at(0));
      if (!k) return err("Unknown cell kind in modes");
      c.cells.push_back({*k, jc.at(1).get<uint64_t>(), jc.at(2).get<uint32_t>()});
    }
    for (auto& jm : j.at("modes")) {
      RecMode m;
      m.id = jm.at("id");
      m.name = jm.at("name");
      m.desc = jm.at("desc");
      m.tested = jm.at("tested");
      m.sensor = jm.at("sensor");
      m.stock_impact = jm.value("stock_impact", "");
      for (auto& e : jm.at("entries"))
        m.entries.push_back({e.at("size"), e.at("fps"), e.at("codec"), e.at("label"), e.at("mbps").get<int>()});
      m.group = jm.at("group");
      m.rows = jm.at("rows").get<MenuRows>();
      for (auto& s : jm.value("swaps", json::array())) {
        MenuSwap w{s.at(0).get<int>(), s.at(1).get<uint32_t>(), s.at(2).get<uint32_t>()};
        if (w.table < 0 || w.table >= kMenuTables || (w.offset & 15) != 0) return err("Mode " + m.id + " has a bad menu swap");
        m.swaps.push_back(w);
      }
      for (auto& o : jm.at("ops")) {
        int i = o.at(0);
        if (i < 0 || i >= int(c.cells.size())) return err("Mode " + m.id + " uses an unknown cell");
        m.ops.push_back({i, o.at(1).get<uint32_t>()});
      }
      c.modes.push_back(std::move(m));
    }
    return c;
  } catch (const std::exception& e) {
    return err(std::string("Modes JSON is invalid: ") + e.what());
  }
}

const ModeCatalog& builtin_modes() {
  static const ModeCatalog cat = [] {
    auto b = lb::assets::modes_json();
    auto r = parse_modes(std::string(reinterpret_cast<const char*>(b.data()), b.size()));
    if (!r) throw std::runtime_error(r.error());
    return std::move(r.value());
  }();
  return cat;
}

// Cells that only change framing (sensor crop) or the live view.
// Cells that only change the live view. The sensor crop table starts at 0x1_1EAB_EFE0 and is not
// soft: a mode that loses a crop records the other mode's sensor area at its own size.
static bool soft_cell(uint64_t a) {
  if (a >= 0x11EABEF00 && a < 0x11EABEFE0) return true;
  if (a >= 0x11EAC99E0 && a < 0x11EAC9A40) return true;
  if ((a >= 0x11D325440 && a < 0x11D325480) || (a >= 0x11D363B50 && a < 0x11D363BC4)) return true;
  for (uint64_t lo : {0x11D14E320ull, 0x11D14F818ull, 0x11D158438ull, 0x11D15BC30ull, 0x11D253020ull, 0x11D2F5770ull,
                      0x11D2F5760ull, 0x11D328800ull})
    if (a == lo || a == lo + 4) return true;
  return a == 0x11D153D54 || a == 0x11D153DA4 || a == 0x11D153DAC || a == 0x11D153CB0;
}

ModeMerge merge_modes(const ModeCatalog& cat, const ModeSet& ids) {
  ModeMerge out;
  std::map<int, const RecMode*> owner;
  std::array<std::map<uint16_t, const RecMode*>, kMenuTables> qid_owner;
  std::map<std::pair<int, uint32_t>, std::pair<uint32_t, const RecMode*>> swap_owner;  // (table, offset)
  for (auto& m : cat.modes) {
    if (!ids.count(m.id)) continue;
    std::map<const RecMode*, bool> clash;  // winner -> hard
    for (auto& [i, v] : m.ops) {
      auto [it, fresh] = owner.try_emplace(i, &m);
      if (fresh) out.cells[i] = v;
      else if (out.cells[i] != v) clash[it->second] |= !soft_cell(cat.cells[i].addr);
    }
    for (int t = 0; t < kMenuTables; ++t)
      for (auto q : m.rows[t]) {
        auto [it, fresh] = qid_owner[t].try_emplace(q, &m);
        if (fresh) out.rows[t].push_back(q);
        else if (it->second != &m) clash[it->second] = true;
      }
    for (auto& sw : m.swaps) {
      auto [it, fresh] = swap_owner.try_emplace({sw.table, sw.offset}, sw.word, &m);
      if (fresh) out.swaps.push_back(sw);
      else if (it->second.first != sw.word) clash[it->second.second] = true;
    }
    for (auto& w : cat.modes)
      if (auto it = clash.find(&w); it != clash.end()) out.conflicts.push_back({w.id, m.id, it->second});
  }
  return out;
}

std::vector<std::string> hard_conflicts(const ModeCatalog& cat, const std::string& id) {
  std::vector<std::string> out;
  for (auto& m : cat.modes) {
    if (m.id == id) continue;
    for (auto& c : merge_modes(cat, {id, m.id}).conflicts)
      if (c.hard) {
        out.push_back(m.id);
        break;
      }
  }
  return out;
}

std::string modes_conflict_error(const ModeCatalog& cat, const ModeSet& ids) {
  for (auto& c : merge_modes(cat, ids).conflicts) {
    if (!c.hard) continue;
    auto name = [&](const std::string& id) { auto m = cat.find(id); return "\"" + (m ? m->name : id) + "\""; };
    return name(c.winner) + " and " + name(c.loser) +
           " can't be on together: they need the same camera settings with different values. Switch one off. Nothing was changed.";
  }
  return {};
}

namespace {
// The bytes a write sets: address -> (value, bits it decides). MMIO is a separate address space.
using ByteMap = std::map<uint64_t, std::pair<uint8_t, uint8_t>>;
void add_bytes(ByteMap& b, OpKind k, uint64_t addr, uint32_t val, uint32_t clear_mask) {
  bool rmw = k == OpKind::Dram32Rmw || k == OpKind::Mmio32Rmw;
  if (k == OpKind::Mmio32 || k == OpKind::Mmio32Rmw) addr |= 1ull << 63;
  for (int i = 0; i < (is16(k) ? 2 : 4); ++i) {
    auto bits = uint8_t(rmw ? ((clear_mask | val) >> (8 * i)) : 0xFF);
    if (bits) b[addr + uint64_t(i)] = {uint8_t(val >> (8 * i)), bits};
  }
}
ByteMap choice_bytes(const Patch& p, int choice) {
  ByteMap b;
  if (choice <= 0 || choice >= int(p.choices.size())) return b;
  for (auto& op : p.choices[choice].ops)
    for (int k = 0; k < op.count; ++k) add_bytes(b, op.kind, op.addr + uint64_t(k) * op.effective_stride(), op.val, op.clear_mask);
  return b;
}
ByteMap mode_bytes(const ModeCatalog& cat, const RecMode& m) {
  ByteMap b;
  for (auto& [i, v] : m.ops) add_bytes(b, cat.cells[i].kind, cat.cells[i].addr, v, 0);
  return b;
}
bool bytes_clash(const ByteMap& a, const ByteMap& b) {
  for (auto& [addr, vb] : a)
    if (auto it = b.find(addr); it != b.end() && ((vb.first ^ it->second.first) & vb.second & it->second.second)) return true;
  return false;
}
}  // namespace

std::vector<std::string> patch_mode_conflicts(const ModeCatalog& cat, const Patch& p, int choice) {
  std::vector<std::string> out;
  auto pb = choice_bytes(p, choice);
  if (pb.empty()) return out;
  for (auto& m : cat.modes)
    if (bytes_clash(pb, mode_bytes(cat, m))) out.push_back(m.id);
  return out;
}

bool patches_clash(const Patch& a, int choice_a, const Patch& b, int choice_b) {
  return a.id != b.id && bytes_clash(choice_bytes(a, choice_a), choice_bytes(b, choice_b));
}

std::string selection_conflict_error(const Catalog& pc, const ModeCatalog& mc, const PatchPicks& picks, const ModeSet& modes) {
  if (auto e = modes_conflict_error(mc, modes); !e.empty()) return e;
  auto label = [](const Patch& p, int c) { return "\"" + p.name + ": " + p.choices[c].label + "\""; };
  const std::string tail = " can't be on together: they need the same camera settings with different values. Switch one off. Nothing was changed.";
  for (size_t i = 0; i < picks.size(); ++i) {
    auto* p = pc.find(picks[i].first);
    int c = picks[i].second;
    if (!p || c <= 0 || c >= int(p->choices.size())) continue;
    for (auto& id : patch_mode_conflicts(mc, *p, c))
      if (modes.count(id)) return label(*p, c) + " and \"" + mc.find(id)->name + "\"" + tail;
    for (size_t j = i + 1; j < picks.size(); ++j) {
      auto* q = pc.find(picks[j].first);
      int d = picks[j].second;
      if (q && d > 0 && d < int(q->choices.size()) && patches_clash(*p, c, *q, d)) return label(*p, c) + " and " + label(*q, d) + tail;
    }
  }
  return {};
}

bool patch_shares_cells(const ModeCatalog& cat, const ModeSet& ids, const Patch& p, int choice) {
  if (choice <= 0 || choice >= int(p.choices.size())) return false;
  auto merged = merge_modes(cat, ids);
  std::set<uint64_t> addrs;
  for (auto& [i, v] : merged.cells) addrs.insert(cat.cells[i].addr);
  for (auto& op : p.choices[choice].ops)
    for (int k = 0; k < op.count; ++k)
      if (addrs.count(op.addr + uint64_t(k) * op.effective_stride())) return true;
  return false;
}

}  // namespace lb

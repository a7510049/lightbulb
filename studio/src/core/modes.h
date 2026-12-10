// Extra recording modes, generated from s5ii_os/tools/mode_lab.py by tools/gen_modes.py.
// Modes add up: the cells of all picked modes are merged and written in one go.
#pragma once

#include <array>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/catalog.h"

namespace lb {

struct ModeCell { OpKind kind; uint64_t addr; uint32_t stock; };

// One entry in the camera's recording list.
struct ModeEntry {
  std::string size, fps, codec, label;  // label: text in the list
  int mbps = 0;
};

// Menu tables in the camera: list and whitelist for 59.94, 50 and 24 Hz. An entry needs both;
// ProRes lists already contain theirs, so those modes only add to the whitelists.
enum { kRowsListNtsc, kRowsWhiteNtsc, kRowsListPal, kRowsWhitePal, kRowsList24, kRowsWhite24, kMenuTables };
using MenuRows = std::array<std::vector<uint16_t>, kMenuTables>;
// A row of a copied stock list that gets a new word while the mode is on. The 4:2:2 twin of an entry a
// mode adds shows the same text but keeps its stock size, and records a green picture.
struct MenuSwap { int table; uint32_t offset, word; };

struct RecMode {
  std::string id, name, desc, sensor, stock_impact;
  std::string group;  // RECORDING MODES, ALL-INTRA or PRORES
  std::vector<ModeEntry> entries;
  bool tested = false;
  MenuRows rows;                               // entries added to the camera's menu tables
  std::vector<MenuSwap> swaps;                 // stock list rows pointed at the mode's own entry
  std::vector<std::pair<int, uint32_t>> ops;   // cell index -> value
};

struct ModeCatalog {
  std::vector<uint8_t> stub;  // the commit program from mode_lab
  std::vector<ModeCell> cells;
  std::vector<RecMode> modes;  // earlier modes win shared cells
  const RecMode* find(const std::string& id) const;
  const ModeCell* cell(OpKind k, uint64_t addr) const;
};

Result<ModeCatalog> parse_modes(const std::string& json_text);
const ModeCatalog& builtin_modes();

// `winner` keeps its value. hard: both need the same sensor, scaler, size code or menu entry with
// different values. Such modes can't be on together: the loser still writes its other cells and
// breaks the winner too (6K XPan 60p with 3K Open Gate 60p kept recording after Stop).
// Otherwise only the live view may be off.
struct ModeConflict { std::string winner, loser; bool hard; };

struct ModeMerge {
  std::map<int, uint32_t> cells;  // cell index -> value
  MenuRows rows;
  std::vector<MenuSwap> swaps;
  std::vector<ModeConflict> conflicts;
};
using ModeSet = std::set<std::string>;
ModeMerge merge_modes(const ModeCatalog& cat, const ModeSet& ids);

// Modes that can't be on together with `id` (hard conflicts), in catalog order.
std::vector<std::string> hard_conflicts(const ModeCatalog& cat, const std::string& id);
// Why these modes can't be on together; empty when they can.
std::string modes_conflict_error(const ModeCatalog& cat, const ModeSet& ids);

// Do this patch choice and these modes write the same cells?
bool patch_shares_cells(const ModeCatalog& cat, const ModeSet& ids, const Patch& p, int choice);

// A patch choice can't be on together with a mode, or with another patch's choice, when both set the
// same memory to different values: like two modes, the one that loses still writes the rest of its
// cells (CinemaScope 4K 48/60p rebuilds the 4K entries that 3K Open Gate 50/60p uses).
using PatchPicks = std::vector<std::pair<std::string, int>>;  // (patch id, choice), like Selections
std::vector<std::string> patch_mode_conflicts(const ModeCatalog& cat, const Patch& p, int choice);
bool patches_clash(const Patch& a, int choice_a, const Patch& b, int choice_b);
// Why these patch choices and modes can't be on together; empty when they can. Covers modes too.
std::string selection_conflict_error(const Catalog& pc, const ModeCatalog& mc, const PatchPicks& picks, const ModeSet& modes);

}  // namespace lb

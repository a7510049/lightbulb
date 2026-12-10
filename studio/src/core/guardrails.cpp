#include "core/guardrails.h"

namespace lb {
namespace {
struct Range { uint64_t lo, hi; };

constexpr Range kCodeWindows[] = {
    {0x11CB4A2A0, 0x11CB4A2E0},
    {0x11CE59DD0, 0x11CE5A0D0}, {0x11CF7F9B4, 0x11CF7F9B8},
    {0x11D064EC8, 0x11D064ECC}, {0x11D064F08, 0x11D064F0C},
    {0x11D14E300, 0x11D14E340}, {0x11D14F800, 0x11D14F840},
    {0x11D153B70, 0x11D153E00}, {0x11D157B20, 0x11D157B50}, {0x11D158420, 0x11D158450},
    {0x11D15AF40, 0x11D15AF60}, {0x11D15BC20, 0x11D15BC50},
    {0x11D217654, 0x11D217658},  // pq_3dnr.c weight read (tdnr_wght_max, B25)
    {0x11D253010, 0x11D253050}, {0x11D2AC41C, 0x11D2AC428}, {0x11D2ACA20, 0x11D2ACE00}, {0x11D2AEA10, 0x11D2AEA50},
    {0x11D2AEE70, 0x11D2AEE90},
    {0x11D2F5750, 0x11D2F5780}, {0x11D325440, 0x11D325480}, {0x11D3287E0, 0x11D328820}, {0x11D363B50, 0x11D363BC4},
    {0x11DA61254, 0x11DA61270}, {0x11DA61530, 0x11DA61590}, {0x11DA698C0, 0x11DA69D00}, {0x11DABEEB0, 0x11DAC0700},
    {0x11DAC09B8, 0x11DAC09BC}, {0x11DAC0ECC, 0x11DAC0ED0}, {0x11DAC11D4, 0x11DAC11D8}, {0x11DAC148C, 0x11DAC1490},
    {0x11DAC1698, 0x11DAC169C},
    {0x11DAC4F44, 0x11DAC4F48},
    {0x11F5372A0, 0x11F5374D0}, {0x11F560AA0, 0x11F560AB0}, {0x11F7A3388, 0x11F7A3398},
    {0x11F8DCD58, 0x11F8DCD68},
};

// No window may overlap 0x10F810000..0x10F916400: the RAM copies the camera can save to
// flash (ow, adj, eep_fix and the 0x10F89xxxx blocks, B24). core_tests checks this.
constexpr Range kDramWindows[] = {
    {0x1028CF000, 0x1028D2000},
    {0x10F9FEF40, 0x10F9FEF80}, {0x10FA00300, 0x10FA00B00}, {0x10FA4EC00, 0x10FA53600},
    {0x110C83000, 0x110CA0000}, {0x1172B0000, 0x117880000}, {0x117D1A510, 0x117D1A538},
    {0x11CB4A9F0, 0x11CB4AA80}, {0x11D001AE0, 0x11D001D60},
    {0x11DC22600, 0x11DC40800}, {0x11DCA7200, 0x11DCAA540}, {0x11DD08000, 0x11DD17800},
    {0x11E757000, 0x11E757400}, {0x11EAB4C00, 0x11EAB4F00}, {0x11EABEF00, 0x11EABF1B0},
    {0x11EAC99E0, 0x11EAC9A40}, {0x11EADA6B0, 0x11EADA840}, {0x11EADAC00, 0x11EADB0F0},
    {0x11F200000, 0x11F2C0000},
    {0x1C8C0C000, 0x1C8C0EC00},
};

// Legacy windows permitted ONLY when restoring already-backed-up stock values from older sessions.
constexpr Range kLegacyRestoreDramWindows[] = {
    {0x10F870000, 0x10F8B0000},
};

template <size_t N>
bool in_any(const Range (&r)[N], uint64_t a) {
  for (auto& x : r)
    if (a >= x.lo && a < x.hi) return true;
  return false;
}
}  // namespace

bool addr_allowed(OpKind kind, uint64_t addr) {
  // The boot-hook cave and its uncached alias are never writable.
  if ((addr >= 0x11FCF0000 && addr < 0x11FD00000) || (addr >= 0x41FCF0000 && addr < 0x41FD00000)) return false;
  switch (kind) {
    case OpKind::Mmio32:
    case OpKind::Mmio32Rmw:
      return addr >= 0x16200000 && addr < 0x164A0000 && (addr & 3) == 0;
    case OpKind::Code32:
      return (addr & 3) == 0 && in_any(kCodeWindows, addr);
    case OpKind::Dram16:
      return (addr & 1) == 0 && in_any(kDramWindows, addr);
    case OpKind::Dram32:
    case OpKind::Dram32Rmw:
      return (addr & 3) == 0 && in_any(kDramWindows, addr);
  }
  return false;
}

bool restore_addr_allowed(OpKind kind, uint64_t addr) {
  if (addr_allowed(kind, addr)) return true;
  if ((addr >= 0x11FCF0000 && addr < 0x11FD00000) || (addr >= 0x41FCF0000 && addr < 0x41FD00000)) return false;
  if (kind == OpKind::Dram16) return (addr & 1) == 0 && in_any(kLegacyRestoreDramWindows, addr);
  if (kind == OpKind::Dram32 || kind == OpKind::Dram32Rmw) return (addr & 3) == 0 && in_any(kLegacyRestoreDramWindows, addr);
  return false;
}

uint64_t to_uncached(uint64_t va) {
  return (va >= 0x100000000ull && va < 0x200000000ull) ? va + kUncachedDelta : va;
}

}  // namespace lb

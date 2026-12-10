#include "core/native_usb_link.h"

#include "core/log.h"
#include "core/native_boot.h"

namespace lb {

namespace {
bool is_mmio(uint64_t va) { return va >= 0x16000000 && va < 0x17000000; }
}  // namespace

Result<std::unique_ptr<NativeUsbLink>> NativeUsbLink::open(LiveConfig cfg, PipeOpener opener,
                                                           S5Protocol::Options opt) {
  std::unique_ptr<NativeUsbLink> link(new NativeUsbLink(std::move(cfg), std::move(opener), std::move(opt)));
  auto p = link->proto();
  if (!p) return err(p.error());
  return link;
}

std::string NativeUsbLink::describe() const { return "Lumix S5 II over USB (native, " + last_pipe_ + ")"; }

Result<S5Protocol*> NativeUsbLink::proto() {
  if (proto_ && proto_->pipe().gone()) proto_.reset();  // replugged: reopen
  if (!proto_) {
    auto pipe = opener_();
    if (!pipe) return err(pipe.error());
    last_pipe_ = (*pipe)->describe();
    proto_ = std::make_unique<S5Protocol>(std::move(*pipe), opt_);
    new_epoch();
  }
  return proto_.get();
}

Result<uint16_t> NativeUsbLink::read16(uint64_t va) {
  if (is_mmio(va)) return Link::read16(va);
  auto idx = s5::index_from_va(va);
  if (!idx) return err(idx.error());
  auto p = proto();
  if (!p) return err(p.error());
  auto r = (*p)->read16_index(*idx);
  if (r) (*p)->pace_read();
  return r;
}

Status NativeUsbLink::write16(uint64_t va, uint16_t val) {
  if (is_mmio(va)) return err("MMIO writes are not available over op 0x76 (" + hex(va) + ")");
  auto idx = s5::index_from_va(va);
  if (!idx) return err(idx.error());
  auto p = proto();
  if (!p) return err(p.error());
  LB_TRY((*p)->write16_index(*idx, val));
  (*p)->pace_write();
  return {};
}

Result<uint32_t> NativeUsbLink::read32(uint64_t va) {
  auto p = proto();
  if (!p) return err(p.error());
  if (is_mmio(va)) return (*p)->read32_48(va);
  if (auto u = s5::uncached48(va, 4); u && (*p)->options().dram_reads_48) {
    // One op 0x48 command on the uncached alias: the same memory op 0x75 reads, in half the commands.
    auto r = (*p)->read32_48(*u);
    if (r) (*p)->pace_read();
    return r;
  }
  auto b = (*p)->read_bytes75(va, 4);
  if (!b) return err(b.error());
  auto& v = *b;
  return uint32_t(v[0]) | uint32_t(v[1]) << 8 | uint32_t(v[2]) << 16 | uint32_t(v[3]) << 24;
}

Result<std::vector<uint8_t>> NativeUsbLink::read_bytes(uint64_t va, size_t len) {
  auto p = proto();
  if (!p) return err(p.error());
  if (auto u = s5::uncached48(va, len); u && (len & 3) == 0 && (*p)->options().dram_reads_48)
    return (*p)->read_bytes48(*u, len);
  return (*p)->read_bytes75(va, len);
}

Status NativeUsbLink::write32(uint64_t va, uint32_t val) {
  if (is_mmio(va)) return err("MMIO writes are not available over op 0x76 (" + hex(va) + ")");
  auto p = proto();
  if (!p) return err(p.error());
  // Like rig.py: halfword writes by index; the 0x4_ alias maps to the same index.
  return (*p)->write_block(va, {uint8_t(val), uint8_t(val >> 8), uint8_t(val >> 16), uint8_t(val >> 24)});
}

Status NativeUsbLink::write32_changed(uint64_t va, uint32_t old_val, uint32_t new_val) {
  if (is_mmio(va)) return err("MMIO writes are not available over op 0x76 (" + hex(va) + ")");
  // Each halfword is its own op 0x76, so leave out the ones that already hold the value.
  bool lo = uint16_t(old_val) != uint16_t(new_val), hi = uint16_t(old_val >> 16) != uint16_t(new_val >> 16);
  if ((va & 3) || (lo && hi)) return write32(va, new_val);
  if (lo) return write16(va, uint16_t(new_val));
  if (hi) return write16(va + 2, uint16_t(new_val >> 16));
  return {};
}

Status NativeUsbLink::write_block(uint64_t va, const std::vector<uint8_t>& data, const ByteProgress& progress) {
  auto p = proto();
  if (!p) return err(p.error());
  return (*p)->write_block(va, data, progress);
}

Status NativeUsbLink::run_op66() {
  auto p = proto();
  if (!p) return err(p.error());
  return (*p)->trigger66(8000);
}

Result<ToolOutput> NativeUsbLink::boot(bool dry_run, bool warm) {
  return boot(dry_run, warm, {});
}

Result<ToolOutput> NativeUsbLink::boot(bool dry_run, bool warm, const StepProgress& progress) {
  if (!dry_run) new_epoch();  // the loader goes into the same cave as the commit program
  // Always use built-in native USB boot when NativeUsbLink is active: faster, zero USB
  // release/reopen churn, and real byte-by-byte progress (HelperLink still uses rig.py).
  if (dry_run) return native::boot_plan();
  auto p = proto();
  if (!p) return err(p.error());
  return native::boot(**p, warm, progress);
}

Result<ToolOutput> NativeUsbLink::rig(RigAction a) {
  new_epoch();
  release();
  return lantern::rig(cfg_, a);
}

Result<ToolOutput> NativeUsbLink::isp_audit(std::string& raw) {
  if (!lantern::check_tools(cfg_)) {
    auto p = proto();
    if (!p) return err(p.error());
    return native::isp_audit(**p, raw);
  }
  release();
  return lantern::isp_audit(cfg_, raw);
}

}  // namespace lb

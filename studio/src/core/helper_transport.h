#pragma once

#include <filesystem>
#include <memory>

#include "core/settings.h"
#include "core/transport.h"
#include "platform/platform.h"

namespace lb {

struct LiveConfig {
  std::filesystem::path repo_root;    // Lightbulb checkout (contains s5ii_os/)
  std::filesystem::path helper_script;
  std::string python;                 // interpreter
  std::filesystem::path tools_dir() const { return os_dir(repo_root) / "tools"; }
};

// Live camera over USB through helper/lb_usb_helper.py (a thin wrapper around the
// existing s5ii_m5_fbscan.S5II transport). One persistent helper process per link.
class HelperLink final : public Link {
 public:
  static Result<std::unique_ptr<HelperLink>> open(const LiveConfig& cfg);
  ~HelperLink() override;

  std::string describe() const override { return "Lumix S5 II over USB (" + backend_ + ")"; }
  bool is_mock() const override { return false; }

  Result<uint32_t> read32(uint64_t va) override;
  Result<std::vector<uint8_t>> read_bytes(uint64_t va, size_t len) override;
  Status write32(uint64_t va, uint32_t val) override;
  Status run_op66() override;

  Result<ToolOutput> boot(bool dry_run, bool warm) override;
  Result<ToolOutput> rig(RigAction a) override;
  Result<ToolOutput> isp_audit(std::string& raw_json_out) override;

 private:
  HelperLink(LiveConfig cfg, std::unique_ptr<platform::LineProcess> p) : cfg_(std::move(cfg)), proc_(std::move(p)) {}
  Status ensure_open();
  void release();
  Result<std::string> call(const std::string& request_json);
  Result<ToolOutput> run_tool(const std::vector<std::string>& args, std::chrono::seconds timeout);

  LiveConfig cfg_;
  std::unique_ptr<platform::LineProcess> proc_;
  std::string backend_ = "USB helper";
};

// Validates a live configuration and explains what is missing.
Status check_live_config(const LiveConfig& cfg);

// The s5ii_os Python tools that still drive boot and the ISP audit
// (and rig.py for parity). Shared by HelperLink and NativeUsbLink; callers must
// release the USB device first, because these tools open their own session.
namespace lantern {
Status check_tools(const LiveConfig& cfg);  // is the Lightbulb folder usable?
Result<ToolOutput> run(const LiveConfig& cfg, const std::vector<std::string>& args, std::chrono::seconds timeout);
Result<ToolOutput> boot(const LiveConfig& cfg, bool dry_run, bool warm);
Result<ToolOutput> rig(const LiveConfig& cfg, RigAction a);
Result<ToolOutput> isp_audit(const LiveConfig& cfg, std::string& raw_json_out);
}  // namespace lantern

}  // namespace lb

// Core tests: no hardware, no UI. Run with ctest or ./lb_core_tests.
#include <random>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <atomic>
#include <functional>
#include <thread>
#include <string>
#include <vector>

#include "core/bulbcfg.h"
#include "core/card_io.h"
#include "core/camera.h"
#include "core/catalog.h"
#include "core/guardrails.h"
#include "core/jobs.h"
#include "core/log.h"
#include "core/modes.h"
#include "core/mock_transport.h"
#include "core/native_boot.h"
#include "core/native_usb_link.h"
#include "core/lj92.h"
#include "core/raw_dng.h"
#include "core/virtual_dng.h"
#include "s5raw2_codec.h"
#include "core/shutdown.h"
#include "core/s5_protocol.h"
#include "fake_s5_camera.h"
#include "core/sd_card.h"
#include "core/sha256.h"
#include "core/updates.h"
#include "core/settings.h"
#include "core/test_harness.h"
#include "platform/platform.h"
#if defined(__linux__) && !defined(__ANDROID__)
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include "lb_assets.h"
#include "nlohmann/json.hpp"

namespace fs = std::filesystem;
using namespace lb;

static int g_fail = 0, g_pass = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (cond) ++g_pass;                                                      \
    else { ++g_fail; std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
  } while (0)

struct TempDir {
  fs::path p;
  TempDir() {
    p = fs::temp_directory_path() / ("lbtest_" + std::to_string(std::rand()) + std::to_string(std::rand()));
    fs::create_directories(p);
  }
  ~TempDir() { std::error_code ec; fs::remove_all(p, ec); }
};

static void write_file(const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; }
static std::string read_file(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), {}};
}

static void test_sha256() {
  std::string abc = "abc";
  CHECK(Sha256::hex_of({reinterpret_cast<const unsigned char*>(abc.data()), abc.size()}) ==
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(Sha256::hex_of({}) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

static void test_catalog() {
  auto& c = builtin_catalog();
  CHECK(c.patches.size() == 23);
  CHECK(c.find("tdnr_wght_max") && c.find("tdnr_wght_max")->choices.size() == 2);  // B25: code, not eep_fix
  CHECK(!c.find("b2r_hpf"));     // MMIO @0x16220970 cannot be written over USB (already OFF in V-Log)
  CHECK(!c.find("tdnr_wght"));   // EEPROM mirror @0x10F883E7E removed
  CHECK(!c.find("tdnr_bldof"));  // EEPROM mirror @0x10F881BD8 removed
  CHECK(!c.find("raw_elf"));     // EEPROM mirror @0x10F883E56 removed
  CHECK(c.groups().size() == 4);
  CHECK(c.find("rec_cs6k") && c.find("rec_cs6k")->choices.size() == 3);
  size_t ops = 0, with_stock = 0;
  for (auto& p : c.patches)
    for (auto& ch : p.choices)
      for (auto& op : ch.ops) {
        ++ops;
        if (op.stock) ++with_stock;
      }
  CHECK(ops == 712);
  CHECK(with_stock == 709);
}

static void test_guardrails() {
  // Same cases as the original bridge's unit test.
  CHECK(!addr_allowed(OpKind::Dram32, 0x11FCF0270));
  CHECK(!addr_allowed(OpKind::Code32, 0x11D0ABA10));
  CHECK(!addr_allowed(OpKind::Mmio32, 0x40000000));
  CHECK(!addr_allowed(OpKind::Dram16, 0x10F883E7E));   // eep_fix EEPROM mirror blocked for new writes
  CHECK(!addr_allowed(OpKind::Dram16, 0x10F881BD8));
  CHECK(!addr_allowed(OpKind::Dram16, 0x10F883E56));
  CHECK(restore_addr_allowed(OpKind::Dram16, 0x10F883E7E));  // legacy backups may still restore
  CHECK(!restore_addr_allowed(OpKind::Dram32, 0x11FCF0270)); // cave still forbidden even on restore
  CHECK(addr_allowed(OpKind::Code32, 0x11DA61544));
  CHECK(addr_allowed(OpKind::Dram32, 0x11DD08858));
  CHECK(addr_allowed(OpKind::Dram16, 0x11F200680));
  CHECK(!addr_allowed(OpKind::Dram32, 0x11DD08856));  // misaligned
  // B25 code sites: exactly these words, not their neighbours.
  for (uint64_t a : {0x11DABF28Cull, 0x11DABFA9Cull, 0x11DAC02B8ull, 0x11DAC148Cull, 0x11D217654ull,
                     0x11D2AC41Cull, 0x11D2AC424ull, 0x11D325444ull, 0x11D363BB4ull})
    CHECK(addr_allowed(OpKind::Code32, a));
  CHECK(!addr_allowed(OpKind::Code32, 0x11D217650) && !addr_allowed(OpKind::Code32, 0x11D217658));
  CHECK(!addr_allowed(OpKind::Code32, 0x11DAC1488) && !addr_allowed(OpKind::Code32, 0x11DAC1490));
  CHECK(!addr_allowed(OpKind::Code32, 0x11D2AC418) && !addr_allowed(OpKind::Code32, 0x11D2AC428));
  // B24: the RAM copies the camera can save to flash take no new write of any kind.
  int persistent_ok = 0;
  for (uint64_t a = 0x10F810000; a < 0x10F916400; a += 4)
    for (OpKind k : {OpKind::Dram16, OpKind::Dram32, OpKind::Dram32Rmw, OpKind::Code32, OpKind::Mmio32})
      if (addr_allowed(k, a)) ++persistent_ok;
  CHECK(persistent_ok == 0);
  // Every op in the catalog must pass the guardrail (so nothing is silently skipped).
  int blocked = 0;
  for (auto& p : builtin_catalog().patches)
    for (auto& ch : p.choices)
      for (auto& op : ch.ops)
        for (int k = 0; k < op.count; ++k)
          if (!addr_allowed(op.kind, op.addr + uint64_t(k) * op.effective_stride())) ++blocked;
  CHECK(blocked == 0);
  // And no catalog op lies in those persistent copies.
  int persistent_ops = 0;
  for (auto& p : builtin_catalog().patches)
    for (auto& ch : p.choices)
      for (auto& op : ch.ops) {
        uint64_t end = op.addr + uint64_t(op.count) * op.effective_stride();
        if (op.addr < 0x10F916400 && end > 0x10F810000) ++persistent_ops;
      }
  CHECK(persistent_ops == 0);
}

// Byte-for-byte parity with the original Python bridge: for every patch choice
// (and all patches at once) the exact same sequence of USB writes must happen.
static void test_apply_parity() {
  std::ifstream f(std::string(LB_TEST_DATA_DIR) + "/golden_apply.json");
  auto golden = nlohmann::json::parse(f);
  int cases = 0, mismatched = 0;
  for (auto& g : golden) {
    auto link = std::make_unique<MockLink>();
    MockLink* raw = link.get();
    Camera cam(std::move(link), {});
    Selections sel;
    for (auto& s : g["selections"]) sel.push_back({s[0].get<std::string>(), s[1].get<int>()});
    auto rep = cam.apply(sel, false);
    ++cases;
    bool same = rep.ok() && int(rep->ops.size()) == g["ops_count"].get<int>() &&
                int(rep->skipped.size()) == g["skipped"].get<int>() && rep->verify_failed.empty();
    if (same && !rep->has_code_writes) {
      same = raw->writes().size() == g["writes"].size();
      if (same)
        for (size_t i = 0; i < raw->writes().size(); ++i)
          if (raw->writes()[i].first != g["writes"][i][0].get<uint64_t>() ||
              raw->writes()[i].second != g["writes"][i][1].get<uint32_t>()) { same = false; break; }
    } else if (same && rep->has_code_writes) {
      // CODE32 writes go through the cache-flushing op 0x66 commit stub: verify flush + final memory state.
      same = rep->caches_flushed;
      std::map<uint64_t, uint32_t> expected;
      for (auto& w : g["writes"]) expected[w[0].get<uint64_t>()] = w[1].get<uint32_t>();
      for (auto& [a, v] : expected)
        if (*raw->read32(a) != v) { same = false; break; }
    }
    if (!same) {
      ++mismatched;
      std::printf("  parity mismatch for %s\n", g["selections"].dump().c_str());
    }
  }
  CHECK(cases == 43);
  CHECK(mismatched == 0);
}

static void test_status_and_restore() {
  Camera cam(std::make_unique<MockLink>(), {});
  auto st = cam.status();
  CHECK(st.ok());
  CHECK(st->pre.ok);
  CHECK(st->boot_hook_armed == false);  // sitea stock
  CHECK(!st->os_running);
  CHECK(st->patch_states.size() == 23);
  CHECK(st->patch_states["rec_cs6k"] == 0);

  auto rep = cam.apply({{"rec_cs6k", 1}, {"tdnr_alpha", 1}}, false);
  CHECK(rep.ok() && rep->has_code_writes && rep->caches_flushed);
  st = cam.status();
  CHECK(st->patch_states["rec_cs6k"] == 1);
  CHECK(st->patch_states["tdnr_alpha"] == 1);

  // Setting a patch back to stock restores exactly its cells.
  auto back = cam.apply({{"tdnr_alpha", 0}}, false);
  CHECK(back.ok() && back->ops.size() == 3);
  st = cam.status();
  CHECK(st->patch_states["tdnr_alpha"] == 0);
  CHECK(st->patch_states["rec_cs6k"] == 1);

  auto n = cam.restore_all(false);
  CHECK(n.ok() && *n > 40);
  st = cam.status();
  CHECK(st->patch_states["rec_cs6k"] == 0);

  auto dry = cam.apply({{"rec_cs6k", 2}}, true);
  CHECK(dry.ok() && dry->ops.size() == 49);
  st = cam.status();
  CHECK(st->patch_states["rec_cs6k"] == 0);  // dry run wrote nothing

  // Consecutive Code32 processing applies must keep OP66_VA armed (no I-cache poison) and flush every time,
  // including the 4 patches that previously failed after a prior Code32 apply:
  // tdnr_alpha, cnr_otf_c, r2y_edge, r2y_edge_detail.
  Camera cam_proc(std::make_unique<MockLink>(), {});
  int prog_calls = 0;
  float last_frac = -1.f;
  bool monotonic = true;
  StepProgress track = [&](const std::string&, float f) {
    ++prog_calls;
    if (f < last_frac) monotonic = false;
    last_frac = f;
  };
  for (const char* pid : {"r2y_ynr", "tdnr_alpha", "cnr_otf_c", "r2y_edge", "r2y_edge_detail", "r2y_csy",
                          "tdnr_wght_max"}) {
    last_frac = -1.f;
    auto r = cam_proc.apply({{pid, 1}}, false, track);
    CHECK(r.ok() && r->has_code_writes && r->caches_flushed && r->verify_failed.empty());
    CHECK(*cam_proc.link().read32(0x11FCF02D0) == 0x17FFFF4C);  // stays armed between applies
  }
  CHECK(prog_calls > 10 && monotonic);
  auto st_proc = cam_proc.status();
  CHECK(st_proc.ok() && st_proc->patch_states["tdnr_alpha"] == 1 && st_proc->patch_states["cnr_otf_c"] == 1 &&
        st_proc->patch_states["r2y_edge"] == 1 && st_proc->patch_states["r2y_edge_detail"] == 1);
  // Restore with modes + processing patches: hook stays armed until battery pull (no I-cache poison),
  // so Restore -> Apply -> Restore works reliably in the same session!
  CHECK(cam_proc.set_modes({"full_height_48p"}, {}, false).ok());
  CHECK(cam_proc.set_modes({}, {}, false, /*unarm_when_empty=*/true).ok());
  CHECK(*cam_proc.link().read32(0x11FCF02D0) == 0x17FFFF4C);
  CHECK(cam_proc.restore_all(false).ok());
  CHECK(*cam_proc.link().read32(0x11FCF02D0) == 0x17FFFF4C);  // stays armed until battery pull
  // Follow-up Apply right after Restore must succeed cleanly and flush caches again:
  auto re_apply = cam_proc.apply({{"tdnr_alpha", 1}, {"r2y_edge", 1}}, false);
  CHECK(re_apply.ok() && re_apply->caches_flushed && re_apply->verify_failed.empty());
  CHECK(cam_proc.set_modes({"full_height_48p"}, {{"tdnr_alpha", 1}, {"r2y_edge", 1}}, false).ok());
  CHECK(cam_proc.status()->patch_states["tdnr_alpha"] == 1 && cam_proc.status()->modes.count("full_height_48p") == 1);
  CHECK(cam_proc.set_modes({}, {}, false).ok());
  CHECK(cam_proc.restore_all(false).ok());
  CHECK(cam_proc.status()->patch_states["tdnr_alpha"] == 0 && !cam_proc.status()->modes_active);
}

static void test_boot_flow_and_logs() {
  Camera cam(std::make_unique<MockLink>(), {});
  auto b = cam.link().boot(false, false);
  CHECK(b.ok() && b->ok);
  auto st = cam.status();
  CHECK(st->os_running);
  auto logs = cam.read_logs();
  CHECK(logs.ok() && logs->ram_log.find("Lightbulb OS v1.8") != std::string::npos);
  auto seq = cam.unload_to_rec();
  CHECK(seq.ok());
  st = cam.status();
  CHECK(!st->os_running);
  // ... and it can be started again afterwards
  CHECK(cam.link().boot(false, false)->ok);
  CHECK(cam.status()->os_running);
}

// A "real" (non-demo) link whose firmware side answers the RIG! mailbox like Lightbulb OS.
class MailboxLink : public MockLink {
 public:
  bool is_mock() const override { return false; }
  int32_t rc = 0;
  std::vector<uint32_t> cmds;
  Status write32(uint64_t va, uint32_t val) override {
    auto s = MockLink::write32(va, val);
    if (va == 0x1C8C0F104) {  // doorbell: seq written last
      cmds.push_back(*read32(0x1C8C0F10C));
      (void)MockLink::write32(0x1C8C0F108, val);              // ack = seq
      (void)MockLink::write32(0x1C8C0F118, uint32_t(rc));     // rc
      (void)MockLink::write32(0x1C8C0F11C, 3);                // body length
      (void)MockLink::write32(0x1C8C0F120, 0x004B4F);         // "OK\0"
    }
    return s;
  }
};

static void test_rig_mailbox() {
  auto link = std::make_unique<MailboxLink>();
  MailboxLink* raw = link.get();
  Camera cam(std::move(link), {});
  auto r = cam.rig(RigAction::LaunchDoom);
  CHECK(r.ok() && r->ok);
  CHECK(raw->cmds.size() == 1 && raw->cmds[0] == 2);           // mod.launch
  CHECK(*raw->read32(0x1C8C0F110) == 2);                       // arg0 = Doom
  CHECK(*raw->read32(0x1C8C0F100) == 0x52494721);              // magic set when missing
  CHECK(r->out.find("OK") != std::string::npos);
  r = cam.rig(RigAction::Quit);
  CHECK(r.ok() && raw->cmds.back() == 99);
  auto u = cam.unload_to_rec();
  CHECK(u.ok() && raw->cmds.back() == 99 && *raw->read32(0x1C8C0F110) == 1);
  raw->rc = -3;
  u = cam.unload_to_rec();
  CHECK(!u.ok() && u.error().find("rc -3") != std::string::npos);
}

static void test_status_layouts() {
  // rig.py layout: magic 'LBO\x01', heartbeat @4, uptime @8, log_len @32 (requires siteA hooked!)
  auto link = std::make_unique<MockLink>();
  (void)link->write32(0x11D0ABA10, 0x94B911D8);  // siteA hooked by Lightbulb OS
  (void)link->write32(0x41FCF0284, 0x00000000);  // boot hook not armed while OS running
  (void)link->write32(0x4C8C0F000, 0x4C424F01);
  (void)link->write32(0x4C8C0F004, 7);
  (void)link->write32(0x4C8C0F008, 123456);
  (void)link->write32(0x4C8C0F00C, 4);
  Camera cam(std::move(link), {});
  auto st = cam.status();
  CHECK(st.ok() && st->os_running && st->heartbeat == 7 && st->uptime_ms == 123456 && st->active_mod_id == 4);
  auto link2 = std::make_unique<MockLink>();
  (void)link2->write32(0x4C8C0F000, 0x4C424FEE);
  Camera cam2(std::move(link2), {});
  st = cam2.status();
  CHECK(st.ok() && !st->os_running && st->os_state == CameraStatus::OsState::Error);
}

static void test_precondition_failure_blocks_writes() {
  auto link = std::make_unique<MockLink>();
  (void)link->write32(0x10F936008, 0x0373);  // pretend FW 3.6
  MockLink* raw = link.get();
  Camera cam(std::move(link), {});
  size_t before = raw->writes().size();
  auto r = cam.apply({{"rec_cs6k", 1}}, false);
  CHECK(!r.ok());
  CHECK(r.ok() || r.error().find("Firmware") != std::string::npos);
  CHECK(raw->writes().size() == before);
}

static void test_backup_persisted_before_write() {
  TempDir t;
  fs::path bk = t.p / "backup.json";
  // A Camera over a mock does not persist (demo mode); exercise BackupStore directly.
  BackupStore s(bk);
  s.put(BackupStore::key(OpKind::Dram32, 0x11DD08858), 0x1DC3ED88);
  CHECK(s.save().ok());
  BackupStore r(bk);
  CHECK(r.load().ok());
  CHECK(r.has("dram32:0x11dd08858"));
  write_file(bk, "{not json");
  BackupStore bad(bk);
  CHECK(!bad.load().ok());
}

static void test_bulbcfg() {
  TempDir t;
  CHECK(write_bulbcfg(t.p, {{"keep_boot_hook", 1}, {"patch.rec_cs6k", 2}}).ok());
  auto c = read_bulbcfg(t.p);
  CHECK(c.ok() && c->exists);
  CHECK(c->values["patch.rec_cs6k"] == 2);
  CHECK(read_file(t.p / "DATA" / "BULBCFG.TXT").rfind("version=9\n", 0) == 0);
  // Merge keeps unrelated keys and writes a backup of the previous file.
  CHECK(write_bulbcfg(t.p, {{"patch.tdnr_alpha", 1}}).ok());
  c = read_bulbcfg(t.p);
  CHECK(c->values["keep_boot_hook"] == 1 && c->values["patch.tdnr_alpha"] == 1);
  CHECK(fs::exists(t.p / "DATA" / "BULBCFG.BAK"));
  CHECK(!fs::exists(t.p / "DATA" / "BULBCFG.NEW"));
  auto parsed = parse_bulbcfg("version=9\nfoo = 3\nbar=abc\n# comment\n");
  CHECK(parsed.values.size() == 1 && parsed.values["foo"] == 3 && parsed.ignored_lines.size() == 2);
}

static void test_deploy() {
  TempDir t;
  fs::path src = t.p / "BULB.TXT";
  std::string payload(3 * 1024 * 1024 + 17, 'x');
  for (size_t i = 0; i < payload.size(); ++i) payload[i] = char((i * 2654435761u) >> 13);
  write_file(src, payload);
  fs::path sd = t.p / "sd";
  fs::create_directories(sd / "DCIM");

  std::vector<float> fractions;
  auto rep = deploy_bulb(src, sd, [&](const std::string&, float f) { fractions.push_back(f); return true; });
  CHECK(rep.ok());
  CHECK(read_file(sd / "BULB.TXT") == payload);
  CHECK(!rep->replaced_existing);
  CHECK(!fs::exists(sd / "BULB.NEW"));
  CHECK(!fractions.empty() && fractions.back() == 1.0f);

  // Update: the old version is kept as BULB.BAK.
  std::string v2 = payload + "v2";
  write_file(src, v2);
  rep = deploy_bulb(src, sd, nullptr);
  CHECK(rep.ok() && rep->replaced_existing);
  CHECK(read_file(sd / "BULB.TXT") == v2);
  CHECK(read_file(sd / "BULB.BAK") == payload);

  // Cancel mid-write: the card keeps the previous working file, no temp left behind.
  write_file(src, payload + "v3");
  int calls = 0;
  rep = deploy_bulb(src, sd, [&](const std::string& stage, float) { return !(stage == "Writing" && ++calls > 2); });
  CHECK(!rep.ok());
  CHECK(read_file(sd / "BULB.TXT") == v2);
  CHECK(!fs::exists(sd / "BULB.NEW"));

  // Missing card / missing build give clear errors.
  CHECK(!deploy_bulb(src, t.p / "nope", nullptr).ok());
  CHECK(!deploy_bulb(t.p / "missing.txt", sd, nullptr).ok());

  auto card = inspect_card({sd, "sd", "", "", true, false});
  CHECK(card.has_bulb && card.has_dcim && card.bulb_sha256.size() == 64);
}

static void test_sd_logs() {
  TempDir t;
  fs::create_directories(t.p / "DATA");
  write_file(t.p / "DATA" / "CRASH00.TXT", "mock crash log\n");
  write_file(t.p / "DATA" / "IMG.JPG", "x");
  auto logs = list_sd_logs(t.p);
  CHECK(logs.size() == 1 && logs[0].name == "CRASH00.TXT");
}


// ---------------------------------------------------------------- native USB

static lb::S5Protocol::Options no_sleep() {
  lb::S5Protocol::Options o;
  o.sleep = [](std::chrono::milliseconds) {};
  return o;
}

static std::vector<uint8_t> unhex(const std::string& s) {
  std::vector<uint8_t> v;
  for (size_t i = 0; i + 1 < s.size(); i += 2) v.push_back(uint8_t(std::stoul(s.substr(i, 2), nullptr, 16)));
  return v;
}

// Byte-for-byte against the uploaded Python implementation (tests/data/s5_reference.json).
static void test_s5_reference() {
  std::ifstream f(std::string(LB_TEST_DATA_DIR) + "/s5_reference.json");
  auto ref = nlohmann::json::parse(f);
  int frames = 0;
  for (auto& fr : ref["frames"]) {
    auto got = lb::s5::build_frame(uint8_t(fr["cls"].get<int>()), uint8_t(fr["op"].get<int>()), unhex(fr["operands"]));
    CHECK(lbtest::to_hex(got) == fr["frame"].get<std::string>());
    ++frames;
  }
  CHECK(frames == 5);
  auto py_log = [](const nlohmann::json& s) {
    std::vector<std::string> v;
    for (auto& e : s["log"]) v.push_back(e[0] == "ctrl" ? "ctrl:" + std::to_string(e[1].get<int>()) : "out:" + e[1].get<std::string>());
    return v;
  };
  for (auto& s : ref["sessions"]) {
    auto pipe = std::make_unique<lbtest::ReferencePipe>();
    auto* raw = pipe.get();
    lb::S5Protocol proto(std::move(pipe), no_sleep());
    std::string call = s["call"];
    if (call == "read_bytes75") {
      auto r = proto.read_bytes75(s["va"].get<uint64_t>(), s["len"].get<size_t>());
      CHECK(r.ok() && lbtest::to_hex(*r) == s["result"].get<std::string>());
    } else if (call == "read32") {
      auto r = proto.read32_48(s["va"].get<uint64_t>());
      CHECK(r.ok() && *r == s["result"].get<uint32_t>());
    } else {
      CHECK(proto.write_block(s["va"].get<uint64_t>(), unhex(s["data"])).ok());
    }
    CHECK(raw->log == py_log(s));
    CHECK(raw->protocol_errors == 0);
  }
}

static void test_s5_retries() {
  auto pipe = std::make_unique<lbtest::EmulatedCamera>();
  auto* cam = pipe.get();
  (void)cam->mem.write32(0x1C8C0F000, 0xA1B2C3D4);
  lb::S5Protocol proto(std::move(pipe), no_sleep());
  cam->drop_replies = 2;
  cam->corrupt_replies = 1;
  auto r = proto.read_bytes75(0x4C8C0F000, 4);  // uncached alias -> same index
  CHECK(r.ok() && lbtest::rd32(*r, 0) == 0xA1B2C3D4);
  CHECK(proto.retries() >= 1);
  // Also verify a standalone bad-checksum reply triggers retry + resync cleanly.
  auto retries_before = proto.retries();
  cam->corrupt_replies = 1;
  r = proto.read_bytes75(0x4C8C0F000, 4);
  CHECK(r.ok() && lbtest::rd32(*r, 0) == 0xA1B2C3D4 && proto.retries() == retries_before + 1);
  cam->drop_replies = 50;
  r = proto.read_bytes75(0x1C8C0F000, 2);
  CHECK(!r.ok() && r.error().find("0x1c8c0f000") != std::string::npos);
  cam->drop_replies = 0;
  auto before = proto.transfers();
  cam->unplugged = true;  // errno 19: give up at once
  CHECK(!proto.read32_48(0x16D00004).ok());
  CHECK(proto.transfers() == before + 1);
  cam->unplugged = false;
  CHECK(!proto.read32_48(0x80000000).ok());              // bit 31: refused like peek48
  // op 0x48 DRAM reads: only the uncached alias, 4-aligned, entirely below bit 31.
  CHECK(lb::s5::uncached48(0x11FCF0000, 496) == 0x41FCF0000ull);
  CHECK(lb::s5::uncached48(0x41FCF0280, 28) == 0x41FCF0280ull);
  CHECK(lb::s5::uncached48(0x17FFFFFFC, 4) == 0x47FFFFFFCull);
  CHECK(!lb::s5::uncached48(0x17FFFFFFC, 8));             // runs into bit 31
  CHECK(!lb::s5::uncached48(0x1C8C04000, 4));             // STAGE: bit 31
  CHECK(!lb::s5::uncached48(0x4C8C0F000, 4));             // status page: bit 31
  CHECK(!lb::s5::uncached48(0x11FCF0002, 4));             // unaligned
  CHECK(!lb::s5::uncached48(0x16300000, 4));              // MMIO is not DRAM
  CHECK(!lb::s5::uncached48(0x11FCF0000, 0));
  CHECK(!proto.read_bytes48(0x4C8C0F000, 4).ok() && !proto.read_bytes48(0x11FCF0000, 4).ok());  // only the 0x4_ alias below bit 31
  CHECK(!proto.read_bytes75(0x0C8C0F000, 2).ok());        // not a DRAM alias
  CHECK(!proto.write_block(0x1C8C0F001, {1, 2}).ok());    // odd address
  CHECK(cam->protocol_errors == 0);
}

// The whole Camera layer on the native link, against an emulated camera.
static void test_native_link_camera() {
  lbtest::EmulatedCamera emu;
  TempDir td;
  int opens = 0;
  auto link = lb::NativeUsbLink::open(
      lb::LiveConfig{}, [&]() -> lb::Result<std::unique_ptr<lb::UsbPipe>> {
        ++opens;
        return std::unique_ptr<lb::UsbPipe>(new lbtest::PipeRef(emu));
      },
      no_sleep());
  CHECK(link.ok());
  lb::NativeUsbLink* raw = link->get();
  Camera cam(std::move(*link), td.p / "backup.json");
  auto st = cam.status();
  CHECK(st.ok() && st->pre.ok && !st->os_running);

  // Patches: CODE32 ops go through the cache-flushing commit stub and read back cleanly.
  auto rep = cam.apply({{"rec_cs6k", 1}, {"tdnr_alpha", 1}}, false);
  CHECK(rep.ok() && rep->verify_failed.empty() && rep->caches_flushed);
  CHECK(cam.status()->patch_states["rec_cs6k"] == 1);
  CHECK(cam.status()->patch_states["tdnr_alpha"] == 1);
  CHECK(cam.restore_all(false).ok());
  CHECK(cam.status()->patch_states["rec_cs6k"] == 0);
  CHECK(cam.status()->patch_states["tdnr_alpha"] == 0);

  // Lightbulb OS running: status page and RIG! commands natively.
  (void)emu.mem.write32(0x11D0ABA10, 0x94B911D8);  // siteA hooked while OS running
  (void)emu.mem.write32(0x41FCF0284, 0x00000000);  // boot hook not armed
  (void)emu.mem.write32(0x1C8C0F000, 0x4C424F01);
  (void)emu.mem.write32(0x1C8C0F004, 9);
  st = cam.status();
  CHECK(st.ok() && st->os_running && st->heartbeat == 9);
  auto g = cam.rig(RigAction::LaunchSettings);
  CHECK(g.ok() && g->ok && emu.rig_cmds.size() == 1 && emu.rig_cmds[0] == 2);
  auto u = cam.unload_to_rec();
  CHECK(u.ok() && emu.rig_cmds.size() == 2 && emu.rig_cmds[1] == 99);
  emu.rig_rc = -2;
  CHECK(!cam.unload_to_rec().ok());

  // MMIO writes are refused.
  CHECK(!raw->write32(0x16D00000, 1).ok());
  // 32-bit DRAM reads below bit 31 are one op 0x48 on the uncached alias; above it, two op 0x75.
  (void)emu.mem.write32(0x11FCF0100, 0xCAFEF00D);
  (void)emu.mem.write32(0x1C8C04100, 0x12345678);
  auto xfers_before = raw->protocol()->transfers();
  auto r48 = raw->read32(0x11FCF0100);
  CHECK(r48.ok() && *r48 == 0xCAFEF00D && raw->protocol()->transfers() == xfers_before + 1);
  xfers_before = raw->protocol()->transfers();
  auto r75 = raw->read32(0x1C8C04100);
  CHECK(r75.ok() && *r75 == 0x12345678 && raw->protocol()->transfers() == xfers_before + 2);
  xfers_before = raw->protocol()->transfers();
  auto blk = raw->read_bytes(0x11FCF0100, 64);
  CHECK(blk.ok() && lbtest::rd32(*blk, 0) == 0xCAFEF00D && raw->protocol()->transfers() == xfers_before + 16);
  // Only the halfwords that change are written.
  auto hw = emu.halfword_writes.size();
  CHECK(raw->write32_changed(0x11FCF0100, 0xCAFEF00D, 0xCAFE0001).ok() && emu.halfword_writes.size() == hw + 1);
  CHECK(emu.halfword_writes.back().first == 0x11FCF0100 && *emu.mem.read32(0x11FCF0100) == 0xCAFE0001);
  CHECK(raw->write32_changed(0x11FCF0100, 0xCAFE0001, 0xBEEF0001).ok() && emu.halfword_writes.size() == hw + 2);
  CHECK(emu.halfword_writes.back().first == 0x11FCF0102 && *emu.mem.read32(0x11FCF0100) == 0xBEEF0001);
  CHECK(raw->write32_changed(0x11FCF0100, 0xBEEF0001, 0xBEEF0001).ok() && emu.halfword_writes.size() == hw + 2);
  CHECK(raw->write32_changed(0x11FCF0100, 0xBEEF0001, 0x00010002).ok() && emu.halfword_writes.size() == hw + 4);
  CHECK(*emu.mem.read32(0x11FCF0100) == 0x00010002);
  // Native 16-bit read16/write16 use a single USB op 0x75 / op 0x76 transfer (not 2/4 via read32+write32).
  xfers_before = raw->protocol()->transfers();
  auto w16 = raw->read16(0x11F200682);
  CHECK(w16.ok() && *w16 == 0x0038 && raw->protocol()->transfers() == xfers_before + 1);
  xfers_before = raw->protocol()->transfers();
  CHECK(raw->write16(0x11F200680, 0x1234).ok() && raw->protocol()->transfers() == xfers_before + 1);
  // Without the Lightbulb folder the built-in boot is used; a dry run writes nothing.
  auto writes = emu.halfword_writes.size();
  auto b = raw->boot(true, false);
  CHECK(b.ok() && b->ok && emu.halfword_writes.size() == writes);
  raw->release();
  CHECK(cam.status().ok() && opens == 2);
  CHECK(emu.protocol_errors == 0);
}

// A lost reply in the middle of a block costs that halfword again, not the whole block.
static void test_write_block_resumes() {
  auto pipe = std::make_unique<lbtest::EmulatedCamera>();
  auto* cam = pipe.get();
  lb::S5Protocol proto(std::move(pipe), no_sleep());
  std::vector<uint8_t> data(64);
  for (size_t i = 0; i < data.size(); ++i) data[i] = uint8_t(0x30 + i);
  cam->drop_reply_in = 20;  // the 21st halfword is written but its answer never comes
  CHECK(proto.write_block(0x1C8C04100, data).ok());
  CHECK(proto.retries() == 1);
  CHECK(cam->halfword_writes.size() == 33);  // 32 + the one sent again
  auto back = proto.read_bytes75(0x1C8C04100, 64);
  CHECK(back.ok() && *back == data);
  CHECK(cam->protocol_errors == 0);
}

// The commit program is read back in full once per USB session, not on every commit.
static void test_commit_program_once_per_session() {
  lbtest::EmulatedCamera emu;
  TempDir td;
  auto link = lb::NativeUsbLink::open(
      lb::LiveConfig{}, [&]() -> lb::Result<std::unique_ptr<lb::UsbPipe>> {
        return std::unique_ptr<lb::UsbPipe>(new lbtest::PipeRef(emu));
      },
      no_sleep());
  CHECK(link.ok());
  lb::NativeUsbLink* raw = link->get();
  Camera cam(std::move(*link), td.p / "backup.json");
  CHECK(cam.apply({{"tdnr_alpha", 1}}, false).ok());  // uploads and reads back the program
  auto before = raw->protocol()->transfers();
  auto warm = cam.apply({{"r2y_ynr", 1}}, false);
  CHECK(warm.ok() && warm->verify_failed.empty() && warm->caches_flushed);
  CHECK(raw->protocol()->transfers() - before < 124);  // a full readback alone is 124 commands
  (void)emu.mem.write32(0x11FCF0100, 0xDEADBEEF);    // the cave changes behind Studio's back
  CHECK(cam.apply({{"r2y_lpf", 1}}, false).ok());     // same session: not read again
  raw->release();                                     // replug or battery pull: a new session
  auto again = cam.apply({{"tdnr_spnr", 1}}, false);
  CHECK(!again.ok() && again.error().find("Readback mismatch") != std::string::npos);
  CHECK(emu.protocol_errors == 0);
}

// With dram_reads_48 off, DRAM reads use op 0x75 only (the behaviour before op 0x48 reads).
static void test_native_link_no48() {
  lbtest::EmulatedCamera emu;
  auto o = no_sleep();
  o.dram_reads_48 = false;
  auto link = lb::NativeUsbLink::open(
      lb::LiveConfig{}, [&]() -> lb::Result<std::unique_ptr<lb::UsbPipe>> {
        return std::unique_ptr<lb::UsbPipe>(new lbtest::PipeRef(emu));
      },
      o);
  CHECK(link.ok());
  (void)emu.mem.write32(0x11FCF0100, 0xCAFEF00D);
  auto before = (*link)->protocol()->transfers();
  auto r = (*link)->read32(0x11FCF0100);
  CHECK(r.ok() && *r == 0xCAFEF00D && (*link)->protocol()->transfers() == before + 2);
  before = (*link)->protocol()->transfers();
  CHECK((*link)->read_bytes(0x11FCF0100, 8).ok() && (*link)->protocol()->transfers() == before + 4);
  CHECK(emu.protocol_errors == 0);
}

// Built-in boot and ISP audit: every USB message equals rig.py / b22 audit.
static void test_native_boot() {
  std::ifstream f(std::string(LB_TEST_DATA_DIR) + "/boot_reference.json");
  auto ref = nlohmann::json::parse(f);
  auto load = [](lbtest::MemPipe& p, const nlohmann::json& m) {
    for (auto& [k, v] : m.items()) p.mem[std::stoull(k)] = v.get<uint32_t>();
  };
  for (auto& c : ref["boot"]) {
    auto pipe = std::make_unique<lbtest::MemPipe>();
    auto* raw = pipe.get();
    load(*raw, c["mem"]);
    raw->no_reply = c["no_reply"];
    lb::S5Protocol proto(std::move(pipe), no_sleep());
    auto r = lb::native::boot(proto, c["warm"]);
    CHECK(r.ok() == !c["aborted"].get<bool>());
    CHECK(raw->log == c["log"].get<std::vector<std::string>>());
    CHECK(raw->protocol_errors == 0);
    if (c["name"] == "cold") CHECK(r->ok && r->out.find("Started (459808") != std::string::npos);
    if (c["name"] == "hook armed") CHECK(!r->ok && !r->err.empty());  // loader never reported done
  }
  auto pipe = std::make_unique<lbtest::MemPipe>();
  auto* raw = pipe.get();
  load(*raw, ref["audit"]["mem"]);
  lb::S5Protocol proto(std::move(pipe), no_sleep());
  std::string out;
  auto r = lb::native::isp_audit(proto, out);
  CHECK(r.ok() && r->ok);
  CHECK(raw->log == ref["audit"]["log"].get<std::vector<std::string>>());
  CHECK(nlohmann::json::parse(out)["decoded"] == ref["audit"]["decoded"]);
}

// A card behind the document API (Android), with every step able to fail.
struct FakeBackend final : lb::CardBackend {
  std::map<std::string, std::vector<unsigned char>> files;
  bool rename_works = true, corrupt = false;
  int fail_writes_after = -1;
  Entry stat(const std::string& p) override {
    Entry e{p.substr(p.rfind('/') + 1)};
    if (auto it = files.find(p); it != files.end()) { e.exists = true; e.size = it->second.size(); e.mtime_ms = 1000; }
    else if (p == "/saf/1") e.exists = e.dir = true;
    else for (auto& [k, v] : files) if (k.rfind(p + "/", 0) == 0) e.exists = e.dir = true;
    return e;
  }
  Result<std::vector<unsigned char>> read(const std::string& p, size_t max) override {
    if (!files.count(p)) return lb::err("missing");
    auto v = files[p];
    if (v.size() > max) v.resize(max);
    return v;
  }
  Status write(const std::string& p, std::span<const unsigned char> b) override {
    if (fail_writes_after == 0) return lb::err("card removed");
    if (fail_writes_after > 0) --fail_writes_after;
    files[p] = {b.begin(), b.end()};
    if (corrupt) files[p].back() ^= 1;
    return {};
  }
  Status remove(const std::string& p) override { return files.erase(p) ? Status{} : Status(lb::err("missing")); }
  Status rename(const std::string& p, const std::string& n) override {
    if (!rename_works) return lb::err("not supported");
    auto to = p.substr(0, p.rfind('/') + 1) + n;
    if (files.count(to)) return lb::err("exists");
    files[to] = files[p];
    files.erase(p);
    return {};
  }
  std::vector<Entry> list(const std::string& d) override {
    std::vector<Entry> v;
    for (auto& [k, x] : files) if (k.rfind(d + "/", 0) == 0) v.push_back(stat(k));
    return v;
  }
  bool space(const std::string&, uint64_t*, uint64_t*) override { return false; }
  std::string label(const std::string&) override { return "LUMIX"; }
};

static void test_document_card() {
  FakeBackend b;
  lb::set_card_backend(&b);
  TempDir td;
  std::ofstream(td.p / "BULB.TXT", std::ios::binary) << "new build";
  auto text = [&](const char* n) { auto& v = b.files[std::string("/saf/1/") + n]; return std::string(v.begin(), v.end()); };
  auto put = [&](const char* s) { b.files.clear(); std::string t = s; b.files["/saf/1/BULB.TXT"] = {t.begin(), t.end()}; };
  for (bool rename : {true, false}) {
    put("old build");
    b.rename_works = rename;
    auto r = lb::deploy_bulb(td.p / "BULB.TXT", "/saf/1", nullptr);
    CHECK(r.ok() && r->replaced_existing && text("BULB.TXT") == "new build" && text("BULB.BAK") == "old build");
    CHECK(!b.stat("/saf/1/BULB.NEW").exists);
  }
  b.rename_works = true;
  put("old build");
  b.corrupt = true;
  CHECK(!lb::deploy_bulb(td.p / "BULB.TXT", "/saf/1", nullptr).ok() && text("BULB.TXT") == "old build");
  b.corrupt = false;
  for (int n : {0, 1}) {  // the card is pulled during the new file / the backup
    put("old build");
    b.fail_writes_after = n;
    CHECK(!lb::deploy_bulb(td.p / "BULB.TXT", "/saf/1", nullptr).ok() && text("BULB.TXT") == "old build");
    b.fail_writes_after = -1;
  }
  put("old build");
  CHECK(!lb::deploy_bulb(td.p / "BULB.TXT", "/saf/1", [](const std::string&, float f) { return f < 0.5f; }).ok());
  CHECK(text("BULB.TXT") == "old build" && !b.stat("/saf/1/BULB.NEW").exists);
  auto cards = lb::scan_cards({"/saf/1"});
  CHECK(!cards.empty() && cards[0].vol.label == "LUMIX" && cards[0].has_bulb && !cards[0].bulb_sha256.empty());
  CHECK(!cards[0].vol.folder_only);
  {
    // Android 11+ hands out a folder of the card (DATA), never its top folder: such a card is
    // for clips only, and BULB.TXT is not installed into it.
    auto hex = [](const std::string& t) {
      std::string o;
      for (unsigned char c : t) { o += "0123456789abcdef"[c >> 4]; o += "0123456789abcdef"[c & 15]; }
      return o;
    };
    std::string data_tree = "/saf/" + hex("content://com.android.externalstorage.documents/tree/1A2B-3C4D%3ADATA");
    std::string top_tree = "/saf/" + hex("content://com.android.externalstorage.documents/tree/1A2B-3C4D%3A");
    std::string bulb(b.files["/saf/1/BULB.TXT"].begin(), b.files["/saf/1/BULB.TXT"].end());
    b.files[data_tree + "/RAW000.BIN"] = {'x'};
    b.files[top_tree + "/BULB.TXT"] = {bulb.begin(), bulb.end()};
    auto fc = lb::scan_cards({data_tree, top_tree});
    const lb::SdCard* data_card = nullptr;
    const lb::SdCard* top_card = nullptr;
    for (auto& c : fc) {
      if (c.vol.mount.generic_string() == data_tree) data_card = &c;
      if (c.vol.mount.generic_string() == top_tree) top_card = &c;
    }
    CHECK(data_card && data_card->vol.folder_only);
    CHECK(top_card && !top_card->vol.folder_only);
  }
  CHECK(lb::write_bulbcfg("/saf/1", {{"patch.rec_cs6k", 1}}).ok());
  CHECK(lb::read_bulbcfg("/saf/1")->values.at("patch.rec_cs6k") == 1);
  CHECK(lb::list_sd_logs("/saf/1").size() == 1);
  {
    const std::string sb_txt =
        "# LIGHTBULB SDBENCH\n"
        "SCHEMA=sdbench-v3\n"
        "SWEEP 4M 4194304 16777216 474 35.3 107 118 145 0\n"
        "SUSTAINED_64M_MBPS=33.5\n"
        "SUSTAINED_TAIL_MBPS=34.8\n"
        "SUSTAINED_MIN_CHUNK_MBPS=15.9\n"
        "SUSTAINED_MAX_MS=263\n"
        "BEST_CHUNK_KIB=4096\n"
        "SUSTAINED_MBPS=33.5\n"
        "MAX_CHUNK_MS=263\n"
        "# END_SDBENCH\n";
    b.files["/saf/1/DATA/SDBENCH.TXT"] = {sb_txt.begin(), sb_txt.end()};
    auto sb = lb::read_sd_bench("/saf/1");
    CHECK(sb.has_value() && sb->exists && sb->has_64m_endurance);
    if (sb) {
      CHECK(sb->sustained_64m_mbps > 33.4 && sb->sustained_64m_mbps < 33.6);
      CHECK(sb->sustained_tail_mbps > 34.7 && sb->sustained_tail_mbps < 34.9);
      CHECK(sb->sustained_max_ms == 263 && sb->grade == SdCardGrade::GoodV30);
    }
  }
  lb::set_card_backend(nullptr);
}

// Closing the app stops camera work between messages, without retrying.
static void test_stop() {
  auto pipe = std::make_unique<lbtest::MemPipe>();
  auto* raw = pipe.get();
  lb::S5Protocol proto(std::move(pipe), no_sleep());
  lb::g_stopping = true;
  CHECK(!proto.read_bytes75(0x1C8C0F000, 64).ok());
  lb::g_stopping = false;
  CHECK(raw->log.empty() && proto.retries() == 0);
}

static void test_updates() {
  CHECK(version_newer("1.10", "1.9") && version_newer("2.0.1", "2.0") && !version_newer("1.3", "1.3.0") && !version_newer("1.2", "1.3"));
  CHECK(!version_newer("2-beta", "1.0") && !version_newer("", "1") && !version_newer("1..2", "1"));
  std::string body(5000, 'x');
  std::string sha = Sha256::hex_of({reinterpret_cast<const unsigned char*>(body.data()), body.size()});
  const std::string base = "https://github.com/LoredCast/lightbulb/releases/download/";
  auto rel = [&](const std::string& tag, const std::string& file, const std::string& url, const std::string& digest, size_t size, const char* extra = "") {
    return nlohmann::json{{"tag_name", tag}, {"draft", std::string(extra) == "draft"}, {"prerelease", std::string(extra) == "pre"},
                          {"assets", {{{"name", file}, {"browser_download_url", url}, {"digest", digest}, {"size", size}}}}};
  };
  nlohmann::json list = nlohmann::json::array();
  list.push_back(rel("os-v1.3", "BULB.TXT", base + "os-v1.3/BULB.TXT", "sha256:" + sha, body.size()));
  list.push_back(rel("os-v1.10", "BULB.TXT", base + "os-v1.10/BULB.TXT", "sha256:" + sha, body.size()));
  list.push_back(rel("os-v1.4", "BULB.TXT", base + "os-v1.4/BULB.TXT", "sha256:" + sha, body.size()));
  list.push_back(rel("os-v9", "BULB.TXT", base + "os-v9/BULB.TXT", "sha256:" + sha, body.size(), "draft"));
  list.push_back(rel("os-v8", "BULB.TXT", base + "os-v8/BULB.TXT", "sha256:" + sha, body.size(), "pre"));
  list.push_back(rel("os-v7", "BULB.TXT", "https://example.com/BULB.TXT", "sha256:" + sha, body.size()));
  list.push_back(rel("os-v6", "BULB.TXT", base + "x", "", body.size()));
  list.push_back(rel("os-v5", "BULB.TXT", base + "x", "sha256:" + sha, 900u << 20));
  list.push_back(rel("studio-v3.0.0", "app", base + "studio-v3.0.0/app", "sha256:" + sha, body.size()));
  list.push_back(7);
  auto r = parse_releases(list.dump(), "app");
  CHECK(r && r->os && r->os->version == "1.10" && r->studio && r->studio->version == "3.0.0");
  // Nightly builds also take the OS from nightly prereleases (never the app); stable builds never do.
  auto nl = list;
  nl.push_back(rel("nightly-1.10.4", "BULB.TXT", base + "nightly-1.10.4/BULB.TXT", "sha256:" + sha, body.size(), "pre"));
  nl.push_back(rel("nightly-3.0.0.9", "app", base + "nightly-3.0.0.9/app", "sha256:" + sha, body.size(), "pre"));
  nl.push_back(rel("nightly-1.10.5", "BULB.TXT", base + "nightly-1.10.5/BULB.TXT", "sha256:" + sha, body.size(), "draft"));
  auto st = parse_releases(nl.dump(), "app");
  CHECK(st && st->os->version == "1.10" && st->studio->version == "3.0.0");
  auto ng = parse_releases(nl.dump(), "app", true);
  CHECK(ng && ng->os->version == "1.10.4" && ng->studio->version == "3.0.0");
  // A stable release newer than the last nightly wins on the nightly channel too.
  nl.push_back(rel("os-v1.11", "BULB.TXT", base + "os-v1.11/BULB.TXT", "sha256:" + sha, body.size()));
  CHECK(parse_releases(nl.dump(), "app", true)->os->version == "1.11");
  CHECK(version_newer("1.6.2.7", "1.6.2") && version_newer("1.6.3", "1.6.2.7"));
  CHECK(parse_releases("[]", "app") && !parse_releases("[]", "app")->os);
  CHECK(!parse_releases("{\"message\":\"Not Found\"}", "app") && !parse_releases("<html>", "app"));
  CHECK(parse_releases(R"([{"tag_name":null,"assets":3},{"tag_name":"os-v1","assets":[{"name":5}]}])", "app"));
  TempDir t;
  fs::path dst = t.p / "sub" / "BULB.TXT";
  auto good = [&](const std::string&, const fs::path& p, uint64_t) { write_file(p, body); return Status{}; };
  auto bad = [&](const std::string&, const fs::path& p, uint64_t) { write_file(p, std::string(5000, 'y')); return Status{}; };
  auto off = [&](const std::string&, const fs::path&, uint64_t) { return Status(err("offline")); };
  CHECK(download_release(*r->os, dst, good) && read_file(dst) == body);
  write_file(dst, "keep me");
  CHECK(!download_release(*r->os, dst, bad) && read_file(dst) == "keep me");
  CHECK(!download_release(*r->os, dst, off) && read_file(dst) == "keep me");
  std::error_code ec;
  CHECK(!fs::exists(dst.string() + ".part", ec));
  CHECK(!platform::http_download("http://example.com/", t.p / "x", 100));  // never without https
}

// The numbers below come from running mode_lab.py (see the conflict table in its data).
static void test_modes() {
  auto& c = builtin_modes();
  CHECK(c.modes.size() == 31 && c.cells.size() == 904 && c.stub.size() == 496);
  // The display aspect code (get_movie_aspect and its caller) stays stock: changing it to 3:2
  // made 3K Open Gate 50/60p crash the camera in live view.
  bool display_code = false;
  for (auto& x : c.cells)
    display_code |= (x.addr >= 0x11CF781B0 && x.addr < 0x11CF782B0) || (x.addr >= 0x11D061F00 && x.addr < 0x11D061F70);
  CHECK(!display_code);
  CHECK(!addr_allowed(OpKind::Code32, 0x11D061F10) && !addr_allowed(OpKind::Code32, 0x11CF78234));
  std::set<std::string> groups;
  for (auto& m : c.modes) {
    std::set<uint16_t> ids;
    for (auto& r : m.rows) ids.insert(r.begin(), r.end());
    CHECK(m.entries.size() == ids.size() && !ids.empty() && !m.sensor.empty());
    for (int t : {kRowsListNtsc, kRowsListPal, kRowsList24})  // every listed entry is allowed too
      for (auto q : m.rows[t]) CHECK(std::count(m.rows[t + 1].begin(), m.rows[t + 1].end(), q) == 1);
    groups.insert(m.group);
  }
  CHECK(groups.size() == 3 && !c.find("3k_og_hfr") && !c.find("6k_xpan_48p") && !c.find("6k_xpan_60p"));
  auto& xp = c.find("6k_xpan240_60p")->entries;
  CHECK(xp[0].size == "3840x1600" && xp[0].fps == "59.94p" && xp[0].mbps == 200 && xp[1].fps == "50.00p");
  CHECK(!c.find("6k_xpan240_60p")->stock_impact.empty());
  int tested = 0, blocked = 0;
  for (auto& m : c.modes) tested += m.tested;
  for (auto& x : c.cells) blocked += !addr_allowed(x.kind, x.addr);
  CHECK(tested == 8 && blocked == 0);  // full_height_48p moved to Experimental (8px center strip caveat)
  auto conflict = [&](const char* a, const char* b) {
    auto m = merge_modes(c, {a, b});
    return m.conflicts.empty() ? 0 : m.conflicts[0].hard ? 2 : 1;
  };
  CHECK(conflict("full_height_48p", "2k_og_120p") == 0);
  CHECK(conflict("full_height_48p", "ff_12bit_48p") == 0);
  CHECK(conflict("full_height_48p", "6k_xpan240_60p") == 0);  // zero crop clash after dropping asp=0!
  CHECK(conflict("6k_xpan240_60p", "2k_og_120p") == 1);
  CHECK(conflict("6k_xpan240_60p", "ff_12bit_48p") == 2);
  CHECK(conflict("6k_xpan240_60p", "3k_og_60p") == 2);
  auto all = merge_modes(c, {"full_height_48p", "6k_xpan240_60p", "ff_12bit_48p", "2k_og_120p"});
  CHECK(all.rows[kRowsListNtsc].size() == 7 && all.rows[kRowsList24].empty());
  // Modes that can't be on together: the generator's lists (also in Lightbulb OS) match the rule here.
  {
    auto blob = lb::assets::modes_json();
    auto raw = nlohmann::json::parse(std::string(reinterpret_cast<const char*>(blob.data()), blob.size()));
    bool same = true, symmetric = true;
    for (auto& jm : raw.at("modes")) {
      auto mine = hard_conflicts(c, jm.at("id"));
      same &= mine == jm.at("conflicts").get<std::vector<std::string>>();
      for (auto& o : mine) {
        auto back = hard_conflicts(c, o);
        symmetric &= std::find(back.begin(), back.end(), jm.at("id").get<std::string>()) != back.end();
      }
    }
    CHECK(same && symmetric);
  }
  auto x60 = hard_conflicts(c, "6k_xpan240_60p");
  CHECK(std::find(x60.begin(), x60.end(), "3k_og_60p") != x60.end() && hard_conflicts(c, "full_height_48p").empty());
  CHECK(!modes_conflict_error(c, {"6k_xpan240_60p", "3k_og_60p"}).empty() && modes_conflict_error(c, {"6k_xpan240_60p", "6k_xpan240_48p", "full_height_48p"}).empty());
  ModeSet every;  // as many as can be on together: each mode unless it conflicts with an earlier one
  for (auto& m : c.modes) {
    auto ex = hard_conflicts(c, m.id);
    if (std::none_of(ex.begin(), ex.end(), [&](auto& id) { return every.count(id) != 0; })) every.insert(m.id);
  }
  CHECK(every.size() >= 19 && modes_conflict_error(c, every).empty());
  // The sensor crop table is not soft: 6K XPan 48p and 2K Open Gate 120p need different full-frame 16:9 crops.
  auto x48 = hard_conflicts(c, "6k_xpan240_48p");
  CHECK(std::find(x48.begin(), x48.end(), "2k_og_120p") != x48.end() && std::find(x48.begin(), x48.end(), "3k_ultra_hfr") != x48.end());
  // Patches that rebuild the same entries as a mode, or set the same sensor mode as another patch.
  {
    auto& pc = builtin_catalog();
    auto conf = [&](const char* id, int ch) { return patch_mode_conflicts(c, *pc.find(id), ch); };
    auto has = [](const std::vector<std::string>& v, const char* id) { return std::find(v.begin(), v.end(), id) != v.end(); };
    CHECK(has(conf("rec_cs4k_60p", 2), "3k_og_60p") && has(conf("rec_cs4k_60p", 2), "6k_xpan240_60p"));
    // CinemaScope 4K 4096x1728 goes with every mode that keeps C4K at 1728 lines; 8:3 XPan records 1536.
    CHECK(conf("rec_cs4k_60p", 1) == std::vector<std::string>{"6k_xpan83_48p"});
    // The two XPan variants change the same cells to other sizes: one variant at a time. Within a
    // variant, 48p and 50/60p agree on every shared cell and go together.
    auto family = [](const std::string& id) { return id.substr(0, id.rfind('_')); };
    for (const char* a : {"6k_xpan240_48p", "6k_xpan83_48p", "6k_xpan240_60p", "6k_xpan83_60p"})
      for (const char* b : {"6k_xpan240_48p", "6k_xpan83_48p", "6k_xpan240_60p", "6k_xpan83_60p"})
        if (std::string(a) != b) CHECK(has(hard_conflicts(c, a), b) == (family(a) != family(b)));
    CHECK(conf("rec_cs6k", 1) == std::vector<std::string>{"6k_xpan_24p"} && conf("rec_og_size", 4) == std::vector<std::string>{"3k_og_24p"});
    CHECK(patches_clash(*pc.find("rec_cs6k"), 2, *pc.find("rec_sensor_lab"), 2) && !patches_clash(*pc.find("rec_cs6k"), 2, *pc.find("rec_sensor_lab"), 1));
    // Processing patches go with every mode and every other patch.
    bool proc_free = true;
    for (auto& p : pc.patches) {
      if (p.group != "NR OFF" && p.group != "SHARP OFF") continue;
      for (int ch = 1; ch < int(p.choices.size()); ++ch) {
        proc_free &= patch_mode_conflicts(c, p, ch).empty();
        for (auto& q : pc.patches)
          for (int d = 1; d < int(q.choices.size()); ++d) proc_free &= !patches_clash(p, ch, q, d);
      }
    }
    CHECK(proc_free);
    PatchPicks all_proc;
    for (auto& p : pc.patches)
      if (p.group == "NR OFF" || p.group == "SHARP OFF") all_proc.push_back({p.id, 1});
    CHECK(selection_conflict_error(pc, c, all_proc, every).empty());
    auto e1 = selection_conflict_error(pc, c, {{"rec_cs4k_60p", 2}}, {"3k_og_60p"});
    auto e2 = selection_conflict_error(pc, c, {{"rec_cs6k", 2}, {"rec_sensor_lab", 3}}, {});
    CHECK(e1.find("can't be on together") != std::string::npos && e1.find("CinemaScope") != std::string::npos && e2.find("Sensor Lab") != std::string::npos);
    CHECK(selection_conflict_error(pc, c, {{"rec_cs4k_60p", 1}, {"rec_cs6k", 0}}, {"6k_xpan240_48p"}).empty());
  }

  auto link = std::make_unique<MockLink>();
  auto* raw = link.get();
  Camera cam(std::move(link), {});
  auto cells_are = [&](const ModeMerge& m) {
    for (size_t i = 0; i < c.cells.size(); ++i) {
      auto& x = c.cells[i];
      auto it = m.cells.find(int(i));
      if (it == m.cells.end()) continue;
      uint32_t v = is16(x.kind) ? *raw->read16(x.addr) : *raw->read32(x.addr);
      if (v != it->second) return false;
    }
    return true;
  };
  CHECK(!cam.status()->modes_active);
  // Modes that can't be on together are refused before anything is read or written.
  size_t writes0 = raw->writes().size();
  auto both = cam.set_modes({"6k_xpan240_60p", "3k_og_60p"}, {}, false);
  CHECK(!both && both.error().find("can't be on together") != std::string::npos && raw->writes().size() == writes0);
  CHECK(!cam.set_modes({"6k_xpan240_60p", "3k_og_60p"}, {}, true));
  CHECK(!cam.set_modes({"3k_og_60p"}, {{"rec_cs4k_60p", 2}}, false) && raw->writes().size() == writes0);
  auto dry = cam.set_modes({"2k_og_120p"}, {}, true);
  CHECK(dry && *dry > 150 && !cam.status()->modes_active && raw->writes().empty());
  ModeSet one{"2k_og_120p"}, two{"2k_og_120p", "full_height_48p"};
  // A cell expected to hold its value already (here: stock, which the mode keeps) but which
  // doesn't is still staged and set.
  int keep = -1;
  for (auto& [i, v] : merge_modes(c, one).cells)
    if (v == c.cells[i].stock && c.cells[i].kind != OpKind::Code32) { keep = i; break; }
  CHECK(keep >= 0);
  auto& kc = c.cells[keep];
  if (is16(kc.kind)) (void)raw->write16(kc.addr, uint16_t(kc.stock ^ 0x5A));
  else (void)raw->write32(kc.addr, kc.stock ^ 0x5A5A);
  CHECK(cam.set_modes(one, {}, false) && cam.status()->modes == one);
  CHECK(cells_are(merge_modes(c, one)));
  auto planned = cam.set_modes(two, {}, true);
  auto staged = cam.set_modes(two, {}, false);
  CHECK(planned && staged && cam.status()->modes == two);  // stacks
  CHECK(*staged < *planned);  // what "one" already set is not staged again
  CHECK(cells_are(merge_modes(c, two)));
  CHECK(*raw->read32(0x1028CF4C0) == 0x010100DB && *raw->read32(0x1028CF4F0) == 0x010100FB && *raw->read32(0x1028CF500) == 0xFFFF);
  CHECK(*raw->read32(0x11CB4AA68) == 0x028CF000 && *raw->read32(0x11D001D40) == 0x028D0A00);
  // The 4:2:2 twins (0x016E, 0x0111, 0x00E8) show the modes' texts but keep their stock size and record
  // green (PS529169): written after the copy, their rows point at the modes' entries, flag bits kept.
  CHECK(*raw->read32(0x1028CF000 + 0x380) == 0x0101016F && *raw->read32(0x1028CF000 + 0x390) == 0x0101816F);
  CHECK(*raw->read32(0x1028D0000 + 0x1E0) == 0x010100FB && *raw->read32(0x1028D0000 + 0x060) == 0x010100D9);
  CHECK(merge_modes(c, two).swaps.size() == 8 && merge_modes(c, {"ff_12bit_48p"}).swaps.empty());  // 4K size kept: 4:2:2 is fine
  CHECK(cam.set_modes(one, {}, false) && cam.status()->modes == one);  // one is taken away again
  bool back = true;
  for (auto& [i, v] : merge_modes(c, {"full_height_48p"}).cells)
    if (!merge_modes(c, one).cells.count(i)) back &= (is16(c.cells[i].kind) ? *raw->read16(c.cells[i].addr) : *raw->read32(c.cells[i].addr)) == c.cells[i].stock;
  CHECK(back);
  CHECK(*raw->read32(0x11CB4A9F8) == 0x0FA000C8);  // no 24 Hz entries: that list stays stock
  ModeSet mov{"alli_4k_400", "prores_c4k"};
  CHECK(merge_modes(c, mov).conflicts.empty() && merge_modes(c, {"prores_c4k", "prores_fhd", "alli_c4k_400"}).conflicts.empty());
  CHECK(cam.set_modes(mov, {}, false) && cam.status()->modes == mov);
  CHECK(*raw->read32(0x1028CF4C0) == 0x010100C9 && *raw->read32(0x1028CF4E0) == 0xFFFF);       // All-Intra in the list
  CHECK(*raw->read32(0x1028D02A0) == 0x010100CA && *raw->read32(0x1028D1260) == 0x010100D6);   // 25p and 24.00p in theirs
  CHECK(*raw->read32(0x1028CFA00 + 332 + 8) == 0x81E601E6 && *raw->read32(0x1028D1A00 + 124 + 4) == 0x81E801E8);  // ProRes: allowed
  CHECK(*raw->read16(0x10F9FEF48) == 9 && *raw->read32(0x11D064EC8) == 0x7100201F);
  CHECK(*raw->read32(0x11CB4A9F8) == 0x028D1000 && *raw->read32(0x11D001D48) == 0x028D1A00);
  CHECK(cam.set_modes({"prores_fhd"}, {}, false) && cam.status()->modes == ModeSet{"prores_fhd"});  // nothing added to the MOV list
  CHECK(*raw->read32(0x11D064EC8) == 0x7100101F && *raw->read32(0x11CB4A9F8) == 0x0FA000C8 && *raw->read32(0x11D001AF8) == 0x028D1A00);
  CHECK(cam.set_modes(every, {}, false) && cam.status()->modes == every);
  (void)raw->write32(0x1028CF4C0, 0x01010000);  // another tool changed the menu
  CHECK(cam.status()->modes_active && !cam.status()->modes_known);
  CHECK(cam.set_modes({}, {}, false));
  CHECK(!cam.status()->modes_active && *raw->read32(0x11CB4AA68) == 0x0FA00338 && *raw->read32(0x11FCF02D0) == 0x17FFFF4C);
  bool stock = true;
  for (auto& x : c.cells) stock &= (is16(x.kind) ? *raw->read16(x.addr) : *raw->read32(x.addr)) == x.stock;
  CHECK(stock);
  // A patch that stays on keeps its cells when a mode that shares them (same values) goes away.
  CHECK(cam.apply({{"rec_cs4k_60p", 1}}, false));
  CHECK(cam.set_modes({"6k_xpan240_48p"}, {{"rec_cs4k_60p", 1}}, false) && cam.set_modes({}, {{"rec_cs4k_60p", 1}}, false));
  CHECK(cam.status()->patch_states["rec_cs4k_60p"] == 1);
  // A patch and a mode that need different values are refused.
  CHECK(cam.apply({{"rec_cs4k_60p", 0}, {"rec_og_size", 4}}, false));
  CHECK(!cam.set_modes({"3k_og_24p"}, {{"rec_og_size", 4}}, false) && cam.status()->patch_states["rec_og_size"] == 4);
  // Unknown code or a running Lightbulb: nothing is written.
  Camera cam2(std::make_unique<MockLink>(), {});
  (void)cam2.link().write32(0x11CE59E08, 0x12345678);
  CHECK(!cam2.set_modes(one, {}, false) && !cam2.status()->modes_active);
  Camera cam3(std::make_unique<MockLink>(), {});
  (void)cam3.link().boot(false, false);
  CHECK(!cam3.set_modes(one, {}, false) && !cam3.status()->modes_active);
}

// Fault-injecting non-mock link (seeded with authentic FW 3.7 stock values) for safety tests.
class FaultLink : public MockLink {
 public:
  FaultLink() {
    for (auto& p : builtin_catalog().patches)
      for (auto& ch : p.choices)
        for (auto& op : ch.ops)
          if (op.stock) {
            for (int k = 0; k < op.count; ++k) {
              uint64_t a = op.addr + uint64_t(k) * op.effective_stride();
              if (is16(op.kind)) (void)MockLink::write16(a, uint16_t(*op.stock));
              else (void)MockLink::write32(a, *op.stock);
            }
          }
    clear_writes();
  }
  bool is_mock() const override { return false; }

  uint64_t ignore_write_va = 0;       // silently drop writes to this VA
  uint64_t flip_read_va = 0;          // XOR read value on every 2nd read of this VA
  int flip_reads_seen = 0;
  bool flip_once = false;             // only the first flipped read is wrong
  uint64_t corrupt_block_va = 0;      // corrupt byte at corrupt_block_off during write_block(va)
  size_t corrupt_block_off = 0;
  int op66_calls = 0;

  Result<uint32_t> read32(uint64_t va) override {
    auto r = MockLink::read32(va);
    if (r && flip_read_va && va == flip_read_va && (++flip_reads_seen % 2 == 0)) {
      if (flip_once) flip_read_va = 0;
      return *r ^ 0x100u;
    }
    return r;
  }
  Status write32(uint64_t va, uint32_t val) override {
    if (ignore_write_va && va == ignore_write_va) return {};
    return MockLink::write32(va, val);
  }
  Status write_block(uint64_t va, const std::vector<uint8_t>& data, const ByteProgress& progress = {}) override {
    auto copy = data;
    if (corrupt_block_va && va == corrupt_block_va && corrupt_block_off < copy.size())
      copy[corrupt_block_off] ^= 0x5Au;
    return MockLink::write_block(va, copy, progress);
  }
  Status run_op66() override {
    ++op66_calls;
    auto st = MockLink::run_op66();
    // The camera's own code changes other bits of a cell right after the commit.
    if (st && fw_touch_va) (void)MockLink::write32(fw_touch_va, *MockLink::read32(fw_touch_va) ^ fw_touch_xor);
    return st;
  }
  uint64_t fw_touch_va = 0;
  uint32_t fw_touch_xor = 0;
};

// R2Y edge shadow words: the camera rewrites their flags and strength with its settings, and only
// bit 0 (the enable bit) is the patch's. Read-back and both restores look at that bit alone and
// leave the camera's newer bits in place.
static void test_rmw_owned_bits() {
  TempDir td;
  auto l = std::make_unique<FaultLink>();
  (void)l->write32(0x117D1A518, 0x05110005);
  (void)l->write32(0x117D1A520, 0x00110005);
  (void)l->write32(0x117D1A528, 0x08110005);
  l->clear_writes();
  l->fw_touch_va = 0x117D1A520;
  l->fw_touch_xor = 0x00440000;  // the setup path rewrites byte 2
  FaultLink* r = l.get();
  fs::path bk = td.p / "r2y.json";
  Camera c(std::move(l), bk);
  auto a = c.apply({{"r2y_edge", 1}}, false);
  CHECK(a.ok() && a->verify_failed.empty());
  CHECK(*r->read32(0x117D1A518) == 0x05110004 && *r->read32(0x117D1A520) == 0x00550004 &&
        *r->read32(0x117D1A528) == 0x08110004);

  // Back to stock for this patch: bit 0 returns, the camera's byte 2 stays.
  r->fw_touch_xor = 0x00000006;  // the tuning path rewrites bits 1 and 2
  auto b = c.apply({{"r2y_edge", 0}}, false);
  CHECK(b.ok() && b->verify_failed.empty());
  CHECK(*r->read32(0x117D1A520) == 0x00550003 && *r->read32(0x117D1A518) == 0x05110005);

  // Restore stock from the backup: same, and every cell leaves the backup.
  CHECK(c.apply({{"r2y_edge", 1}}, false).ok());
  CHECK(*r->read32(0x117D1A520) == 0x00550004);
  r->fw_touch_xor = 0x0F000000;  // byte 3, the strength
  auto res = c.restore_all(false);
  CHECK(res.ok());
  CHECK(*r->read32(0x117D1A520) == 0x0F550005 && *r->read32(0x117D1A528) == 0x08110005);
  BackupStore left(bk);
  CHECK(left.load().ok() && left.cells().empty());
}

static void test_safety_hardening() {
  // 1 & 2: USB pacing defaults + late/stale reply queue drain + anchor check + whole-block redo.
  {
    lb::S5Protocol::Options def;
    CHECK(def.write_pace_us == 2000);
    CHECK(def.read_pace_us == 1000);
    CHECK(def.verify_anchors == true);

    auto pipe = std::make_unique<lbtest::EmulatedCamera>();
    auto* cam = pipe.get();
    (void)cam->mem.write32(0x1C8C0F000, 0xA1B2C3D4);
    cam->preserve_queue = true;
    cam->late_replies = 1;       // first op times out and drops 5 stale pairs (10 packets!) into IN FIFO
    cam->late_stale_pairs = 5;   // exceeds old 3-packet drain cap
    lb::S5Protocol proto(std::move(pipe), no_sleep());
    auto r = proto.read_bytes75(0x1C8C0F000, 4);
    CHECK(r.ok() && lbtest::rd32(*r, 0) == 0xA1B2C3D4);
    CHECK(proto.retries() >= 1);
    CHECK(cam->protocol_errors == 0);
  }

  // 4: Restore verifies every cell, retains unverified cells in backup, and allows restoring legacy EEPROM cells.
  {
    TempDir td;
    fs::path bk = td.p / "backup.json";
    auto link = std::make_unique<FaultLink>();
    FaultLink* raw = link.get();
    Camera cam(std::move(link), bk);

    // Apply a non-code DRAM patch and verify backup was saved.
    auto r = cam.apply({{"rec_cs6k", 1}}, false);
    CHECK(r.ok() && r->verify_failed.empty());
    CHECK(fs::exists(bk));

    // Drop writes to 0x11DD08858 during restore: restore MUST fail and KEEP that cell in backup!
    raw->ignore_write_va = 0x11DD08858;
    auto res = cam.restore_all(false);
    CHECK(!res.ok() && res.error().find("0x11dd08858") != std::string::npos);
    BackupStore partial(bk);
    CHECK(partial.load().ok());
    CHECK(partial.has("dram32:0x11dd08858"));  // failed cell retained!
    CHECK(partial.cells().size() == 1);        // all verified cells were removed

    // Once the cell becomes writable again, a retry restores it and empties the backup.
    raw->ignore_write_va = 0;
    auto res2 = cam.restore_all(false);
    CHECK(res2.ok() && *res2 == 1);
    BackupStore empty(bk);
    CHECK(empty.load().ok() && empty.cells().empty());

    // Legacy EEPROM cell in an old backup file (0x10F883E7E) is still allowed to restore!
    (void)raw->write16(0x10F883E7E, 0x0000);  // pretend old tool zeroed it
    BackupStore legacy(bk);
    legacy.put(BackupStore::key(OpKind::Dram16, 0x10F883E7E), 0x8080);
    CHECK(legacy.save().ok());
    Camera cam2(std::make_unique<FaultLink>(), bk);
    (void)cam2.link().write16(0x10F883E7E, 0x0000);
    auto res3 = cam2.restore_all(false);
    CHECK(res3.ok() && *res3 == 1);
    CHECK(*cam2.link().read16(0x10F883E7E) == 0x8080);
  }

  // 6: Backup reads: a cell with no known stock value is read twice and an unstable read refused;
  // a read that matches nothing is read again; already-patched cell saves real FW 3.7 stock; garbage refused.
  {
    TempDir td;
    // No known stock value (R2Y .bss shadow): unstable double-read refuses before writing anything.
    auto l1 = std::make_unique<FaultLink>();
    l1->flip_read_va = 0x117D1A518;
    FaultLink* r1 = l1.get();
    Camera c1(std::move(l1), td.p / "b1.json");
    auto a1 = c1.apply({{"r2y_edge", 1}}, false);
    CHECK(!a1.ok() && a1.error().find("Unstable USB read") != std::string::npos);
    CHECK(r1->writes().empty() && r1->op66_calls == 0);

    // A cell with a known stock value is read once; a bad first read is read again, not refused.
    auto l0 = std::make_unique<FaultLink>();
    l0->flip_read_va = 0x11DA61544;
    l0->flip_reads_seen = 1;  // the very first read comes back wrong
    l0->flip_once = true;
    fs::path b0 = td.p / "b0.json";
    Camera c0(std::move(l0), b0);
    auto a0 = c0.apply({{"tdnr_alpha", 1}}, false);
    CHECK(a0.ok() && a0->verify_failed.empty());
    BackupStore s0(b0);
    CHECK(s0.load().ok() && s0.cells().at("code32:0x11da61544") == 0x39400023u);

    // Already-patched cell with missing backup saves TRUE FW 3.7 stock (0x39400023), NOT patched 0x52800023!
    auto l2 = std::make_unique<FaultLink>();
    (void)l2->write32(0x11DA61544, 0x52800023);  // already patched from an earlier session
    l2->clear_writes();
    fs::path b2 = td.p / "b2.json";
    Camera c2(std::move(l2), b2);
    auto a2 = c2.apply({{"tdnr_alpha", 1}}, false);
    CHECK(a2.ok());
    BackupStore s2(b2);
    CHECK(s2.load().ok());
    CHECK(s2.has("code32:0x11da61544") && s2.cells().at("code32:0x11da61544") == 0x39400023u);  // true stock preserved!

    // Unexpected garbage value refuses before writing anything.
    auto l3 = std::make_unique<FaultLink>();
    (void)l3->write32(0x11DD08858, 0xDEADBEEF);
    l3->clear_writes();
    FaultLink* r3 = l3.get();
    Camera c3(std::move(l3), td.p / "b3.json");
    auto a3 = c3.apply({{"rec_cs6k", 1}}, false);
    CHECK(!a3.ok() && a3.error().find("Unexpected memory value") != std::string::npos);
    CHECK(r3->writes().empty());
  }

  // 7: Full byte-for-byte CAVE & STAGE readback before op 0x66: a halfword that came back wrong is
  // written again; one that stays wrong aborts before op 0x66. Plus V8 camera-side bounds (PAE6).
  {
    TempDir td;
    // Corrupt 1 byte in the middle of a fresh CAVE upload (byte 200 of 496): rewritten, then committed.
    auto l1 = std::make_unique<FaultLink>();
    l1->corrupt_block_va = 0x11FCF0000;
    l1->corrupt_block_off = 200;
    FaultLink* r1 = l1.get();
    Camera c1(std::move(l1), td.p / "c1.json");
    auto a1 = c1.apply({{"tdnr_alpha", 1}}, false);
    CHECK(a1.ok() && a1->verify_failed.empty() && r1->op66_calls == 1);
    auto cave = r1->read_bytes(0x11FCF0000, 496);
    CHECK(cave.ok() && *cave == builtin_modes().stub);
    // A CAVE word that never takes the write: caught, op 0x66 never runs.
    auto l1b = std::make_unique<FaultLink>();
    l1b->ignore_write_va = 0x11FCF00C8;
    FaultLink* r1b = l1b.get();
    Camera c1b(std::move(l1b), td.p / "c1b.json");
    auto a1b = c1b.apply({{"tdnr_alpha", 1}}, false);
    CHECK(!a1b.ok() && a1b.error().find("Readback mismatch") != std::string::npos);
    CHECK(r1b->op66_calls == 0);

    // Corrupt 1 byte in the middle of STAGE (byte 20): rewritten, then committed.
    auto l2 = std::make_unique<FaultLink>();
    l2->corrupt_block_va = 0x1C8C04000;
    l2->corrupt_block_off = 20;
    FaultLink* r2 = l2.get();
    Camera c2(std::move(l2), td.p / "c2.json");
    auto a2 = c2.apply({{"tdnr_alpha", 1}}, false);
    CHECK(a2.ok() && a2->verify_failed.empty() && r2->op66_calls == 1);
    CHECK(c2.status()->patch_states["tdnr_alpha"] == 1);
    // A STAGE word that never takes the write: caught, magic disarmed, op 0x66 never runs.
    auto l2b = std::make_unique<FaultLink>();
    l2b->ignore_write_va = 0x1C8C04014;
    FaultLink* r2b = l2b.get();
    Camera c2b(std::move(l2b), td.p / "c2b.json");
    auto a2b = c2b.apply({{"tdnr_alpha", 1}}, false);
    CHECK(!a2b.ok() && a2b.error().find("Readback mismatch") != std::string::npos);
    CHECK(r2b->op66_calls == 0);
    CHECK(*r2b->read32(0x1C8C04000) == 0);  // stage magic disarmed

    // Camera-side V8 stub rejects an out-of-range write (EEPROM mirror 0x10F883E7E) with PAE6!
    MockLink m;
    uint16_t orig_eep = *m.read16(0x10F883E7E);
    (void)m.write32(0x11FCF02D0, 0x17FFFF4C);  // arm handler
    (void)m.write32(0x1C8C04000, 0x50415436);  // STAGE_MAGIC
    (void)m.write32(0x1C8C04004, 1);           // 1 op
    (void)m.write32(0x1C8C04008, 0);           // flags = 0
    (void)m.write32(0x1C8C0400C, 0);           // 0 copies
    (void)m.write32(0x1C8C04010, 0x0F883E7Eu | 1u);  // forbidden EEPROM address (halfword)
    (void)m.write32(0x1C8C04014, 0x0000);
    CHECK(m.run_op66().ok());
    CHECK(*m.read32(0x1C8C04008) == 0x50414536u);  // "PAE6"
    CHECK(*m.read32(0x1C8C0400C) == 0u);           // 0 ops applied
    CHECK(*m.read16(0x10F883E7E) == orig_eep);     // untouched!
  }
}

// Activity log file, step lines and failure details: what a user copies into a bug report.
static void test_log_and_jobs() {
  namespace fs = std::filesystem;
  fs::path dir = fs::temp_directory_path() / ("lb_log_test_" + std::to_string(std::rand()));
  std::error_code ec;
  fs::remove_all(dir, ec);
  log_info("before the file");  // earlier lines are written when the file is set
  ActivityLog::get().set_file(dir / "studio.log");
  CHECK(ActivityLog::get().file() == dir / "studio.log");

  JobRunner jobs;
  std::atomic<int> done{0};
  jobs.submit("Test task", [&](JobContext& ctx) -> Status {
    ctx.progress("Reading block (1/3)", 0.1f);
    ctx.progress("Reading block (2/3)", 0.5f);  // same step: no second log line
    ctx.progress("Checking values at 0x11D217654", 0.9f);
    ++done;
    return err("value at 0x11D217654 is 0x12001c01, expected 0x12001c00");
  });
  for (int i = 0; i < 500 && (done == 0 || jobs.busy()); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  auto oc = jobs.last_outcome();
  CHECK(oc && !oc->ok && oc->stage == "Checking values at 0x11D217654");
  std::string d = oc ? oc->details() : "";
  CHECK(d.find("Task: Test task (failed)") != std::string::npos);
  CHECK(d.find("Last step: Checking values at 0x11D217654") != std::string::npos);
  CHECK(d.find("Error: value at 0x11D217654") != std::string::npos);
  CHECK(d.find("Took: ") != std::string::npos);

  std::string all = ActivityLog::get().text();
  auto count = [&](const std::string& needle) {
    size_t n = 0;
    for (size_t at = all.find(needle); at != std::string::npos; at = all.find(needle, at + 1)) ++n;
    return n;
  };
  CHECK(count("Test task: started") == 1);
  CHECK(count("Reading block") == 1);
  CHECK(count("ERROR Test task: failed (") == 1);
  CHECK(count("during \"Checking values at 0x11D217654\": value at") == 1);

  std::string file;
  {
    std::ifstream f(dir / "studio.log");  // closed before the folder is removed (Windows)
    file.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  }
  CHECK(file.find("INFO  before the file") != std::string::npos);
  CHECK(file.find("ERROR Test task: failed") != std::string::npos);
  // Lines carry the date and milliseconds: "YYYY-MM-DD HH:MM:SS.mmm LEVEL text".
  auto nl = file.find("INFO  before the file");
  CHECK(nl != std::string::npos && nl >= 24 && file[nl - 5] == '.' && file[nl - 24 + 4] == '-');

  CHECK(format_duration(std::chrono::milliseconds(850)) == "850 ms");
  CHECK(format_duration(std::chrono::milliseconds(3200)) == "3.2 s");
  CHECK(format_duration(std::chrono::milliseconds(125000)) == "2 min 05 s");
  ActivityLog::get().set_file({});  // closes the log file
  CHECK(ActivityLog::get().file().empty());
  fs::remove_all(dir, ec);
  CHECK(!ec && !fs::exists(dir));
}

static uint32_t test_crc32(const uint8_t* p, size_t n) {
  uint32_t c = 0xFFFFFFFFU;
  for (size_t i = 0; i < n; ++i) {
    c ^= p[i];
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320U & (0U - (c & 1U)));
  }
  return c ^ 0xFFFFFFFFU;
}

static void push_u16(std::vector<uint8_t>& b, uint16_t v) {
  b.push_back(static_cast<uint8_t>(v & 0xFF));
  b.push_back(static_cast<uint8_t>(v >> 8));
}

static void push_u32(std::vector<uint8_t>& b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
}

static void push_u64(std::vector<uint8_t>& b, uint64_t v) {
  for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
}

static void test_export_folder_name() {
  CHECK(cinemadng_folder_name("", "RAW028") == "RAW028_CinemaDNG");
  CHECK(cinemadng_folder_name("{clip}_CinemaDNG", "RAW028") == "RAW028_CinemaDNG");
  CHECK(cinemadng_folder_name("Shoot A/{clip}: take?", "RAW028") == "Shoot A_RAW028_ take_");
  CHECK(cinemadng_folder_name("  {clip} grade. ", "RAW1") == "RAW1 grade");
  CHECK(cinemadng_folder_name(" .. ", "RAW1") == "RAW1_CinemaDNG");
  TempDir t;
  CHECK(unused_folder(t.p, "A") == t.p / "A");
  fs::create_directories(t.p / "A");
  CHECK(unused_folder(t.p, "A") == t.p / "A_2");
  fs::create_directories(t.p / "A_2");
  CHECK(unused_folder(t.p, "A") == t.p / "A_3");
}

static void test_raw_dng() {
  // 1) User-friendly SD speed benchmark parsing & card grading (all 5 tiers + stall check)
  const std::string v30_txt =
      "# LIGHTBULB SDBENCH\n"
      "SCHEMA=SDBENCH_V1\n"
      "SWEEP 64K 65536 33554432 2380 14.1 1 4 19 0\n"
      "SWEEP 256K 262144 33554432 1320 25.4 5 10 38 0\n"
      "SWEEP 1M 1048576 33554432 970 34.6 24 30 62 0\n"
      "SWEEP 4M 4194304 33554432 848 39.6 92 106 144 0\n"
      "SUSTAINED_MBPS=39.6\n"
      "BEST_CHUNK_KIB=4096\n"
      "MAX_CHUNK_MS=144\n"
      "# END_SDBENCH\n";
  auto rep = parse_sdbench_text(v30_txt);
  CHECK(rep.exists);
  CHECK(rep.sweeps.size() == 4);
  CHECK(rep.best_mbps > 39.5 && rep.best_mbps < 39.7);
  CHECK(rep.best_chunk_kib == 4096);
  CHECK(rep.max_stall_ms == 144);
  CHECK(rep.stalls_ok);
  CHECK(rep.grade == SdCardGrade::GoodV30);
  CHECK(rep.modes.size() == 6);
  CHECK(rep.modes[0].continuous_ok);   // 1080p LOG6/LOG7 (21 MB/s)
  CHECK(rep.modes[1].continuous_ok);   // 2K OG LOG6/LOG7 (27 MB/s)
  CHECK(rep.modes[2].continuous_ok);   // 3K 2.39:1 LOG6 6:1 (30 MB/s)
  CHECK(rep.modes[3].continuous_ok);   // 3K 2.39:1 LOG7 5:1 (37 MB/s)
  CHECK(!rep.modes[4].continuous_ok);  // 2K OG Lossless (49 MB/s)
  CHECK(!rep.modes[5].continuous_ok);  // 3K OG LOG6/LOG7 (59 MB/s)

  // 64 MiB endurance pass + SLC cache drop detection
  const std::string slc_txt =
      "SWEEP 4M 4194304 16777216 400 41.9 95 100 110 0\n"
      "SUSTAINED_64M_MBPS=31.0\n"
      "SUSTAINED_TAIL_MBPS=28.5\n"
      "SUSTAINED_MIN_CHUNK_MBPS=24.2\n"
      "SUSTAINED_MAX_MS=173\n"
      "SUSTAINED_MBPS=28.5\n"
      "# END_SDBENCH\n";
  auto slc = parse_sdbench_text(slc_txt);
  CHECK(slc.has_64m_endurance && slc.slc_drop_detected);
  CHECK(slc.grade == SdCardGrade::FairBasic);
  CHECK(slc.sustained_max_ms == 173 && slc.stalls_ok);

  CHECK(parse_sdbench_text("SUSTAINED_MBPS=14.2\nMAX_CHUNK_MS=500\n").grade == SdCardGrade::TooSlow);
  CHECK(!parse_sdbench_text("SUSTAINED_MBPS=14.2\nMAX_CHUNK_MS=500\n").stalls_ok);
  CHECK(parse_sdbench_text("SUSTAINED_MBPS=24.0\n").grade == SdCardGrade::FairBasic);
  CHECK(parse_sdbench_text("SUSTAINED_MBPS=62.5\n").grade == SdCardGrade::GreatV60);
  CHECK(parse_sdbench_text("SUSTAINED_MBPS=125.0\n").grade == SdCardGrade::ExcellentV90);
  CHECK(!parse_sdbench_text("# empty\n").exists);

  TempDir sd;
  fs::create_directories(sd.p / "DATA");
  write_file(sd.p / "DATA" / "SDBENCH.TXT", v30_txt);
  auto from_sd = read_sd_bench(sd.p);
  CHECK(from_sd.has_value());
  CHECK(from_sd->grade == SdCardGrade::GoodV30);

  // 2) Cinema frame rate snapping
  CHECK(snap_cinema_fps(23.976) == std::make_pair(24000, 1001));
  CHECK(snap_cinema_fps(24.10)  == std::make_pair(24, 1));
  CHECK(snap_cinema_fps(25.02)  == std::make_pair(25, 1));
  CHECK(snap_cinema_fps(29.97)  == std::make_pair(30000, 1001));
  CHECK(snap_cinema_fps(59.94)  == std::make_pair(60000, 1001));

  // 3) Codec decoders: RAW16, HW12P/RAW12P, LOG8_RAW + malformed rejection
  const uint32_t W = 16, H = 4, N = W * H;
  std::vector<uint8_t> raw16_bytes(N * 2);
  for (uint32_t i = 0; i < N; ++i) {
    uint16_t v = static_cast<uint16_t>(512 + i * 256);
    raw16_bytes[i * 2]     = static_cast<uint8_t>(v & 0xFF);
    raw16_bytes[i * 2 + 1] = static_cast<uint8_t>(v >> 8);
  }
  auto d16 = decode_s5rv_payload(0, raw16_bytes.data(), raw16_bytes.size(), W, H);
  CHECK(d16.ok() && d16->size() == N);
  CHECK((*d16)[0] == 512 && (*d16)[10] == static_cast<uint16_t>(512 + 10 * 256));

  std::vector<uint8_t> hw12p_bytes((N * 3) / 2);
  for (uint32_t i = 0; i < N; i += 2) {
    uint32_t a = (32U + i * 17U) & 0xFFFU;
    uint32_t b = (32U + (i + 1U) * 17U) & 0xFFFU;
    size_t o = (i / 2) * 3;
    hw12p_bytes[o]     = static_cast<uint8_t>(a & 0xFFU);
    hw12p_bytes[o + 1] = static_cast<uint8_t>(((a >> 8) & 0x0FU) | ((b & 0x0FU) << 4));
    hw12p_bytes[o + 2] = static_cast<uint8_t>((b >> 4) & 0xFFU);
  }
  auto d12 = decode_s5rv_payload(6, hw12p_bytes.data(), hw12p_bytes.size(), W, H);
  CHECK(d12.ok() && d12->size() == N);
  CHECK((*d12)[0] == (32U << 4) && (*d12)[1] == ((32U + 17U) << 4));
  CHECK((*d12)[N - 1] == (((32U + (N - 1U) * 17U) & 0xFFFU) << 4));

  std::vector<uint8_t> log8_bytes(N);
  for (uint32_t i = 0; i < N; ++i) log8_bytes[i] = static_cast<uint8_t>(i * 4);
  auto dlog = decode_s5rv_payload(5, log8_bytes.data(), log8_bytes.size(), W, H);
  CHECK(dlog.ok() && dlog->size() == N);
  CHECK((*dlog)[0] == 16);  // midpoint of [0, 1] in 12-bit << 4
  CHECK((*dlog)[N - 1] > (*dlog)[N / 2] && (*dlog)[N / 2] > (*dlog)[1]);

  CHECK(!decode_s5rv_payload(6, hw12p_bytes.data(), hw12p_bytes.size() - 3, W, H).ok());
  CHECK(!decode_s5rv_payload(99, hw12p_bytes.data(), hw12p_bytes.size(), W, H).ok());

  // LOG8_DPCM (codec 3): row 0 h=0 (constant), row 1 h=2 (zigzag +1/-1 with 4 pad bits)
  std::vector<uint8_t> dpcm;
  // Row 0: hdr=0x00, v0=10, v1=20 -> 16 pixels alternating 10, 20
  dpcm.push_back(0x00);
  dpcm.push_back(10);
  dpcm.push_back(20);
  // Row 1: hdr=0x02, v0=10, v1=20, then 14 2-bit residuals: zigzag 2 (+1) for even, 1 (-1) for odd
  dpcm.push_back(0x02);
  dpcm.push_back(10);
  dpcm.push_back(20);
  uint64_t rbits = 0;
  for (int i = 0; i < 14; ++i) rbits |= static_cast<uint64_t>((i & 1) ? 1U : 2U) << (i * 2);
  for (int b = 0; b < 4; ++b) dpcm.push_back(static_cast<uint8_t>((rbits >> (b * 8)) & 0xFFU));
  auto ddpcm = decode_s5rv_payload(3, dpcm.data(), dpcm.size(), 16, 2);
  CHECK(ddpcm.ok() && ddpcm->size() == 32);
  if (ddpcm.ok()) {
    CHECK((*ddpcm)[0] == (*ddpcm)[14]);   // row 0 even pixels equal
    CHECK((*ddpcm)[1] == (*ddpcm)[15]);   // row 0 odd pixels equal
    CHECK((*ddpcm)[16 + 14] > (*ddpcm)[16 + 0]);  // row 1 even increased by +7
    CHECK((*ddpcm)[16 + 15] < (*ddpcm)[16 + 1]);  // row 1 odd decreased by -7
  }

  // 4) Synthetic 2-frame S5RV v1 HW12P clip -> scan_sd_raw_clips -> inspect -> DaVinci CinemaDNG export
  std::vector<uint8_t> clip;
  // 64-byte S5RV file header
  push_u32(clip, 0x56523553U);  // "S5RV"
  push_u16(clip, 1);            // version
  push_u16(clip, 64);           // header_bytes
  push_u32(clip, W);
  push_u32(clip, H);
  push_u16(clip, 16);           // bits_in
  push_u16(clip, 512);          // black_level
  clip.push_back(0);            // cfa_phase RGGB
  clip.push_back(6);            // codec_id HW12P
  clip.push_back(1);            // rec_mode BURST
  clip.push_back(0);            // crop_id 0
  push_u32(clip, 24000000U);    // cntvct_hz
  push_u32(clip, 0);            // start_cntvct_lo
  push_u32(clip, 0);            // start_cntvct_hi
  push_u32(clip, 0);            // sensor_stride_bytes
  for (int i = 0; i < 20; ++i) clip.push_back(0);
  uint32_t hcrc = test_crc32(clip.data(), 60);
  push_u32(clip, hcrc);
  CHECK(clip.size() == 64);

  // Two frames spaced 41.67 ms apart (1,000,000 ticks @ 24 MHz = 24.0 fps)
  for (uint32_t fi = 0; fi < 2; ++fi) {
    std::vector<uint8_t> fhdr;
    push_u32(fhdr, 0x52463553U);  // "S5FR"
    push_u32(fhdr, fi);
    push_u64(fhdr, static_cast<uint64_t>(fi) * 1000000ULL);
    push_u32(fhdr, static_cast<uint32_t>(hw12p_bytes.size()));
    push_u32(fhdr, test_crc32(hw12p_bytes.data(), hw12p_bytes.size()));
    push_u16(fhdr, 0);
    push_u16(fhdr, 1);  // bit 0 = payload_crc_valid
    push_u32(fhdr, test_crc32(fhdr.data(), 28));
    CHECK(fhdr.size() == 32);
    clip.insert(clip.end(), fhdr.begin(), fhdr.end());
    clip.insert(clip.end(), hw12p_bytes.begin(), hw12p_bytes.end());
  }
  // 32-byte footer (s5rv_end_hdr_t)
  std::vector<uint8_t> ftr;
  push_u32(ftr, 0x4E453553U);  // "S5EN"
  push_u32(ftr, 2);            // frame_count
  push_u64(ftr, clip.size());  // total_bytes prior to footer
  push_u64(ftr, 2000000ULL);   // end_ticks
  push_u32(ftr, 0);            // dropped
  push_u32(ftr, test_crc32(ftr.data(), 28));
  CHECK(ftr.size() == 32);
  clip.insert(clip.end(), ftr.begin(), ftr.end());

  fs::path clip_path = sd.p / "DATA" / "RAW007.BIN";
  {
    std::ofstream f(clip_path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(clip.data()), static_cast<std::streamsize>(clip.size()));
  }
  fs::path clip_older = sd.p / "DATA" / "RAW002.BIN";
  {
    std::ofstream f(clip_older, std::ios::binary);
    f.write(reinterpret_cast<const char*>(clip.data()), static_cast<std::streamsize>(clip.size()));
  }

  auto clips = scan_sd_raw_clips(sd.p);
  CHECK(clips.size() == 2);
  if (clips.size() < 2) return;
  CHECK(clips[0].name == "RAW007.BIN");  // newest recorded clip first!
  CHECK(clips[1].name == "RAW002.BIN");
  CHECK(clips[0].width == W && clips[0].height == H);
  CHECK(clips[0].codec_id == 6 && clips[0].codec_name == "HW12P");
  CHECK(clips[0].frame_count == 2 && clips[0].has_footer && !clips[0].truncated);
  CHECK(clips[0].fps_num == 24 && clips[0].fps_den == 1);

  int prog_calls = 0;
  auto exp = export_s5rv_to_cinemadng(clip_path, sd.p / "exports", [&](const std::string&, float) {
    ++prog_calls;
    return true;
  });
  CHECK(exp.ok());
  CHECK(exp->frames_exported == 2);
  CHECK(exp->fps_num == 24 && exp->fps_den == 1);
  CHECK(prog_calls >= 2);
  CHECK(fs::is_regular_file(exp->out_dir / "RAW007_000000.dng"));
  CHECK(fs::is_regular_file(exp->out_dir / "RAW007_000001.dng"));
  CHECK(fs::is_regular_file(exp->out_dir / "manifest.json"));

  // Verify CinemaDNG 1.4 TIFF structure (34 strictly ascending tags incl. FrameRate 51044)
  std::string dng = read_file(exp->out_dir / "RAW007_000000.dng");
  CHECK(dng.size() > N * 2 + 400);
  CHECK(dng[0] == 'I' && dng[1] == 'I' && static_cast<uint8_t>(dng[2]) == 42);
  auto u16at = [&](size_t o) -> uint16_t {
    return static_cast<uint16_t>(static_cast<uint8_t>(dng[o]) | (static_cast<uint8_t>(dng[o + 1]) << 8));
  };
  auto u32at = [&](size_t o) -> uint32_t {
    return static_cast<uint32_t>(static_cast<uint8_t>(dng[o])) |
           (static_cast<uint32_t>(static_cast<uint8_t>(dng[o + 1])) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(dng[o + 2])) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(dng[o + 3])) << 24);
  };
  uint32_t ifd_off = u32at(4);
  uint16_t ntags = u16at(ifd_off);
  CHECK(ntags == 34);
  uint16_t prev_tag = 0;
  bool has_framerate = false, has_cm1 = false, has_cm2 = false, has_active_area = false;
  bool has_tc = false, has_reel = false;
  uint32_t white = 0, illum1 = 0;
  for (uint16_t t = 0; t < ntags; ++t) {
    uint16_t tag = u16at(ifd_off + 2 + t * 12);
    if (tag == 50717) white = u32at(ifd_off + 2 + t * 12 + 8);
    if (tag == 50778) illum1 = u16at(ifd_off + 2 + t * 12 + 8);
    if (tag == 51043) has_tc = true;
    if (tag == 51081) has_reel = true;
    CHECK(tag > prev_tag);
    prev_tag = tag;
    if (tag == 51044) {
      has_framerate = true;
      uint32_t voff = u32at(ifd_off + 2 + t * 12 + 8);
      CHECK(u32at(voff) == 24 && u32at(voff + 4) == 1);
    }
    if (tag == 50721) has_cm1 = true;
    if (tag == 50722) has_cm2 = true;
    if (tag == 50829) has_active_area = true;
  }
  // One D65 colour matrix (the DC-S5M2's), white at the sensor's clip point, timecode and reel name.
  CHECK(has_framerate && has_cm1 && !has_cm2 && has_active_area);
  CHECK(white == 63984 && illum1 == 21);
  CHECK(has_tc && has_reel);
  CHECK(dng.find("Panasonic") != std::string::npos);
  CHECK(dng.find("DC-S5M2") != std::string::npos);

  // 5) Detailed inspector, random-access decode, Bayer preview demosaic & trimmed FPS-override export
  auto det = inspect_s5rv_clip_detailed(clip_path);
  CHECK(det.ok() && det->frames.size() == 2);
  if (det.ok()) {
    CHECK(det->frames[1].dt_ms > 41.0f && det->frames[1].dt_ms < 42.5f);
    CHECK(det->compression_ratio > 1.3 && det->compression_ratio < 1.4);
    auto f1 = decode_s5rv_frame_at(*det, 1);
    CHECK(f1.ok() && f1->size() == N);
    if (f1.ok()) {
      auto prev = demosaic_bayer_preview(f1->data(), W, H, 512, 0, 0.5f, 2, 0);
      CHECK(prev.width == W / 2 && prev.height == H / 2);
      CHECK(prev.rgba.size() == (W / 2) * (H / 2) * 4);
      uint32_t hsum = 0;
      for (uint32_t c : prev.hist_luma) hsum += c;
      CHECK(hsum == prev.width * prev.height);

      // Verify V-Log view mode lifts shadows to Panasonic V-Log 0.125 floor (>= 31/255) and differs from LUT
      auto prev_vlog = demosaic_bayer_preview(f1->data(), W, H, 512, 0, 0.5f, 2, 1);
      CHECK(prev_vlog.width == prev.width && prev_vlog.height == prev.height);
      CHECK(prev_vlog.rgba[0] >= 31 && prev_vlog.rgba[1] >= 31 && prev_vlog.rgba[2] >= 31);
      CHECK(prev_vlog.rgba != prev.rgba);

      // Full resolution (zoomed player): one pixel per sensor pixel, and on a flat field every
      // pixel has exactly the half-resolution colour (only the sampling differs).
      auto full = demosaic_bayer_preview(f1->data(), W, H, 512, 0, 0.5f, 2, 0, 0, true);
      CHECK(full.width == W && full.height == H && full.rgba.size() == size_t(W) * H * 4);
      std::vector<uint16_t> flat(N);
      for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) flat[size_t(y) * W + x] = uint16_t((y & 1) ? ((x & 1) ? 9000 : 15000) : ((x & 1) ? 15000 : 11000));
      auto fh = demosaic_bayer_preview(flat.data(), W, H, 512, 0, 0.f, 0, 0);
      auto ff = demosaic_bayer_preview(flat.data(), W, H, 512, 0, 0.f, 0, 0, 0, true);
      bool same = ff.width == W;
      for (uint32_t y = 0; same && y < H; y += 7)
        for (uint32_t x = 0; same && x < W; x += 5)
          for (int c = 0; c < 3; ++c)
            same = same && ff.rgba[(size_t(y) * W + x) * 4 + c] == fh.rgba[(size_t(y / 2) * (W / 2) + x / 2) * 4 + c];
      CHECK(same);
    }
  }

  // 6) A dropped frame (one 24p period missing between frames 1 and 2) is filled with the
  //    previous frame, and the player's white balance becomes the DNG's AsShotNeutral.
  {
    std::vector<uint8_t> gclip(clip.begin(), clip.begin() + 64);
    auto put32 = [&](size_t o, uint32_t v) { for (int b = 0; b < 4; ++b) gclip[o + b] = static_cast<uint8_t>(v >> (8 * b)); };
    put32(48, 24);  // fps_num: the sensor's rate, as the recorder writes it
    put32(52, 1);   // fps_den
    put32(60, test_crc32(gclip.data(), 60));
    const uint64_t ticks[3] = {0, 1000000ULL, 3000000ULL};
    for (uint32_t fi = 0; fi < 3; ++fi) {
      std::vector<uint8_t> fhdr;
      push_u32(fhdr, 0x52463553U);
      push_u32(fhdr, fi);
      push_u64(fhdr, ticks[fi]);
      push_u32(fhdr, static_cast<uint32_t>(hw12p_bytes.size()));
      push_u32(fhdr, test_crc32(hw12p_bytes.data(), hw12p_bytes.size()));
      push_u16(fhdr, 0);
      push_u16(fhdr, 1);
      push_u32(fhdr, test_crc32(fhdr.data(), 28));
      gclip.insert(gclip.end(), fhdr.begin(), fhdr.end());
      gclip.insert(gclip.end(), hw12p_bytes.begin(), hw12p_bytes.end());
    }
    fs::path gpath = sd.p / "gap" / "RAW050.BIN";
    fs::create_directories(gpath.parent_path());
    {
      std::ofstream f(gpath, std::ios::binary);
      f.write(reinterpret_cast<const char*>(gclip.data()), static_cast<std::streamsize>(gclip.size()));
    }
    RawExportOptions gopt;
    gopt.wb_gain_r = 1.25f;  // AsShotNeutral R = 1/1.25 = 0.8
    gopt.wb_gain_b = 2.5f;   // AsShotNeutral B = 1/2.5 = 0.4
    auto gexp = export_s5rv_to_cinemadng(gpath, sd.p / "gap_out", nullptr, gopt);
    CHECK(gexp.ok());
    if (gexp.ok()) {
      CHECK(gexp->frames_exported == 3);
      CHECK(gexp->frames_repeated == 1);
      for (int k = 0; k < 4; ++k) CHECK(fs::is_regular_file(gexp->out_dir / ("RAW050_00000" + std::to_string(k) + ".dng")));
      CHECK(!fs::exists(gexp->out_dir / "RAW050_000004.dng"));
      CHECK(read_file(gexp->out_dir / "RAW050_000002.dng") == read_file(gexp->out_dir / "RAW050_000001.dng"));
      std::string g = read_file(gexp->out_dir / "RAW050_000000.dng");
      auto g32 = [&](size_t o) -> uint32_t {
        uint32_t v = 0;
        for (int b = 0; b < 4; ++b) v |= static_cast<uint32_t>(static_cast<uint8_t>(g[o + b])) << (8 * b);
        return v;
      };
      uint32_t gifd = g32(4);
      uint16_t gn = static_cast<uint16_t>(g32(gifd) & 0xFFFFU);
      bool found = false;
      for (uint16_t t = 0; t < gn; ++t) {
        size_t e = gifd + 2 + t * 12;
        if ((g32(e) & 0xFFFFU) != 50728) continue;
        uint32_t v = g32(e + 8);
        found = g32(v) == 8000 && g32(v + 8) == 10000 && g32(v + 16) == 4000;
      }
      CHECK(found);
      CHECK(read_file(gexp->out_dir / "manifest.json").find("\"frames_repeated\": 1") != std::string::npos);
    }
    RawExportOptions nofill;
    nofill.fill_gaps = false;
    auto nexp = export_s5rv_to_cinemadng(gpath, sd.p / "gap_nofill", nullptr, nofill);
    CHECK(nexp.ok() && nexp->frames_repeated == 0 && !fs::exists(nexp->out_dir / "RAW050_000003.dng"));
  }

  // 7) Audio recorded into the clip (S5AU chunks): parsed, played back with gaps as silence,
  //    and exported as a WAV cut to the exported frames.
  {
    std::vector<uint8_t> aclip(clip.begin(), clip.begin() + 64);
    auto put32 = [&](size_t o, uint32_t v) { for (int b = 0; b < 4; ++b) aclip[o + b] = static_cast<uint8_t>(v >> (8 * b)); };
    put32(48, 24);
    put32(52, 1);
    put32(60, test_crc32(aclip.data(), 60));
    auto pcm = [](uint32_t first, uint32_t n) {
      std::vector<uint8_t> b;
      for (uint32_t k = 0; k < n; ++k) {
        uint16_t l = static_cast<uint16_t>((first + k) & 0x7FFF);
        push_u16(b, l);
        push_u16(b, static_cast<uint16_t>(-static_cast<int16_t>(l)));
      }
      return b;
    };
    auto add_audio = [&](uint32_t seq, uint32_t first, uint32_t n, uint16_t flags) {
      auto body = pcm(first, n);
      std::vector<uint8_t> h;
      push_u32(h, 0x55413553U);  // "S5AU"
      push_u32(h, seq);
      push_u64(h, 500000ULL);    // first audio block arrived 20.8 ms after frame 0
      push_u32(h, static_cast<uint32_t>(body.size()));
      push_u32(h, first);
      push_u16(h, 1024);
      push_u16(h, flags);
      push_u32(h, test_crc32(h.data(), 28));
      aclip.insert(aclip.end(), h.begin(), h.end());
      aclip.insert(aclip.end(), body.begin(), body.end());
    };
    for (uint32_t fi = 0; fi < 3; ++fi) {
      std::vector<uint8_t> fhdr;
      push_u32(fhdr, 0x52463553U);
      push_u32(fhdr, fi);
      push_u64(fhdr, fi * 1000000ULL);
      push_u32(fhdr, static_cast<uint32_t>(hw12p_bytes.size()));
      push_u32(fhdr, test_crc32(hw12p_bytes.data(), hw12p_bytes.size()));
      push_u16(fhdr, 0);
      push_u16(fhdr, 1);
      push_u32(fhdr, test_crc32(fhdr.data(), 28));
      aclip.insert(aclip.end(), fhdr.begin(), fhdr.end());
      aclip.insert(aclip.end(), hw12p_bytes.begin(), hw12p_bytes.end());
      if (fi == 0) add_audio(0, 0, 2048, 0);
      if (fi == 2) add_audio(1, 4096, 1024, 1);  // 2048 samples were lost before this chunk
    }
    fs::path apath = sd.p / "aud" / "RAW060.BIN";
    fs::create_directories(apath.parent_path());
    {
      std::ofstream f(apath, std::ios::binary);
      f.write(reinterpret_cast<const char*>(aclip.data()), static_cast<std::streamsize>(aclip.size()));
    }
    auto ad = inspect_s5rv_clip_detailed(apath);
    CHECK(ad.ok());
    if (ad.ok()) {
      CHECK(ad->frames.size() == 3 && !ad->info.truncated);
      CHECK(ad->info.audio_in_clip && ad->info.audio_chunks == 2 && ad->info.audio_gaps == 1);
      CHECK(ad->audio.size() == 2 && ad->info.audio_end_sample == 5120);
      // Frame 0 was captured 1000 samples before the first block arrived, which held 1024 samples.
      CHECK(std::llround(raw_audio_sample_at_ticks(ad->info, 0)) == 24);
      auto rd = RawFileReader::open(apath);
      CHECK(rd.ok());
      if (rd.ok()) {
        std::vector<int16_t> lr(2 * 8);
        read_clip_audio(*ad, **rd, 2044, 8, lr.data());  // 2044..2047 real, 2048..2051 lost
        CHECK(lr[0] == 2044 && lr[1] == -2044 && lr[6] == 2047 && lr[8] == 0 && lr[15] == 0);
        read_clip_audio(*ad, **rd, 4095, 3, lr.data());
        CHECK(lr[0] == 0 && lr[2] == 4096 && lr[4] == 4097);
        read_clip_audio(*ad, **rd, -4, 6, lr.data());
        CHECK(lr[6] == 0 && lr[8] == 0 && lr[9] == 0);
      }
      auto da = decode_s5rv_frame_at(*ad, 2);
      CHECK(da.ok());
    }
    auto aexp = export_s5rv_to_cinemadng(apath, sd.p / "aud_out", nullptr, RawExportOptions{});
    CHECK(aexp.ok());
    if (aexp.ok()) {
      CHECK(aexp->frames_exported == 3 && aexp->audio_copied && aexp->audio_samples == 6000);
      std::string w = read_file(aexp->out_dir / "RAW060.wav");
      size_t data_pos = w.find("data");
      CHECK(w.substr(0, 4) == "RIFF" && w.find("bext") == 12 && data_pos != std::string::npos);
      size_t pcm_off = (data_pos != std::string::npos) ? data_pos + 8 : 44;
      CHECK(w.size() == pcm_off + 6000 * 4);
      auto s16 = [&](size_t frame, int ch) {
        size_t o = pcm_off + frame * 4 + ch * 2;
        return static_cast<int16_t>(static_cast<uint8_t>(w[o]) | (static_cast<uint8_t>(w[o + 1]) << 8));
      };
      if (w.size() == pcm_off + 6000 * 4) {
        CHECK(s16(0, 0) == 24 && s16(0, 1) == -24);   // starts at frame 0's sample
        CHECK(s16(2023, 0) == 2047 && s16(2024, 0) == 0);  // then the lost audio is silent
        CHECK(s16(4072, 0) == 4096);                  // and the next chunk lands at its own sample
      }
      CHECK(read_file(aexp->out_dir / "manifest.json").find("\"audio_wav\": \"RAW060.wav\"") != std::string::npos);
    }
    RawExportOptions noaud;
    noaud.write_audio = false;
    auto nexp2 = export_s5rv_to_cinemadng(apath, sd.p / "aud_none", nullptr, noaud);
    CHECK(nexp2.ok() && !nexp2->audio_copied && !fs::exists(nexp2->out_dir / "RAW060.wav"));
  }

  // LOG7_DPCM (7) & LOG6_DPCM (8) h=0 constant-row decode checks
  std::vector<uint8_t> d7;
  // 2 rows of 16 px, h=0 -> 1 byte hdr + 14 bits (2 bytes) per row = 3 bytes/row
  for (int r = 0; r < 2; ++r) {
    d7.push_back(0x00);
    uint32_t pair = 12U | (40U << 7);
    d7.push_back(static_cast<uint8_t>(pair & 0xFFU));
    d7.push_back(static_cast<uint8_t>((pair >> 8) & 0xFFU));
  }
  auto dec7 = decode_s5rv_payload(7, d7.data(), d7.size(), 16, 2);
  CHECK(dec7.ok() && dec7->size() == 32 && (*dec7)[0] == (*dec7)[14] && (*dec7)[1] > (*dec7)[0]);

  std::vector<uint8_t> d6;
  for (int r = 0; r < 2; ++r) {
    d6.push_back(0x00);
    uint32_t pair = 6U | (20U << 6);
    d6.push_back(static_cast<uint8_t>(pair & 0xFFU));
    d6.push_back(static_cast<uint8_t>((pair >> 8) & 0xFFU));
  }
  auto dec6 = decode_s5rv_payload(8, d6.data(), d6.size(), 16, 2);
  CHECK(dec6.ok() && dec6->size() == 32 && (*dec6)[0] == (*dec6)[14] && (*dec6)[1] > (*dec6)[0]);

  // Trimmed 1-frame export with explicit 30000/1001 FPS override
  RawExportOptions opt;
  opt.fps_num = 30000;
  opt.fps_den = 1001;
  opt.start_frame = 1;
  opt.end_frame = 2;
  auto exp2 = export_s5rv_to_cinemadng(clip_path, sd.p / "exports_trim", nullptr, opt);
  CHECK(exp2.ok() && exp2->frames_exported == 1 && exp2->fps_num == 30000 && exp2->fps_den == 1001);
}


// A test-side S5RV DPCM encoder for codes (not pixels): cross-block prediction, one residual
// width per 16-pixel block, rows byte-aligned. Matches the camera's bitstream.
static std::vector<uint8_t> xblk_encode_codes(const std::vector<uint16_t>& codes, uint32_t w, uint32_t h,
                                              uint32_t bits) {
  std::vector<uint8_t> out;
  const uint32_t nb = (w + 15) / 16, hb = (nb + 1) / 2;
  for (uint32_t y = 0; y < h; ++y) {
    size_t hdr = out.size();
    out.resize(out.size() + hb, 0);
    uint64_t acc = 0;
    uint32_t nbits = 0;
    auto put = [&](uint32_t v, uint32_t k) {
      if (!k) return;
      acc |= static_cast<uint64_t>(v) << nbits;
      nbits += k;
      while (nbits >= 8) { out.push_back(static_cast<uint8_t>(acc)); acc >>= 8; nbits -= 8; }
    };
    uint32_t pv0 = 1U << (bits - 1), pv1 = pv0;
    for (uint32_t b = 0; b < nb; ++b) {
      uint32_t z = std::min<uint32_t>(16, w - b * 16);
      const uint16_t* v = codes.data() + static_cast<size_t>(y) * w + b * 16;
      uint32_t zz[16], k = 0;
      for (uint32_t i = 0; i < z; ++i) {
        int32_t pred = i >= 2 ? v[i - 2] : static_cast<int32_t>(i == 0 ? pv0 : pv1);
        int32_t d = static_cast<int32_t>(v[i]) - pred;
        zz[i] = static_cast<uint32_t>((d << 1) ^ (d >> 31));
        while (k < 14 && (zz[i] >> k) != 0) ++k;
      }
      out[hdr + b / 2] |= static_cast<uint8_t>((b & 1) ? (k << 4) : k);
      for (uint32_t i = 0; i < z; ++i) put(zz[i], k);
      if (z >= 2) { pv0 = v[z - 2]; pv1 = v[z - 1]; }
    }
    if (nbits) out.push_back(static_cast<uint8_t>(acc));
  }
  return out;
}

static void test_raw_calibration() {
  // White level: the decoded value of a sensor-clipped pixel (63995 -> 12-bit 3999) per codec.
  CHECK(s5rv_white_level(0) == 63984 && s5rv_white_level(2) == 63984 && s5rv_white_level(6) == 63984);
  CHECK(s5rv_white_level(3) == 63744);  // LOG8: top bin 3968..3999 decodes to 3984
  CHECK(s5rv_white_level(7) == 64000);  // LOG7
  CHECK(s5rv_white_level(8) == 64512);  // LOG6
  CHECK(s5rv_white_level(4) == 63872);  // LOG9
  auto day = s5m2_daylight_gains();
  auto tung = s5m2_tungsten_gains();
  CHECK(day.first > 2.1f && day.first < 2.4f && day.second > 1.3f && day.second < 1.6f);
  CHECK(tung.first < day.first && tung.second > day.second);

  // A cross-block LOG clip with a LOG8 frame and a LOG7 frame (AUTO quality): both decode, and
  // the 8-bit export stores exactly the recorded codes.
  TempDir td;
  const uint32_t W = 64, H = 8, N = W * H;
  std::vector<uint16_t> c8(N), c7(N);
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) {
      c8[y * W + x] = static_cast<uint16_t>(60 + ((x * 7 + y * 13) % 90) + (x & 1) * 5);
      c7[y * W + x] = static_cast<uint16_t>(20 + ((x * 3 + y * 5) % 60));
    }
  std::vector<uint8_t> clip;
  push_u32(clip, 0x56523553U); push_u16(clip, 1); push_u16(clip, 64);
  push_u32(clip, W); push_u32(clip, H); push_u16(clip, 16); push_u16(clip, 512);
  clip.push_back(0); clip.push_back(3); clip.push_back(0); clip.push_back(0);  // RGGB, LOG8, STREAM
  push_u32(clip, 24000000U); push_u32(clip, 0); push_u32(clip, 0);
  push_u32(clip, 1U << 3);  // flags: cross-block DPCM
  push_u64(clip, 0); push_u32(clip, 24); push_u32(clip, 1); push_u32(clip, 2400U);
  push_u32(clip, test_crc32(clip.data(), 60));
  const std::vector<uint16_t>* cs[2] = {&c8, &c7};
  const uint8_t codec[2] = {3, 7};
  for (uint32_t fi = 0; fi < 2; ++fi) {
    auto pl = xblk_encode_codes(*cs[fi], W, H, fi == 0 ? 8 : 7);
    std::vector<uint8_t> fh;
    push_u32(fh, 0x52463553U); push_u32(fh, fi); push_u64(fh, 1000000ULL * fi);
    push_u32(fh, static_cast<uint32_t>(pl.size())); push_u32(fh, test_crc32(pl.data(), pl.size()));
    push_u16(fh, 0); push_u16(fh, static_cast<uint16_t>(1U | ((codec[fi] + 1U) << 8)));
    push_u32(fh, test_crc32(fh.data(), 28));
    clip.insert(clip.end(), fh.begin(), fh.end());
    clip.insert(clip.end(), pl.begin(), pl.end());
  }
  fs::path cp = td.p / "RAW040.BIN";
  std::ofstream(cp, std::ios::binary).write(reinterpret_cast<const char*>(clip.data()), clip.size());
  auto det = inspect_s5rv_clip_detailed(cp);
  CHECK(det.ok() && det->frames.size() == 2 && det->info.auto_quality &&
        (det->info.file_flags & kS5rvFlagDpcmXblk) != 0);
  if (!det.ok() || det->frames.size() != 2) return;
  CHECK(s5rv_frame_codec(det->info, det->frames[0].flags) == 3);
  CHECK(s5rv_frame_codec(det->info, det->frames[1].flags) == 7);
  auto f0 = decode_s5rv_frame_at(*det, 0);
  auto f1 = decode_s5rv_frame_at(*det, 1);
  CHECK(f0.ok() && f1.ok());
  // without the cross-block flag the same payload is not the same picture
  RawClipDetail legacy = *det;
  legacy.info.file_flags = 0;
  auto f0_legacy = decode_s5rv_frame_at(legacy, 0);
  CHECK(!f0_legacy.ok() || *f0_legacy != *f0);

  RawExportOptions o8;
  o8.dng_bits = 8;
  o8.write_audio = false;
  auto e8 = export_s5rv_to_cinemadng(cp, td.p / "e8", nullptr, o8);
  CHECK(e8.ok() && e8->frames_exported == 2);
  RawExportOptions o12 = o8;
  o12.dng_bits = 12;
  o12.deband = false;
  auto e12 = export_s5rv_to_cinemadng(cp, td.p / "e12", nullptr, o12);
  CHECK(e12.ok());
  if (e8.ok() && e12.ok() && f0.ok() && f1.ok()) {
    for (uint32_t fi = 0; fi < 2; ++fi) {
      std::string name = "RAW040_00000" + std::to_string(fi) + ".dng";
      std::string d8 = read_file(e8->out_dir / name), d12 = read_file(e12->out_dir / name);
      CHECK(d8.size() > N && d12.size() > N * 3 / 2);
      // pixels are the last N bytes (8-bit codes) / N*1.5 bytes (12-bit, MSB first)
      const uint8_t* p8 = reinterpret_cast<const uint8_t*>(d8.data()) + d8.size() - N;
      bool codes_ok = true, lin_ok = true, p12_ok = true;
      const auto& pix = fi == 0 ? *f0 : *f1;
      for (uint32_t i = 0; i < N; ++i) codes_ok &= p8[i] == (*cs[fi])[i];
      // LinearizationTable (50712) maps each code to the decoded value
      size_t lt = d8.find(std::string("\x18\xC6\x03\x00", 4));
      lin_ok = lt != std::string::npos;
      if (lin_ok) {
        uint32_t off = static_cast<uint8_t>(d8[lt + 8]) | (static_cast<uint8_t>(d8[lt + 9]) << 8) |
                       (static_cast<uint8_t>(d8[lt + 10]) << 16);
        for (uint32_t i = 0; i < N; ++i) {
          uint32_t c = p8[i];
          uint16_t v = static_cast<uint16_t>(static_cast<uint8_t>(d8[off + c * 2]) | (static_cast<uint8_t>(d8[off + c * 2 + 1]) << 8));
          lin_ok &= v == pix[i];
        }
      }
      // 12-bit holds noise-matched codes: its LinearizationTable maps each back to within half a
      // step (a step is about 0.2 sigma of the sensor noise) of the decoded value.
      const uint8_t* p12 = reinterpret_cast<const uint8_t*>(d12.data()) + d12.size() - N * 3 / 2;
      size_t lt12 = d12.find(std::string("\x18\xC6\x03\x00", 4));
      p12_ok = lt12 != std::string::npos;
      const uint32_t n12 = p12_ok ? (static_cast<uint8_t>(d12[lt12 + 4]) | (static_cast<uint8_t>(d12[lt12 + 5]) << 8)) : 0;
      const uint32_t off12 = p12_ok ? (static_cast<uint8_t>(d12[lt12 + 8]) | (static_cast<uint8_t>(d12[lt12 + 9]) << 8) |
                                       (static_cast<uint8_t>(d12[lt12 + 10]) << 16)) : 0;
      p12_ok &= n12 > 3500 && n12 <= 4096;
      auto lin12 = [&](uint32_t c) {
        return static_cast<int>(static_cast<uint8_t>(d12[off12 + c * 2]) | (static_cast<uint8_t>(d12[off12 + c * 2 + 1]) << 8));
      };
      for (uint32_t i = 0; p12_ok && i < N; i += 2, p12 += 3) {
        uint32_t a = (p12[0] << 4) | (p12[1] >> 4), b = ((p12[1] & 0xFU) << 8) | p12[2];
        for (auto [c, v] : {std::pair<uint32_t, int>{a, pix[i]}, {b, pix[i + 1]}}) {
          double sig = std::sqrt(36.0 + 0.45 * std::max(0, v - 512));
          p12_ok &= c < n12 && std::abs(lin12(c) - v) <= 0.15 * sig + 1.0;
        }
      }
      CHECK(codes_ok && lin_ok && p12_ok);
    }
  }

  // De-band: a slow LOG7 gradient cut into steps gets smooth, a linear codec is left alone.
  {
    const uint32_t GW = 512, GH = 64;
    std::vector<uint16_t> codes(GW * GH);
    for (uint32_t y = 0; y < GH; ++y)
      for (uint32_t x = 0; x < GW; ++x) codes[y * GW + x] = static_cast<uint16_t>(30 + x / 64);  // 8 steps
    std::vector<uint8_t> g;
    push_u32(g, 0x56523553U); push_u16(g, 1); push_u16(g, 64);
    push_u32(g, GW); push_u32(g, GH); push_u16(g, 16); push_u16(g, 512);
    g.push_back(0); g.push_back(7); g.push_back(0); g.push_back(0);
    push_u32(g, 24000000U); push_u32(g, 0); push_u32(g, 0); push_u32(g, 1U << 3);
    push_u64(g, 0); push_u32(g, 24); push_u32(g, 1); push_u32(g, 2400U);
    push_u32(g, test_crc32(g.data(), 60));
    auto pl = xblk_encode_codes(codes, GW, GH, 7);
    std::vector<uint8_t> fh;
    push_u32(fh, 0x52463553U); push_u32(fh, 0); push_u64(fh, 0);
    push_u32(fh, static_cast<uint32_t>(pl.size())); push_u32(fh, 0);
    push_u16(fh, 0); push_u16(fh, 0); push_u32(fh, test_crc32(fh.data(), 28));
    g.insert(g.end(), fh.begin(), fh.end());
    g.insert(g.end(), pl.begin(), pl.end());
    fs::path gp = td.p / "RAW041.BIN";
    std::ofstream(gp, std::ios::binary).write(reinterpret_cast<const char*>(g.data()), g.size());
    auto gd = inspect_s5rv_clip_detailed(gp);
    auto gf = gd.ok() ? decode_s5rv_frame_at(*gd, 0) : Result<std::vector<uint16_t>>(err("no clip"));
    CHECK(gf.ok());
    if (gf.ok()) {
      auto smooth = *gf;
      s5rv_deband(smooth.data(), 7, GW, GH);
      auto smooth4 = *gf;
      s5rv_deband(smooth4.data(), 7, GW, GH, 4);
      CHECK(smooth4 == smooth);
      auto max_step = [&](const std::vector<uint16_t>& v) {
        int m = 0;
        for (uint32_t x = 2; x < GW; x += 2) m = std::max(m, std::abs(int(v[32 * GW + x]) - int(v[32 * GW + x - 2])));
        return m;
      };
      size_t distinct_before = std::set<uint16_t>(gf->begin(), gf->end()).size();
      size_t distinct_after = std::set<uint16_t>(smooth.begin(), smooth.end()).size();
      CHECK(max_step(smooth) * 3 < max_step(*gf));
      CHECK(distinct_after > distinct_before * 8);
      // every pixel stays inside its code's step (between the neighbouring codes' values)
      bool inside = true;
      for (size_t i = 0; i < smooth.size(); ++i) {
        int v = smooth[i];
        int code = 30 + int(i % GW) / 64;
        int prev = code > 30 ? (*gf)[(i / GW) * GW + (code - 31) * 64] : 0;
        int next = code < 37 ? (*gf)[(i / GW) * GW + (code - 29) * 64] : 65535;
        inside &= v > prev && v < next;
      }
      CHECK(inside);
      auto lin = *gf;
      s5rv_deband(lin.data(), 2, GW, GH);
      CHECK(lin == *gf);
    }
  }
}

static void test_harness_suite() {
  // 1. Embedded test plan loads cleanly and validates 100% of patch variants, modes, and conflict orders.
  const TestPlan& plan = builtin_test_plan();
  CHECK(plan.schema == "lightbulb-test-plan-v1");
  CHECK(plan.cases.size() >= 150);
  auto errs = plan.validate(builtin_catalog(), builtin_modes());
  CHECK(errs.empty());

  const TestCaseDef* c_patch = plan.find("PE-PATCH-rec_cs6k-c1");
  const TestCaseDef* c_other = plan.find("PE-PATCH-tdnr_alpha-c1");
  const TestCaseDef* c_conf  = plan.find("INT-CONFLICT-6k_xpan240_48p-then-3k_og_60p");
  CHECK(c_patch && c_other && c_conf);

  TempDir td;
  fs::path sess_path = td.p / "session.json";
  BenchConditions cond;
  cond.card_model = "TestCard V90 256GB";
  cond.studio_version = "test";

  // 2. Full progression on simulated camera (MockLink): auto-tagged Simulated, missing evidence cannot pass!
  {
    auto link = std::make_unique<MockLink>();
    Camera cam(std::move(link), td.p / "bk1.json");
    TestSession s = TestSession::create_new(plan, cond, EvidenceTier::Physical, sess_path);

    // Before baseline verification, dependent cases are Blocked because camera_trust == Unknown.
    CHECK(s.camera_trust == CameraTrust::Unknown);
    CHECK(s.effective_outcome(*c_patch) == CaseOutcome::Blocked);

    CHECK(s.verify_stock_baseline(cam, c_patch).ok());
    CHECK(s.camera_trust == CameraTrust::VerifiedStock);
    CHECK(s.tier == EvidenceTier::Simulated);  // MockLink forces Simulated tier!
    CHECK(s.effective_outcome(*c_patch) == CaseOutcome::NotRun);

    // Apply & live readback verification
    CHECK(s.apply_case(cam, *c_patch).ok());
    CHECK(s.camera_trust == CameraTrust::VerifiedPatched);
    CHECK(s.state_for(*c_patch).readback_verified);

    // Restore stock & verify live readback
    CHECK(s.restore_stock(cam, c_patch).ok());
    CHECK(s.camera_trust == CameraTrust::VerifiedStock);
    CHECK(s.state_for(*c_patch).restored_verified);

    // Missing clip evidence -> mark_pass MUST fail!
    std::string why;
    CHECK(!s.can_mark_pass(*c_patch, false, &why) && why.find("clip") != std::string::npos);
    CHECK(!s.mark_pass(*c_patch, false).ok());

    // Attach verified clip evidence, still missing manual checks -> mark_pass MUST fail!
    ClipEvidence good_clip;
    good_clip.filename = "P1000001.MOV";
    good_clip.sha256 = "0123456789abcdef";
    good_clip.probe_ran = true;
    good_clip.probe_ok = true;
    good_clip.full_decode_ran = true;
    good_clip.full_decode_ok = true;
    s.state_for(*c_patch).clips.push_back(good_clip);
    CHECK(!s.can_mark_pass(*c_patch, true, &why) && why.find("manual") != std::string::npos);
    CHECK(!s.mark_pass(*c_patch, true).ok());

    // Complete all required manual checks -> mark_pass succeeds!
    for (const auto& m : c_patch->required_manual_checks) {
      s.set_manual_check(*c_patch, m, ManualCheckVal::Pass);
    }
    CHECK(s.mark_pass(*c_patch, true).ok());
    CHECK(s.effective_outcome(*c_patch) == CaseOutcome::Pass);

    // 3. Conflict interaction order test: guard rejects conflicting second mode while preserving first.
    CHECK(s.apply_case(cam, *c_conf).ok());
    CHECK(s.state_for(*c_conf).conflict_verified);
    CHECK(s.restore_stock(cam, c_conf).ok());
    for (const auto& m : c_conf->required_manual_checks) {
      s.set_manual_check(*c_conf, m, ManualCheckVal::Pass);
    }
    CHECK(s.mark_pass(*c_conf, false).ok());

    // 4. Crash / restart resume from per-step saved session JSON preserves every field!
    auto resumed = TestSession::load(sess_path);
    CHECK(resumed.ok());
    CHECK(resumed->session_id == s.session_id);
    CHECK(resumed->tier == EvidenceTier::Simulated);
    CHECK(resumed->camera_trust == CameraTrust::VerifiedStock);
    CHECK(resumed->conditions.card_model == "TestCard V90 256GB");
    CHECK(resumed->effective_outcome(*c_patch) == CaseOutcome::Pass);
    CHECK(resumed->effective_outcome(*c_conf) == CaseOutcome::Pass);

    // 5. Export report & verify simulated passes NEVER qualify as physical verification!
    fs::path runs_dir = td.p / "runs";
    fs::path sim_rep = runs_dir / "sim_run.json";
    CHECK(resumed->export_report(plan, sim_rep).ok());
    auto pub_sim = load_public_test_status(plan, runs_dir);
    CHECK(pub_sim[c_patch->id].status == "Experimental");
    CHECK(pub_sim[c_patch->id].physical_passes == 0);

    // Promote a genuine physical report -> status becomes Tested; physical failure surfaces explicitly!
    TestSession phys = *resumed;
    phys.tier = EvidenceTier::Physical;
    phys.mark_fail(*c_other, "Observed banding on V90 card");
    CHECK(phys.export_report(plan, runs_dir / "phys_run.json").ok());
    auto pub_phys = load_public_test_status(plan, runs_dir);
    CHECK(pub_phys[c_patch->id].status == "Tested");
    CHECK(pub_phys[c_patch->id].physical_passes == 1);
    CHECK(pub_phys[c_other->id].status == "Experimental (known failure)");
    CHECK(pub_phys[c_other->id].physical_fails == 1);
  }

  // 6. Partial apply & failed restore via FaultLink -> camera_trust becomes Unknown, blocks dependent cases,
  //    and recovery re-establishes stock baseline cleanly!
  {
    auto link = std::make_unique<FaultLink>();
    FaultLink* raw = link.get();
    Camera cam(std::move(link), td.p / "bk2.json");
    TestSession s = TestSession::create_new(plan, cond, EvidenceTier::Physical, td.p / "sess_fault.json");
    CHECK(s.verify_stock_baseline(cam, c_patch).ok());
    CHECK(s.camera_trust == CameraTrust::VerifiedStock);

    // Inject partial apply (drop write to 0x11DD08858): apply fails -> camera_trust == Unknown -> blocks other cases!
    raw->ignore_write_va = 0x11DD08858;
    CHECK(!s.apply_case(cam, *c_patch).ok());
    CHECK(s.camera_trust == CameraTrust::Unknown);
    CHECK(s.effective_outcome(*c_other) == CaseOutcome::Blocked);
    CHECK(!s.apply_case(cam, *c_other).ok());  // refuses apply while Unknown!

    // Clear fault & recover -> restores stock & unblocks queue!
    raw->ignore_write_va = 0;
    CHECK(s.run_recovery(cam).ok());
    CHECK(s.camera_trust == CameraTrust::VerifiedStock);
    CHECK(s.effective_outcome(*c_other) == CaseOutcome::NotRun);

    // Apply cleanly, then inject restore failure -> camera_trust MUST stay Unknown (never trusts ACK)!
    CHECK(s.apply_case(cam, *c_patch).ok());
    raw->ignore_write_va = 0x11DD08858;
    CHECK(!s.restore_stock(cam, c_patch).ok());
    CHECK(s.camera_trust == CameraTrust::Unknown);
    CHECK(s.effective_outcome(*c_other) == CaseOutcome::Blocked);

    // Recover after fault clears -> verified stock restored!
    raw->ignore_write_va = 0;
    CHECK(s.run_recovery(cam).ok());
    CHECK(s.camera_trust == CameraTrust::VerifiedStock);
    CHECK(s.effective_outcome(*c_other) == CaseOutcome::NotRun);
  }
}

// BRICE2 rows (S5RAW 2 since 2026-12-09): every predictor round-trips, a row carries its
// predictor, and slices written before (BRICE, left prediction) still decode as they did.
void test_s5raw2_brice2() {
  s5r2_codec_init();
  const uint32_t W = 200, H = 70;  // a tail block of 8 and a second slice of 6 rows
  const size_t N = static_cast<size_t>(W) * H;
  std::vector<uint16_t> raw16(N);
  uint32_t seed = 12345;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) {
      seed = seed * 1103515245U + 12345U;
      const uint32_t base = 600U + ((x / 7U) * 97U + (y / 5U) * 211U) % 30000U;
      raw16[y * W + x] = static_cast<uint16_t>(base + (seed >> 16) % 300U);
    }
  std::vector<uint8_t> buf(s5r2_codec_bound(S5RV_CODEC_S5R2_LL12, W, H));
  std::vector<uint16_t> ref_std;
  size_t sizes[3] = {0, 0, 0};
  for (uint8_t pred : {uint8_t(S5R2_PRED_MED), uint8_t(S5R2_PRED_AVG), uint8_t(S5R2_PRED_LEFT)}) {
    s5r2_set_encode_pred(pred);
    CHECK(s5r2_encode_pred() == pred);
    size_t n = s5r2_encode_rows(S5RV_CODEC_S5R2_LL12, 0, raw16.data(), W, 0, H, W * 2, buf.data(), buf.size(), nullptr, false);
    sizes[pred] = n;
    auto d = decode_s5rv_payload(10, buf.data(), n, W, H, 0);
    bool exact = d.ok();
    for (size_t i = 0; exact && i < N; ++i) exact = (*d)[i] == static_cast<uint16_t>(raw16[i] & 0xFFF0U);
    CHECK(exact);
    // Slice flags BRICE + BLK16; row 2 of the first slice names the predictor in its seed word.
    std::vector<s5r2_slice_info_t> sl(4);
    CHECK(s5r2_index_slices(buf.data(), n, H, sl.data(), sl.size()) == 2);
    CHECK((sl[0].hdr.flags & S5R2_SLICE_FLAGS_BRICE2) == S5R2_SLICE_FLAGS_BRICE2);
    const uint8_t* rows = buf.data() + sizeof(s5r2_slice_hdr_t);
    size_t off = 0;
    for (int r = 0; r < 2; ++r) off += 8U + (rows[off + 4] | (rows[off + 5] << 8) | (rows[off + 6] << 16));
    CHECK(rows[off + 3] == pred);
    // Lossy: the predictor changes the size, never the pixels.
    size_t ns = s5r2_encode_rows(S5RV_CODEC_S5R2_STD, 0, raw16.data(), W, 0, H, W * 2, buf.data(), buf.size(), nullptr, false);
    auto ds = decode_s5rv_payload(12, buf.data(), ns, W, H, 0);
    CHECK(ds.ok());
    if (ds.ok()) {
      if (ref_std.empty()) ref_std = *ds;
      else CHECK(*ds == ref_std);
    }
    // A damaged predictor field is refused, not misread.
    if (pred == S5R2_PRED_MED) {
      size_t n2 = s5r2_encode_rows(S5RV_CODEC_S5R2_LL12, 0, raw16.data(), W, 0, H, W * 2, buf.data(), buf.size(), nullptr, false);
      buf[sizeof(s5r2_slice_hdr_t) + off + 3] = 3;
      std::vector<uint16_t> out(N);
      CHECK(s5r2_decode_frame(buf.data(), n2, out.data(), W, H) != 0);
    }
  }
  s5r2_set_encode_pred(S5R2_PRED_MED);
  CHECK(sizes[S5R2_PRED_MED] > 0 && sizes[S5R2_PRED_MED] < sizes[S5R2_PRED_LEFT]);

  // BRICE slices from the encoder before BRICE2 (40x4 test frame): the same pixels as then.
  static const uint8_t kLl12V1[] = {
      0x53, 0x35, 0x53, 0x32, 0x04, 0x00, 0x00, 0x00, 0x0C, 0x40, 0xFF, 0x0F, 0x14, 0x01, 0x00, 0x00,
      0x20, 0x30, 0x06, 0x00, 0x34, 0x00, 0x00, 0x00, 0x87, 0x0A, 0x00, 0x00, 0x93, 0x24, 0x49, 0x92,
      0x24, 0x09, 0x00, 0x30, 0x18, 0x0C, 0x06, 0x83, 0xC1, 0x60, 0x30, 0x18, 0x0C, 0x06, 0x83, 0xA1,
      0xAA, 0xAA, 0xAA, 0xEA, 0xE0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0,
      0xC0, 0xC0, 0xC0, 0xF0, 0x43, 0xE8, 0x90, 0x43, 0x0C, 0x31, 0xC4, 0x10, 0x43, 0x7B, 0xEE, 0x09,
      0xD7, 0x80, 0x29, 0x00, 0x40, 0x00, 0x00, 0x00, 0xBA, 0x0B, 0x00, 0x00, 0xAB, 0x22, 0xAA, 0x88,
      0x2A, 0x00, 0x00, 0x18, 0x6C, 0xB0, 0xC1, 0x06, 0x07, 0x12, 0x88, 0xC1, 0x06, 0x1B, 0x1C, 0x48,
      0x20, 0x3E, 0xFB, 0x6C, 0x70, 0xBD, 0xBE, 0x6E, 0xF0, 0x40, 0x06, 0xD2, 0xE0, 0x06, 0x37, 0x78,
      0x20, 0x03, 0x69, 0x70, 0x83, 0xFB, 0x1C, 0xE8, 0x81, 0x0C, 0xA4, 0xC1, 0x0D, 0x5E, 0x5F, 0x83,
      0x07, 0x32, 0x90, 0x06, 0x37, 0xB8, 0xC1, 0x0D, 0x9E, 0x44, 0x00, 0x00, 0x8E, 0xE1, 0x4C, 0x00,
      0x40, 0x00, 0x00, 0x00, 0xBA, 0x0B, 0x00, 0x00, 0xA3, 0xA2, 0xA2, 0xA2, 0xA2, 0x00, 0x00, 0x00,
      0x50, 0xA2, 0x89, 0x02, 0x74, 0x68, 0x93, 0x38, 0x25, 0x7A, 0x28, 0x40, 0x87, 0x3E, 0x89, 0xD3,
      0xA1, 0xDD, 0xDD, 0xFD, 0xD0, 0x00, 0x3D, 0xF4, 0xA1, 0x71, 0xFA, 0xE4, 0x43, 0x03, 0xF4, 0xD0,
      0x87, 0xC6, 0xE9, 0x93, 0x0F, 0x0D, 0xD0, 0x43, 0x1F, 0xDA, 0xDD, 0x00, 0x7D, 0xF2, 0x93, 0x01,
      0x7A, 0xE8, 0x43, 0x03, 0xF4, 0xC9, 0x00, 0x00, 0x45, 0x32, 0x70, 0x00, 0x30, 0x00, 0x00, 0x00,
      0x86, 0x06, 0x00, 0x00, 0x93, 0x54, 0x52, 0x49, 0x25, 0x00, 0x3C, 0x4D, 0x53, 0x55, 0x4D, 0x53,
      0x55, 0x4F, 0x33, 0x55, 0xCF, 0x03, 0x00, 0xF0, 0xFF, 0x8D, 0x8D, 0x55, 0x55, 0xF8, 0x8D, 0x53,
      0x55, 0x8F, 0x8D, 0x55, 0x55, 0x8D, 0x8F, 0x8D, 0x53, 0x92, 0x4A, 0x5A, 0x3D, 0x4D, 0x55, 0x35,
      0x4F, 0x05, 0x00, 0x00,
  };
  static const uint8_t kStdV1[] = {
      0x53, 0x35, 0x53, 0x32, 0x04, 0x00, 0xE2, 0x04, 0x0A, 0x60, 0x91, 0x02, 0xE4, 0x00, 0x00, 0x00,
      0x44, 0x00, 0x08, 0x00, 0x28, 0x00, 0x00, 0x00, 0x55, 0x07, 0x00, 0x00, 0x83, 0x48, 0x52, 0x55,
      0x55, 0x00, 0x30, 0xD4, 0xD0, 0x78, 0x8E, 0xA9, 0x74, 0x8C, 0x29, 0x55, 0x55, 0xD5, 0x47, 0xC8,
      0x10, 0x42, 0x04, 0x00, 0x00, 0x00, 0xCF, 0xBD, 0xFF, 0x81, 0x20, 0x47, 0xA3, 0xE1, 0x68, 0x34,
      0x9F, 0x33, 0x00, 0x00, 0xB2, 0x10, 0x12, 0x00, 0x34, 0x00, 0x00, 0x00, 0x88, 0x08, 0x00, 0x00,
      0xEB, 0xEA, 0x54, 0x03, 0x00, 0xC0, 0x29, 0x78, 0x0B, 0x6F, 0x1F, 0xDA, 0xD0, 0x43, 0xFF, 0xBC,
      0x4A, 0x6A, 0x80, 0x57, 0xA7, 0xBA, 0x5A, 0x78, 0x3C, 0x91, 0xC7, 0x5E, 0x3A, 0xAA, 0x56, 0x13,
      0x43, 0x9D, 0x79, 0xFD, 0x51, 0x48, 0x3F, 0xD5, 0xA5, 0x2E, 0xCB, 0x65, 0xD5, 0x30, 0x47, 0x6E,
      0x07, 0x00, 0x00, 0x00, 0xE7, 0xB0, 0x17, 0x00, 0x34, 0x00, 0x00, 0x00, 0x88, 0x08, 0x00, 0x00,
      0x6B, 0xAD, 0xB5, 0x02, 0x00, 0xB8, 0xA7, 0x1C, 0xC3, 0xA7, 0xFC, 0xE2, 0x97, 0x1C, 0xAB, 0x97,
      0xFC, 0xCA, 0x7F, 0xD4, 0x5A, 0x6B, 0x5D, 0x4C, 0x1E, 0x52, 0xCC, 0x3E, 0x51, 0xEC, 0xBD, 0x31,
      0x6C, 0x1E, 0x31, 0xAC, 0x9D, 0x11, 0xAC, 0xB5, 0x72, 0x37, 0xEC, 0x52, 0x57, 0x04, 0x5B, 0x27,
      0x00, 0x00, 0x00, 0x00, 0x10, 0x11, 0x1C, 0x00, 0x24, 0x00, 0x00, 0x00, 0x64, 0x03, 0x00, 0x00,
      0xDB, 0x66, 0x33, 0x05, 0xE8, 0xFF, 0x9C, 0xAF, 0xBD, 0xEF, 0x8D, 0xF0, 0x00, 0xE0, 0xFF, 0x87,
      0x68, 0x5F, 0xA4, 0xE9, 0x58, 0x9A, 0x29, 0x69, 0x9A, 0xA9, 0x69, 0x52, 0xA3, 0xFE, 0xEF, 0xF3,
      0x02, 0x00, 0x00, 0x00,
  };
  auto fnv = [](const std::vector<uint16_t>& v) {
    uint32_t h = 2166136261U;
    for (uint16_t p : v) { h = (h ^ (p & 0xFFU)) * 16777619U; h = (h ^ (p >> 8)) * 16777619U; }
    return h;
  };
  std::vector<uint16_t> src(40 * 4);
  for (uint32_t y = 0; y < 4; ++y)
    for (uint32_t x = 0; x < 40; ++x)
      src[y * 40 + x] = static_cast<uint16_t>(512U + ((x * 37U + y * 101U + ((x * y) % 13U) * 211U) * 29U) % 40000U);
  auto d1 = decode_s5rv_payload(10, kLl12V1, sizeof kLl12V1, 40, 4, 0);
  CHECK(d1.ok() && fnv(*d1) == 0xCF7FFA31U);
  bool exact = d1.ok();
  for (size_t i = 0; exact && i < src.size(); ++i) exact = (*d1)[i] == static_cast<uint16_t>(src[i] & 0xFFF0U);
  CHECK(exact);
  auto d2 = decode_s5rv_payload(12, kStdV1, sizeof kStdV1, 40, 4, 0);
  CHECK(d2.ok() && fnv(*d2) == 0xDE4EF68CU);
}

void test_s5raw2_lj92_vdng() {
  TempDir td;
  constexpr uint32_t W = 128, H = 96;
  const size_t N = static_cast<size_t>(W) * H;
  std::vector<uint16_t> raw16(N);
  uint32_t rng = 0xCAFEBABEU;
  for (uint32_t y = 0; y < H; ++y) {
    for (uint32_t x = 0; x < W; ++x) {
      rng = rng * 1664525U + 1013904223U;
      uint32_t v = 512U + ((x * 380U + y * 240U) % 58000U);
      int32_t n = static_cast<int32_t>((rng >> 24) & 31U) - 16;
      raw16[y * W + x] = static_cast<uint16_t>(std::clamp<int32_t>(static_cast<int32_t>(v) + n, 0, 65535));
    }
  }

  // 1) LJ92 Lossless JPEG round-trip across 8, 10, 12, and 16 bits (incl. 16-bit -32768 edge!)
  for (uint8_t prec : {uint8_t(8), uint8_t(10), uint8_t(12), uint8_t(16)}) {
    std::vector<uint16_t> src(N);
    uint32_t sh = 16U - prec;
    for (size_t i = 0; i < N; ++i) src[i] = static_cast<uint16_t>(raw16[i] >> sh);
    if (prec == 16) {
      src[0] = 0;
      src[2] = 32768;  // exercises diff == -32768 category 16!
      src[4] = 65535;
    }
    auto enc = lj92_encode_bayer(src.data(), W, H, prec);
    CHECK(enc.ok() && !enc->empty());
    uint8_t got_prec = 0;
    auto dec = lj92_decode_bayer(enc->data(), enc->size(), W, H, &got_prec);
    CHECK(dec.ok() && got_prec == prec && *dec == src);
  }

  // 2) CinemaDNG LJ92 (TIFF Compression = 7) writer: verify tags & compression ratio
  fs::path lj12_path = td.p / "test_lj12.dng";
  fs::path u12_path  = td.p / "test_u12.dng";
  CHECK(write_cinemadng_lj92(lj12_path, raw16.data(), W, H, 512, 0, 24, 1, 12).ok());
  {
    DngFrameParams fp;
    fp.width = W; fp.height = H; fp.dng_bits = 12; fp.dng_lj92 = false;
    auto u12 = build_cinemadng_frame(fp, raw16.data());
    CHECK(u12.ok() && u12->size() == cinemadng_uncompressed_size(fp));
    std::ofstream fo(u12_path, std::ios::binary);
    fo.write(reinterpret_cast<const char*>(u12->data()), static_cast<std::streamsize>(u12->size()));
  }
  CHECK(fs::file_size(lj12_path) < fs::file_size(u12_path));
  {
    std::string d = read_file(lj12_path);
    auto u16at = [&](size_t o) -> uint16_t {
      return static_cast<uint16_t>(static_cast<uint8_t>(d[o]) | (static_cast<uint8_t>(d[o + 1]) << 8));
    };
    auto u32at = [&](size_t o) -> uint32_t {
      return static_cast<uint32_t>(static_cast<uint8_t>(d[o])) |
             (static_cast<uint32_t>(static_cast<uint8_t>(d[o + 1])) << 8) |
             (static_cast<uint32_t>(static_cast<uint8_t>(d[o + 2])) << 16) |
             (static_cast<uint32_t>(static_cast<uint8_t>(d[o + 3])) << 24);
    };
    uint32_t ifd = u32at(4);
    uint16_t nt = u16at(ifd);
    uint16_t comp = 0, bps = 0;
    for (uint16_t t = 0; t < nt; ++t) {
      uint16_t tag = u16at(ifd + 2 + t * 12);
      if (tag == 258) bps  = u16at(ifd + 2 + t * 12 + 8);
      if (tag == 259) comp = u16at(ifd + 2 + t * 12 + 8);
    }
    CHECK(bps == 12 && comp == 7);
  }

  // 3) S5RAW 2 codecs (LOSSLESS10, S5R2_LL12, S5R2_HQ/STD/CMP/V30) via Studio decoder
  s5r2_codec_init();
  std::vector<uint8_t> enc_buf(s5r2_codec_bound(S5RV_CODEC_S5R2_LL12, W, H));
  {
    size_t n10 = s5r2_encode_rows(S5RV_CODEC_LOSSLESS10, 0, raw16.data(), W, 0, H, W * 2, enc_buf.data(), enc_buf.size(), nullptr, false);
    CHECK(n10 > 0);
    auto d10 = decode_s5rv_payload(9, enc_buf.data(), n10, W, H, 0);
    CHECK(d10.ok() && d10->size() == N);
    bool exact10 = d10.ok();
    for (size_t i = 0; exact10 && i < N; ++i)
      if ((*d10)[i] != static_cast<uint16_t>((raw16[i] >> 6) << 6)) exact10 = false;
    CHECK(exact10);

    size_t n12 = s5r2_encode_rows(S5RV_CODEC_S5R2_LL12, 0, raw16.data(), W, 0, H, W * 2, enc_buf.data(), enc_buf.size(), nullptr, false);
    auto d12 = decode_s5rv_payload(10, enc_buf.data(), n12, W, H, 0);
    CHECK(d12.ok() && d12->size() == N);
    bool exact12 = d12.ok();
    for (size_t i = 0; exact12 && i < N; ++i)
      if ((*d12)[i] != static_cast<uint16_t>((raw16[i] >> 4) << 4)) exact12 = false;
    CHECK(exact12);

    size_t prev_sz = n12;
    for (uint8_t cid : {uint8_t(11), uint8_t(12), uint8_t(13), uint8_t(14)}) {
      size_t nl = s5r2_encode_rows(static_cast<s5rv_codec_t>(cid), 0, raw16.data(), W, 0, H, W * 2, enc_buf.data(), enc_buf.size(), nullptr, false);
      auto dl = decode_s5rv_payload(cid, enc_buf.data(), nl, W, H, 0);
      CHECK(nl > 0 && dl.ok() && dl->size() == N && nl <= prev_sz);
      prev_sz = nl;
    }

    // Long Rice codes: a block whose whole residual sits in one sample can have a unary run
    // of 33 zeros, more than one decoder refill guarantees (RAW118 frame 183). Mixed with
    // noise blocks every bit alignment occurs; LL12 is exact, so it must round-trip.
    {
      const uint32_t LW = 512, LH = 256;
      std::vector<uint16_t> lr(size_t(LW) * LH);
      uint32_t rs = 12345;
      auto rnd = [&] { rs = rs * 1103515245u + 12345u; return (rs >> 16) & 0x7FFF; };
      for (uint32_t y = 0; y < LH; ++y) {
        int32_t c[2] = {600, 600};
        for (uint32_t x = 0; x < LW; x += 16) {
          const bool step = rnd() % 3 != 0;
          const uint32_t at = x + 2 * (rnd() % 8);
          for (uint32_t i = x; i < x + 16; ++i) {
            int32_t& ch = c[i & 1];
            if (step) {
              if (i == at) ch += (rnd() & 1) ? 17 : -17;  // -17: z = 33 at k = 0, a 33-zero run
            } else {
              ch += int32_t(rnd() % 7) - 3;
            }
            ch = std::clamp(ch, 300, 3800);
            lr[size_t(y) * LW + i] = uint16_t(ch << 4);
          }
        }
      }
      std::vector<uint8_t> lbuf(s5r2_codec_bound(S5RV_CODEC_S5R2_LL12, LW, LH));
      size_t ln = s5r2_encode_rows(S5RV_CODEC_S5R2_LL12, 0, lr.data(), LW, 0, LH, LW * 2, lbuf.data(), lbuf.size(), nullptr, false);
      auto ld = decode_s5rv_payload(10, lbuf.data(), ln, LW, LH, 0);
      CHECK(ln > 0 && ld.ok());
      CHECK(ld.ok() && *ld == lr);
    }

    // Noise model v3: a frame at its own k (AUTO) reports it, decodes to its bins' middles,
    // de-bands inside its bins, and gives every frame the same uncompressed DNG size.
    std::vector<uint16_t> enc3(S5R2_V3_LUT_SIZE), rec3(S5R2_V3_MAX_CODES), lo3(S5R2_V3_MAX_CODES);
    for (uint16_t k : {uint16_t(1250), uint16_t(2800)}) {
      size_t nl = s5r2_encode_rows(S5RV_CODEC_S5R2_STD, k, raw16.data(), W, 0, H, W * 2, enc_buf.data(), enc_buf.size(), nullptr, false);
      uint32_t curve = 0;
      auto dl = decode_s5rv_payload(12, enc_buf.data(), nl, W, H, 0, &curve);
      CHECK(dl.ok() && curve == (12U | (uint32_t(k) << 8) | kS5rvCurveV3));
      const uint32_t nc = s5r2_build_v3_lut(k, enc3.data(), rec3.data(), lo3.data(), nullptr);
      bool mid_ok = dl.ok() && nc > 100;
      for (size_t i = 0; mid_ok && i < N; ++i) mid_ok = (*dl)[i] == rec3[enc3[s5r2_v3_index(raw16[i])]];
      CHECK(mid_ok);
      CHECK(s5rv_white_level(curve) == rec3[enc3[s5r2_v3_index(3999U << 4)]]);
      if (dl.ok()) {
        std::vector<uint16_t> db = *dl;
        s5rv_deband(db.data(), curve, W, H);
        bool inside = true;
        for (size_t i = 0; inside && i < N; ++i) inside = enc3[s5r2_v3_index(db[i])] == enc3[s5r2_v3_index((*dl)[i])];
        CHECK(inside);
        if (k == 2800) {
          // A gentle, noise-free ramp in the shadows shows 2.8 sigma steps, and de-band smooths them.
          std::vector<uint16_t> ramp(N);
          for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x) ramp[y * W + x] = static_cast<uint16_t>(600U + x * 3U);
          size_t nr = s5r2_encode_rows(S5RV_CODEC_S5R2_STD, k, ramp.data(), W, 0, H, W * 2, enc_buf.data(), enc_buf.size(), nullptr, false);
          uint32_t rc = 0;
          auto dr = decode_s5rv_payload(12, enc_buf.data(), nr, W, H, 0, &rc);
          CHECK(dr.ok());
          if (dr.ok()) {
            std::vector<uint16_t> sm = *dr;
            s5rv_deband(sm.data(), rc, W, H);
            bool in_bins = true;
            for (size_t i = 0; in_bins && i < N; ++i) in_bins = enc3[s5r2_v3_index(sm[i])] == enc3[s5r2_v3_index((*dr)[i])];
            CHECK(sm != *dr && in_bins);
          }
        }
        DngFrameParams fp;
        fp.width = W; fp.height = H; fp.dng_bits = 12; fp.codec_id = curve; fp.debanded = true;
        auto u12 = build_cinemadng_frame(fp, db.data());
        DngFrameParams fp0 = fp;
        fp0.codec_id = 12;  // Virtual DNG sizes a frame before decoding it, from the codec alone
        CHECK(u12.ok() && u12->size() == cinemadng_uncompressed_size(fp0));
      }
    }

    // ISO noise models: Lightbulb's ISO setting picks sigma^2 = 25 + ISO/4000 * (v - 512); every
    // slice names it, decodes to that model's bins, and Studio keys bins, white level, export
    // depth and the clip's ISO by it.
    {
      CHECK(s5r2_iso_model_of(640) == 12 && s5r2_iso_of_model(12) == 640);
      CHECK(s5r2_iso_model_of(4000) == 20 && s5r2_iso_of_model(20) == 4000);
      CHECK(s5r2_iso_model_of(700) == 12 && s5r2_iso_model_of(0) == 0 && s5r2_iso_of_model(0) == 0);
      CHECK(s5r2_iso_model_of(1000000U) == S5R2_ISO_STEPS && s5r2_iso_of_model(S5R2_ISO_STEPS + 1) == 0);
      std::vector<uint16_t> e(S5R2_V3_LUT_SIZE), r(S5R2_V3_MAX_CODES), l(S5R2_V3_MAX_CODES);
      // Every model's codes fit, even ISO 50 at k 0.5 (its step widens until they do), and the
      // last code reaches the top of the range.
      bool fit = true;
      for (uint32_t m = 0; m <= S5R2_ISO_STEPS; ++m) {
        uint8_t cb = 0;
        uint32_t n = s5r2_build_model_lut(static_cast<uint8_t>(m), 500, e.data(), r.data(), l.data(), &cb);
        fit = fit && n >= 2 && n <= S5R2_V3_MAX_CODES && cb <= 12 && e[S5R2_V3_LUT_SIZE - 1] == n - 1;
      }
      CHECK(fit);
      // Bins are k x the model's sigma wide (ISO 640 and 4000 at k 1.25, 20000 above black).
      for (uint8_t m : {uint8_t(12), uint8_t(20)}) {
        (void)s5r2_build_model_lut(m, 1250, e.data(), r.data(), l.data(), nullptr);
        uint32_t c = e[s5r2_v3_index(20512U)];
        double width = static_cast<double>(l[c + 1] - l[c]);
        double sigma = std::sqrt(25.0 + 20000.0 * s5r2_iso_of_model(m) / 4000.0);
        CHECK(std::abs(width - 1.25 * sigma) <= 5.0);
      }

      s5r2_set_encode_noise_model(12);
      CHECK(s5r2_encode_noise_model() == 12);
      size_t ni = s5r2_encode_rows(S5RV_CODEC_S5R2_STD, 1250, raw16.data(), W, 0, H, W * 2, enc_buf.data(), enc_buf.size(), nullptr, false);
      std::vector<uint8_t> iso_frame(enc_buf.begin(), enc_buf.begin() + static_cast<std::ptrdiff_t>(ni));
      s5r2_set_encode_noise_model(0);  // the decoder must not depend on the encoder's tables
      std::vector<s5r2_slice_info_t> sl(128);
      int ns = s5r2_index_slices(iso_frame.data(), iso_frame.size(), H, sl.data(), sl.size());
      bool named = ns > 0;
      for (int i = 0; named && i < ns; ++i)
        named = (sl[i].hdr.flags & S5R2_SLICE_FLAG_NOISE_ISO) && !(sl[i].hdr.flags & S5R2_SLICE_FLAG_NOISE_V3) &&
                sl[i].noise_model == 12 && sl[i].hdr.k_x1000 == 1250;
      CHECK(named);
      const uint32_t want_curve = 12U | (1250U << 8) | kS5rvCurveV3 | (12U << kS5rvCurveModelShift);
      (void)s5r2_build_model_lut(12, 1250, e.data(), r.data(), l.data(), nullptr);
      auto exact = [&](const std::vector<uint8_t>& f, uint32_t want, const std::vector<uint16_t>& ee,
                       const std::vector<uint16_t>& rr) {
        uint32_t curve = 0;
        auto d = decode_s5rv_payload(12, f.data(), f.size(), W, H, 0, &curve);
        bool ok = d.ok() && curve == want;
        for (size_t i = 0; ok && i < N; ++i) ok = (*d)[i] == rr[ee[s5r2_v3_index(raw16[i])]];
        return ok;
      };
      CHECK(exact(iso_frame, want_curve, e, r));
      CHECK(s5rv_curve_noise_model(want_curve) == 12);
      CHECK(s5rv_white_level(want_curve) == r[e[s5r2_v3_index(3999U << 4)]]);
      // A model v3 frame between two ISO frames decodes with its own bins (per-thread table cache).
      size_t n3 = s5r2_encode_rows(S5RV_CODEC_S5R2_STD, 1250, raw16.data(), W, 0, H, W * 2, enc_buf.data(), enc_buf.size(), nullptr, false);
      std::vector<uint8_t> v3_frame(enc_buf.begin(), enc_buf.begin() + static_cast<std::ptrdiff_t>(n3));
      std::vector<uint16_t> e3(S5R2_V3_LUT_SIZE), r3(S5R2_V3_MAX_CODES);
      (void)s5r2_build_v3_lut(1250, e3.data(), r3.data(), nullptr, nullptr);
      CHECK(exact(v3_frame, 12U | (1250U << 8) | kS5rvCurveV3, e3, r3));
      CHECK(exact(iso_frame, want_curve, e, r));
      CHECK(v3_frame.size() + static_cast<size_t>(ns) * S5R2_SLICE_EXT_BYTES != iso_frame.size());  // other bins
      // De-band keeps every pixel inside its ISO-model bin.
      uint32_t ic = 0;
      auto di = decode_s5rv_payload(12, iso_frame.data(), iso_frame.size(), W, H, 0, &ic);
      if (di.ok()) {
        std::vector<uint16_t> db = *di;
        s5rv_deband(db.data(), ic, W, H);
        bool inside = true;
        for (size_t i = 0; inside && i < N; ++i) inside = e[s5r2_v3_index(db[i])] == e[s5r2_v3_index((*di)[i])];
        CHECK(inside);
        // The export depth has the same table size for every model (Virtual DNG sizes from the codec).
        for (uint8_t bits : {uint8_t(12), uint8_t(10)}) {
          DngFrameParams fp;
          fp.width = W; fp.height = H; fp.dng_bits = bits; fp.dng_lj92 = false; fp.codec_id = ic; fp.debanded = true;
          if (bits == 10) fp.dng_lj92 = true;
          auto dng = build_cinemadng_frame(fp, db.data());
          CHECK(dng.ok());
          if (bits == 12) {
            DngFrameParams fp0 = fp;
            fp0.codec_id = 12;
            CHECK(dng.ok() && dng->size() == cinemadng_uncompressed_size(fp0));
          }
        }
      }
      // A slice naming no model, or one past the series, is refused.
      std::vector<uint8_t> bad = iso_frame;
      bad[16] = 0;
      CHECK(!decode_s5rv_payload(12, bad.data(), bad.size(), W, H).ok());
      bad[16] = static_cast<uint8_t>(S5R2_ISO_STEPS + 1);
      CHECK(!decode_s5rv_payload(12, bad.data(), bad.size(), W, H).ok());

      // A clip of ISO frames: inspection reports ISO 640, and Virtual DNG writes it (EXIF and
      // TIFF/EP) with a file size that matches what it serves.
      auto pu16 = [](std::vector<uint8_t>& b, uint16_t v) { b.push_back(uint8_t(v & 0xFF)); b.push_back(uint8_t(v >> 8)); };
      auto pu32 = [](std::vector<uint8_t>& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); };
      auto pu64 = [](std::vector<uint8_t>& b, uint64_t v) { for (int i = 0; i < 8; ++i) b.push_back(uint8_t(v >> (8 * i))); };
      auto crc = [](const uint8_t* p, size_t len) {
        uint32_t c = 0xFFFFFFFFU;
        for (size_t i = 0; i < len; ++i) { c ^= p[i]; for (int b = 0; b < 8; ++b) c = (c >> 1) ^ (0xEDB88320U & -(c & 1U)); }
        return ~c;
      };
      std::vector<uint8_t> bin;
      pu32(bin, 0x56523553U); pu16(bin, 1); pu16(bin, 64);
      pu32(bin, W); pu32(bin, H); pu16(bin, 16); pu16(bin, 512);
      bin.push_back(0); bin.push_back(12); bin.push_back(0); bin.push_back(0);  // codec 12 = S5R2_STD
      pu32(bin, 24000000U); pu32(bin, 0x300U); pu32(bin, 0x200U); pu32(bin, 0U);
      pu64(bin, 100000ULL); pu32(bin, 24); pu32(bin, 1); pu32(bin, 2400U);
      pu32(bin, crc(bin.data(), 60));
      for (uint32_t fi = 0; fi < 2; ++fi) {
        std::vector<uint8_t> fh;
        pu32(fh, 0x52463553U); pu32(fh, fi); pu64(fh, 100000ULL + fi * 1000000ULL);
        pu32(fh, static_cast<uint32_t>(iso_frame.size())); pu32(fh, 0);
        pu16(fh, 500); pu16(fh, 0);
        pu32(fh, crc(fh.data(), 28));
        bin.insert(bin.end(), fh.begin(), fh.end());
        bin.insert(bin.end(), iso_frame.begin(), iso_frame.end());
      }
      fs::path idir = td.p / "isocard" / "DATA";
      fs::create_directories(idir);
      {
        std::ofstream fo(idir / "RAW098.BIN", std::ios::binary);
        fo.write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
      }
      auto idet = inspect_s5rv_clip_detailed(idir / "RAW098.BIN");
      CHECK(idet.ok() && idet->iso == 640 && idet->frames.size() == 2);
      VirtualDngFs ivfs;
      VirtualDngOptions ivo;
      ivo.dng_bits = 12; ivo.dng_lj92 = false;
      CHECK(ivfs.open(td.p / "isocard", ivo).ok());
      auto ist = ivfs.stat("/RAW098/RAW098_000000.dng");
      std::vector<uint8_t> idng(ist.exists ? ist.size : 0);
      size_t igot = 0;
      while (igot < idng.size()) {
        int rr = ivfs.read("/RAW098/RAW098_000000.dng", igot, idng.data() + igot, idng.size() - igot);
        if (rr <= 0) break;
        igot += static_cast<size_t>(rr);
      }
      CHECK(ist.exists && igot == idng.size() && igot > 0);
      uint16_t iso_tag = 0;
      if (igot > 8) {
        auto g16 = [&](size_t o) { return static_cast<uint16_t>(idng[o] | (idng[o + 1] << 8)); };
        uint32_t ifd = idng[4] | (idng[5] << 8) | (idng[6] << 16) | (uint32_t(idng[7]) << 24);
        uint16_t nt = g16(ifd);
        for (uint16_t t = 0; t < nt; ++t)
          if (g16(ifd + 2 + t * 12) == 34855) iso_tag = g16(ifd + 2 + t * 12 + 8);
      }
      CHECK(iso_tag == 640);
    }
  }

  // 4) VirtualDngFs end-to-end on a LOSSLESS10 S5RV .BIN clip (both uncompressed O(1) and LJ92 modes!)
  {
    auto push_u16 = [](std::vector<uint8_t>& b, uint16_t v) {
      b.push_back(uint8_t(v & 0xFF)); b.push_back(uint8_t(v >> 8));
    };
    auto push_u32 = [](std::vector<uint8_t>& b, uint32_t v) {
      for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i)));
    };
    auto push_u64 = [](std::vector<uint8_t>& b, uint64_t v) {
      for (int i = 0; i < 8; ++i) b.push_back(uint8_t(v >> (8 * i)));
    };
    auto crc32_local = [](const uint8_t* p, size_t l) -> uint32_t {
      uint32_t c = 0xFFFFFFFFU;
      for (size_t i = 0; i < l; ++i) {
        c ^= p[i];
        for (int b = 0; b < 8; ++b) c = (c >> 1) ^ (0xEDB88320U & -(c & 1U));
      }
      return ~c;
    };

    size_t pay_len = s5r2_encode_rows(S5RV_CODEC_LOSSLESS10, 0, raw16.data(), W, 0, H, W * 2,
                                      enc_buf.data(), enc_buf.size(), nullptr, false);
    std::vector<uint8_t> bin;
    push_u32(bin, 0x56523553U); push_u16(bin, 1); push_u16(bin, 64);
    push_u32(bin, W); push_u32(bin, H); push_u16(bin, 16); push_u16(bin, 512);
    bin.push_back(0); bin.push_back(9); bin.push_back(0); bin.push_back(0);  // codec 9 = LOSSLESS10
    push_u32(bin, 24000000U); push_u32(bin, 0x300U); push_u32(bin, 0x200U); push_u32(bin, 4U);  // audio flag
    push_u64(bin, 100000ULL); push_u32(bin, 24); push_u32(bin, 1); push_u32(bin, 2400U);
    push_u32(bin, crc32_local(bin.data(), 60));

    // 2 video frames + 1 audio chunk
    for (uint32_t fi = 0; fi < 2; ++fi) {
      std::vector<uint8_t> fh;
      push_u32(fh, 0x52463553U); push_u32(fh, fi); push_u64(fh, 100000ULL + fi * 1000000ULL);
      push_u32(fh, static_cast<uint32_t>(pay_len)); push_u32(fh, 0);
      push_u16(fh, 500); push_u16(fh, 0);
      push_u32(fh, crc32_local(fh.data(), 28));
      bin.insert(bin.end(), fh.begin(), fh.end());
      bin.insert(bin.end(), enc_buf.begin(), enc_buf.begin() + static_cast<std::ptrdiff_t>(pay_len));
    }
    std::vector<uint8_t> ah;
    push_u32(ah, 0x55413553U); push_u32(ah, 0); push_u64(ah, 100000ULL);
    push_u32(ah, 4096U); push_u32(ah, 0U); push_u16(ah, 1024U); push_u16(ah, 0U);
    push_u32(ah, crc32_local(ah.data(), 28));
    bin.insert(bin.end(), ah.begin(), ah.end());
    bin.insert(bin.end(), 4096U, 0x11);

    fs::path vsrc = td.p / "card" / "DATA";
    fs::create_directories(vsrc);
    {
      std::ofstream fo(vsrc / "RAW099.BIN", std::ios::binary);
      fo.write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
    }

    // Mode A: 12-bit uncompressed (O(1) stat)
    VirtualDngFs vfs;
    VirtualDngOptions vo;
    vo.dng_bits = 12; vo.dng_lj92 = false;
    CHECK(vfs.open(td.p / "card", vo).ok() && vfs.clip_count() == 1);
    auto root_ents = vfs.readdir("/");
    CHECK(root_ents.size() == 1 && root_ents[0] == "RAW099");
    auto st0 = vfs.stat("/RAW099/RAW099_000000.dng");
    CHECK(st0.exists && !st0.is_dir && st0.size > 0);
    // Partial chunked reads just like FUSE kernel does
    std::vector<uint8_t> full_dng(st0.size);
    size_t got = 0;
    while (got < full_dng.size()) {
      int r = vfs.read("/RAW099/RAW099_000000.dng", got, full_dng.data() + got, std::min<size_t>(4096, full_dng.size() - got));
      CHECK(r > 0);
      if (r <= 0) break;
      got += static_cast<size_t>(r);
    }
    CHECK(got == full_dng.size() && full_dng[0] == 'I' && full_dng[1] == 'I');
    // Broadcast WAV check (bext chunk present!)
    auto wst = vfs.stat("/RAW099/RAW099.wav");
    CHECK(wst.exists && wst.size > 650);
    std::vector<uint8_t> whdr(64);
    CHECK(vfs.read("/RAW099/RAW099.wav", 0, whdr.data(), whdr.size()) == 64);
    CHECK(std::memcmp(whdr.data(), "RIFF", 4) == 0 && std::memcmp(whdr.data() + 12, "bext", 4) == 0);

    // Mode B: 10-bit LJ92 compressed virtual DNG
    VirtualDngFs vfs_lj;
    VirtualDngOptions vo_lj;
    vo_lj.dng_bits = 10; vo_lj.dng_lj92 = true;
    CHECK(vfs_lj.open(td.p / "card", vo_lj).ok());
    auto st_lj = vfs_lj.stat("/RAW099/RAW099_000000.dng");
    CHECK(st_lj.exists && st_lj.size > 200 && st_lj.size < st0.size);

    // Mode C: anti-alias keeps the O(1) sizes (only the pixels change) and reads back whole
    VirtualDngFs vfs_aa;
    VirtualDngOptions vo_aa;
    vo_aa.dng_bits = 12; vo_aa.dng_lj92 = false; vo_aa.antialias = kAntiAliasLight;
    CHECK(vfs_aa.open(td.p / "card", vo_aa).ok());
    auto st_aa = vfs_aa.stat("/RAW099/RAW099_000000.dng");
    CHECK(st_aa.exists && st_aa.size == st0.size);
    std::vector<uint8_t> aa_dng(st_aa.size);
    size_t aa_got = 0;
    while (aa_got < aa_dng.size()) {
      int r = vfs_aa.read("/RAW099/RAW099_000000.dng", aa_got, aa_dng.data() + aa_got, aa_dng.size() - aa_got);
      if (r <= 0) break;
      aa_got += static_cast<size_t>(r);
    }
    CHECK(aa_got == aa_dng.size() && aa_dng[0] == 'I');
  }
}

// A card driver left over from a pulled card (more drivers than mounts) is found; one with a
// mount of its own is not.
void test_stale_card_driver() {
#if defined(__linux__) && !defined(__ANDROID__)
  const std::string dev = "/dev/lb-test-card-" + std::to_string(::getpid());
  CHECK(lb::platform::stale_card_driver(dev, 0) == 0);
  // a process named mount.exfat with the device among its arguments, and no mount of it
  pid_t pid = ::fork();
  if (pid == 0) {
    ::setpgid(0, 0);
    ::execlp("sh", "mount.exfat", "-c", "sleep 20; :", dev.c_str(), static_cast<char*>(nullptr));
    ::_exit(127);
  }
  bool found = false;
  for (int i = 0; i < 50 && !found; ++i) {
    found = lb::platform::stale_card_driver(dev, 0) == pid;
    if (!found) ::usleep(20000);
  }
  CHECK(found);
  CHECK(lb::platform::stale_card_driver(dev, 3600) == 0);  // too young to call stale
  CHECK(lb::platform::stale_card_driver(dev + "x", 0) == 0);
  ::kill(-pid, SIGKILL);  // the fake driver and its sleep
  int st = 0;
  ::waitpid(pid, &st, 0);
  for (int i = 0; i < 50 && lb::platform::stale_card_driver(dev, 0) != 0; ++i) ::usleep(20000);
  CHECK(lb::platform::stale_card_driver(dev, 0) == 0);
#endif
}

// Anti-alias: false colour from detail above the Bayer limit goes, flat noise and clipped
// highlights stay as recorded, every CFA phase.
void test_antialias() {
  const uint32_t W = 256, H = 128;
  const uint16_t black = 512;
  std::mt19937 rng(7);
  auto noisy = [&](double v) {
    std::normal_distribution<double> nd(0.0, std::sqrt(36.0 + 0.45 * std::max(0.0, v - black)));
    return static_cast<uint16_t>(std::clamp(std::lround(v + nd(rng)), 0L, 65535L));
  };
  // grey (equal raw R, G, B) diagonal grating just under the full-resolution limit: a Bayer
  // sensor without a low-pass filter turns it into false colour
  auto grating = [&](uint8_t phase, std::vector<uint16_t>& px) {
    (void)phase;
    px.resize(static_cast<size_t>(W) * H);
    const double f = 0.40, ang = 0.35;
    for (uint32_t y = 0; y < H; ++y)
      for (uint32_t x = 0; x < W; ++x)
        px[static_cast<size_t>(y) * W + x] = noisy(black + 6000.0 +
            4000.0 * std::sin(2 * 3.14159265358979 * f * (x * std::cos(ang) + y * std::sin(ang))));
  };
  // bilinear demosaic false colour: mean |R - G| + |B - G| inside the frame
  auto false_colour = [&](const std::vector<uint16_t>& px, uint8_t phase) {
    const int ox = phase & 1, oy = (phase >> 1) & 1;
    auto v = [&](int x, int y) { return static_cast<double>(px[static_cast<size_t>(y) * W + x]) - black; };
    auto colour = [&](int x, int y) { int cx = (x + ox) & 1, cy = (y + oy) & 1; return cx == cy ? (cx ? 2 : 0) : 1; };
    double sum = 0; int n = 0;
    for (int y = 8; y < static_cast<int>(H) - 8; ++y)
      for (int x = 8; x < static_cast<int>(W) - 8; ++x) {
        double acc[3] = {0, 0, 0}, wsum[3] = {0, 0, 0};
        for (int dy = -1; dy <= 1; ++dy)
          for (int dx = -1; dx <= 1; ++dx) {
            const int c = colour(x + dx, y + dy);
            const double w = (dx ? 1 : 2) * (dy ? 1 : 2);
            acc[c] += w * v(x + dx, y + dy); wsum[c] += w;
          }
        const double r = acc[0] / wsum[0], g = acc[1] / wsum[1], b = acc[2] / wsum[2];
        sum += std::fabs(r - g) + std::fabs(b - g); ++n;
      }
    return sum / n;
  };
  for (uint8_t phase = 0; phase < 4; ++phase) {
    std::vector<uint16_t> px;
    grating(phase, px);
    const double before = false_colour(px, phase);
    auto light = px, strong = px;
    s5rv_antialias(light.data(), S5RV_CODEC_LOSSLESS10, W, H, black, phase, kAntiAliasLight, 2);
    s5rv_antialias(strong.data(), S5RV_CODEC_LOSSLESS10, W, H, black, phase, kAntiAliasStrong, 1);
    const double fl = false_colour(light, phase), fs = false_colour(strong, phase);
    std::printf("    anti-alias phase %u: false colour %.0f -> light %.0f, strong %.0f\n",
                static_cast<unsigned>(phase), before, fl, fs);
    CHECK(fl < 0.6 * before);
    CHECK(fs < fl);
  }
  {  // flat noise: as recorded
    std::vector<uint16_t> px(static_cast<size_t>(W) * H);
    for (auto& p : px) p = noisy(black + 3000.0);
    auto out = px;
    s5rv_antialias(out.data(), S5RV_CODEC_LOSSLESS10, W, H, black, 0, kAntiAliasStrong, 3);
    size_t changed = 0;
    for (size_t i = 0; i < px.size(); ++i) changed += out[i] != px[i];
    std::printf("    anti-alias flat noise: %.2f%% of pixels changed\n", 100.0 * changed / px.size());
    CHECK(changed < px.size() / 50);
  }
  {  // clipped highlights and their surroundings stay
    std::vector<uint16_t> px;
    grating(0, px);
    const uint16_t white = s5rv_white_level(S5RV_CODEC_LOSSLESS10);
    for (uint32_t y = 40; y < 60; ++y)
      for (uint32_t x = 100; x < 140; ++x) px[static_cast<size_t>(y) * W + x] = white;
    auto out = px;
    s5rv_antialias(out.data(), S5RV_CODEC_LOSSLESS10, W, H, black, 0, kAntiAliasStrong, 2);
    bool kept = true, changed_far = false;
    for (uint32_t y = 34; y < 66; ++y)
      for (uint32_t x = 94; x < 146; ++x) kept &= out[static_cast<size_t>(y) * W + x] == px[static_cast<size_t>(y) * W + x];
    for (uint32_t x = 0; x < 60; ++x) changed_far |= out[80 * W + x] != px[80 * W + x];
    CHECK(kept);
    CHECK(changed_far);
    bool in_range = true;
    for (size_t i = 0; i < out.size(); ++i) in_range &= out[i] <= white;
    CHECK(in_range);
  }
  {  // off and tiny frames are left alone
    std::vector<uint16_t> px;
    grating(0, px);
    auto out = px;
    s5rv_antialias(out.data(), S5RV_CODEC_LOSSLESS10, W, H, black, 0, kAntiAliasOff, 2);
    CHECK(out == px);
    CHECK(std::string(antialias_name(kAntiAliasLight)) == "light");
  }
}

void test_display_file_name() {
  CHECK(lb::display_file_name("82DF-5E33%3ADATA%2FRAW006.BIN") == "RAW006.BIN");
  CHECK(lb::display_file_name("primary%3ADownload%2FRAW001.BIN") == "RAW001.BIN");
  CHECK(lb::display_file_name("RAW002.BIN") == "RAW002.BIN");
  CHECK(lb::display_file_name("RAW%20003.BIN") == "RAW 003.BIN");
  CHECK(lb::display_file_name("RAW004%2") == "RAW004%2");
  CHECK(lb::display_file_name("50%") == "50%");
}

static void test_settings_language() {
  Settings def;
#ifdef _WIN32
  CHECK(def.language == "zh-TW");
#else
  CHECK(def.language == "en");
#endif
  // Save & load round-trip without clobbering any existing user settings file.
  fs::path p = Settings::file();
  std::error_code ec;
  bool had = fs::exists(p, ec);
  std::string old = had ? read_file(p) : "";
  Settings s;
  s.language = "zh-TW";
  CHECK(bool(s.save()));
  Settings loaded = Settings::load();
  CHECK(loaded.language == "zh-TW");
  s.language = "en";
  CHECK(bool(s.save()));
  CHECK(Settings::load().language == "en");
  if (had) write_file(p, old);
  else fs::remove(p, ec);
}

int main() {
  struct { const char* name; void (*fn)(); } tests[] = {
      {"settings language default and persistence", test_settings_language},
      {"activity log file and job details", test_log_and_jobs},
      {"sha256", test_sha256},
      {"clip display names", test_display_file_name},
      {"updates from GitHub", test_updates},
      {"catalog", test_catalog},
      {"guardrails", test_guardrails},
      {"recording modes", test_modes},
      {"apply parity with original bridge", test_apply_parity},
      {"status, stock restore, dry run", test_status_and_restore},
      {"safety hardening (all 7 fixes)", test_safety_hardening},
      {"read-modify-write cells: only the patch's bits", test_rmw_owned_bits},
      {"boot flow and logs", test_boot_flow_and_logs},
      {"RIG! mailbox protocol (as rig.py)", test_rig_mailbox},
      {"status page layouts", test_status_layouts},
      {"precondition failure blocks writes", test_precondition_failure_blocks_writes},
      {"backup store", test_backup_persisted_before_write},
      {"BULBCFG.TXT", test_bulbcfg},
      {"safe SD deploy", test_deploy},
      {"SD logs", test_sd_logs},
      {"native USB: frames match the Python tools", test_s5_reference},
      {"native USB: retries and refusals", test_s5_retries},
      {"built-in boot and ISP audit match rig.py", test_native_boot},
      {"card behind the document API", test_document_card},
      {"closing stops camera work", test_stop},
      {"native USB: camera flows on an emulated S5 II", test_native_link_camera},
      {"native USB: op 0x75 only when op 0x48 reads are off", test_native_link_no48},
      {"native USB: a lost reply does not restart a block write", test_write_block_resumes},
      {"commit program read back once per USB session", test_commit_program_once_per_session},
      {"export folder name template and _2 suffix", test_export_folder_name},
      {"direct RAW CinemaDNG 1.4 & SD speed benchmark", test_raw_dng},
      {"RAW calibration, cross-block DPCM, 8/12-bit DNG, de-band", test_raw_calibration},
      {"S5RAW2 10b/12b/lossy codecs, LJ92 CinemaDNG & VirtualDngFs", test_s5raw2_lj92_vdng},
      {"S5RAW2 BRICE2 predictors and BRICE clips from before", test_s5raw2_brice2},
      {"anti-alias (false colour, flat noise, clipped highlights, CFA phases)", test_antialias},
      {"leftover card driver after a pulled card", test_stale_card_driver},
      {"bench test harness (plan, faults, recovery, resume, evidence)", test_harness_suite},
  };
  for (auto& t : tests) {
    int before = g_fail;
    t.fn();
    std::printf("%s %s\n", g_fail == before ? "[ ok ]" : "[FAIL]", t.name);
  }
  std::printf("\n%d checks passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

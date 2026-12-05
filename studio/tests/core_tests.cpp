// Core tests: no hardware, no UI. Run with ctest or ./lb_core_tests.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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
#include "core/shutdown.h"
#include "core/s5_protocol.h"
#include "fake_s5_camera.h"
#include "core/sd_card.h"
#include "core/sha256.h"
#include "core/updates.h"
#include "core/settings.h"
#include "platform/platform.h"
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
  for (uint64_t a : {0x11DABF28Cull, 0x11DABFA9Cull, 0x11DAC02B8ull, 0x11DAC148Cull, 0x11D217654ull})
    CHECK(addr_allowed(OpKind::Code32, a));
  CHECK(!addr_allowed(OpKind::Code32, 0x11D217650) && !addr_allowed(OpKind::Code32, 0x11D217658));
  CHECK(!addr_allowed(OpKind::Code32, 0x11DAC1488) && !addr_allowed(OpKind::Code32, 0x11DAC1490));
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
  CHECK(logs.ok() && logs->ram_log.find("Lightbulb OS v1.6.2") != std::string::npos);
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
  CHECK(lb::write_bulbcfg("/saf/1", {{"patch.rec_cs6k", 1}}).ok());
  CHECK(lb::read_bulbcfg("/saf/1")->values.at("patch.rec_cs6k") == 1);
  CHECK(lb::list_sd_logs("/saf/1").size() == 1);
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
  CHECK(c.modes.size() == 28 && c.cells.size() == 824 && c.stub.size() == 496);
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
  CHECK(groups.size() == 3 && !c.find("3k_og_hfr"));
  auto& xp = c.find("6k_xpan_60p")->entries;
  CHECK(xp[0].size == "3840x1600" && xp[0].fps == "59.94p" && xp[0].mbps == 200 && xp[1].fps == "50.00p");
  CHECK(!c.find("6k_xpan_60p")->stock_impact.empty());
  int tested = 0, blocked = 0;
  for (auto& m : c.modes) tested += m.tested;
  for (auto& x : c.cells) blocked += !addr_allowed(x.kind, x.addr);
  CHECK(tested == 5 && blocked == 0);
  auto conflict = [&](const char* a, const char* b) {
    auto m = merge_modes(c, {a, b});
    return m.conflicts.empty() ? 0 : m.conflicts[0].hard ? 2 : 1;
  };
  CHECK(conflict("full_height_48p", "2k_og_120p") == 0);
  CHECK(conflict("full_height_48p", "ff_12bit_48p") == 0);
  CHECK(conflict("full_height_48p", "6k_xpan_60p") == 0);  // zero crop clash after dropping asp=0!
  CHECK(conflict("6k_xpan_60p", "2k_og_120p") == 1);
  CHECK(conflict("6k_xpan_60p", "ff_12bit_48p") == 2);
  CHECK(conflict("6k_xpan_60p", "3k_og_60p") == 2);
  auto all = merge_modes(c, {"full_height_48p", "6k_xpan_60p", "ff_12bit_48p", "2k_og_120p"});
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
  auto x60 = hard_conflicts(c, "6k_xpan_60p");
  CHECK(std::find(x60.begin(), x60.end(), "3k_og_60p") != x60.end() && hard_conflicts(c, "full_height_48p").empty());
  CHECK(!modes_conflict_error(c, {"6k_xpan_60p", "3k_og_60p"}).empty() && modes_conflict_error(c, {"6k_xpan_60p", "6k_xpan_48p", "full_height_48p"}).empty());
  ModeSet every;  // as many as can be on together: each mode unless it conflicts with an earlier one
  for (auto& m : c.modes) {
    auto ex = hard_conflicts(c, m.id);
    if (std::none_of(ex.begin(), ex.end(), [&](auto& id) { return every.count(id) != 0; })) every.insert(m.id);
  }
  CHECK(every.size() >= 20 && modes_conflict_error(c, every).empty());
  // The sensor crop table is not soft: 6K XPan 48p and 2K Open Gate 120p need different full-frame 16:9 crops.
  auto x48 = hard_conflicts(c, "6k_xpan_48p");
  CHECK(std::find(x48.begin(), x48.end(), "2k_og_120p") != x48.end() && std::find(x48.begin(), x48.end(), "3k_ultra_hfr") != x48.end());
  // Patches that rebuild the same entries as a mode, or set the same sensor mode as another patch.
  {
    auto& pc = builtin_catalog();
    auto conf = [&](const char* id, int ch) { return patch_mode_conflicts(c, *pc.find(id), ch); };
    auto has = [](const std::vector<std::string>& v, const char* id) { return std::find(v.begin(), v.end(), id) != v.end(); };
    CHECK(has(conf("rec_cs4k_60p", 2), "3k_og_60p") && has(conf("rec_cs4k_60p", 2), "6k_xpan_60p") && conf("rec_cs4k_60p", 1).empty());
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
    CHECK(selection_conflict_error(pc, c, {{"rec_cs4k_60p", 1}, {"rec_cs6k", 0}}, {"6k_xpan_48p"}).empty());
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
  auto both = cam.set_modes({"6k_xpan_60p", "3k_og_60p"}, {}, false);
  CHECK(!both && both.error().find("can't be on together") != std::string::npos && raw->writes().size() == writes0);
  CHECK(!cam.set_modes({"6k_xpan_60p", "3k_og_60p"}, {}, true));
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
  CHECK(cam.set_modes({"6k_xpan_48p"}, {{"rec_cs4k_60p", 1}}, false) && cam.set_modes({}, {{"rec_cs4k_60p", 1}}, false));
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
      {"activity log file and job details", test_log_and_jobs},
      {"sha256", test_sha256},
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
      {"settings language default and persistence", test_settings_language},
  };
  for (auto& t : tests) {
    int before = g_fail;
    t.fn();
    std::printf("%s %s\n", g_fail == before ? "[ ok ]" : "[FAIL]", t.name);
  }
  std::printf("\n%d checks passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

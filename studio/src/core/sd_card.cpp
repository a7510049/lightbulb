#include "core/sd_card.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#ifdef __linux__
#include <sys/stat.h>
#endif

#include "core/card_io.h"
#include "core/log.h"
#include "core/sha256.h"

namespace lb {

namespace fs = std::filesystem;

static CardBackend* g_backend = nullptr;
void set_card_backend(CardBackend* b) { g_backend = b; }
CardBackend* card_backend(const fs::path& p) {
  if (!g_backend) return nullptr;
  const std::string s = p.generic_string();
  return s.rfind("/saf/", 0) == 0 || s.rfind("/downloads/", 0) == 0 ? g_backend : nullptr;
}

std::string human_bytes(uint64_t b) {
  const char* units[] = {"B", "KB", "MB", "GB", "TB"};
  double v = double(b);
  int u = 0;
  while (v >= 1024 && u < 4) { v /= 1024; ++u; }
  char buf[32];
  std::snprintf(buf, sizeof buf, u == 0 ? "%.0f %s" : "%.1f %s", v, units[u]);
  return buf;
}

static std::string time_text(int64_t ms) {
  return format_time(std::chrono::system_clock::time_point(std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::milliseconds(ms))), true);
}

static std::string file_mtime(const fs::path& p) {
  std::error_code ec;
  auto ft = fs::last_write_time(p, ec);
  if (ec) return "";
  auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
      ft - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
  return format_time(sys, true);
}

namespace {

std::map<std::string, std::pair<std::pair<uint64_t, int64_t>, std::string>> g_backend_hashes;  // guarded by g_hash_mu

struct CachedHash { uint64_t size; fs::file_time_type mtime; std::string sha; };
std::mutex g_hash_mu;
std::map<fs::path, CachedHash> g_hashes;

std::string scan_hash(const fs::path& p, uint64_t size, bool reuse) {
  using namespace std::chrono_literals;
  std::error_code ec;
  auto mtime = fs::last_write_time(p, ec);
  bool have_time = !ec;
  if (reuse && have_time) {
    std::lock_guard lk(g_hash_mu);
    auto it = g_hashes.find(p);
    if (it != g_hashes.end() && it->second.size == size && it->second.mtime == mtime) return it->second.sha;
  }
  auto h = sha256_file(p);
  std::lock_guard lk(g_hash_mu);
  // FAT stores times in 2 s steps, so a file touched just now could change again
  // without its time changing. Only remember hashes of files that have been left alone.
  if (h && have_time && fs::file_time_type::clock::now() - mtime > 5s) g_hashes[p] = {size, mtime, *h};
  else g_hashes.erase(p);
  return h ? *h : std::string();
}

void forget_hash(const fs::path& p) {
  std::lock_guard lk(g_hash_mu);
  g_hashes.erase(p);
}

}  // namespace

void forget_hashes() {
  std::lock_guard lk(g_hash_mu);
  g_hashes.clear();
  g_backend_hashes.clear();
}

LocalBuild inspect_local_build(const fs::path& bulb, bool reuse_hashes) {
  LocalBuild b;
  b.path = bulb;
  std::error_code ec;
  if (bulb.empty() || !fs::is_regular_file(bulb, ec)) return b;
  b.exists = true;
  b.size = fs::file_size(bulb, ec);
  b.sha256 = scan_hash(bulb, b.size, reuse_hashes);
  b.mtime = file_mtime(bulb);
  return b;
}

SdCard inspect_card(const platform::Volume& v, bool reuse_hashes) {
  SdCard c;
  c.vol = v;
  std::error_code ec;
  if (auto* b = card_backend(v.mount)) {
    c.has_dcim = b->stat((v.mount / "DCIM").generic_string()).dir;
    c.has_data = b->stat((v.mount / "DATA").generic_string()).dir;
    std::string file = (v.mount / "BULB.TXT").generic_string();
    auto e = b->stat(file);
    c.has_bulb = e.exists && !e.dir;
    if (c.has_bulb) {
      c.bulb_size = e.size;
      std::pair<uint64_t, int64_t> stamp{e.size, e.mtime_ms};
      {
        std::lock_guard lk(g_hash_mu);
        auto it = g_backend_hashes.find(file);
        if (reuse_hashes && it != g_backend_hashes.end() && it->second.first == stamp) c.bulb_sha256 = it->second.second;
      }
      if (c.bulb_sha256.empty())
        if (auto data = b->read(file, size_t(e.size) + 1)) {
          c.bulb_sha256 = Sha256::hex_of(*data);
          std::lock_guard lk(g_hash_mu);
          g_backend_hashes[file] = {stamp, c.bulb_sha256};
        }
    }
    c.looks_like_camera_card = c.has_dcim || c.has_bulb || c.has_data;
    if (!c.looks_like_camera_card) {
      // If Android OEM blocked root selection and the user picked DATA directly, still recognize it.
      for (const auto& ent : b->list(v.mount.generic_string())) {
        if (ent.dir) continue;
        std::string up = ent.name;
        for (auto& ch : up) ch = char(std::toupper(static_cast<unsigned char>(ch)));
        if (up == "BULBCFG.TXT" || up == "SDBENCH.TXT" ||
            (up.rfind("RAW", 0) == 0 && up.size() >= 8 && up.substr(up.size() - 4) == ".BIN")) {
          c.has_data = true;
          c.looks_like_camera_card = true;
          break;
        }
      }
    }
    (void)b->space(v.mount.generic_string(), &c.free_bytes, &c.total_bytes);
    return c;
  }
  c.has_dcim = fs::is_directory(v.mount / "DCIM", ec);
  c.has_data = fs::is_directory(v.mount / "DATA", ec);
  fs::path bulb = v.mount / "BULB.TXT";
  c.has_bulb = fs::is_regular_file(bulb, ec);
  if (c.has_bulb) {
    c.bulb_size = fs::file_size(bulb, ec);
    c.bulb_sha256 = scan_hash(bulb, c.bulb_size, reuse_hashes);
  } else {
    forget_hash(bulb);
  }
  c.looks_like_camera_card = c.has_dcim || c.has_bulb || c.has_data;
  auto sp = fs::space(v.mount, ec);
  if (!ec) {
    c.free_bytes = sp.available;
    c.total_bytes = sp.capacity;
  }
  return c;
}

namespace {

bool is_stale_mountpoint_dir(const fs::path& p) {
#ifdef __linux__
  std::string s = p.generic_string();
  bool under_media = s.rfind("/run/media/", 0) == 0 || s.rfind("/media/", 0) == 0 || s.rfind("/mnt/", 0) == 0;
  if (!under_media) return false;
  struct stat st_self{}, st_parent{};
  if (::stat(p.c_str(), &st_self) != 0) return true;
  if (::stat(p.parent_path().c_str(), &st_parent) != 0) return false;
  // If st_dev matches its parent under /run/media|/media|/mnt, nothing is mounted there (empty leftover dir).
  return st_self.st_dev == st_parent.st_dev;
#else
  (void)p;
  return false;
#endif
}

std::set<std::string> g_prev_mounts;

}  // namespace

// Android: "/saf/<hex of content://.../tree/<id>>" -> the tree's document id, e.g. "1A2B-3C4D:DATA"
// (a folder of the card) or "1A2B-3C4D:" (its top folder). Empty for other paths.
static std::string saf_tree_doc_id(const fs::path& p) {
  std::string s = p.generic_string();
  if (s.rfind("/saf/", 0) != 0) return {};
  auto hexv = [](char c) { return c >= 'a' ? c - 'a' + 10 : c >= 'A' ? c - 'A' + 10 : c - '0'; };
  std::string hex = s.substr(5, s.find('/', 5) == std::string::npos ? std::string::npos : s.find('/', 5) - 5);
  std::string uri;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) uri += char(hexv(hex[i]) << 4 | hexv(hex[i + 1]));
  auto t = uri.find("/tree/");
  if (t == std::string::npos) return {};
  std::string enc = uri.substr(t + 6, uri.find('/', t + 6) == std::string::npos ? std::string::npos : uri.find('/', t + 6) - t - 6);
  std::string id;
  for (size_t i = 0; i < enc.size(); ++i) {
    if (enc[i] == '%' && i + 2 < enc.size()) { id += char(hexv(enc[i + 1]) << 4 | hexv(enc[i + 2])); i += 2; }
    else id += enc[i];
  }
  return id;
}

std::vector<SdCard> scan_cards(const std::vector<fs::path>& manual_paths, bool reuse_hashes) {
  std::vector<SdCard> out;
  std::set<std::string> seen;
  std::set<std::string> prev_copy;
  {
    std::lock_guard lk(g_hash_mu);
    prev_copy = g_prev_mounts;
  }

  auto add = [&](const platform::Volume& v, bool manual) {
    std::error_code ec;
    auto* b = card_backend(v.mount);
    if (!b) {
      if (!fs::is_directory(v.mount, ec) || ec) return;
#ifndef __ANDROID__
      (void)fs::space(v.mount, ec);
      if (ec) return;  // unmounted or unresponsive mountpoint
#endif
    }
    auto canon = b ? v.mount.string() : fs::weakly_canonical(v.mount, ec).string();
    if (!seen.insert(canon).second) return;
    // Newly appeared mount (e.g. card reinserted at the same path): always re-hash BULB.TXT.
    bool allow_cache = reuse_hashes && prev_copy.count(canon) != 0;
    auto c = inspect_card(v, allow_cache);
    c.manual = manual;
    out.push_back(std::move(c));
  };
  // Live OS-mounted volumes first so they keep device/fs/removable metadata (needed for Eject).
  for (auto& v : platform::list_candidate_volumes()) add(v, false);
  for (auto& p : manual_paths) {
    std::error_code ec;
    auto* b = card_backend(p);
    if (b ? (!b->stat(p.generic_string()).dir && b->list(p.generic_string()).empty())
          : (!fs::is_directory(p, ec) || is_stale_mountpoint_dir(p))) continue;
    platform::Volume v;
    v.mount = p;
    if (std::string id = saf_tree_doc_id(p); !id.empty()) {
      auto colon = id.find(':');
      std::string uuid = id.substr(0, colon);
      // the whole card is open already (all files access): this folder of it is not a second card
      if (seen.count("/storage/" + uuid)) continue;
      v.folder_only = colon != std::string::npos && colon + 1 < id.size();
    }
    v.label = b ? b->label(p.generic_string()) : p.filename().string();
    add(v, true);
  }
  // Forget cards that are gone: another card may get the same mount point later.
  {
    std::lock_guard lk(g_hash_mu);
    g_prev_mounts = seen;
    std::erase_if(g_hashes, [&](const auto& kv) {
      if (kv.first.filename() != "BULB.TXT") return false;
      std::error_code ec;
      auto dir = kv.first.parent_path();
      auto canon = fs::weakly_canonical(dir, ec).string();
      return !seen.count(canon) || !fs::exists(kv.first, ec);
    });
  }
  // Camera cards first, then the rest.
  std::stable_sort(out.begin(), out.end(), [](const SdCard& a, const SdCard& b) {
    return a.looks_like_camera_card > b.looks_like_camera_card;
  });
  return out;
}

// ------------------------------------------------------------------ safe writes
namespace {

Status write_all(const fs::path& p, std::span<const unsigned char> bytes, const Progress& progress,
                 float p0, float p1) {
  std::FILE* f = std::fopen(p.string().c_str(), "wb");
  if (!f) return err("Cannot create " + p.string() + " (is the card write-protected or full?)");
  const size_t chunk = 256 * 1024;
  size_t done = 0;
  while (done < bytes.size()) {
    size_t n = std::min(chunk, bytes.size() - done);
    if (std::fwrite(bytes.data() + done, 1, n, f) != n) {
      std::fclose(f);
      return err("Write error on " + p.string() + " (card full or removed?)");
    }
    done += n;
    if (progress && !progress("Writing", p0 + (p1 - p0) * float(done) / float(bytes.size()))) {
      std::fclose(f);
      return err("Cancelled");
    }
  }
  if (std::fflush(f) != 0 || std::fclose(f) != 0) return err("Could not finish writing " + p.string());
  return platform::sync_file(p);
}

Status verify_on_card(const fs::path& p, const std::string& expected_sha, uint64_t expected_size) {
  platform::drop_file_cache(p);
  std::error_code ec;
  auto sz = fs::file_size(p, ec);
  if (ec) return err("Cannot stat " + p.string() + ": " + ec.message());
  if (sz != expected_size)
    return err("Size mismatch after writing " + p.filename().string() + " (" + std::to_string(sz) + " vs " +
               std::to_string(expected_size) + " bytes)");
  auto h = sha256_file(p);
  if (!h) return err(h.error());
  if (*h != expected_sha)
    return err("Checksum mismatch after writing " + p.filename().string() +
               ". The card may be failing or was removed during the write.");
  return {};
}

void remove_quiet(const fs::path& p) {
  std::error_code ec;
  fs::remove(p, ec);
}

Result<std::vector<unsigned char>> slurp(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return err("Cannot open " + p.string());
  std::vector<unsigned char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (f.bad()) return err("Read error on " + p.string());
  return b;
}

// Same idea for cards behind a CardBackend, which cannot swap files in one step: the
// new file is complete and checked on the card before the old one is removed, and the
// old content is put back if the swap fails.
Status backend_replace(CardBackend& b, const fs::path& dst, std::span<const unsigned char> bytes, const std::string& sha,
                       const std::string& backup_name, const Progress& progress, bool* replaced, fs::path* backup_out) {
  const std::string target = dst.generic_string(), name = dst.filename().string();
  const std::string tmp = (dst.parent_path() / (dst.stem().string() + ".NEW")).generic_string();
  auto check = [&](const std::string& p) -> Status {
    auto back = b.read(p, bytes.size() + 1);
    if (!back) return err("Cannot read back " + p.substr(p.rfind('/') + 1) + ": " + back.error());
    if (back->size() != bytes.size() || Sha256::hex_of(*back) != sha)
      return err("Checksum mismatch after writing. The card may be failing or was removed during the write.");
    return {};
  };
  auto step = [&](const char* s, float f) { return !progress || progress(s, f); };
  auto old = b.stat(target);
  uint64_t free_b = 0, total = 0;
  uint64_t need = bytes.size() + (old.exists ? old.size : 0) + 512 * 1024;
  if (b.space(dst.parent_path().generic_string(), &free_b, &total) && free_b < need)
    return err("Not enough free space on the card: need " + human_bytes(need) + ", have " + human_bytes(free_b));

  if (!step("Writing", 0.10f)) return err("Cancelled");
  if (b.stat(tmp).exists) (void)b.remove(tmp);
  auto fail = [&](Status s) { (void)b.remove(tmp); return s; };
  if (auto s = b.write(tmp, bytes); !s) return fail(s);
  if (!step("Verifying", 0.55f)) return fail(err("Cancelled"));
  if (auto s = check(tmp); !s) return fail(s);

  std::vector<unsigned char> old_bytes;
  if (old.exists) {
    if (!step("Keeping the previous version", 0.70f)) return fail(err("Cancelled"));
    auto r = b.read(target, size_t(old.size) + 1);
    if (!r) return fail(err("Could not read the existing " + name + ": " + r.error()));
    old_bytes = std::move(*r);
    if (Sha256::hex_of(old_bytes) != sha) {
      std::string bak = (dst.parent_path() / backup_name).generic_string();
      if (b.stat(bak).exists) (void)b.remove(bak);
      if (auto s = b.write(bak, old_bytes); !s) return fail(err("Could not back up the existing " + name + ": " + s.error()));
      if (backup_out) *backup_out = bak;
    }
    if (replaced) *replaced = true;
  }
  (void)step("Finishing", 0.85f);
  if (old.exists)
    if (auto s = b.remove(target); !s) return fail(err("Could not replace " + name + ": " + s.error()));
  Status done = b.rename(tmp, name);
  if (!done || !b.stat(target).exists) done = b.write(target, bytes);  // rename not supported: write it directly
  if (done) done = check(target);
  if (!done) {
    if (old.exists) {
      if (b.stat(target).exists) (void)b.remove(target);
      Status undo = b.write(target, old_bytes);
      return err(done.error() + (undo ? " The previous version was put back." : " The previous version is in " + backup_name + "."));
    }
    return done;
  }
  if (b.stat(tmp).exists) (void)b.remove(tmp);
  return {};
}

// Shared core of deploy_bulb / write_file_safely.
Status replace_with_verified(const fs::path& dst, std::span<const unsigned char> bytes, const std::string& sha,
                             const std::string& backup_name, const Progress& progress, bool* replaced,
                             fs::path* backup_out) {
  if (auto* b = card_backend(dst)) return backend_replace(*b, dst, bytes, sha, backup_name, progress, replaced, backup_out);
  const fs::path dir = dst.parent_path();
  // A card driver left over from before the card was pulled could write its old copy of the
  // folders over this write (and everything else on the card).
  for (const auto& v : platform::list_candidate_volumes()) {
    const std::string m = v.mount.generic_string();
    if (v.stale_driver_pid && !m.empty() && dst.generic_string().rfind(m, 0) == 0)
      return err("Not writing to " + v.label + ": a card driver from before the card was pulled out is still "
                 "running (process " + std::to_string(v.stale_driver_pid) + ") and could damage the card. "
                 "End it (sudo kill " + std::to_string(v.stale_driver_pid) + ") or restart the computer, then try again.");
  }
  const fs::path tmp = dir / (dst.stem().string() + ".NEW");
  std::error_code ec;

  // 1. Space check (new file + a copy of the old one as backup, plus slack).
  uint64_t old_size = fs::is_regular_file(dst, ec) ? fs::file_size(dst, ec) : 0;
  auto sp = fs::space(dir, ec);
  uint64_t need = bytes.size() + old_size + 512 * 1024;
  if (!ec && sp.available < need)
    return err("Not enough free space on the card: need " + human_bytes(need) + ", have " + human_bytes(sp.available));

  // 2. Write the new content next to the old file and verify it from the card.
  remove_quiet(tmp);
  if (auto s = write_all(tmp, bytes, progress, 0.05f, 0.70f); !s) {
    remove_quiet(tmp);
    return s;
  }
  if (progress) progress("Verifying", 0.75f);
  if (auto s = verify_on_card(tmp, sha, bytes.size()); !s) {
    remove_quiet(tmp);
    return s;
  }

  // 3. Keep the previous version (copy, so dst is never missing).
  if (old_size > 0 || fs::exists(dst, ec)) {
    if (progress) progress("Keeping the previous version", 0.82f);
    fs::path bak = dir / backup_name;
    auto old = slurp(dst);
    if (old) {
      std::string old_sha = Sha256::hex_of(*old);
      if (old_sha != sha) {
        if (auto s = write_all(bak, *old, nullptr, 0, 0); !s) {
          remove_quiet(tmp);
          return err("Could not back up the existing " + dst.filename().string() + ": " + s.error());
        }
        if (backup_out) *backup_out = bak;
      }
    }
    if (replaced) *replaced = true;
  }

  // 4. Swap in atomically and make the directory entry durable.
  if (progress) progress("Finishing", 0.88f);
  if (auto s = platform::atomic_replace(tmp, dst); !s) {
    remove_quiet(tmp);
    return err("Could not replace " + dst.filename().string() + ": " + s.error());
  }
  (void)platform::sync_dir(dir);

  // 5. Final check of the file the camera will actually read.
  if (progress) progress("Final check", 0.92f);
  if (auto s = verify_on_card(dst, sha, bytes.size()); !s) return s;

  // 6. Everything onto the card: the rename and the backup are folder and allocation changes
  //    that a FUSE card driver can still hold in memory after the files' own fsync.
  if (progress) progress("Flushing to the card", 0.97f);
  (void)platform::sync_file(dst);
  return platform::sync_volume(dir);
}

}  // namespace

Status write_file_safely(const fs::path& dst, std::span<const unsigned char> bytes, const std::string& backup_name) {
  std::error_code ec;
  if (!card_backend(dst)) fs::create_directories(dst.parent_path(), ec);
  if (ec) return err("Cannot create " + dst.parent_path().string() + ": " + ec.message());
  std::string sha = Sha256::hex_of(bytes);
  return replace_with_verified(dst, bytes, sha, backup_name, nullptr, nullptr, nullptr);
}

Result<DeployReport> deploy_bulb(const fs::path& src, const fs::path& sd_root, const Progress& progress) {
  std::error_code ec;
  auto* be = card_backend(sd_root);
  if (be ? !be->stat(sd_root.generic_string()).dir : !fs::is_directory(sd_root, ec)) return err("SD card not found at " + sd_root.string() + ". Was it removed?");
  if (!fs::is_regular_file(src, ec))
    return err("No Lightbulb build found at " + src.string() + ". Build it or pick the file in Settings.");
  if (progress) progress("Reading build", 0.01f);
  auto bytes = slurp(src);
  if (!bytes) return err(bytes.error());
  if (bytes->empty()) return err("The Lightbulb build " + src.string() + " is empty.");
  std::string sha = Sha256::hex_of(*bytes);

  DeployReport rep;
  rep.dst = sd_root / "BULB.TXT";
  rep.bytes = bytes->size();
  rep.sha256 = sha;
  auto s = replace_with_verified(rep.dst, *bytes, sha, "BULB.BAK", progress, &rep.replaced_existing, &rep.backup);
  if (!s) return err(s.error());
  if (progress) progress("Done", 1.0f);
  return rep;
}

std::vector<LogFile> list_sd_logs(const fs::path& sd_root) {
  std::vector<LogFile> out;
  fs::path data = sd_root / "DATA";
  std::error_code ec;
  auto is_log = [](std::string ext) {
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    return ext == ".TXT" || ext == ".LOG" || ext == ".JSON" || ext == ".CSV";
  };
  if (auto* b = card_backend(sd_root)) {
    fs::path dir = data;
    auto files = b->list(dir.generic_string());
    if (files.empty()) {
      dir = sd_root;
      files = b->list(dir.generic_string());
    }
    std::sort(files.begin(), files.end(), [](auto& x, auto& y) { return x.mtime_ms > y.mtime_ms; });
    for (auto& e : files)
      if (!e.dir && is_log(fs::path(e.name).extension().string())) out.push_back({dir / e.name, e.name, e.size, time_text(e.mtime_ms)});
    return out;
  }
  if (!fs::is_directory(data, ec)) return out;
  std::vector<std::pair<fs::file_time_type, LogFile>> tmp;
  for (auto& e : fs::directory_iterator(data, ec)) {
    if (!e.is_regular_file(ec)) continue;
    if (!is_log(e.path().extension().string())) continue;
    LogFile lf{e.path(), e.path().filename().string(), e.file_size(ec), file_mtime(e.path())};
    tmp.push_back({e.last_write_time(ec), lf});
  }
  std::sort(tmp.begin(), tmp.end(), [](auto& a, auto& b) { return a.first > b.first; });
  for (auto& [_, lf] : tmp) out.push_back(lf);
  return out;
}

Result<std::string> read_text_file(const fs::path& p, size_t max_bytes) {
  if (auto* b = card_backend(p)) {
    auto r = b->read(p.generic_string(), max_bytes);
    if (!r) return err(r.error());
    return std::string(r->begin(), r->end());
  }
  std::ifstream f(p, std::ios::binary);
  if (!f) return err("Cannot open " + p.string());
  std::string s(max_bytes, '\0');
  f.read(s.data(), std::streamsize(max_bytes));
  s.resize(size_t(f.gcount()));
  return s;
}

}  // namespace lb

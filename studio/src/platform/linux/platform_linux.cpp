// Linux desktop (Wayland first, X11 works too).
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>

#include "core/log.h"
#include "platform/platform.h"

namespace lb::platform {

namespace {

fs::path home() {
  const char* h = std::getenv("HOME");
  return h ? fs::path(h) : fs::path("/tmp");
}

fs::path xdg(const char* var, const char* fallback) {
  const char* v = std::getenv(var);
  return (v && *v) ? fs::path(v) : home() / fallback;
}

// /proc/self/mountinfo escapes spaces etc. as \040.
std::string unescape(const std::string& s) {
  std::string o;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\\' && i + 3 < s.size()) {
      o += char(std::stoi(s.substr(i + 1, 3), nullptr, 8));
      i += 3;
    } else {
      o += s[i];
    }
  }
  return o;
}

bool sysfs_removable(const std::string& dev) {
  // /dev/sdb1 -> sdb, /dev/mmcblk0p1 -> mmcblk0
  std::string name = fs::path(dev).filename().string();
  if (name.empty()) return false;
  fs::path cls = fs::path("/sys/class/block") / name;
  std::error_code ec;
  fs::path real = fs::canonical(cls, ec);
  if (ec) return false;
  // Partition -> parent disk directory
  fs::path disk = fs::exists(real / "partition") ? real.parent_path() : real;
  if (disk.filename().string().rfind("mmcblk", 0) == 0) return true;  // SD/MMC reader
  std::ifstream f(disk / "removable");
  int v = 0;
  f >> v;
  if (v == 1) return true;
  // USB/MMC card readers often report removable=0; check the bus path too.
  std::string rs = real.string();
  return rs.find("/usb") != std::string::npos || rs.find("/mmc") != std::string::npos;
}

// The disk a partition belongs to: /dev/sda1 -> sda, /dev/mmcblk0p1 -> mmcblk0.
std::string parent_disk(const std::string& dev) {
  std::string name = fs::path(dev).filename().string();
  std::error_code ec;
  fs::path real = fs::canonical(fs::path("/sys/class/block") / name, ec);
  if (ec) return name;
  return (fs::exists(real / "partition") ? real.parent_path() : real).filename().string();
}

// The kernel's media sequence number of a disk: it changes every time a card goes into the
// reader (Linux 5.15+). 0 where the kernel has none.
uint64_t disk_seq(const std::string& disk) {
  std::ifstream f("/sys/class/block/" + disk + "/diskseq");
  uint64_t v = 0;
  f >> v;
  return v;
}

std::vector<std::string> read_cmdline(const fs::path& proc_dir) {
  std::ifstream f(proc_dir / "cmdline", std::ios::binary);
  std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  std::vector<std::string> args;
  size_t s = 0;
  for (size_t i = 0; i <= all.size(); ++i)
    if (i == all.size() || all[i] == '\0') {
      if (i > s) args.push_back(all.substr(s, i - s));
      s = i + 1;
    }
  return args;
}

// Seconds since the process started, from /proc/<pid>/stat (field 22, in clock ticks).
double process_age_s(const fs::path& proc_dir) {
  std::ifstream f(proc_dir / "stat");
  std::string st((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  auto rp = st.rfind(')');
  if (rp == std::string::npos) return 0;
  std::istringstream is(st.substr(rp + 2));
  std::string tok;
  for (int field = 3; field <= 22 && (is >> tok); ++field)
    if (field == 22) {
      double up = 0;
      std::ifstream u("/proc/uptime");
      u >> up;
      return up - std::atof(tok.c_str()) / static_cast<double>(::sysconf(_SC_CLK_TCK));
    }
  return 0;
}

}  // namespace

// A FUSE card driver (mount.exfat, exfat-fuse, ntfs-3g) still running for `dev` without a mount
// of its own: left over from before the card was pulled. Every live FUSE mount of the device has
// one driver; more drivers than mounts means a stale one. Returns the oldest stale pid, 0 if none.
int stale_card_driver(const std::string& dev, double min_age_s) {
  static const std::set<std::string> kDrivers = {"mount.exfat", "mount.exfat-fuse", "exfat-fuse",
                                                 "ntfs-3g", "mount.ntfs-3g", "mount.ntfs", "fusefat"};
  int mounts = 0;
  {
    std::ifstream mf("/proc/self/mountinfo");
    std::string ml;
    while (std::getline(mf, ml)) {
      auto dash = ml.find(" - ");
      if (dash == std::string::npos) continue;
      std::istringstream post(ml.substr(dash + 3));
      std::string fstype, source;
      post >> fstype >> source;
      if (source == dev && fstype.rfind("fuse", 0) == 0) ++mounts;
    }
  }
  std::vector<std::pair<double, int>> drivers;  // age, pid
  std::error_code ec;
  for (const auto& e : fs::directory_iterator("/proc", ec)) {
    const std::string pid = e.path().filename().string();
    if (pid.empty() || pid.find_first_not_of("0123456789") != std::string::npos) continue;
    auto args = read_cmdline(e.path());
    if (args.empty() || !kDrivers.count(fs::path(args[0]).filename().string())) continue;
    bool has_dev = false;
    for (size_t i = 1; i < args.size(); ++i) has_dev |= args[i] == dev;
    if (!has_dev) continue;
    drivers.push_back({process_age_s(e.path()), std::atoi(pid.c_str())});
  }
  if (static_cast<int>(drivers.size()) <= mounts) return 0;
  std::sort(drivers.rbegin(), drivers.rend());  // oldest first: the mount from before the pull
  return drivers.front().first >= min_age_s ? drivers.front().second : 0;
}

void try_mount_unmounted_cards(const std::string& skip_device, bool user_asked) {
  // Cards already mounted once in this insertion (disk -> diskseq): never mounted again by
  // the background scan, so a card the user unmounts stays unmounted until it is reinserted.
  static std::mutex mu;
  static std::map<std::string, uint64_t> mounted_once;
  std::lock_guard lk(mu);
  std::set<std::string> present;
  using namespace std::chrono_literals;
  // Detect unmounted removable FAT/exFAT partitions (common on Wayland desktops
  // without an active file-manager automounter or after re-inserting an SD card).
  auto r = run_process({"lsblk", "-nrpo", "NAME,FSTYPE,MOUNTPOINT,RM,TRAN"}, {}, 3s);
  if (!r || r->exit_code != 0) return;
  std::istringstream iss(r->out);
  std::string line;
  while (std::getline(iss, line)) {
    // Parse whitespace-delimited fields carefully (MOUNTPOINT may be empty!).
    // Use lsblk -P? Even simpler: inspect NAME, FSTYPE, RM via /sys/class/block.
    std::istringstream ls(line);
    std::string name, fstype;
    if (!(ls >> name >> fstype)) continue;
    if (name.rfind("/dev/", 0) != 0) continue;
    present.insert(name);
    if (fstype != "exfat" && fstype != "vfat" && fstype != "msdos" && fstype != "fat") continue;
    if (!sysfs_removable(name)) continue;
    const uint64_t seq = disk_seq(parent_disk(name));
    // Check if already mounted in /proc/self/mountinfo before invoking udisksctl.
    bool mounted = false;
    {
      std::ifstream mf("/proc/self/mountinfo");
      std::string ml;
      while (std::getline(mf, ml)) {
        if (ml.find(" " + name + " ") != std::string::npos) { mounted = true; break; }
      }
    }
    auto once = mounted_once.find(name);
    if (once != mounted_once.end() && once->second != seq) {  // another card went in
      mounted_once.erase(once);
      once = mounted_once.end();
    }
    if (mounted) {
      mounted_once[name] = seq;
      continue;
    }
    if (!skip_device.empty() && name == skip_device) continue;
    if (once != mounted_once.end() && !user_asked) continue;  // unmounted on purpose
    if (int pid = stale_card_driver(name)) {
      static std::set<std::pair<std::string, int>> warned;
      if (warned.insert({name, pid}).second)
        log_warn("Not mounting " + name + ": a card driver from before the card was pulled out is still "
                 "running (process " + std::to_string(pid) + ") and could write old folder data onto it. "
                 "End it (sudo kill " + std::to_string(pid) + ") or restart the computer.");
      continue;
    }
    auto m = run_process({"udisksctl", "mount", "--no-user-interaction", "-b", name}, {}, 8s);
    if (m && m->exit_code == 0) {
      mounted_once[name] = seq;
      log_info("Auto-mounted SD card: " + name);
    }
  }
  // A card that left the reader starts over when it comes back.
  std::erase_if(mounted_once, [&](const auto& kv) { return !present.count(kv.first); });
}

std::vector<Volume> list_candidate_volumes() {
  std::vector<Volume> out;
  std::ifstream f("/proc/self/mountinfo");
  std::string line;
  static const std::set<std::string> kFs = {
      "vfat", "exfat", "msdos", "fat", "fuseblk", "fuse.exfat", "fuse.vfat", "fuse.exfat-fuse", "ntfs3",
  };
  static const std::set<std::string> kRemovableOnlyFs = {"ext4", "f2fs"};
  while (std::getline(f, line)) {
    auto dash = line.find(" - ");
    if (dash == std::string::npos) continue;
    std::istringstream pre(line.substr(0, dash)), post(line.substr(dash + 3));
    std::string id, parent, majmin, root, mnt, opts;
    pre >> id >> parent >> majmin >> root >> mnt >> opts;
    std::string fstype, source, superopts;
    post >> fstype >> source >> superopts;
    bool rem = sysfs_removable(source);
    bool is_fuse = fstype.rfind("fuse", 0) == 0;
    if (!kFs.count(fstype) && !(rem && (kRemovableOnlyFs.count(fstype) || is_fuse))) continue;
    mnt = unescape(mnt);
    // Never offer the EFI system partition or other system mounts.
    if (mnt == "/" || mnt.rfind("/boot", 0) == 0 || mnt.rfind("/efi", 0) == 0) continue;
    // A card pulled while a file on it was open leaves its old mount behind. Its device is
    // gone (or now belongs to the reinserted card, mounted again elsewhere): skip it.
    if (source.rfind("/dev/", 0) == 0 && !fs::exists("/sys/dev/block/" + majmin)) continue;
    Volume v;
    v.mount_id = std::atol(id.c_str());
    v.mount = mnt;
    v.label = fs::path(mnt).filename().string();
    v.device = source;
    v.fs_type = fstype;
    v.removable = rem;
    v.read_only = (opts.rfind("ro", 0) == 0 && (opts.size() == 2 || opts[2] == ','));
    if (source.rfind("/dev/", 0) == 0) v.stale_driver_pid = stale_card_driver(source);
    out.push_back(v);
  }
  // The same device mounted twice: only the newest mount shows what is on the card now.
  std::erase_if(out, [&](const Volume& v) {
    if (v.device.rfind("/dev/", 0) != 0) return false;
    for (const auto& o : out)
      if (o.device == v.device && o.mount_id > v.mount_id) return true;
    return false;
  });
  return out;
}

bool can_eject() { return true; }

Status eject_volume(const Volume& v) {
  using namespace std::chrono_literals;
  if (v.device.rfind("/dev/", 0) == 0) {
    auto r = run_process({"udisksctl", "unmount", "--no-user-interaction", "-b", v.device}, {}, 20s);
    if (r && r->exit_code == 0) {
      // Power-off cuts the reader so it is safe to pull; harmless if it fails (built-in readers).
      (void)run_process({"udisksctl", "power-off", "--no-user-interaction", "-b", v.device}, {}, 10s);
      return {};
    }
    std::string why = r ? (r->err.empty() ? r->out : r->err) : r.error();
    auto g = run_process({"gio", "mount", "-u", v.mount.string()}, {}, 20s);
    if (g && g->exit_code == 0) return {};
    return err("Could not eject " + v.label + ": " + why);
  }
  auto g = run_process({"gio", "mount", "-u", v.mount.string()}, {}, 20s);
  if (g && g->exit_code == 0) return {};
  return err("Could not eject " + v.label + ". Use your file manager to eject it.");
}

fs::path config_dir() { return xdg("XDG_CONFIG_HOME", ".config") / "lightbulb-studio"; }
fs::path data_dir() { return xdg("XDG_DATA_HOME", ".local/share") / "lightbulb-studio"; }

fs::path executable_dir() {
  std::error_code ec;
  auto p = fs::read_symlink("/proc/self/exe", ec);
  return ec ? fs::current_path() : p.parent_path();
}

void reveal_in_file_manager(const fs::path& p) {
  std::error_code ec;
  using namespace std::chrono_literals;
  fs::path target = fs::is_directory(p, ec) ? p : p.parent_path();
  // xdg-open returns quickly; keep the timeout short so the worker isn't held.
  (void)run_process({"xdg-open", target.string()}, {}, 5s);
}

std::string default_python() { return "python3"; }

}  // namespace lb::platform

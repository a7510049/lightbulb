// macOS (Apple Silicon). Not yet built/tested; kept deliberately small.
#include <mach-o/dyld.h>
#include <sys/mount.h>

#include <climits>
#include <cstdlib>
#include <cstring>

#include "platform/platform.h"

namespace lb::platform {

static fs::path home() {
  const char* h = std::getenv("HOME");
  return h ? fs::path(h) : fs::path("/tmp");
}

std::vector<Volume> list_candidate_volumes() {
  std::vector<Volume> out;
  std::error_code ec;
  for (auto& e : fs::directory_iterator("/Volumes", ec)) {
    if (e.is_symlink(ec)) continue;  // the boot volume is a symlink to /
    struct statfs st {};
    if (::statfs(e.path().c_str(), &st) != 0) continue;
    std::string type = st.f_fstypename;
    if (type != "msdos" && type != "exfat") continue;
    Volume v;
    v.mount = e.path();
    v.label = e.path().filename().string();
    v.device = st.f_mntfromname;
    v.fs_type = type;
    v.removable = !(st.f_flags & MNT_ROOTFS);
    v.read_only = st.f_flags & MNT_RDONLY;
    out.push_back(v);
  }
  return out;
}

bool can_eject() { return true; }

Status eject_volume(const Volume& v) {
  using namespace std::chrono_literals;
  auto r = run_process({"diskutil", "eject", v.mount.string()}, {}, 30s);
  if (!r) return err(r.error());
  if (r->exit_code != 0) return err("Could not eject " + v.label + ": " + r->err + r->out);
  return {};
}

fs::path config_dir() { return home() / "Library/Application Support/Lightbulb Studio"; }
fs::path data_dir() { return config_dir(); }

fs::path executable_dir() {
  char buf[PATH_MAX];
  uint32_t size = sizeof buf;
  if (_NSGetExecutablePath(buf, &size) != 0) return fs::current_path();
  return fs::path(buf).parent_path();
}

void reveal_in_file_manager(const fs::path& p) {
  using namespace std::chrono_literals;
  (void)run_process({"open", "-R", p.string()}, {}, 5s);
}

std::string default_python() { return "python3"; }
void try_mount_unmounted_cards(const std::string&, bool) {}
int stale_card_driver(const std::string&, double) { return 0; }

}  // namespace lb::platform

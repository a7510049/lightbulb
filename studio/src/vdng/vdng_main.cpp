// lightbulb-vdng — Cross-Platform Virtual CinemaDNG Mount Daemon
//
// Mounts a directory of Lumix S5 II RAW .BIN clips (or a single .BIN file) as
// a virtual folder of DaVinci Resolve-ready CinemaDNG sequences + Broadcast WAVs
// with zero duplicated DNG disk space!
//
// Supported backends (selected automatically at build time):
//   - Linux   : libfuse3 (FUSE_USE_VERSION 35) or libfuse2
//   - macOS   : macFUSE  (FUSE_USE_VERSION 29)
//   - Windows : WinFsp   (FUSE_USE_VERSION 28, mounts as drive letter or folder)
//
// Usage:
//   lightbulb-vdng [--format lj92-12|lj92-10|12|16|8] [--no-deband] [--antialias light|strong]
//                  [--no-fill-gaps] [--iso N]
//                  [--cache N] [--foreground] <source_dir_or_bin> <mountpoint>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#if defined(LB_VDNG_FUSE3)
#define FUSE_USE_VERSION 35
#include <fuse3/fuse.h>
#elif defined(_WIN32)
#define FUSE_USE_VERSION 28
#include <fuse.h>
#else
#define FUSE_USE_VERSION 29
#include <fuse.h>
#endif

#include "core/virtual_dng.h"

namespace {

lb::VirtualDngFs g_fs;

// WinFsp's FUSE layer has its own stat and offset types (the layout its DLL expects).
#if defined(_WIN32)
#include <windows.h>
#include <fcntl.h>
#ifndef O_ACCMODE
#define O_ACCMODE (O_RDONLY | O_WRONLY | O_RDWR)
#endif
using vdng_stat = struct fuse_stat;
using vdng_off = fuse_off_t;
#define VDNG_SET_TIMES(st, t) ((st)->st_mtim.tv_sec = (st)->st_atim.tv_sec = (st)->st_ctim.tv_sec = (st)->st_birthtim.tv_sec = (t))
#else
using vdng_stat = struct stat;
using vdng_off = off_t;
#define VDNG_SET_TIMES(st, t) ((st)->st_mtime = (st)->st_atime = (st)->st_ctime = static_cast<time_t>(t))
#endif

#if defined(LB_VDNG_FUSE3)
int vdng_getattr(const char* path, vdng_stat* st, struct fuse_file_info*) {
#else
int vdng_getattr(const char* path, vdng_stat* st) {
#endif
  std::memset(st, 0, sizeof(*st));
  auto vs = g_fs.stat(path ? path : "/");
  if (!vs.exists) return -ENOENT;
  if (vs.is_dir) {
    st->st_mode = S_IFDIR | 0555;
    st->st_nlink = 2;
  } else {
    st->st_mode = S_IFREG | 0444;
    st->st_nlink = 1;
    st->st_size = static_cast<vdng_off>(vs.size);
  }
  VDNG_SET_TIMES(st, vs.mtime_sec);
  return 0;
}

#if defined(LB_VDNG_FUSE3)
int vdng_readdir(const char* path, void* buf, fuse_fill_dir_t filler, vdng_off,
                 struct fuse_file_info*, enum fuse_readdir_flags) {
  auto vs = g_fs.stat(path ? path : "/");
  if (!vs.exists || !vs.is_dir) return -ENOENT;
  filler(buf, ".", nullptr, 0, FUSE_FILL_DIR_DEFAULTS);
  filler(buf, "..", nullptr, 0, FUSE_FILL_DIR_DEFAULTS);
  for (const auto& name : g_fs.readdir(path ? path : "/")) {
    filler(buf, name.c_str(), nullptr, 0, FUSE_FILL_DIR_DEFAULTS);
  }
  return 0;
}
#else
int vdng_readdir(const char* path, void* buf, fuse_fill_dir_t filler, vdng_off,
                 struct fuse_file_info*) {
  auto vs = g_fs.stat(path ? path : "/");
  if (!vs.exists || !vs.is_dir) return -ENOENT;
  filler(buf, ".", nullptr, 0);
  filler(buf, "..", nullptr, 0);
  for (const auto& name : g_fs.readdir(path ? path : "/")) {
    filler(buf, name.c_str(), nullptr, 0);
  }
  return 0;
}
#endif

int vdng_open(const char* path, struct fuse_file_info* fi) {
  auto vs = g_fs.stat(path ? path : "");
  if (!vs.exists || vs.is_dir) return -ENOENT;
  if ((fi->flags & O_ACCMODE) != O_RDONLY) return -EACCES;
  return 0;
}

int vdng_read(const char* path, char* buf, size_t size, vdng_off offset, struct fuse_file_info*) {
  if (offset < 0) return -EINVAL;
  int n = g_fs.read(path ? path : "", static_cast<uint64_t>(offset),
                    reinterpret_cast<uint8_t*>(buf), size);
  return n < 0 ? -ENOENT : n;
}

#if defined(_WIN32)
// winfsp-x64.dll is delay-loaded (see CMakeLists.txt): it lives in the WinFsp folder, which is
// not on PATH. Loading it here by its full path makes the first FUSE call find it.
bool load_winfsp() {
  for (const wchar_t* key : {L"SOFTWARE\\WOW6432Node\\WinFsp", L"SOFTWARE\\WinFsp"}) {
    wchar_t dir[MAX_PATH];
    DWORD n = sizeof dir;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"InstallDir", RRF_RT_REG_SZ, nullptr, dir, &n) != ERROR_SUCCESS) continue;
    std::wstring dll = dir;
    if (!dll.empty() && dll.back() != L'\\') dll += L'\\';
    dll += L"bin\\winfsp-x64.dll";
    if (LoadLibraryW(dll.c_str())) return true;
  }
  return LoadLibraryW(L"winfsp-x64.dll") != nullptr;
}
#endif

void print_usage(const char* prog) {
  std::fprintf(stderr,
               "Usage: %s [options] <source_dir_or_bin> <mountpoint>\n"
               "Options:\n"
               "  --format <fmt>   12 (12-bit packed, default), 16 (16-bit), 8 (8-bit LOG),\n"
               "                   lj92-12 (Blackmagic lossless JPEG 12-bit), lj92-10 (10-bit LJ92)\n"
               "  --no-deband      Disable LOG de-banding\n"
               "  --antialias <s>  off, light or strong: soften stair-stepping and false colour\n"
               "  --no-fill-gaps   Do not repeat dropped frames\n"
               "  --iso N          ISO as shot, written to the DNGs (EXIF)\n"
               "  --cache <N>      LRU frame cache count (default: 24)\n"
               "  --foreground|-f  Stay in foreground\n",
               prog);
}

}  // namespace

int main(int argc, char** argv) {
  lb::VirtualDngOptions opt;
  bool foreground = false;
  std::vector<std::string> pos;

  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "-h" || a == "--help") {
      print_usage(argv[0]);
      return 0;
    } else if (a == "-f" || a == "--foreground") {
      foreground = true;
    } else if (a == "--no-deband") {
      opt.deband = false;
    } else if (a == "--antialias" && i + 1 < argc) {
      std::string s = argv[++i];
      opt.antialias = s == "strong" ? lb::kAntiAliasStrong : s == "light" ? lb::kAntiAliasLight : lb::kAntiAliasOff;
    } else if (a == "--no-fill-gaps") {
      opt.fill_gaps = false;
    } else if (a == "--iso" && i + 1 < argc) {
      opt.iso = static_cast<uint32_t>(std::max(0, std::atoi(argv[++i])));
    } else if (a == "--format" && i + 1 < argc) {
      std::string f = argv[++i];
      if (f == "lj92-12" || f == "lj92") { opt.dng_bits = 12; opt.dng_lj92 = true; }
      else if (f == "lj92-10")           { opt.dng_bits = 10; opt.dng_lj92 = true; }
      else if (f == "16")                { opt.dng_bits = 16; opt.dng_lj92 = false; }
      else if (f == "8")                 { opt.dng_bits = 8;  opt.dng_lj92 = false; }
      else                               { opt.dng_bits = 12; opt.dng_lj92 = false; }
    } else if (a == "--cache" && i + 1 < argc) {
      opt.cache_frames = static_cast<size_t>(std::max(2, std::atoi(argv[++i])));
    } else if (!a.empty() && a[0] != '-') {
      pos.push_back(a);
    } else {
      std::fprintf(stderr, "Unknown option: %s\n", a.c_str());
      print_usage(argv[0]);
      return 2;
    }
  }

  if (pos.size() != 2) {
    print_usage(argv[0]);
    return 2;
  }

#if defined(_WIN32)
  if (!load_winfsp()) {
    std::fprintf(stderr, "lightbulb-vdng: WinFsp is not installed (https://winfsp.dev)\n");
    return 3;  // Lightbulb Studio offers to install it
  }
#endif
  auto st = g_fs.open(std::filesystem::path(pos[0]), opt);
  if (!st) {
    std::fprintf(stderr, "lightbulb-vdng: %s\n", st.error().c_str());
    return 1;
  }
  std::fprintf(stderr, "lightbulb-vdng: mounted %zu clip(s) from %s at %s (%s %u-bit)\n",
               g_fs.clip_count(), pos[0].c_str(), pos[1].c_str(),
               opt.dng_lj92 ? "LJ92" : "uncompressed", static_cast<unsigned>(opt.dng_bits));

  struct fuse_operations ops{};
  ops.getattr = vdng_getattr;
  ops.readdir = vdng_readdir;
  ops.open    = vdng_open;
  ops.read    = vdng_read;

  std::vector<char*> fargs;
  std::string prog = argv[0];
  std::string f_flag = "-f";
  std::string o_flag = "-o";
#if defined(_WIN32)
  std::string o_opts = "ro,volname=LightbulbRAW";
#elif defined(__APPLE__)
  std::string o_opts = "ro,volname=LightbulbRAW,local";
#else
  std::string o_opts = "ro,fsname=lightbulb-vdng";
#endif
  fargs.push_back(prog.data());
  if (foreground) fargs.push_back(f_flag.data());
  fargs.push_back(o_flag.data());
  fargs.push_back(o_opts.data());
  fargs.push_back(pos[1].data());

  return fuse_main(static_cast<int>(fargs.size()), fargs.data(), &ops, nullptr);
}

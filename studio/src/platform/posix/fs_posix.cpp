// Durable-file primitives shared by Linux, macOS and Android.
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

#include "platform/platform.h"

namespace lb::platform {

static Error errno_err(const std::string& what) { return Error{what + ": " + std::strerror(errno)}; }

Status sync_file(const fs::path& p) {
  int fd = ::open(p.c_str(), O_RDONLY);
  if (fd < 0) return errno_err("open " + p.string());
#if defined(__APPLE__)
  // fsync() on macOS does not flush the device cache; F_FULLFSYNC does.
  int rc = ::fcntl(fd, F_FULLFSYNC);
  if (rc != 0) rc = ::fsync(fd);
#else
  int rc = ::fsync(fd);
#endif
  int saved = errno;
  ::close(fd);
  errno = saved;
  if (rc != 0) return errno_err("fsync " + p.string());
  return {};
}

Status sync_dir(const fs::path& dir) {
  int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY);
  if (fd < 0) return errno_err("open " + dir.string());
  int rc = ::fsync(fd);
  ::close(fd);
  // Some FAT drivers reject fsync on directories; the data itself is already synced.
  if (rc != 0 && errno != EINVAL && errno != EROFS) return errno_err("fsync " + dir.string());
  return {};
}

Status sync_volume(const fs::path& mount) {
#if defined(__linux__) && !defined(__ANDROID__)
  int fd = ::open(mount.c_str(), O_RDONLY | O_DIRECTORY);
  if (fd >= 0) {
    (void)::syncfs(fd);
    ::close(fd);
  }
#else
  (void)mount;
#endif
  // A FUSE driver writes the card through the block device's page cache; only a full sync
  // reaches those pages (syncfs on the FUSE mount does not).
  ::sync();
  return {};
}

void drop_file_cache(const fs::path& p) {
#if defined(__linux__)
  int fd = ::open(p.c_str(), O_RDONLY);
  if (fd < 0) return;
  ::posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
  ::close(fd);
#else
  (void)p;
#endif
}

Status atomic_replace(const fs::path& from, const fs::path& to) {
  if (::rename(from.c_str(), to.c_str()) != 0) return errno_err("rename " + from.string() + " -> " + to.string());
  return {};
}

}  // namespace lb::platform

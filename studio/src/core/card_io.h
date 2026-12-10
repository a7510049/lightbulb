// Cards that are not a normal folder. On Android a card is only reachable through the
// system's document API; its paths look like /saf/<id>/DATA/BULBCFG.TXT.
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "core/result.h"

namespace lb {

class CardBackend {
 public:
  struct Entry {
    std::string name;
    bool exists = false, dir = false;
    uint64_t size = 0;
    int64_t mtime_ms = 0;
  };
  virtual ~CardBackend() = default;
  virtual Entry stat(const std::string& path) = 0;
  virtual Result<std::vector<unsigned char>> read(const std::string& path, size_t max_bytes) = 0;
  virtual Status write(const std::string& path, std::span<const unsigned char> bytes) = 0;  // creates folders, flushes
  virtual Status remove(const std::string& path) = 0;
  virtual Status rename(const std::string& path, const std::string& new_name) = 0;  // same folder, target must not exist
  virtual std::vector<Entry> list(const std::string& dir) = 0;
  virtual bool space(const std::string& root, uint64_t* free_bytes, uint64_t* total) = 0;
  virtual std::string label(const std::string& root) = 0;
  // A POSIX file descriptor open for reading (the caller closes it), or -1. Lets large
  // files (RAW clips) be read in place with pread instead of whole into memory.
  virtual int open_read_fd(const std::string& path) { (void)path; return -1; }
};

void set_card_backend(CardBackend* b);
// The backend for this path, or null for a normal file path.
CardBackend* card_backend(const std::filesystem::path& p);

}  // namespace lb

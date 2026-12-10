#ifdef __ANDROID__
#include <android/log.h>
#endif
#include "core/log.h"

#include <cstdio>
#include <ctime>
#include <system_error>

namespace lb {

namespace {
constexpr size_t kMaxEntries = 2000;
constexpr size_t kMaxFileBytes = 2u << 20;

// Wide-char open on Windows, so a user folder with non-ASCII letters works.
std::FILE* open_append(const std::filesystem::path& p) {
#if defined(_WIN32)
  return _wfopen(p.c_str(), L"ab");
#else
  return std::fopen(p.c_str(), "ab");
#endif
}
}  // namespace

ActivityLog& ActivityLog::get() {
  static ActivityLog instance;
  return instance;
}

ActivityLog::~ActivityLog() {
  if (file_) std::fclose(file_);
}

void ActivityLog::write_line_locked(const LogEntry& e) {
  if (!file_) return;
  std::string line = format_entry(e);
  line += '\n';
  if (file_bytes_ + line.size() > kMaxFileBytes) {
    std::fclose(file_);
    file_ = nullptr;
    std::error_code ec;
    auto old = file_path_;
    old += ".1";
    std::filesystem::rename(file_path_, old, ec);
    file_ = open_append(file_path_);
    file_bytes_ = 0;
    if (!file_) return;
  }
  std::fwrite(line.data(), 1, line.size(), file_);
  std::fflush(file_);
  file_bytes_ += line.size();
}

void ActivityLog::add(Level level, std::string text) {
#ifdef __ANDROID__
  __android_log_write(level == Level::Error ? ANDROID_LOG_ERROR : level == Level::Warn ? ANDROID_LOG_WARN : ANDROID_LOG_INFO,
                      "Lightbulb", text.c_str());
#endif
  std::lock_guard lk(mu_);
  entries_.push_back({std::chrono::system_clock::now(), level, std::move(text)});
  write_line_locked(entries_.back());
  if (entries_.size() > kMaxEntries) entries_.erase(entries_.begin(), entries_.begin() + (entries_.size() - kMaxEntries));
  ++version_;
}

void ActivityLog::set_file(const std::filesystem::path& path) {
  std::lock_guard lk(mu_);
  if (file_) std::fclose(file_);
  file_ = nullptr;
  file_path_ = path;
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  file_ = open_append(path);
  if (!file_) return;
  auto sz = std::filesystem::file_size(path, ec);
  file_bytes_ = ec ? 0 : size_t(sz);
  const char* sep = "\n";
  std::fwrite(sep, 1, 1, file_);
  for (auto& e : entries_) write_line_locked(e);
}

std::filesystem::path ActivityLog::file() const {
  std::lock_guard lk(mu_);
  return file_ ? file_path_ : std::filesystem::path{};
}

std::string ActivityLog::text() const {
  std::lock_guard lk(mu_);
  std::string out;
  for (auto& e : entries_) {
    out += format_entry(e);
    out += '\n';
  }
  return out;
}

std::vector<LogEntry> ActivityLog::snapshot() const {
  std::lock_guard lk(mu_);
  return entries_;
}

uint64_t ActivityLog::version() const {
  std::lock_guard lk(mu_);
  return version_;
}

std::string format_time(std::chrono::system_clock::time_point t, bool utc_iso, bool with_ms) {
  std::time_t tt = std::chrono::system_clock::to_time_t(t);
  std::tm tm{};
#if defined(_WIN32)
  if (utc_iso) gmtime_s(&tm, &tt); else localtime_s(&tm, &tt);
#else
  if (utc_iso) gmtime_r(&tt, &tm); else localtime_r(&tt, &tm);
#endif
  char buf[48];
  size_t n = std::strftime(buf, sizeof buf, utc_iso ? "%Y-%m-%dT%H:%M:%S" : "%H:%M:%S", &tm);
  if (with_ms) {
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count() % 1000;
    n += std::snprintf(buf + n, sizeof buf - n, ".%03d", int(ms < 0 ? ms + 1000 : ms));
  }
  if (utc_iso) std::snprintf(buf + n, sizeof buf - n, "Z");
  return buf;
}

const char* level_name(Level l) {
  switch (l) {
    case Level::Info: return "INFO ";
    case Level::Ok: return "OK   ";
    case Level::Warn: return "WARN ";
    case Level::Error: return "ERROR";
  }
  return "INFO ";
}

std::string format_entry(const LogEntry& e) {
  std::time_t tt = std::chrono::system_clock::to_time_t(e.when);
  std::tm tm{};
#if defined(_WIN32)
  localtime_s(&tm, &tt);
#else
  localtime_r(&tt, &tm);
#endif
  char day[16];
  std::strftime(day, sizeof day, "%Y-%m-%d", &tm);
  return std::string(day) + " " + format_time(e.when, false, true) + " " + level_name(e.level) + " " + e.text;
}

std::string format_duration(std::chrono::milliseconds d) {
  long long ms = d.count();
  char buf[32];
  if (ms < 1000) std::snprintf(buf, sizeof buf, "%lld ms", ms);
  else if (ms < 60000) std::snprintf(buf, sizeof buf, "%.1f s", double(ms) / 1000.0);
  else std::snprintf(buf, sizeof buf, "%lld min %02lld s", ms / 60000, (ms / 1000) % 60);
  return buf;
}

std::string hex(uint64_t v, int width) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "0x%0*llx", width, static_cast<unsigned long long>(v));
  return buf;
}

}  // namespace lb

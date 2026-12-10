#include "core/updates.h"

#include <algorithm>
#include <fstream>

#include "core/sha256.h"
#include "nlohmann/json.hpp"
#include "platform/platform.h"

namespace lb {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {
constexpr const char* kApi = "https://api.github.com/repos/LoredCast/lightbulb/releases?per_page=50";
constexpr const char* kDownloads = "https://github.com/LoredCast/lightbulb/releases/download/";
constexpr uint64_t kMaxOs = 3u * 1024 * 1024;  // the loader's limit
constexpr uint64_t kMaxApp = 64u * 1024 * 1024;

// "1.3.0" -> {1,3,0}; empty when it is not a plain version number.
std::vector<int> parts(const std::string& s) {
  std::vector<int> v;
  size_t i = 0;
  while (i <= s.size()) {
    size_t e = std::min(s.find('.', i), s.size());
    if (e == i || e - i > 6 || s.find_first_not_of("0123456789", i) < e) return {};
    v.push_back(std::stoi(s.substr(i, e - i)));
    i = e + 1;
  }
  return v;
}

std::string slurp(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), {}};
}
}  // namespace

bool version_newer(const std::string& a, const std::string& b) {
  auto x = parts(a), y = parts(b);
  if (x.empty()) return false;
  x.resize(std::max(x.size(), y.size()));
  y.resize(x.size());
  return x > y;
}

Result<Releases> parse_releases(const std::string& text, const std::string& studio_asset, bool nightly) {
  Releases out;
  json list = json::parse(text, nullptr, false);
  if (!list.is_array()) return err("GitHub sent an unexpected answer.");
  auto str = [](const json& o, const char* k) {
    auto i = o.find(k);
    return i != o.end() && i->is_string() ? i->get<std::string>() : std::string();
  };
  auto flag = [](const json& o, const char* k) {
    auto i = o.find(k);
    return i != o.end() && i->is_boolean() && i->get<bool>();
  };
  auto consider = [&](const json& rel, const std::string& prefix, const std::string& name, uint64_t max, std::optional<Release>& best) {
    std::string tag = str(rel, "tag_name");
    if (name.empty() || tag.rfind(prefix, 0) != 0) return;
    Release r;
    r.version = tag.substr(prefix.size());
    if (parts(r.version).empty() || (best && !version_newer(r.version, best->version))) return;
    auto assets = rel.find("assets");
    if (assets == rel.end() || !assets->is_array()) return;
    for (auto& a : *assets) {
      if (!a.is_object() || str(a, "name") != name) continue;
      r.url = str(a, "browser_download_url");
      r.sha256 = str(a, "digest");
      if (r.url.rfind(kDownloads, 0) != 0 || r.sha256.rfind("sha256:", 0) != 0) continue;
      r.sha256 = r.sha256.substr(7);
      if (r.sha256.size() != 64 || r.sha256.find_first_not_of("0123456789abcdef") != std::string::npos) continue;
      auto sz = a.find("size");
      r.size = sz != a.end() && sz->is_number_unsigned() ? sz->get<uint64_t>() : 0;
      if (r.size == 0 || r.size > max) continue;
      best = r;
      return;
    }
  };
  for (auto& rel : list) {
    if (!rel.is_object() || flag(rel, "draft")) continue;
    if (flag(rel, "prerelease")) {
      if (nightly) consider(rel, "nightly-", "BULB.TXT", kMaxOs, out.os);
      continue;
    }
    consider(rel, "os-v", "BULB.TXT", kMaxOs, out.os);
    consider(rel, "studio-v", studio_asset, kMaxApp, out.studio);
  }
  return out;
}

bool nightly_build() {
#ifdef LB_NIGHTLY
  return true;
#else
  return false;
#endif
}

Result<Releases> check_releases(const Fetch& fetch, const fs::path& tmp_dir) {
  std::error_code ec;
  fs::create_directories(tmp_dir, ec);
  fs::path f = tmp_dir / "releases.json";
  Status s = fetch(kApi, f, 4u * 1024 * 1024);
  std::string text = s ? slurp(f) : "";
  fs::remove(f, ec);
  if (!s) return err(s.error());
  return parse_releases(text, studio_asset_name(), nightly_build());
}

Status download_release(const Release& r, const fs::path& dst, const Fetch& fetch) {
  std::error_code ec;
  fs::create_directories(dst.parent_path(), ec);
  fs::path tmp = dst;
  tmp += ".part";
  if (!std::ofstream(tmp, std::ios::binary)) return err("Cannot write to " + dst.parent_path().string());
  Status s = fetch(r.url, tmp, r.size);
  if (s) {
    auto size = fs::file_size(tmp, ec);
    auto hash = sha256_file(tmp);
    if (ec || size != r.size || !hash || *hash != r.sha256) s = err("The download is damaged. Nothing was changed.");
  }
  if (s) s = platform::sync_file(tmp);
  if (s) s = platform::atomic_replace(tmp, dst);
  if (!s) fs::remove(tmp, ec);
  return s;
}

fs::path downloaded_os_file() { return platform::data_dir() / "os" / "BULB.TXT"; }

std::string downloaded_os_version() {
  std::error_code ec;
  if (!fs::is_regular_file(downloaded_os_file(), ec)) return {};
  json j = json::parse(slurp(platform::data_dir() / "os" / "version.json"), nullptr, false);
  if (!j.is_object() || !j.value("version", json()).is_string() || !j.value("sha256", json()).is_string()) return {};
  auto hash = sha256_file(downloaded_os_file());
  return hash && *hash == j["sha256"].get<std::string>() ? j["version"].get<std::string>() : std::string();
}

Status download_os(const Release& r, const Fetch& fetch) {
  LB_TRY(download_release(r, downloaded_os_file(), fetch));
  fs::path info = platform::data_dir() / "os" / "version.json", tmp = info;
  tmp += ".tmp";
  {
    std::ofstream f(tmp, std::ios::trunc);
    f << json{{"version", r.version}, {"sha256", r.sha256}}.dump();
    if (!f.flush()) return err("Cannot write " + tmp.string());
  }
  return platform::atomic_replace(tmp, info);
}

const char* studio_asset_name() {
#if defined(__ANDROID__)
  return "lightbulb-studio.apk";
#elif defined(_WIN32)
  return "lightbulb-studio-setup.exe";
#elif defined(__linux__) && defined(__x86_64__)
  return "lightbulb-studio-linux-x86_64";
#else
  return "";
#endif
}

}  // namespace lb

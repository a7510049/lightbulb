// Finds and downloads new versions from the project's GitHub releases.
// Release tags: "os-v1.3" (BULB.TXT) and "studio-v2.2.0" (this app).
#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "core/result.h"

namespace lb {

inline constexpr const char* kReleasesPage = "https://github.com/LoredCast/lightbulb/releases";

struct Release {
  std::string version;  // "1.3"
  std::string url, sha256;
  uint64_t size = 0;
};

struct Releases {
  std::optional<Release> os, studio;
};

// Downloads `url` to a file, at most max_bytes.
using Fetch = std::function<Status(const std::string& url, const std::filesystem::path& dst, uint64_t max_bytes)>;

bool version_newer(const std::string& a, const std::string& b);  // a > b
// Newest full release of each kind that has the wanted file and a SHA-256 for it. A nightly
// build (`nightly`) also takes Lightbulb OS from nightly prereleases, tagged nightly-<version>;
// the app itself is never updated to a prerelease.
Result<Releases> parse_releases(const std::string& json, const std::string& studio_asset, bool nightly = false);
bool nightly_build();  // built from the nightly branch
Result<Releases> check_releases(const Fetch& fetch, const std::filesystem::path& tmp_dir);
// Downloads to `dst`. The old file is replaced only after size and SHA-256 match.
Status download_release(const Release& r, const std::filesystem::path& dst, const Fetch& fetch);

// The OS file kept in the app's data folder.
std::filesystem::path downloaded_os_file();
std::string downloaded_os_version();  // empty: none
Status download_os(const Release& r, const Fetch& fetch);

const char* studio_asset_name();  // release file for this system; empty: none
}  // namespace lb

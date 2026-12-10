#include "core/bulbcfg.h"

#include <fstream>
#include <sstream>

#include "core/card_io.h"
#include "core/sd_card.h"

namespace lb {

namespace fs = std::filesystem;

static std::string trim(const std::string& s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  size_t b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}

BulbConfig parse_bulbcfg(const std::string& text) {
  BulbConfig c;
  c.raw = text;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    auto eq = line.find('=');
    if (eq == std::string::npos) {
      if (!trim(line).empty()) c.ignored_lines.push_back(line);
      continue;
    }
    std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
    try {
      size_t used = 0;
      long long n = std::stoll(v, &used, 10);
      if (used != v.size() || k.empty()) throw std::invalid_argument("x");
      if (k != "version") c.values[k] = n;
    } catch (...) {
      c.ignored_lines.push_back(line);
    }
  }
  return c;
}

std::string render_bulbcfg(const std::map<std::string, long long>& values) {
  std::string out = "version=" + std::to_string(kBulbCfgVersion) + "\n";
  for (auto& [k, v] : values)
    if (k != "version") out += k + "=" + std::to_string(v) + "\n";
  return out;
}

Result<BulbConfig> read_bulbcfg(const fs::path& sd_root) {
  fs::path p = sd_root / "DATA" / "BULBCFG.TXT";
  std::error_code ec;
  if (auto* b = card_backend(p)) {
    BulbConfig c;
    auto e = b->stat(p.generic_string());
    if (!e.exists) {
      fs::path alt = sd_root / "BULBCFG.TXT";
      auto e2 = b->stat(alt.generic_string());
      if (e2.exists) { p = alt; e = e2; }
    }
    if (e.exists) {
      auto r = b->read(p.generic_string(), 1024 * 1024);
      if (!r) return err(r.error());
      c = parse_bulbcfg(std::string(r->begin(), r->end()));
      c.exists = true;
    }
    c.path = p;
    return c;
  }
  if (!fs::is_regular_file(p, ec)) {
    BulbConfig c;
    c.path = p;
    return c;
  }
  std::ifstream f(p, std::ios::binary);
  if (!f) return err("Cannot open " + p.string());
  std::stringstream ss;
  ss << f.rdbuf();
  auto c = parse_bulbcfg(ss.str());
  c.exists = true;
  c.path = p;
  return c;
}

Status write_bulbcfg(const fs::path& sd_root, const std::map<std::string, long long>& updates,
                     const std::vector<std::string>& remove_keys) {
  std::error_code ec;
  auto* b = card_backend(sd_root);
  if (b ? !b->stat(sd_root.generic_string()).dir : !fs::is_directory(sd_root, ec)) return err("SD card folder not found: " + sd_root.string());
  auto cur = read_bulbcfg(sd_root);
  if (!cur) return err(cur.error());
  auto values = cur->values;
  for (auto& k : remove_keys) values.erase(k);
  for (auto& [k, v] : updates) values[k] = v;
  std::string text = render_bulbcfg(values);
  std::vector<unsigned char> bytes(text.begin(), text.end());
  return write_file_safely(sd_root / "DATA" / "BULBCFG.TXT", bytes, "BULBCFG.BAK");
}

}  // namespace lb

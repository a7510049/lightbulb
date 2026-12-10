// Windows 11. Compiles with MSVC and MinGW; not yet tested on hardware.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winhttp.h>
#include <winioctl.h>

#include <algorithm>
#include <cstdlib>

#include "core/shutdown.h"
#include "platform/platform.h"

namespace lb::platform {

namespace {

std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
  return w;
}

std::string narrow(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(size_t(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

Error last_err(const std::string& what) {
  DWORD e = GetLastError();
  wchar_t* msg = nullptr;
  FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e,
                 0, reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
  std::string m = msg ? narrow(msg) : std::to_string(e);
  if (msg) LocalFree(msg);
  return Error{what + ": " + m};
}

fs::path known_folder(REFKNOWNFOLDERID id) {
  PWSTR p = nullptr;
  fs::path out;
  if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) out = fs::path(p);
  CoTaskMemFree(p);
  return out;
}

std::wstring quote_arg(const std::string& a) {
  std::wstring w = widen(a);
  if (!w.empty() && w.find_first_of(L" \t\"") == std::wstring::npos) return w;
  std::wstring q = L"\"";
  for (size_t i = 0; i < w.size(); ++i) {
    size_t bs = 0;
    while (i < w.size() && w[i] == L'\\') { ++bs; ++i; }
    if (i == w.size()) { q.append(bs * 2, L'\\'); break; }
    if (w[i] == L'"') q.append(bs * 2 + 1, L'\\');
    else q.append(bs, L'\\');
    q += w[i];
  }
  return q + L"\"";
}

std::wstring command_line(const std::vector<std::string>& argv) {
  std::wstring cl;
  for (auto& a : argv) { if (!cl.empty()) cl += L' '; cl += quote_arg(a); }
  return cl;
}

struct Handles {
  HANDLE in_w = nullptr, out_r = nullptr, err_r = nullptr;
  PROCESS_INFORMATION pi{};
};

Result<Handles> spawn(const std::vector<std::string>& argv, const fs::path& cwd, bool want_stdin) {
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE in_r = nullptr, in_w = nullptr, out_r, out_w, err_r, err_w;
  if (!CreatePipe(&out_r, &out_w, &sa, 0) || !CreatePipe(&err_r, &err_w, &sa, 0)) return last_err("CreatePipe");
  SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
  if (want_stdin) {
    if (!CreatePipe(&in_r, &in_w, &sa, 0)) return last_err("CreatePipe");
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
  }
  STARTUPINFOW si{};
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = in_r ? in_r : GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = out_w;
  si.hStdError = err_w;
  std::wstring cl = command_line(argv);
  std::wstring wcwd = cwd.empty() ? std::wstring() : cwd.wstring();
  Handles h;
  BOOL ok = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                           wcwd.empty() ? nullptr : wcwd.c_str(), &si, &h.pi);
  CloseHandle(out_w);
  CloseHandle(err_w);
  if (in_r) CloseHandle(in_r);
  if (!ok) {
    CloseHandle(out_r); CloseHandle(err_r); if (in_w) CloseHandle(in_w);
    return last_err("cannot run " + argv[0]);
  }
  h.in_w = in_w;
  h.out_r = out_r;
  h.err_r = err_r;
  return h;
}

void drain(HANDLE h, std::string& into) {
  DWORD avail = 0;
  while (PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
    char buf[4096];
    DWORD n = 0;
    if (!ReadFile(h, buf, std::min<DWORD>(avail, sizeof buf), &n, nullptr) || n == 0) break;
    into.append(buf, n);
  }
}

class WinLineProcess final : public LineProcess {
 public:
  explicit WinLineProcess(Handles h) : h_(h) {}
  ~WinLineProcess() override {
    CloseHandle(h_.in_w);
    if (WaitForSingleObject(h_.pi.hProcess, 500) == WAIT_TIMEOUT) TerminateProcess(h_.pi.hProcess, 1);
    CloseHandle(h_.out_r); CloseHandle(h_.err_r);
    CloseHandle(h_.pi.hProcess); CloseHandle(h_.pi.hThread);
  }
  Status write_line(const std::string& line) override {
    std::string s = line + "\n";
    DWORD n = 0;
    if (!WriteFile(h_.in_w, s.data(), DWORD(s.size()), &n, nullptr) || n != s.size()) return last_err("helper stdin");
    return {};
  }
  Result<std::string> read_line(std::chrono::milliseconds timeout) override {
    auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
      drain(h_.out_r, buf_);
      drain(h_.err_r, err_);
      if (auto nl = buf_.find('\n'); nl != std::string::npos) {
        std::string line = buf_.substr(0, nl);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        buf_.erase(0, nl + 1);
        return line;
      }
      if (!alive()) return err("helper exited");
      if (stopping()) return err("Lightbulb Studio is closing");
      if (std::chrono::steady_clock::now() > deadline) return err("timed out waiting for the camera");
      Sleep(5);
    }
  }
  bool alive() override { return WaitForSingleObject(h_.pi.hProcess, 0) == WAIT_TIMEOUT; }
  std::string drain_stderr() override { drain(h_.err_r, err_); std::string s; s.swap(err_); return s; }

 private:
  Handles h_;
  std::string buf_, err_;
};

}  // namespace

std::vector<Volume> list_candidate_volumes() {
  std::vector<Volume> out;
  wchar_t drives[512];
  DWORD n = GetLogicalDriveStringsW(511, drives);
  for (wchar_t* d = drives; n && *d; d += wcslen(d) + 1) {
    UINT type = GetDriveTypeW(d);
    if (type != DRIVE_REMOVABLE && type != DRIVE_FIXED) continue;
    wchar_t label[MAX_PATH + 1] = {}, fsname[MAX_PATH + 1] = {};
    DWORD flags = 0;
    if (!GetVolumeInformationW(d, label, MAX_PATH, nullptr, nullptr, &flags, fsname, MAX_PATH)) continue;
    std::string fsn = narrow(fsname);
    if (type == DRIVE_FIXED && fsn != "FAT32" && fsn != "exFAT") continue;  // USB readers can show as fixed
    if (std::wstring(d).rfind(L"C:", 0) == 0) continue;
    Volume v;
    v.mount = fs::path(d);
    std::string drive = narrow(std::wstring(d).substr(0, 2));
    v.label = label[0] ? narrow(label) + " (" + drive + ")" : drive;
    v.device = drive;
    v.fs_type = fsn;
    v.removable = type == DRIVE_REMOVABLE;
    v.read_only = flags & FILE_READ_ONLY_VOLUME;
    out.push_back(v);
  }
  return out;
}

bool can_eject() { return true; }

Status eject_volume(const Volume& v) {
  std::wstring path = L"\\\\.\\" + widen(v.device);
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return last_err("Open " + v.device);
  DWORD n = 0;
  bool ok = DeviceIoControl(h, FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0, &n, nullptr) &&
            DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0, &n, nullptr);
  PREVENT_MEDIA_REMOVAL pmr{FALSE};
  if (ok) {
    DeviceIoControl(h, IOCTL_STORAGE_MEDIA_REMOVAL, &pmr, sizeof pmr, nullptr, 0, &n, nullptr);
    DeviceIoControl(h, IOCTL_STORAGE_EJECT_MEDIA, nullptr, 0, nullptr, 0, &n, nullptr);
  }
  Status s = ok ? Status{} : Status(last_err("Eject " + v.device + " (close any window using the card)"));
  CloseHandle(h);
  return s;
}

fs::path config_dir() { return known_folder(FOLDERID_RoamingAppData) / "Lightbulb Studio"; }
fs::path data_dir() { return known_folder(FOLDERID_LocalAppData) / "Lightbulb Studio"; }

fs::path executable_dir() {
  wchar_t buf[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  return fs::path(std::wstring(buf, n)).parent_path();
}

void reveal_in_file_manager(const fs::path& p) {
  std::error_code ec;
  ShellExecuteW(nullptr, L"open", (fs::is_directory(p, ec) ? p : p.parent_path()).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

Status sync_file(const fs::path& p) {
  HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return last_err("open " + p.string());
  BOOL ok = FlushFileBuffers(h);
  CloseHandle(h);
  return ok ? Status{} : Status(last_err("flush " + p.string()));
}

Status sync_dir(const fs::path&) { return {}; }
// Removable drives use quick removal (write-through) and every file is flushed on its own.
Status sync_volume(const fs::path&) { return {}; }
void drop_file_cache(const fs::path&) {}

Status atomic_replace(const fs::path& from, const fs::path& to) {
  if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    return last_err("replace " + to.string());
  return {};
}

Result<ProcessResult> run_process(const std::vector<std::string>& argv, const fs::path& cwd,
                                  std::chrono::milliseconds timeout) {
  auto h = spawn(argv, cwd, false);
  if (!h) return err(h.error());
  ProcessResult r;
  auto deadline = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    drain(h->out_r, r.out);
    drain(h->err_r, r.err);
    if (WaitForSingleObject(h->pi.hProcess, 20) == WAIT_OBJECT_0) break;
    if (std::chrono::steady_clock::now() > deadline || stopping()) {
      TerminateProcess(h->pi.hProcess, 1);
      r.timed_out = true;
      break;
    }
  }
  drain(h->out_r, r.out);
  drain(h->err_r, r.err);
  DWORD code = 1;
  GetExitCodeProcess(h->pi.hProcess, &code);
  r.exit_code = int(code);
  CloseHandle(h->out_r); CloseHandle(h->err_r);
  CloseHandle(h->pi.hProcess); CloseHandle(h->pi.hThread);
  return r;
}

Result<std::unique_ptr<LineProcess>> spawn_line_process(const std::vector<std::string>& argv, const fs::path& cwd) {
  auto h = spawn(argv, cwd, true);
  if (!h) return err(h.error());
  return std::unique_ptr<LineProcess>(std::make_unique<WinLineProcess>(*h));
}

namespace {
struct Net {  // closes WinHTTP handles
  HINTERNET h = nullptr;
  ~Net() { if (h) WinHttpCloseHandle(h); }
};
fs::path exe_path() {
  std::wstring buf(32768, L'\0');
  buf.resize(GetModuleFileNameW(nullptr, buf.data(), DWORD(buf.size())));
  return fs::path(buf);
}
fs::path old_exe() { fs::path p = exe_path(); p += L".old"; return p; }
}  // namespace

Status http_download(const std::string& url, const fs::path& dst, uint64_t max_bytes) {
  std::wstring w = widen(url), host(256, L'\0'), path(4096, L'\0');
  URL_COMPONENTS u{};
  u.dwStructSize = sizeof u;
  u.lpszHostName = host.data(); u.dwHostNameLength = DWORD(host.size());
  u.lpszUrlPath = path.data(); u.dwUrlPathLength = DWORD(path.size());
  if (!WinHttpCrackUrl(w.c_str(), 0, 0, &u) || u.nScheme != INTERNET_SCHEME_HTTPS) return err("Not a secure address: " + url);
  Net s{WinHttpOpen(L"lightbulb-studio", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0)};
  if (!s.h) s.h = WinHttpOpen(L"lightbulb-studio", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
  if (!s.h) return last_err("Network");
  WinHttpSetTimeouts(s.h, 10000, 10000, 15000, 15000);
  Net c{WinHttpConnect(s.h, host.c_str(), u.nPort, 0)};
  Net r{c.h ? WinHttpOpenRequest(c.h, L"GET", path.c_str(), nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE) : nullptr};
  if (!r.h || !WinHttpSendRequest(r.h, nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(r.h, nullptr))
    return err("No connection to GitHub.");
  DWORD code = 0, n = sizeof code;
  WinHttpQueryHeaders(r.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &n, nullptr);
  if (code != 200) return err(code == 404 ? "Nothing to download there yet." : "GitHub answered with error " + std::to_string(code) + ".");
  HANDLE f = CreateFileW(dst.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return last_err("Write " + dst.string());
  Status st;
  uint64_t total = 0;
  std::string buf(65536, '\0');
  for (;;) {
    DWORD got = 0, put = 0;
    if (stopping()) st = err("Lightbulb Studio is closing");
    else if (!WinHttpReadData(r.h, buf.data(), DWORD(buf.size()), &got)) st = err("The connection broke off.");
    else if ((total += got) > max_bytes) st = err("The download has the wrong size.");
    else if (got && (!WriteFile(f, buf.data(), got, &put, nullptr) || put != got)) st = last_err("Write " + dst.string());
    if (!st || !got) break;
  }
  CloseHandle(f);
  return st;
}

// Updates come as the setup program (lightbulb-studio-setup.exe), which also brings the
// Virtual CinemaDNG helper. Installed with it, the setup runs silently once Studio has closed
// and starts the new version. A copy started from anywhere else gets the setup's normal window.
namespace {
fs::path g_setup;
bool installed_by_setup() {
  std::error_code ec;
  return fs::exists(exe_path().parent_path() / "uninstall.exe", ec);
}
}  // namespace

fs::path update_file() { return data_dir() / "lightbulb-studio-setup.exe"; }

Status install_update(const fs::path& file, const std::string&) {
  g_setup = file;
  return {};
}

void prepare_restart() {}
void restart_if_prepared() {
  if (g_setup.empty()) return;
  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  std::wstring cl = L"\"" + g_setup.wstring() + L"\"";
  if (installed_by_setup()) cl += L" /S /RUN";  // waits until this program has exited
  if (CreateProcessW(g_setup.c_str(), cl.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
}
void clean_old_update() {
  std::error_code ec;
  fs::remove(old_exe(), ec);  // left by the single-file updates of 2.4 and older
  fs::remove(update_file(), ec);
}

std::string default_python() { return "py"; }
void try_mount_unmounted_cards(const std::string&, bool) {}
int stale_card_driver(const std::string&, double) { return 0; }

}  // namespace lb::platform

// Android. Files live in the app's own folder; the SD card is reached through
// MainActivity (Storage Access Framework) and the camera through UsbManager.
#include <jni.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <span>

#include "core/card_io.h"
#include "core/log.h"
#include "platform/platform.h"
#include "platform/platform_android.h"
#include "platform/usb/usb.h"

namespace lb::platform {

namespace {

JavaVM* g_vm = nullptr;
jclass g_cls = nullptr;
std::mutex g_pick_mu;
std::function<void(std::string)> g_pick;

// Attaches the calling thread for as long as it lives.
JNIEnv* env() {
  if (!g_vm) return nullptr;
  JNIEnv* e = nullptr;
  if (g_vm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) == JNI_OK) return e;
  if (g_vm->AttachCurrentThread(&e, nullptr) != JNI_OK) return nullptr;
  struct Detach { ~Detach() { g_vm->DetachCurrentThread(); } };
  thread_local Detach d;
  return e;
}

struct Frame {  // frees local references, also on long-lived threads
  JNIEnv* e;
  explicit Frame(JNIEnv* env) : e(env) { e->PushLocalFrame(32); }
  ~Frame() {
    if (e->ExceptionCheck()) e->ExceptionClear();
    e->PopLocalFrame(nullptr);
  }
};

std::string str(JNIEnv* e, jobject o) {
  if (!o) return {};
  auto s = static_cast<jstring>(o);
  const char* c = e->GetStringUTFChars(s, nullptr);
  std::string r = c ? c : "";
  if (c) e->ReleaseStringUTFChars(s, c);
  return r;
}

jmethodID method(JNIEnv* e, const char* name, const char* sig) { return e->GetStaticMethodID(g_cls, name, sig); }

std::string hex_text(const std::string& s) {
  static const char* d = "0123456789abcdef";
  std::string o;
  for (unsigned char c : s) { o += d[c >> 4]; o += d[c & 15]; }
  return o;
}
std::string unhex_text(const std::string& s) {
  auto v = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
  std::string o;
  for (size_t i = 0; i + 1 < s.size(); i += 2) o += char(v(s[i]) << 4 | v(s[i + 1]));
  return o;
}

// "/downloads/<sub>/<name>": a write-only place in the phone's Download folder (MediaStore).
constexpr const char* kDownloads = "/downloads/";
bool is_downloads(const std::string& p) { return p.rfind(kDownloads, 0) == 0; }

Status downloads_write(const std::string& p, std::span<const unsigned char> b) {
  std::string rest = p.substr(std::strlen(kDownloads));
  auto slash = rest.rfind('/');
  std::string sub = slash == std::string::npos ? "Lightbulb" : rest.substr(0, slash);
  std::string name = slash == std::string::npos ? rest : rest.substr(slash + 1);
  JNIEnv* e = env();
  if (!e) return err("not ready");
  int fd = -1;
  {
    Frame f(e);
    fd = e->CallStaticIntMethod(g_cls, method(e, "downloadsOpenFd", "(Ljava/lang/String;Ljava/lang/String;)I"),
                                e->NewStringUTF(sub.c_str()), e->NewStringUTF(name.c_str()));
    if (e->ExceptionCheck()) fd = -1;
  }
  if (fd < 0) return err("Android did not let Lightbulb save " + name + " in Downloads");
  size_t done = 0;
  while (done < b.size()) {
    ssize_t n = ::write(fd, b.data() + done, b.size() - done);
    if (n <= 0) break;
    done += size_t(n);
  }
  bool ok = done == b.size() && ::fsync(fd) == 0;
  ::close(fd);
  return ok ? Status{} : Status(err("Writing " + name + " to Downloads failed"));
}

class SafBackend final : public CardBackend {
  // "/saf/<hex of the tree uri>/DATA/X" -> tree uri + "DATA/X"
  static std::pair<std::string, std::string> split(const std::string& p) {
    auto end = p.find('/', 5);
    return {unhex_text(p.substr(5, end == std::string::npos ? end : end - 5)), end == std::string::npos ? "" : p.substr(end + 1)};
  }
  template <typename... A>
  static std::string call_string(const char* name, const char* sig, const std::string& p, A... extra) {
    JNIEnv* e = env();
    if (!e) return "not ready";
    Frame f(e);
    auto [tree, rel] = split(p);
    auto r = e->CallStaticObjectMethod(g_cls, method(e, name, sig), e->NewStringUTF(tree.c_str()), e->NewStringUTF(rel.c_str()), extra...);
    if (e->ExceptionCheck()) return "system error";
    return str(e, r);
  }
  static Status status(const std::string& s) { return s.empty() ? Status{} : Status(err(s)); }

 public:
  Entry stat(const std::string& p) override {
    Entry x;
    x.name = p.substr(p.rfind('/') + 1);
    if (is_downloads(p)) return x;  // write-only
    JNIEnv* e = env();
    if (!e) return x;
    Frame f(e);
    auto [tree, rel] = split(p);
    auto a = static_cast<jlongArray>(e->CallStaticObjectMethod(g_cls, method(e, "cardStat", "(Ljava/lang/String;Ljava/lang/String;)[J"),
                                                             e->NewStringUTF(tree.c_str()), e->NewStringUTF(rel.c_str())));
    if (e->ExceptionCheck() || !a) return x;
    jlong v[3]{};
    e->GetLongArrayRegion(a, 0, 3, v);
    x.exists = v[0] != 0;
    x.dir = v[0] == 2;
    x.size = uint64_t(v[1]);
    x.mtime_ms = v[2];
    return x;
  }
  Result<std::vector<unsigned char>> read(const std::string& p, size_t max) override {
    if (is_downloads(p)) return err("Downloads are write-only here");
    JNIEnv* e = env();
    if (!e) return err("not ready");
    Frame f(e);
    auto [tree, rel] = split(p);
    auto a = static_cast<jbyteArray>(e->CallStaticObjectMethod(g_cls, method(e, "cardRead", "(Ljava/lang/String;Ljava/lang/String;J)[B"),
                                                             e->NewStringUTF(tree.c_str()), e->NewStringUTF(rel.c_str()), jlong(max)));
    if (e->ExceptionCheck() || !a) return err("Cannot read " + rel + " from the card");
    std::vector<unsigned char> out(size_t(e->GetArrayLength(a)));
    e->GetByteArrayRegion(a, 0, jsize(out.size()), reinterpret_cast<jbyte*>(out.data()));
    return out;
  }
  Status write(const std::string& p, std::span<const unsigned char> b) override {
    if (is_downloads(p)) return downloads_write(p, b);
    JNIEnv* e = env();
    if (!e) return err("not ready");
    Frame f(e);
    auto [tree, rel] = split(p);
    jbyteArray a = e->NewByteArray(jsize(b.size()));
    if (!a) return err("out of memory");
    e->SetByteArrayRegion(a, 0, jsize(b.size()), reinterpret_cast<const jbyte*>(b.data()));
    auto r = e->CallStaticObjectMethod(g_cls, method(e, "cardWrite", "(Ljava/lang/String;Ljava/lang/String;[B)Ljava/lang/String;"),
                                       e->NewStringUTF(tree.c_str()), e->NewStringUTF(rel.c_str()), a);
    if (e->ExceptionCheck()) return err("system error while writing " + rel);
    std::string s = str(e, r);
    return s.empty() ? Status{} : Status(err("Cannot write " + rel + ": " + s));
  }
  Status remove(const std::string& p) override {
    if (is_downloads(p)) return err("not supported in Downloads");
    return status(call_string("cardRemove", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", p));
  }
  Status rename(const std::string& p, const std::string& n) override {
    if (is_downloads(p)) return err("not supported in Downloads");
    JNIEnv* e = env();
    if (!e) return err("not ready");
    Frame f(e);
    return status(call_string("cardRename", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", p, e->NewStringUTF(n.c_str())));
  }
  std::vector<Entry> list(const std::string& p) override {
    std::vector<Entry> out;
    if (is_downloads(p)) return out;
    JNIEnv* e = env();
    if (!e) return out;
    Frame f(e);
    auto [tree, rel] = split(p);
    auto a = static_cast<jobjectArray>(e->CallStaticObjectMethod(g_cls, method(e, "cardList", "(Ljava/lang/String;Ljava/lang/String;)[Ljava/lang/String;"),
                                                               e->NewStringUTF(tree.c_str()), e->NewStringUTF(rel.c_str())));
    if (e->ExceptionCheck() || !a) return out;
    for (jsize i = 0; i < e->GetArrayLength(a); ++i) {
      jobject o = e->GetObjectArrayElement(a, i);
      std::string s = str(e, o);
      e->DeleteLocalRef(o);
      size_t t3 = s.rfind('\t'), t2 = s.rfind('\t', t3 - 1), t1 = s.rfind('\t', t2 - 1);
      Entry x;
      x.name = s.substr(0, t1);
      x.exists = true;
      x.dir = s[t1 + 1] == '2';
      x.size = std::strtoull(s.c_str() + t2 + 1, nullptr, 10);
      x.mtime_ms = std::strtoll(s.c_str() + t3 + 1, nullptr, 10);
      out.push_back(x);
    }
    return out;
  }
  bool space(const std::string& p, uint64_t* fr, uint64_t* total) override {
    if (is_downloads(p)) return false;
    JNIEnv* e = env();
    if (!e) return false;
    Frame f(e);
    auto a = static_cast<jlongArray>(e->CallStaticObjectMethod(g_cls, method(e, "cardSpace", "(Ljava/lang/String;)[J"),
                                                             e->NewStringUTF(split(p).first.c_str())));
    if (e->ExceptionCheck() || !a) return false;
    jlong v[2]{};
    e->GetLongArrayRegion(a, 0, 2, v);
    *fr = uint64_t(v[0]);
    *total = uint64_t(v[1]);
    return v[1] > 0;
  }
  std::string label(const std::string& p) override {
    JNIEnv* e = env();
    if (!e) return "SD card";
    Frame f(e);
    auto r = e->CallStaticObjectMethod(g_cls, method(e, "cardLabel", "(Ljava/lang/String;)Ljava/lang/String;"),
                                       e->NewStringUTF(split(p).first.c_str()));
    if (e->ExceptionCheck()) return "SD card";
    return str(e, r);
  }
  int open_read_fd(const std::string& p) override {
    if (is_downloads(p)) return -1;
    JNIEnv* e = env();
    if (!e) return -1;
    Frame f(e);
    auto [tree, rel] = split(p);
    jint fd = e->CallStaticIntMethod(g_cls, method(e, "cardOpenFd", "(Ljava/lang/String;Ljava/lang/String;)I"),
                                     e->NewStringUTF(tree.c_str()), e->NewStringUTF(rel.c_str()));
    if (e->ExceptionCheck()) return -1;
    return fd;
  }
};
SafBackend g_saf;

void call_void(const char* name) {
  if (JNIEnv* e = env()) {
    Frame f(e);
    e->CallStaticVoidMethod(g_cls, method(e, name, "()V"));
  }
}

fs::path app_dir() {
  const char* p = std::getenv("LB_ANDROID_DATA_DIR");  // set in main()
  return p ? fs::path(p) : fs::path("/data/local/tmp/lightbulb-studio");
}

}  // namespace

std::vector<Volume> list_candidate_volumes() {
  std::vector<Volume> out;
  JNIEnv* e = env();
  if (!e) return out;
  Frame f(e);
  auto a = static_cast<jobjectArray>(e->CallStaticObjectMethod(g_cls, method(e, "volumes", "()[Ljava/lang/String;")));
  if (e->ExceptionCheck() || !a) return out;
  for (jsize i = 0; i < e->GetArrayLength(a); ++i) {
    jobject o = e->GetObjectArrayElement(a, i);
    std::string s = str(e, o);
    e->DeleteLocalRef(o);
    // path \t label \t read-only \t folder-only
    std::vector<std::string> f;
    for (size_t a = 0;;) {
      size_t b = s.find('\t', a);
      f.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
      if (b == std::string::npos) break;
      a = b + 1;
    }
    if (f.size() < 3) continue;
    Volume v;
    v.mount = f[0];
    v.label = f[1];
    v.removable = true;
    v.read_only = f[2] == "1";
    v.folder_only = f.size() > 3 && f[3] == "1";
    out.push_back(v);
  }
  return out;
}
bool android_needs_card_permission() {
  JNIEnv* e = env();
  if (!e) return false;
  Frame f(e);
  jint r = e->CallStaticIntMethod(g_cls, method(e, "allFiles", "()I"));
  return !e->ExceptionCheck() && r == 2;
}
void android_ask_card_permission() { call_void("askAllFiles"); }
std::string android_unreadable_volume() {
  JNIEnv* e = env();
  if (!e) return {};
  Frame f(e);
  auto r = e->CallStaticObjectMethod(g_cls, method(e, "unreadableVolume", "()Ljava/lang/String;"));
  if (e->ExceptionCheck()) return {};
  return str(e, r);
}
std::string android_last_download() {
  JNIEnv* e = env();
  if (!e) return {};
  Frame f(e);
  auto r = e->CallStaticObjectMethod(g_cls, method(e, "lastDownload", "()Ljava/lang/String;"));
  if (e->ExceptionCheck()) return {};
  return str(e, r);
}
int android_open_content_fd(const std::string& uri) {
  JNIEnv* e = env();
  if (!e) return -1;
  Frame f(e);
  jint fd = e->CallStaticIntMethod(g_cls, method(e, "openContentFd", "(Ljava/lang/String;)I"),
                                   e->NewStringUTF(uri.c_str()));
  return e->ExceptionCheck() ? -1 : fd;
}
Status eject_volume(const Volume&) { call_void("openStorageSettings"); return {}; }
bool can_eject() { return false; }
fs::path config_dir() { return app_dir(); }
fs::path data_dir() { return app_dir(); }
fs::path executable_dir() { return app_dir(); }
void reveal_in_file_manager(const fs::path&) {}
std::string default_python() { return ""; }

Status http_download(const std::string& url, const fs::path& dst, uint64_t max_bytes) {
  JNIEnv* e = env();
  if (!e) return err("not ready");
  Frame f(e);
  auto r = e->CallStaticObjectMethod(g_cls, method(e, "download", "(Ljava/lang/String;Ljava/lang/String;J)Ljava/lang/String;"),
                                     e->NewStringUTF(url.c_str()), e->NewStringUTF(dst.c_str()), jlong(max_bytes));
  if (e->ExceptionCheck()) return err("No connection to GitHub.");
  std::string s = str(e, r);
  return s.empty() ? Status{} : Status(err(s));
}
fs::path update_file() { return app_dir() / "update.apk"; }
Status install_update(const fs::path& file, const std::string&) {
  JNIEnv* e = env();
  if (!e) return err("not ready");
  Frame f(e);
  auto r = e->CallStaticObjectMethod(g_cls, method(e, "installApk", "(Ljava/lang/String;)Ljava/lang/String;"), e->NewStringUTF(file.c_str()));
  if (e->ExceptionCheck()) return err("Android could not start the installation.");
  std::string s = str(e, r);
  return s.empty() ? Status{} : Status(err(s));
}
void prepare_restart() {}  // Android closes and updates the app itself
void restart_if_prepared() {}
void clean_old_update() {
  std::error_code ec;
  fs::remove(update_file(), ec);
}

void android_pick_card(std::function<void(std::string)> done) {
  {
    std::lock_guard lk(g_pick_mu);
    g_pick = std::move(done);
  }
  call_void("pickCard");
}

int android_usb_open() {
  JNIEnv* e = env();
  if (!e) return -1;
  Frame f(e);
  jint fd = e->CallStaticIntMethod(g_cls, method(e, "usbOpen", "()I"));
  return e->ExceptionCheck() ? -3 : fd;
}
void android_usb_close() { call_void("usbClose"); }
void android_usb_ask_again() { call_void("usbAskAgain"); }

void try_mount_unmounted_cards(const std::string&, bool) {}
int stale_card_driver(const std::string&, double) { return 0; }

}  // namespace lb::platform

extern "C" JNIEXPORT void JNICALL Java_org_s5iiunlock_lightbulb_MainActivity_nativeInit(JNIEnv* e, jclass cls) {
  e->GetJavaVM(&lb::platform::g_vm);
  lb::platform::g_cls = static_cast<jclass>(e->NewGlobalRef(cls));
  lb::set_card_backend(&lb::platform::g_saf);
}

extern "C" JNIEXPORT void JNICALL Java_org_s5iiunlock_lightbulb_MainActivity_nativeCardPicked(JNIEnv* e, jclass, jstring uri) {
  std::function<void(std::string)> fn;
  {
    std::lock_guard lk(lb::platform::g_pick_mu);
    fn = std::move(lb::platform::g_pick);
    lb::platform::g_pick = nullptr;
  }
  if (fn) fn("/saf/" + lb::platform::hex_text(lb::platform::str(e, uri)));
}

extern "C" JNIEXPORT void JNICALL Java_org_s5iiunlock_lightbulb_MainActivity_nativeLog(JNIEnv* e, jclass, jint level, jstring msg) {
  std::string s = lb::platform::str(e, msg);
  if (s.empty()) return;
  if (level >= 2) lb::log_error(s);
  else if (level == 1) lb::log_warn(s);
  else lb::log_info(s);
}

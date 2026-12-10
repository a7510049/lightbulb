// The whole UI. Owns the job runner; all slow work happens in jobs and comes back
// through JobContext::post(), so everything in this class is touched only on the
// UI thread, except `Worker`, which is touched only on the job thread.
#pragma once

#include <chrono>
#include <map>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/bulbcfg.h"
#include "core/camera.h"
#include "core/jobs.h"
#include "core/log.h"
#include "core/raw_dng.h"
#include "core/raw_prefetch.h"
#include "core/sd_card.h"
#include "core/settings.h"
#include "core/test_harness.h"
#include "core/updates.h"
#include "imgui.h"
#include "nlohmann/json.hpp"

struct SDL_Window;
struct SDL_AudioStream;

namespace lb::ui {

enum Tab { TabSd = 0, TabStart = 1, TabPatches = 2, TabRaw = 3, TabDiag = 4, TabDev = 5 };

struct AppOptions {
  bool force_demo = false;   // --demo: demo mode, settings are not saved
  int initial_tab = TabSd;
  bool demo_boot = false;    // --demo-boot: boot the demo camera at start (screenshots)
  int patch_page = 0;        // --experimental: open that page (screenshots)
  bool demo_patches = false; // --demo-patches: preselect a few patches (screenshots)
  bool open_settings = false; // --settings: open the settings dialog (screenshots)
  bool demo_deploy = false;  // --demo-deploy: run the SD install once the card is found (screenshots)
  bool show_activity = false; // --activity: open the activity log panel (screenshots)
  bool raw_fullscreen = false; // --raw-fullscreen: open the first clip in the fullscreen player, window unchanged (screenshots)
  float raw_zoom = 0.f;        // --raw-zoom F: fullscreen zoom (1 = fit), with --raw-fullscreen (screenshots)
  int raw_panel = -1;          // --raw-panel N: RAW tab section below the player, 0 Grade .. 3 Details (screenshots)
};

struct RawAudioPcm {
  std::filesystem::path path;
  uint32_t sample_rate = 48000;
  uint16_t channels = 2;
  std::vector<int16_t> samples;  // interleaved S16 LE
  // Audio recorded into the clip is read from the card as it plays instead of held in memory:
  // fill(first_frame, n, out) writes n interleaved frames.
  std::function<void(size_t, size_t, int16_t*)> fill;
  size_t fill_frames = 0;
  size_t total_samples() const { return fill ? fill_frames * channels : samples.size(); }
  bool empty() const { return total_samples() == 0; }
  bool in_clip() const { return static_cast<bool>(fill); }
  double duration_sec() const {
    if (sample_rate == 0 || channels == 0) return 0.0;
    return static_cast<double>(total_samples()) / (static_cast<double>(sample_rate) * channels);
  }
};

class App {
 public:
  App(SDL_Window* window, AppOptions opt);
  ~App();
  void frame();
  bool idle() const;       // no job running or waiting
  bool take_relayout() { bool r = relayout_; relayout_ = false; return r; }  // a dialog changed height
  bool animating() const;  // a spinner or progress bar is on screen
  bool request_quit();     // true: close now; false: the app asks the user first
  bool wants_quit() { return quit_now_ || (std::exchange(close_clicked_, false) && request_quit()); }
  bool go_back();          // phone back key; false: nothing to go back to

 private:
  using Clock = std::chrono::steady_clock;

  // ---- worker-only state
  struct Worker {
    std::unique_ptr<Camera> cam;
  };
  std::shared_ptr<Worker> worker_ = std::make_shared<Worker>();

  // File dialogs answer on another thread, maybe after the app is gone.
  struct DialogLink { std::mutex mu; App* app; };
  std::shared_ptr<DialogLink> dialog_link_ = std::make_shared<DialogLink>();

  // ---- UI state
  SDL_Window* window_;
  AppOptions opt_;
  Settings settings_;
  SettingsWriter settings_writer_;
  int tab_ = TabSd;

  // SD
  std::vector<SdCard> cards_;
  std::map<std::string, BulbConfig> card_cfg_;
  std::map<std::string, SdBenchReport> card_sdbench_;
  std::map<std::string, std::vector<RawClipInfo>> card_raw_clips_;
  std::optional<RawExportReport> last_raw_export_;
  std::string raw_batch_note_;       // outcome of the last batch export
  std::set<std::string> raw_export_sel_;  // clip paths ticked for batch export (empty = all)

  // RAW Video tab (player, inspector, synced WAV audio, CinemaDNG export)
  std::optional<RawClipDetail> raw_clip_;
  std::string raw_clip_error_;
  bool raw_loading_ = false;
  std::string raw_loading_name_;
  uint64_t raw_load_gen_ = 0;
  int raw_frame_idx_ = 0;
  int raw_decoded_idx_ = -1;
  RawPreviewImage raw_preview_;
  unsigned raw_gl_tex_ = 0;
  uint32_t raw_gl_w_ = 0, raw_gl_h_ = 0;
  bool raw_playing_ = false;
  int raw_play_fps_mode_ = 0;  // 0=Measured, 1=24p preview
  int raw_play_start_frame_ = 0;
  uint64_t raw_play_start_ticks_ = 0;  // the play head follows the recorded frame times
  Clock::time_point raw_play_start_wall_{};
  Clock::time_point raw_last_step_{};
  float raw_exposure_ev_ = 0.0f;
  int raw_wb_preset_ = 0;      // 0=Daylight, 1=Tungsten, 2=Auto
  int raw_view_mode_ = 0;      // 0=LUT (Rec.709), 1=V-Log
  bool raw_look_dirty_ = false;
  std::string raw_last_seen_newest_;  // auto-select newly recorded clip on card rescan
  bool raw_export_audio_ = true;      // write <STEM>.wav next to the DNGs
  bool raw_export_fill_gaps_ = true;  // repeat the last frame over dropped frames
  int raw_export_dng_bits_ = 12;      // 16, 12, 10 (LJ92) or 8
  bool raw_export_dng_lj92_ = true;   // Lossless JPEG (LJ92, Blackmagic CinemaDNG)
  bool raw_deband_ = true;            // smooth LOG7/LOG6 steps (preview and export)
  bool raw_iso_other_ = false;        // the Export panel's "Other" ISO field is open
  int vdng_format_idx_ = 0;           // 0=12-bit packed (instant), 1=12-bit LJ92, 2=16-bit, 3=8-bit LOG
  std::filesystem::path vdng_mount_dir_;
  std::string vdng_status_;
  bool vdng_mounted_ = false;
  int64_t vdng_proc_handle_ = -1;     // pid on POSIX, HANDLE cast on Windows
  bool winfsp_busy_ = false;
  std::filesystem::path raw_dir_clips_for_;    // folder of a clip opened from outside the card
  std::vector<std::filesystem::path> raw_dir_clips_;  // its .BIN files, newest first          // Windows: downloading the WinFsp installer
  int raw_export_fps_idx_ = 0; // 0=Auto, 1=23.976, 2=24, 3=25, 4=29.97, 5=30
  int raw_trim_in_ = 0;
  int raw_trim_out_ = 0;       // inclusive in UI (0..N-1)
  std::vector<float> raw_dt_plot_;
  std::vector<float> raw_hist_plot_;
  bool raw_fullscreen_ = false;
  bool show_other_drives_ = false;
  std::filesystem::path raw_attached_wav_;
  std::optional<RawAudioPcm> raw_audio_;
  SDL_AudioStream* raw_audio_stream_ = nullptr;
  uint32_t raw_audio_stream_rate_ = 0;
  uint16_t raw_audio_stream_ch_ = 0;
  size_t raw_audio_cursor_ = 0;
  bool raw_audio_muted_ = false;
  float raw_audio_volume_ = 1.0f;

  LocalBuild build_;
  std::string sel_card_;  // mount path
  bool cards_scanned_ = false;
  bool scanning_ = false;
  bool user_scan_ = false;  // a scan the user asked for (Rescan) is running; background scans don't count
  Clock::time_point last_scan_{};
  std::optional<DeployReport> last_deploy_;
  std::string ejected_label_;
  std::string ejected_device_;

  // Camera
  bool cam_checked_ = false, cam_connected_ = false, polling_ = false;
  int poll_fail_streak_ = 0;
  std::string cam_error_;
  CameraStatus cam_{};
  Clock::time_point last_poll_{};

  struct ToolView {  // tab: where the result shows
    std::string title; std::string text; bool ok = true; int tab = TabStart;
    std::chrono::system_clock::time_point at = std::chrono::system_clock::now();
  };
  std::optional<ToolView> tool_out_;

  // Patches
  std::map<std::string, int> sel_;
  ModeSet sel_modes_;     // picked recording modes
  int patch_page_ = 0;    // 0 tested, 1 experimental
  int patch_target_ = 0;  // 0 camera, 1 SD card
  char patch_filter_[64] = {};
  bool changed_only_ = false;
  bool top_action_visible_ = true;  // the big Apply/Save button is on screen
  std::optional<ApplyReport> preview_;
  int preview_modes_ = 0;
  bool open_preview_ = false;

  // Diagnostics
  int diag_tab_ = 0;
  std::vector<LogEntry> activity_;  // copy of the activity log, refreshed when it changes
  std::vector<std::string> activity_times_;
  uint64_t activity_ver_ = 0;
  // "Copied" feedback after a copy button or a click on a log line.
  Clock::time_point copied_at_{};
  std::string copied_what_;
  void copy_text(const std::string& text, const std::string& what);
  // One line under a running job: elapsed time, and a note when a step takes long.
  std::string busy_timing(const JobRunner::View& v, bool long_form) const;
  std::string ram_log_;
  LogsReport ram_diag_{};
  bool ram_log_loaded_ = false, ram_log_tried_ = false;
  std::vector<LogFile> sd_logs_;
  std::string sd_logs_card_;  // card the list is for
  std::string sd_log_name_, sd_log_text_;
  std::string isp_raw_;
  std::string isp_parsed_from_;  // isp_json_ was parsed from this text
  nlohmann::json isp_json_;
  std::optional<std::filesystem::path> last_bundle_;

  // Asks before something that is hard to take back
  struct Confirm { std::string title, text, button; std::function<void()> action, cancel = {}; };
  std::optional<Confirm> confirm_;

  // Developer Test Harness tab
  bool test_plan_loaded_ = false;
  TestPlan test_plan_;
  std::vector<std::string> test_plan_errors_;
  std::optional<TestSession> test_session_;
  std::vector<std::filesystem::path> dev_saved_sessions_;
  std::filesystem::path dev_last_report_;
  int dev_kind_filter_ = 0;
  int dev_group_filter_ = 0;
  bool dev_full_decode_ = true;
  bool dev_cond_open_ = false;
  bool dev_steps_open_ = true;
  char dev_card_buf_[128] = {}, dev_fs_buf_[32] = {}, dev_temp_buf_[32] = {}, dev_notes_buf_[256] = {};
  char dev_case_notes_buf_[512] = {}, dev_fail_buf_[256] = {};

  // Updates (GitHub releases)
  enum class AppUpdate { None, Available, Installing, Ready };
  AppUpdate app_update_ = AppUpdate::None;
  Releases releases_;
  std::string os_version_;      // downloaded Lightbulb OS
  bool os_busy_ = false, checking_updates_ = false, update_hidden_ = false;
  bool updates_checked_ = false;
  std::string update_error_;
  Clock::time_point last_update_check_{};
  void check_updates();
  void fetch_os();
  void use_downloaded_os();
  void update_app();
  void draw_update_bar();
  void draw_update_settings();

  // Chrome
  bool quit_asked_ = false, quit_now_ = false, close_clicked_ = false, back_pressed_ = false;
  bool relayout_ = false, settings_combo_open_ = false;
  float footer_row_h_ = 0, footer_row_bottom_ = 0;  // measured footer (status row), see frame()
  bool show_settings_ = false, show_activity_ = false;
  float col_x_ = 0, col_w_ = 0;  // the centered content column, screen space
  float settings_form_h_ = 0;
  bool narrow_ = false;          // column < 640 px: stack side-by-side layouts
  bool bottom_nav_ = false;      // phone layout: app bar with the page title on top, tab icons at the bottom
  float nav_h_ = 0;              // height of the bottom navigation (0 without it)
  float nav_reserve_ = 0;        // what the footer leaves free for it
  bool settings_dev_open_ = false, card_cfg_open_ = false;
  int raw_panel_ = 0;            // RAW tab below the player: 0 Grade, 1 Clips, 2 Export, 3 Details
  int tools_tab_ = TabDiag;      // phone bar: the Tools page shown last (Diagnostics or Stability testing)
  float content_scroll_y_ = -1;  // for the touch scroll indicator
  Clock::time_point content_scrolled_at_{};
  // Fullscreen player: overlay auto-hide, zoom and pan, and the window state to restore.
  Clock::time_point raw_fs_touched_{};
  float raw_fs_zoom_ = 1.f;
  ImVec2 raw_fs_pan_{0, 0};
  bool raw_fs_full_ = false;  // fullscreen is zoomed in: decode paused frames at full resolution
  bool raw_fs_window_ = false;
  bool raw_sidecar_open_ = false;
  bool compact_ = false;         // column < 470 px: phone-sized, single column everything
  int last_scrolled_tab_ = -1;   // tracks active tab to scroll horizontal tab bar into view
  uint64_t dismissed_outcome_ = 0;
  Clock::time_point outcome_seen_{};
  uint64_t outcome_seen_seq_ = 0;
  std::string live_check_key_;   // folder + python the check below is for
  std::string live_check_error_;
  Clock::time_point live_check_at_{};
  char repo_buf_[1024] = {}, bulb_buf_[1024] = {}, python_buf_[256] = {};

  // ---- frame parts
  void draw_header();
  void draw_app_bar();      // phone layout header
  void draw_bottom_nav();   // phone layout tabs
  // One source for the status shown in the header and the footer.
  struct StatusLine { std::string text; ImU32 color; bool busy; };
  StatusLine camera_status() const;
  void draw_demo_banner();
  void draw_footer();
  std::string footer_quick_action();
  bool outcome_showing(const std::optional<JobOutcome>& oc) const;
  bool footer_has_news();
  void draw_settings();
  void draw_activity();
  void tab_sd();
  void tab_start();
  void tab_patches();
  void tab_raw();
  void tab_diagnostics();
  void tab_dev();
  void ensure_test_session();
  void dev_run_camera_op(const std::string& title,
                         std::function<Status(Camera&, TestSession&)> fn);
  void open_raw_clip(const std::filesystem::path& clip_path);
  void pick_raw_clip();
  void vdng_mount(const std::filesystem::path& source_dir, const std::filesystem::path& mount_dir);
  void vdng_unmount();
  std::filesystem::path vdng_binary() const;
#ifdef _WIN32
  void install_winfsp();
#endif
  void release_raw_texture();
  void raw_set_playing(bool playing);
  void raw_load_audio_async(const std::filesystem::path& wav_path, double expected_vid_sec);
  void raw_sync_audio_feed();
  double raw_clip_time_sec(int idx) const;
  double raw_frame_period_sec() const;
  void raw_stop_audio();
  void release_raw_audio();
  void draw_raw_fullscreen();
  void draw_tool_out();
  void draw_busy_card();
  void draw_confirm();
  void open_settings();
  void set_demo_mode(bool on);
  void commit_settings_fields();
  void go_to_tab(int t);
  void draw_preview_popup();
  void eject_button(float w);
  void draw_card_row(const SdCard& c);

  // ---- actions (each submits a job)
  void scan_cards(bool quiet);
  void deploy();
  // to: a fixed output folder (e.g. /downloads/Lightbulb on Android); empty asks for one.
  void export_raw_clip(const RawClipInfo& clip, const RawExportOptions& opt = {}, std::string to = {});
  // Exports every clip whole, each into <stem>_CinemaDNG in one folder; clips already exported
  // there (a manifest.json, written last) are skipped, so it can be run again after shooting more.
  void export_raw_batch(std::vector<RawClipInfo> clips, const RawExportOptions& opt, std::string to = {});
  // Export options from the Export panel; whole_clip ignores the trim range.
  RawExportOptions raw_export_options(bool whole_clip) const;
  void save_bulb_to_downloads();  // Android: the card cannot be opened, the user copies it over
  void draw_save_to_downloads();
  std::string bulb_download_note_;
  void eject();
  void rebuild();
  void poll_camera();
  void reset_camera();
  void boot(bool dry);
  void unload_rec();
  void rig(RigAction a);
  void apply_patches(bool dry);
  void restore_stock();
  void save_patches_to_sd();
  void load_patches_from_sd();
  void read_ram_log();
  void load_sd_logs();
  void open_sd_log(const LogFile& f);
  void isp_audit();
  void export_bundle();
  void add_folder_dialog();
  void show_dialog(bool folder, std::function<void(App&, std::string)> fn);
  void pick_build();
  void save_bundle_copy();
  void folder_picked(std::function<void(App&, std::string)> fn);  // asks for a folder

  // ---- helpers
  void save_settings();
  void prepare_demo_assets();
  std::filesystem::path bulb_path() const;
  const SdCard* selected_card() const;
  Selections pending_changes() const;
  int pending_modes() const;   // recording modes to switch on or off
  bool modes_to_write() const;
  bool busy() const { return jobs_.view().user_work; }
  std::filesystem::path helper_script() const;

  // Declared last so it is destroyed first: the worker thread is joined before
  // any other member goes away.
  JobRunner jobs_;
  JobRunner net_;     // downloads, so they never hold up the camera or the card
  JobRunner raw_io_;  // async RAW clip & WAV loader, so UI never freezes on USB SD I/O
  std::unique_ptr<RawFramePrefetch> raw_prefetch_;  // decodes frames ahead on worker threads
};

// Shared compact 2-column SD speed & 64M endurance panel (used by SD and RAW tabs).
void draw_compact_sd_panel(const SdBenchReport& sb, float sc, bool narrow, const char* card_id = "raw_sd_compact");

}  // namespace lb::ui

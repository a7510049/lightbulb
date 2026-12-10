#ifndef LANTERN_INTERNAL_H
#define LANTERN_INTERNAL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "lantern_mem.h"
#include "lantern_svc.h"
#include "lantern_mod.h"
#include "lantern_patch.h"

/* ---------- Assembly / low-level hardware helpers (runtime/crt0.S) ---------- */
#ifndef LANTERN_HOST_TEST
typedef uint64_t lantern_jmp_buf[14];
extern int      lantern_setjmp(lantern_jmp_buf env);
extern void     lantern_longjmp(lantern_jmp_buf env, int val);
extern uint64_t lantern_cntvct(void);
extern void     lantern_dc_ivac_range(uintptr_t addr, size_t len);
extern void     lantern_dc_cvac_range(uintptr_t addr, size_t len);
extern void     lantern_flush_code_smp(uintptr_t addr, size_t len);
extern uint32_t lantern_mmio_read32(uintptr_t addr);
extern void     lantern_mmio_write32(uintptr_t addr, uint32_t val);
#else
#include <setjmp.h>
typedef jmp_buf lantern_jmp_buf;
#define lantern_setjmp(env)      setjmp(env)
#define lantern_longjmp(env, v)  longjmp((env), (v))
uint64_t lantern_cntvct(void);
uint32_t lantern_mmio_read32(uintptr_t addr);
void     lantern_mmio_write32(uintptr_t addr, uint32_t val);
#endif

/* ---------- Dual-allocator & libc hooks (runtime/lantern_libc.c) ---------- */
void     lantern_libc_init(uintptr_t kheap_base, size_t kheap_size,
                           uintptr_t doom_arena_base, size_t doom_arena_size,
                           uintptr_t log_base, size_t log_size);
void    *lantern_kalloc(size_t size);
void     lantern_kfree(void *ptr);
uint32_t lantern_kheap_used(void);
void     lantern_doom_arena_reset(void);
uint32_t lantern_doom_arena_peak(void);
uint32_t lantern_log_length(void);
const char *lantern_log_text(void);   /* the kernel log so far (lantern_log_length bytes) */
uint64_t lantern_log_total(void);     /* bytes logged since boot; RAM keeps only the newest */
/* Copies log text starting at byte `from` (counted since boot). *skipped = bytes
 * that already left RAM. Returns the bytes copied (0 = nothing new). */
size_t   lantern_log_copy_since(uint64_t from, char *dst, size_t cap, uint64_t *skipped);
void     kern_log_open_sd(void);          /* start \DATA\LBLOGn.TXT for this session */
void     kern_log_flush_sd(bool force);   /* append new log text (rate-limited unless force) */
void     lantern_set_exit_jmp(lantern_jmp_buf *env);
int      lantern_last_exit_code(void);
void     lantern_log_printf(const char *fmt, ...);

void     lantern_doom_sections_capture_init(void);
void     lantern_doom_sections_reset(void);

extern uint8_t *g_lantern_wad_base;
extern size_t   g_lantern_wad_size;
void     lantern_wad_window_reclaim(void);

/* ---------- Kernel Display Owner (kernel/kern_disp.c) ---------- */
void     kern_disp_init(uint8_t *backbuf);
uint8_t *kern_disp_acquire(uint32_t *out_w, uint32_t *out_h);
void     kern_disp_commit(void);
void     kern_disp_release(void);
void     kern_disp_clear(uint8_t color);
void     kern_disp_clear_port2_transparent(void);
void     kern_disp_invalidate(void);
void     kern_disp_own_prime(void);
/* Display commit probe and the own-GR0 experiment (kernel/kern_disp_own.c) */
bool     kern_disp_own_map(uint64_t addr, uint64_t *out);
bool     kern_disp_own_requested(void);
bool     kern_disp_own_effective(void);
void     kern_disp_own_refresh(void);
uint8_t *kern_disp_own_buffer(void);
int      kern_disp_own_probe(lantern_disp_probe_t *out);
int      kern_disp_own_set(bool on);
void     kern_disp_own_shutdown(void);
void     kern_disp_own_log(void);
void     kern_disp_fill_rect(int x, int y, int w, int h, uint8_t color);
void     kern_disp_draw_rect(int x, int y, int w, int h, uint8_t color);
void     kern_disp_draw_text(int x, int y, const char *s, uint8_t fg, uint8_t bg, int scale);
void     kern_disp_draw_text_ex(int x, int y, const char *s, uint8_t fg, uint8_t bg, int sx, int sy);
void     kern_disp_anti_clear_tick(void);
void     kern_disp_anti_clear_rec_hud(void);
void     kern_disp_anti_clear_rec_idle(void);
bool     kern_disp_is_full_mode(void);
void     kern_disp_set_game_owner(bool active);
void     kern_disp_set_force_full(bool full);
bool     kern_disp_is_game_owner(void);
const uint8_t *kern_disp_get_backbuf(void);
uint32_t kern_disp_last_commit_us(void);
uint32_t kern_disp_commit_count(void);
uint32_t kern_disp_full_commit_count(void);

/* ---------- Kernel Input Manager (kernel/kern_input.c) ---------- */
void     kern_input_init(uint64_t param0);
void     kern_input_shutdown(bool is_bg_task);
void     kern_input_poll_hw(void);
void     kern_input_inject(lantern_btn_t btn, bool pressed);
int      kern_input_pop(lantern_input_ev_t *ev_out);
uint32_t kern_input_held_mask(void);
void     kern_input_flush(void);
bool     kern_input_home_chord_triggered(void);
void     kern_input_clear_home_chord(void);
bool     kern_input_toggle_triggered(void);
void     kern_input_clear_toggle(void);
bool     kern_input_is_hooked(void);
void     kern_input_set_chord_mode(uint8_t mode);
void     kern_input_set_toggle_mode(uint8_t mode);
void     kern_input_set_suppress(bool suppress);
bool     kern_input_get_suppress(void);
void     kern_input_install_btn_boot_hook(void);
bool     kern_input_btn_boot_hook_armed(void);
/* Raw k19 button banks (0 = keys, 1 = dials/switches, 2 = joystick/AF-ON) and the REC button. */
void     kern_input_raw_banks(uint32_t out[3]);
int      kern_input_set_rec_button(uint8_t bank, uint32_t mask);
void     kern_input_get_rec_button(uint8_t *bank, uint32_t *mask);
void     kern_input_learn_rec_start(void);
int      kern_input_learn_rec_state(uint8_t *bank, uint32_t *mask); /* 0 off, 1 waiting, 2 found */
void     kern_input_learn_rec_stop(void);
uint32_t kern_input_census(lantern_input_census_t *out, uint32_t cap);
#ifdef LANTERN_HOST_TEST
void     kern_input_host_banks(uint32_t b0, uint32_t b1, uint32_t b2);
#endif

/* ---------- OSAL Broker (kernel/kern_broker.c) ---------- */
void     kern_broker_init(bool bg_mode, bool audio_allowed);
void     kern_broker_osal_poll_once(void);
void     kern_broker_osal_enforce_gr1_fast(void);
void     kern_broker_set_audio_allowed(bool allowed);
void     kern_broker_set_speaker_vol(uint8_t vol);
int      kern_broker_disp_hide_gr1(void);
int      kern_broker_disp_restore_gr1(void);
void     kern_broker_disp_keep_gr1_hidden(void);
bool     kern_broker_is_gr1_hidden(void);
int      kern_broker_file_read(const char *path, void *dst, size_t max_bytes, size_t *out_bytes);
int      kern_broker_file_read_prog(const char *path, void *dst, size_t max_bytes, size_t *out_bytes,
                                    lantern_progress_cb_t cb, void *ctx);
int      kern_broker_file_write(const char *path, const void *src, size_t bytes,
                                char *actual_path_out, size_t actual_path_cap);
int      kern_broker_file_open(const char *path, uint32_t mode,
                               char *actual_path_out, size_t actual_path_cap);
int      kern_broker_file_write_fd(int fd, const void *src, size_t bytes, size_t *out_written);
int      kern_broker_file_write_fd_chunk(int fd, const void *src, size_t bytes,
                                         uint32_t dfs_chunk_bytes, size_t *out_written);
int      kern_broker_file_write_fd_async_start(int fd, const void *src, size_t bytes,
                                               uint32_t dfs_chunk_bytes);
bool     kern_broker_file_write_fd_async_busy(void);
int      kern_broker_file_write_fd_async_wait(size_t *out_written);
int      kern_broker_file_seek(int fd, uint64_t offset);
int      kern_broker_file_sync(int fd);
int      kern_broker_file_close(int fd);
int      kern_broker_file_append(const char *path, const void *src, size_t bytes);
int      kern_broker_file_has_size(const char *path, uint64_t min_bytes, bool *exists_ok);
void     kern_broker_file_close_all(void);
int      kern_broker_crus_read(uint32_t reg, uint32_t *val_out);
typedef void (*lantern_audrec_cb_t)(const int16_t *pcm_s16, uint32_t frames, uint32_t sample_rate);

int      kern_broker_audio_start(lantern_audio_mix_cb_t cb);
void     kern_broker_audio_stop(void);
bool     kern_broker_audio_is_active(void);
uint32_t kern_broker_audio_cb_hits(void);
int      kern_broker_audrec_start(lantern_audrec_cb_t cb);
void     kern_broker_audrec_stop(void);
bool     kern_broker_audrec_is_active(void);
uint32_t kern_broker_audrec_cb_hits(void);
void     kern_broker_set_inject_export_fail(bool enable);
bool     kern_broker_get_inject_export_fail(void);

/* ---------- Kernel Instruments, Dataset Store & Jobs (kernel/kern_instruments.c) ---------- */
void     kern_inst_init(void *dataset_mem, size_t dataset_bytes,
                        void *export_mem, size_t export_bytes,
                        void *frame_pool, size_t frame_pool_bytes);
const lantern_reg_desc_t *kern_inst_reg_table(size_t *out_count);
void     kern_inst_set_inject_missing(uint32_t reg_idx);
int      kern_inst_capture_regsnap(const char *label, uint32_t *out_job_id, uint32_t *out_snap_id);
int      kern_inst_capture_regdiff(uint32_t base_id, uint32_t follow_id, lantern_regdiff_t *out_diff);
void     kern_inst_timing_sample(lantern_timing_sample_t *out);
int      kern_inst_frame_probe(lantern_frame_probe_t *out);
int      kern_inst_raw_probe_export(lantern_raw_probe_summary_t *out);
int      kern_inst_sd_bench(uint32_t total_mib, lantern_sd_bench_result_t *out);
int      kern_inst_linux_dump(lantern_linux_dump_result_t *out, lantern_progress_cb_t cb, void *ctx);
typedef struct { const char *name; uint64_t va; uint32_t len; } lantern_memsnap_region_t;
int      kern_inst_memsnap(uint32_t iso_label, lantern_memsnap_result_t *out, lantern_progress_cb_t cb, void *ctx);
uint32_t kern_inst_camera_iso(void);   /* the camera's ISO from RTOS state, 0 = not readable */
#ifdef LANTERN_HOST_TEST
/* regions NULL: the camera's table again. hole_page_va: one page that reads as unmapped. */
void     kern_inst_memsnap_set_test(const lantern_memsnap_region_t *regions, size_t count,
                                    const uint8_t *img, uint64_t img_va, size_t img_len, uint64_t hole_page_va);
void     kern_inst_linux_dump_set_test_image(const uint8_t *base, size_t len);
#endif
int      kern_inst_sd_bench_prog(uint32_t total_mib, lantern_sd_bench_result_t *out,
                                 lantern_sd_bench_cb_t cb, void *cb_ctx);
int      kern_inst_raw_tap_1frame(lantern_raw_tap_result_t *out);
void     kern_raw_rec_init(void *frame_pool, size_t frame_pool_bytes,
                           void *export_mem, size_t export_bytes);
int      kern_raw_fmt_probe(lantern_raw_fmt_result_t *out);
int      kern_raw_record(const lantern_raw_rec_cfg_t *cfg, lantern_raw_rec_result_t *out,
                         lantern_raw_rec_cb_t cb, void *cb_ctx);
int      kern_raw_audio_in_probe(char *detail_out, size_t detail_cap);
void     kern_raw_keepalive_tick(void);
bool     kern_os_is_visible(void);
const uint8_t *kern_inst_frame_pool_ptr(size_t *out_bytes);
size_t   kern_inst_format_regs_csv(char *buf, size_t cap, uint32_t snap_a, uint32_t snap_b);
/* A3/A4: Async job generation & late-completion isolation */
uint32_t kern_inst_submit_async_job(lantern_job_kind_t kind, bool is_capture,
                                    uint32_t owner_view_gen, void *view_cb_buf,
                                    uint32_t *out_gen_id);
bool     kern_inst_complete_async_job(uint32_t job_id, uint32_t gen_id,
                                      uint32_t current_view_gen, int32_t rc,
                                      lantern_result_vocab_t vocab, const char *detail);
/* B1: Canonical experiment engine & byte-identical manifest serializer */
size_t   kern_recipe_format_canonical_manifest(char *buf, size_t cap,
                                               const char *run_id, const char *recipe_name,
                                               const char *mode_tag, const char *control_run_id,
                                               uint32_t snap_a, uint32_t snap_b,
                                               const lantern_regdiff_t *diff,
                                               lantern_export_state_t export_state,
                                               lantern_result_vocab_t result_vocab);
int      kern_recipe_run_text(const char *recipe_text, char *summary_out, size_t summary_cap);
int      kern_recipe_run_sd(const char *path, char *summary_out, size_t summary_cap);
uint32_t kern_recipe_run_count(void);
/* App-region scan instrument (kernel/kern_scan.c) */
int      kern_scan_run(uint64_t start, uint64_t len, const char *out_path,
                       char *detail, size_t detail_cap);
/* P0: Full resumable RTOS code/data dump instrument (kernel/kern_scan.c) */
typedef struct {
    const char *name;
    uint64_t    start;
    uint32_t    len;
} lantern_dump_range_t;

typedef struct {
    uint32_t active;
    uint32_t chunks;
    uint64_t bytes;
    uint64_t total;
    uint32_t errors;
    uint32_t eta_ms;
} lantern_dump_progress_t;

void     kern_dump_get_progress(lantern_dump_progress_t *out);
void     kern_dump_request_stop(void);
void     kern_dump_clear_stop(void);
int      kern_dump_run_ranges(const lantern_dump_range_t *ranges, size_t range_count,
                              const char *manifest_path, const char *state_path,
                              uint32_t chunk_size, uint32_t stop_after_chunks,
                              char *detail, size_t detail_cap);
int      kern_dump_run(const char *manifest_path, char *detail, size_t detail_cap);
int      kern_dump_run_limited(const char *manifest_path, uint32_t stop_after_chunks,
                               char *detail, size_t detail_cap);
void     kern_status_refresh(void);
bool     kern_poll_dump_stop_cmd(void);

/* A1/A2/A9: ABI validation, view generation, degraded runtime & idle budget */
int      kern_validate_module_contract(const lantern_module_t *m, uint32_t runtime_caps,
                                       char *err_buf, size_t err_cap);
int      kern_launch_module_adhoc(const lantern_module_t *m, uint32_t runtime_caps);
uint32_t kern_view_generation(void);
bool     kern_runtime_is_degraded(void);
void     kern_runtime_clear_degraded(void);
void     kern_home_record_budget(uint32_t dt_ms, bool is_idle);
uint32_t kern_home_active_ms(void);
uint32_t kern_home_idle_ms(void);
uint32_t kern_inst_dataset_count(void);
const lantern_regsnap_t *kern_inst_dataset_get(uint32_t index);
const lantern_regsnap_t *kern_inst_dataset_find_by_id(uint32_t snap_id);
int      kern_inst_export_diff(uint32_t base_id, uint32_t follow_id, uint32_t *out_job_id,
                               char *out_path, size_t out_path_cap);
uint32_t kern_inst_job_count(void);
bool     kern_inst_job_get(uint32_t index, lantern_job_t *out);
bool     kern_inst_job_find(uint32_t job_id, lantern_job_t *out);
bool     kern_inst_has_active_capture_job(void);
uint32_t kern_inst_active_job_count(void);
void     kern_inst_cancel_pending_jobs(void);
void     kern_inst_set_sim_active_capture(bool active);

/* ---------- Kernel Main / Settings / Lifecycle (kernel/kern_main.c) ---------- */
uint32_t kern_time_ms(void);
void     kern_sleep_ms(uint32_t ms);
void     kern_get_health(lantern_health_t *out);
const lantern_settings_t *kern_get_settings(void);
const lantern_theme_t    *kern_get_theme(void);
int      kern_apply_settings(const lantern_settings_t *next);
void     kern_get_isp_status(lantern_isp_status_t *out);
void     kern_isp_restore_all_stock(void);
void     kern_isp_patches_tick(void);
uint8_t  kern_active_patch_count(void);
int      kern_settings_save_sd(void);
int      kern_settings_load_sd(void);
bool     kern_os_is_visible(void);
void     kern_os_set_visible(bool visible);
const char *kern_toggle_hotkey_label(uint8_t mode);
const char *kern_toggle_hotkey_short_label(uint8_t mode);
const char *kern_tdnr_preset_label(uint8_t preset);
uint32_t kern_module_count(void);
const lantern_module_t *kern_module_get(uint32_t idx);
mod_status_t kern_module_status(uint32_t idx);
const char  *kern_module_summary(uint32_t idx);
const char  *kern_module_last_error(uint32_t idx);
int      kern_launch_module(uint32_t idx);
int      kern_stop_active_module(void);
void     kern_request_shutdown(void);
bool     kern_shutdown_requested(void);
bool     kern_step_once(void);
uint32_t kern_get_doom_launches(void);
uint32_t kern_get_wb_exports(void);
void     kern_inc_wb_exports(void);

/* ---------- Home Shell UI (shell/home_ui.c) ---------- */
void     home_ui_init(void);
void     home_ui_set_banner(const char *msg, uint8_t color);
void     home_ui_tick(void);
void     home_ui_render(void);
bool     home_ui_is_idle(void);

static inline bool os_is_zh(void) { return kern_get_settings()->ui_lang != 0U; }
static inline const char *os_tr(const char *en, const char *zh) { return os_is_zh() ? zh : en; }

/* ---------- Host-Test HAL ---------- */
#ifdef LANTERN_HOST_TEST
uint16_t kern_patches_host_read_tdnr0(void);
uint32_t kern_patches_host_read_code32(uintptr_t addr);
uint32_t kern_patches_host_read_dram32(uintptr_t addr);
void     kern_patches_host_write_dram32(uintptr_t addr, uint32_t val);
lantern_cmd_page_t    *kern_host_cmd_page(void);
lantern_status_page_t *kern_host_status_page(void);
void     host_hal_init(const char *sd_root_dir);
void     host_hal_set_mmio(uint64_t addr, uint32_t val);
void     host_hal_set_crus(uint32_t reg, uint32_t val, int rc);
void     host_hal_advance_ms(uint32_t ms);
void     host_hal_tick_audio(uint32_t frames);
uint32_t host_hal_audio_peak(void);
uint32_t host_hal_audio_frames(void);
int      host_hal_file_read(const char *path, void *dst, size_t max_bytes, size_t *out_bytes);
int      host_hal_file_write(const char *path, const void *src, size_t bytes,
                             char *actual_path_out, size_t actual_path_cap);
int      host_hal_file_open(const char *path, uint32_t mode,
                            char *actual_path_out, size_t actual_path_cap);
int      host_hal_file_write_fd(int fd, const void *src, size_t bytes, size_t *out_written);
int      host_hal_file_seek(int fd, uint64_t offset);
int      host_hal_file_sync(int fd);
int      host_hal_file_close(int fd);
int      host_hal_file_has_size(const char *path, uint64_t min_bytes, bool *exists_ok);
void     host_hal_file_close_all(void);
void     host_hal_file_reset_stats(void);
uint32_t host_hal_file_open_count(void);
uint32_t host_hal_file_close_count(void);
uint32_t host_hal_file_sync_count(void);
int      host_hal_crus_read(uint32_t reg, uint32_t *val_out);
#endif

#endif /* LANTERN_INTERNAL_H */

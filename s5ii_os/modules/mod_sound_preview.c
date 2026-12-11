/* A read-only speaker preview using the existing Lightbulb module services. */
#include <string.h>
#include "lantern_mod.h"

#define WAV_PATH "\\DATA\\SHUTTER.WAV"
#define PREVIEW_RATE 48000U
#define MAX_PCM_BYTES (2U * PREVIEW_RATE)
#define MAX_FILE_BYTES (MAX_PCM_BYTES + 2048U)
#define DRAIN_MS 120U  /* More than one full broker audio ring at 48 kHz. */
#define TIMEOUT_MS 2000U

static const lantern_svc_table_t *g_svc;
static mod_status_t g_status;
static _Alignas(64) uint8_t g_wav[MAX_FILE_BYTES];
static const uint8_t *g_pcm;
static uint32_t g_frames;
static uint32_t g_cursor;  /* Written by the audio callback, observed by the UI. */
static uint32_t g_started_at;
static uint32_t g_drain_at;
static bool g_playing;
static bool g_draining;

static const char *label(const char *en, const char *zh)
{
    return g_svc && g_svc->get_settings()->ui_lang ? zh : en;
}

static uint32_t read_le(const uint8_t *p, unsigned bytes)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < bytes; ++i)
        value |= (uint32_t)p[i] << (8U * i);
    return value;
}

static bool parse_wave(size_t len)
{
    if (len < 12 || len >= sizeof(g_wav) || memcmp(g_wav, "RIFF", 4) ||
        read_le(g_wav + 4, 4) != len - 8 || memcmp(g_wav + 8, "WAVE", 4))
        return false;

    bool format = false;
    const uint8_t *pcm = NULL;
    uint32_t frames = 0;
    size_t off = 12;
    while (len - off >= 8) {
        const uint8_t *chunk = g_wav + off;
        uint32_t size = read_le(chunk + 4, 4);
        off += 8;
        if (size > len - off || (size == len - off && (size & 1U)))
            return false;

        const uint8_t *body = g_wav + off;
        if (memcmp(chunk, "fmt ", 4) == 0) {
            if (format || size < 16 || read_le(body, 2) != 1 ||
                read_le(body + 2, 2) != 1 || read_le(body + 4, 4) != PREVIEW_RATE ||
                read_le(body + 8, 4) != 2U * PREVIEW_RATE ||
                read_le(body + 12, 2) != 2 || read_le(body + 14, 2) != 16)
                return false;
            format = true;
        } else if (memcmp(chunk, "data", 4) == 0) {
            if (pcm || !size || size > MAX_PCM_BYTES || (size & 1U))
                return false;
            pcm = body;
            frames = size / 2U;
        }
        off += size + (size & 1U);
    }
    if (off != len || !format || !pcm) return false;

    g_pcm = pcm;
    g_frames = frames;
    __atomic_store_n(&g_cursor, 0U, __ATOMIC_RELEASE);
    return true;
}

static void mix(int16_t *dst, uint32_t frames, uint32_t rate)
{
    uint32_t cursor = __atomic_load_n(&g_cursor, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < frames; ++i) {
        int16_t sample = 0;
        if (rate == PREVIEW_RATE && cursor < g_frames) {
            uint32_t bits = read_le(g_pcm + 2U * cursor++, 2);
            sample = (int16_t)((int32_t)(bits ^ 0x8000U) - 0x8000);
        }
        *dst++ = sample;
        *dst++ = sample;
    }
    __atomic_store_n(&g_cursor, cursor, __ATOMIC_RELEASE);
}

static void render(const char *message)
{
    const lantern_theme_t *theme = g_svc->get_theme();
    g_svc->disp_clear(theme->bg);
    g_svc->disp_draw_text_ex(18, 18, label("SOUND PREVIEW", "音效試播"), theme->fg, LCOL_TRANSP, 2, 2);
    g_svc->disp_draw_text_ex(20, 90, "DATA/SHUTTER.WAV", theme->fg, LCOL_TRANSP, 2, 2);
    g_svc->disp_draw_text_ex(20, 130, "48 kHz / PCM 16-bit / Mono / <= 1 s", theme->fg_dim, LCOL_TRANSP, 2, 2);
    g_svc->disp_draw_text_ex(20, 204, message, theme->accent, LCOL_TRANSP, 2, 2);
    g_svc->disp_draw_text_ex(20, 448, label("SET: Play   Q: Home", "SET：試播  Q：首頁"),
                             theme->fg_dim, LCOL_TRANSP, 2, 2);
    g_svc->disp_commit();
}

static void play(void)
{
    if (!g_svc->get_settings()->audio_enabled) {
        render(label("Enable Doom Sound in Settings", "請在設定開啟 Doom 音效"));
        return;
    }
    if (g_svc->audio_is_active()) {
        render(label("Speaker busy", "喇叭使用中"));
        return;
    }

    size_t bytes = 0;
    if (g_svc->file_read(WAV_PATH, g_wav, sizeof(g_wav), &bytes) != 0) {
        render(label("Cannot read SHUTTER.WAV", "無法讀取 SHUTTER.WAV"));
        return;
    }
    if (!parse_wave(bytes)) {
        render(label("Unsupported WAV file", "不支援的 WAV 格式"));
        return;
    }
    if (g_svc->audio_start(mix) != 0) {
        render(label("Speaker unavailable", "喇叭無法使用"));
        return;
    }
    g_playing = true;
    g_draining = false;
    g_started_at = g_svc->time_ms();
    render(label("Playing", "試播中"));
}

static void stop_audio(void)
{
    if (g_playing) {
        g_svc->audio_stop();
        g_playing = false;
    }
}

static int preview_start(const lantern_svc_table_t *svc)
{
    g_svc = svc;
    g_status = MOD_RUNNING;
    render(label("Ready", "就緒"));
    return 0;
}

static bool preview_tick(void)
{
    lantern_input_ev_t event;
    while (g_svc->input_poll(&event)) {
        if (!event.pressed) continue;
        if (event.btn == LBTN_Q) {
            stop_audio();
            g_status = MOD_IDLE;
            return false;
        }
        if (event.btn == LBTN_SET && !g_playing) play();
    }

    if (g_playing) {
        uint32_t now = g_svc->time_ms();
        if (!g_draining && __atomic_load_n(&g_cursor, __ATOMIC_ACQUIRE) == g_frames) {
            g_draining = true;
            g_drain_at = now;
        }
        if (g_draining && now - g_drain_at >= DRAIN_MS) {
            stop_audio();
            render(label("Done", "試播完成"));
        } else if (now - g_started_at >= TIMEOUT_MS) {
            stop_audio();
            render(label("Playback timed out", "試播逾時"));
        }
    }
    return true;
}

static int preview_request_stop(void)
{
    stop_audio();
    g_status = MOD_IDLE;
    return 0;
}

static mod_status_t preview_status(void) { return g_status; }
static const char *preview_summary(void) { return label("Play an SD-card WAV", "試播 SD 卡 WAV"); }

static void preview_release(void)
{
    preview_request_stop();
    if (g_svc) g_svc->disp_release();
    g_svc = NULL;
}

const lantern_module_t g_mod_sound_preview = {
    .id = 7,
    .name = "Sound Preview",
    .category = LANTERN_MOD_CAT_RESEARCH,
    .min_abi_major = 0,
    .min_abi_minor = 2,
    .svc_mask = LANTERN_SVC_DISP | LANTERN_SVC_INPUT | LANTERN_SVC_AUDIO | LANTERN_SVC_FILE_READ,
    .start = preview_start,
    .tick = preview_tick,
    .request_stop = preview_request_stop,
    .get_status = preview_status,
    .get_summary = preview_summary,
    .release = preview_release,
};

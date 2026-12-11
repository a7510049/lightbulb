#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "lantern_mod.h"

static lantern_settings_t settings = { .audio_enabled = 1 };
static const lantern_theme_t theme;
static const uint8_t wav[] = {
    'R','I','F','F', 40,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x80,0xbb,0,0, 0,0x77,1,0, 2,0, 16,0,
    'd','a','t','a', 4,0,0,0, 0,0x80, 0xff,0x7f,
};
static uint8_t file[sizeof(wav)];
static size_t file_size = sizeof(file);
static int reads, starts, stops, released, start_rc, read_rc;
static uint32_t now;
static lantern_btn_t button;
static bool event_pending, active;
static lantern_audio_mix_cb_t callback;

static const lantern_settings_t *get_settings(void) { return &settings; }
static const lantern_theme_t *get_theme(void) { return &theme; }
static uint32_t time_ms(void) { return now; }
static void clear(uint8_t color) { (void)color; }
static void draw(int x, int y, const char *s, uint8_t fg, uint8_t bg, int sx, int sy)
{
    (void)x; (void)y; (void)s; (void)fg; (void)bg; (void)sx; (void)sy;
}
static void commit(void) {}
static void release(void) { ++released; }

static int poll(lantern_input_ev_t *ev)
{
    if (!event_pending) return 0;
    *ev = (lantern_input_ev_t){ .btn = button, .pressed = 1 };
    event_pending = false;
    return 1;
}

static int read_file(const char *path, void *dst, size_t cap, size_t *len)
{
    assert(strcmp(path, "\\DATA\\SHUTTER.WAV") == 0 && cap > sizeof(file));
    ++reads;
    if (read_rc) return read_rc;
    memcpy(dst, file, file_size);
    *len = file_size;
    return 0;
}

static int start_audio(lantern_audio_mix_cb_t cb)
{
    assert(!active);
    ++starts;
    if (start_rc) return start_rc;
    active = true;
    callback = cb;
    return 0;
}

static void stop_audio(void)
{
    assert(active);
    active = false;
    callback = NULL;
    ++stops;
}

static bool is_active(void) { return active; }

static bool press(lantern_btn_t btn)
{
    button = btn;
    event_pending = true;
    return g_mod_sound_preview.tick();
}

int main(void)
{
    const lantern_svc_table_t svc = {
        .time_ms = time_ms, .get_settings = get_settings, .get_theme = get_theme,
        .disp_clear = clear, .disp_draw_text_ex = draw, .disp_commit = commit, .disp_release = release,
        .input_poll = poll, .file_read = read_file,
        .audio_start = start_audio, .audio_stop = stop_audio, .audio_is_active = is_active,
    };

    memcpy(file, wav, sizeof(file));
    assert(g_mod_sound_preview.start(&svc) == 0);
    assert(press(LBTN_SHUTTER) && !reads && !starts);

    settings.audio_enabled = 0;
    assert(press(LBTN_SET) && !reads && !starts);
    settings.audio_enabled = 1;
    active = true;
    assert(press(LBTN_SET) && !reads && !starts);
    active = false;

    read_rc = -1;
    assert(press(LBTN_SET) && reads == 1 && starts == 0);
    read_rc = 0;
    file_size--;
    assert(press(LBTN_SET) && reads == 2 && starts == 0);
    file_size++;
    file[22] = 2;
    assert(press(LBTN_SET) && reads == 3 && starts == 0);
    file[22] = 1;

    start_rc = -2;
    assert(press(LBTN_SET) && starts == 1 && !active && stops == 0);
    start_rc = 0;
    assert(press(LBTN_SET) && starts == 2 && active);
    assert(press(LBTN_SET) && starts == 2);

    int16_t output[6];
    callback(output, 3, 48000);
    assert(output[0] == -32768 && output[1] == -32768);
    assert(output[2] == 32767 && output[3] == 32767);
    assert(output[4] == 0 && output[5] == 0);
    assert(g_mod_sound_preview.tick() && active);
    now += 119;
    assert(g_mod_sound_preview.tick() && active);
    now++;
    assert(g_mod_sound_preview.tick() && !active && stops == 1);

    assert(press(LBTN_SET) && active);
    now += 2000;
    assert(g_mod_sound_preview.tick() && !active && stops == 2);
    assert(press(LBTN_SET) && active);
    assert(!press(LBTN_Q) && !active && stops == 3);
    assert(g_mod_sound_preview.get_status() == MOD_IDLE);
    g_mod_sound_preview.release();
    assert(released == 1 && stops == 3);
    puts("Sound Preview: WAV validation, playback, drain, timeout and cleanup passed");
    return 0;
}

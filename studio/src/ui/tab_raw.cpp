// Dedicated RAW tab: cinema monitor player with fullscreen & keyboard shortcuts,
// compact clip library, DaVinci Resolve CinemaDNG 1.4 export, scientific telemetry,
// and compact 64 MiB SD endurance readiness panel.
#include "ui/i18n.h"
#include "ui/app.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#if !defined(__ANDROID__) && !defined(_WIN32)
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include "core/card_io.h"
#include "core/sha256.h"
#include "core/log.h"
#include "platform/platform.h"
#include "imgui.h"
#include "ui/theme.h"
#include "ui/widgets.h"

namespace lb::ui {

namespace fs = std::filesystem;

namespace {

// Minimal GL texture uploader via SDL_GL_GetProcAddress (Desktop GL & GLES3 safe).
constexpr unsigned kGlTexture2D    = 0x0DE1;
constexpr unsigned kGlRgba         = 0x1908;
constexpr unsigned kGlUnsignedByte = 0x1401;
constexpr unsigned kGlLinear       = 0x2601;
constexpr unsigned kGlClampToEdge  = 0x812F;
constexpr unsigned kGlTexMinFilter = 0x2801;
constexpr unsigned kGlTexMagFilter = 0x2800;
constexpr unsigned kGlTexWrapS     = 0x2802;
constexpr unsigned kGlTexWrapT     = 0x2803;
constexpr unsigned kGlUnpackAlign  = 0x0CF5;

struct GlTexApi {
  using GenTexFn     = void (*)(int, unsigned*);
  using DelTexFn     = void (*)(int, const unsigned*);
  using BindTexFn    = void (*)(unsigned, unsigned);
  using TexParamFn   = void (*)(unsigned, unsigned, int);
  using PixelStoreFn = void (*)(unsigned, int);
  using TexImg2DFn   = void (*)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*);
  using TexSub2DFn   = void (*)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*);

  GenTexFn gen_tex = nullptr;
  DelTexFn del_tex = nullptr;
  BindTexFn bind_tex = nullptr;
  TexParamFn tex_param = nullptr;
  PixelStoreFn pixel_store = nullptr;
  TexImg2DFn tex_img2d = nullptr;
  TexSub2DFn tex_sub2d = nullptr;

  bool ready() const {
    return gen_tex && del_tex && bind_tex && tex_param && pixel_store && tex_img2d && tex_sub2d;
  }
};

const GlTexApi& gl_api() {
  static GlTexApi api = [] {
    GlTexApi a;
    a.gen_tex     = reinterpret_cast<GlTexApi::GenTexFn>(SDL_GL_GetProcAddress("glGenTextures"));
    a.del_tex     = reinterpret_cast<GlTexApi::DelTexFn>(SDL_GL_GetProcAddress("glDeleteTextures"));
    a.bind_tex    = reinterpret_cast<GlTexApi::BindTexFn>(SDL_GL_GetProcAddress("glBindTexture"));
    a.tex_param   = reinterpret_cast<GlTexApi::TexParamFn>(SDL_GL_GetProcAddress("glTexParameteri"));
    a.pixel_store = reinterpret_cast<GlTexApi::PixelStoreFn>(SDL_GL_GetProcAddress("glPixelStorei"));
    a.tex_img2d   = reinterpret_cast<GlTexApi::TexImg2DFn>(SDL_GL_GetProcAddress("glTexImage2D"));
    a.tex_sub2d   = reinterpret_cast<GlTexApi::TexSub2DFn>(SDL_GL_GetProcAddress("glTexSubImage2D"));
    return a;
  }();
  return api;
}

constexpr unsigned kGlNearest = 0x2600;

// Magnified texels: sharp squares (pixel peeping) or smooth. Object state, so the last call
// before rendering wins for every draw of the texture in that frame.
void set_texture_sharp(unsigned tex, bool sharp) {
  const auto& gl = gl_api();
  if (!gl.ready() || tex == 0) return;
  gl.bind_tex(kGlTexture2D, tex);
  gl.tex_param(kGlTexture2D, kGlTexMagFilter, static_cast<int>(sharp ? kGlNearest : kGlLinear));
}

void upload_rgba_texture(unsigned& tex, uint32_t& tex_w, uint32_t& tex_h, const RawPreviewImage& img) {
  const auto& gl = gl_api();
  if (!gl.ready() || img.width == 0 || img.height == 0 || img.rgba.empty()) return;
  if (tex == 0) {
    gl.gen_tex(1, &tex);
    gl.bind_tex(kGlTexture2D, tex);
    gl.tex_param(kGlTexture2D, kGlTexMinFilter, static_cast<int>(kGlLinear));
    gl.tex_param(kGlTexture2D, kGlTexMagFilter, static_cast<int>(kGlLinear));
    gl.tex_param(kGlTexture2D, kGlTexWrapS, static_cast<int>(kGlClampToEdge));
    gl.tex_param(kGlTexture2D, kGlTexWrapT, static_cast<int>(kGlClampToEdge));
  } else {
    gl.bind_tex(kGlTexture2D, tex);
  }
  gl.pixel_store(kGlUnpackAlign, 1);
  if (tex_w != img.width || tex_h != img.height) {
    gl.tex_img2d(kGlTexture2D, 0, static_cast<int>(kGlRgba),
                 static_cast<int>(img.width), static_cast<int>(img.height),
                 0, kGlRgba, kGlUnsignedByte, img.rgba.data());
    tex_w = img.width;
    tex_h = img.height;
  } else {
    gl.tex_sub2d(kGlTexture2D, 0, 0, 0,
                 static_cast<int>(img.width), static_cast<int>(img.height),
                 kGlRgba, kGlUnsignedByte, img.rgba.data());
  }
  gl.bind_tex(kGlTexture2D, 0);
}

std::pair<int32_t, int32_t> export_fps_preset(int idx) {
  switch (idx) {
    case 1: return {24000, 1001};
    case 2: return {24, 1};
    case 3: return {25, 1};
    case 4: return {30000, 1001};
    case 5: return {30, 1};
    default: return {0, 1};
  }
}

void draw_hairline() {
  auto* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  float w = ImGui::GetContentRegionAvail().x;
  dl->AddLine(p, {p.x + w, p.y}, col::Line, 1.0f);
  ImGui::Dummy({0, 5});
}

// Right-aligned text inside a table cell (fixes left-aligned numeric columns).
void right_aligned_mono(const char* text, ImU32 color = col::Text) {
  ImGui::PushFont(fonts().mono, size::Small);
  float tw = ImGui::CalcTextSize(text).x;
  float avail = ImGui::GetContentRegionAvail().x;
  if (avail > tw + 2.0f) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - tw);
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::TextUnformatted(text);
  ImGui::PopStyleColor();
  ImGui::PopFont();
}

// Coherent UI-font segmented strip (crisp 6px radius, distinct subtle active fill — NOT solid CTA pill!).
struct StripCell {
  const char* label;
  float width;
  bool active;    // subtle elevated active state (for toggles like Real | 24p)
  bool emphasis;  // slightly brighter neutral button (for Play/Pause, NOT cream CTA!)
  const char* tip;
  Icon icon = Icon::None;  // drawn instead of the label
};

int draw_control_strip(const char* id, const StripCell* cells, int count, float h, float sc) {
  ImGui::PushID(id);
  float total_w = 0.0f;
  for (int i = 0; i < count; ++i) total_w += cells[i].width;
  ImVec2 p = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  float rad = 7 * sc;
  dl->AddRectFilled(p, {p.x + total_w, p.y + h}, IM_COL32(16, 16, 16, 255), rad);

  int clicked = -1;
  float x = p.x;
  ImGui::PushFont(fonts().body, size::Small);
  for (int i = 0; i < count; ++i) {
    float cw = cells[i].width;
    ImGui::SetCursorScreenPos({x, p.y});
    ImGui::PushID(i);
    bool hit = ImGui::InvisibleButton("##c", {cw, h});
    bool hov = ImGui::IsItemHovered();
    bool down = ImGui::IsItemActive();
    if (hov && cells[i].tip) Tooltip("%s", cells[i].tip);
    ImGui::PopID();

    if (cells[i].active) {
      dl->AddRectFilled({x + 2, p.y + 2}, {x + cw - 2, p.y + h - 2},
                        hov ? IM_COL32(58, 58, 58, 255) : IM_COL32(44, 44, 44, 255), 5 * sc);
      dl->AddRect({x + 2, p.y + 2}, {x + cw - 2, p.y + h - 2}, accent_alpha(120), 5 * sc, 0, 1.0f);
    } else if (cells[i].emphasis) {
      dl->AddRectFilled({x + 1, p.y + 1}, {x + cw - 1, p.y + h - 1},
                        down ? IM_COL32(66, 66, 66, 255) : (hov ? IM_COL32(50, 50, 50, 255) : IM_COL32(34, 34, 34, 255)), 5 * sc);
    } else if (down) {
      dl->AddRectFilled({x + 1, p.y + 1}, {x + cw - 1, p.y + h - 1}, IM_COL32(48, 48, 48, 255), 5 * sc);
    } else if (hov) {
      dl->AddRectFilled({x + 1, p.y + 1}, {x + cw - 1, p.y + h - 1}, col::ControlHi, 5 * sc);
    }
    if (i > 0) {
      dl->AddLine({x, p.y + 5 * sc}, {x, p.y + h - 5 * sc}, col::Line, 1.0f);
    }
    ImU32 fg = (cells[i].active || cells[i].emphasis || hov) ? col::Text : col::TextDim;
    if (cells[i].icon != Icon::None) {
      DrawIcon(dl, cells[i].icon, {x + cw * 0.5f, p.y + h * 0.5f}, std::min(h * 0.5f, 18 * sc), fg);
    } else {
      ImVec2 ts = ImGui::CalcTextSize(cells[i].label);
      dl->AddText({x + (cw - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f}, fg, cells[i].label);
    }
    if (hit) clicked = i;
    x += cw;
  }
  ImGui::PopFont();

  dl->AddRect(p, {p.x + total_w, p.y + h}, IM_COL32(46, 46, 46, 255), rad, 0, 1.0f);
  ImGui::SetCursorScreenPos(p);
  ImGui::Dummy({total_w, h});
  ImGui::PopID();
  return clicked;
}

// Custom cinema timeline scrubber: distinct top playhead caret vs bottom In/Out trim brackets
// (zero collision into a confusing cross at frame 0000!).
bool draw_timeline_scrubber(const char* id, int* frame, int max_frame, int trim_in, int trim_out, float sc) {
  float w = ImGui::GetContentRegionAvail().x;
  float h = TouchUi() ? 44 * sc : 28 * sc;
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton(id, {w, h});
  bool changed = false;
  float pad = 6 * sc;
  float track_w = std::max(1.0f, w - 2 * pad);
  if ((ImGui::IsItemActive() || ImGui::IsItemClicked()) && max_frame > 0) {
    float mx = ImGui::GetIO().MousePos.x;
    float t = std::clamp((mx - (p.x + pad)) / track_w, 0.0f, 1.0f);
    int nf = static_cast<int>(std::lround(t * static_cast<float>(max_frame)));
    if (nf != *frame) {
      *frame = nf;
      changed = true;
    }
  }
  auto* dl = ImGui::GetWindowDrawList();
  float track_y = p.y + h * 0.52f;
  float track_h = 4 * sc;
  float x0 = p.x + pad;
  float x1 = p.x + pad + track_w;

  // Base track
  dl->AddRectFilled({x0, track_y - track_h * 0.5f}, {x1, track_y + track_h * 0.5f}, IM_COL32(255, 255, 255, 40), 2 * sc);

  float denom = static_cast<float>(std::max(1, max_frame));
  float t_in  = std::clamp(static_cast<float>(trim_in) / denom, 0.0f, 1.0f);
  float t_out = std::clamp(static_cast<float>(trim_out) / denom, 0.0f, 1.0f);
  float t_cur = std::clamp(static_cast<float>(*frame) / denom, 0.0f, 1.0f);

  float xin  = x0 + t_in * track_w;
  float xout = x0 + t_out * track_w;
  float xcur = x0 + t_cur * track_w;

  // Active trim span on track
  dl->AddRectFilled({xin, track_y - track_h * 0.5f}, {xout, track_y + track_h * 0.5f}, accent_alpha(150), 2 * sc);

  // Subtle bottom bracket ticks for In / Out (only below track so they never cross the top playhead!)
  float by0 = track_y + track_h * 0.5f + 1 * sc;
  float by1 = p.y + h - 2 * sc;
  dl->AddLine({xin, by0}, {xin, by1}, col::TextDim, 1.5f * sc);
  dl->AddLine({xin, by1}, {xin + 4 * sc, by1}, col::TextDim, 1.5f * sc);
  dl->AddLine({xout, by0}, {xout, by1}, col::TextDim, 1.5f * sc);
  dl->AddLine({xout - 4 * sc, by1}, {xout, by1}, col::TextDim, 1.5f * sc);

  // Crisp top playhead caret + vertical needle (visually distinct from In/Out brackets!)
  float top_y = p.y + 2 * sc;
  dl->AddTriangleFilled({xcur - 4.5f * sc, top_y}, {xcur + 4.5f * sc, top_y}, {xcur, top_y + 6 * sc}, col::Text);
  dl->AddLine({xcur, top_y + 5 * sc}, {xcur, track_y + track_h * 0.5f + 2 * sc}, col::Text, 1.8f * sc);
  if (TouchUi()) dl->AddCircleFilled({xcur, track_y}, 7 * sc, col::Text);  // a knob a finger can find

  return changed;
}

// Monochrome log-scale luma histogram with proper top clearance for "Clip X.XX%".
void draw_luma_histogram(const std::vector<float>& hist, float clipped_pct, float w, float h, float sc) {
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::Dummy({w, h});
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, {p.x + w, p.y + h}, IM_COL32(10, 10, 10, 255), 4 * sc);
  dl->AddRect(p, {p.x + w, p.y + h}, col::Line, 4 * sc, 0, 1.0f);
  if (hist.empty()) return;

  float hdr_pad = 16 * sc;  // dedicated clearance so Clip% never crowds the top border!
  float max_v = 1.0f;
  for (float v : hist) max_v = std::max(max_v, std::log1p(v));

  float inner_w = w - 8 * sc;
  float inner_h = std::max(8 * sc, h - hdr_pad - 4 * sc);
  float base_y  = p.y + h - 3 * sc;
  float bw      = inner_w / static_cast<float>(hist.size());

  // Subtle vertical quartile gridlines
  for (int q = 1; q <= 3; ++q) {
    float gx = p.x + 4 * sc + inner_w * (static_cast<float>(q) * 0.25f);
    dl->AddLine({gx, p.y + hdr_pad}, {gx, base_y}, IM_COL32(34, 34, 34, 255), 1.0f);
  }
  for (size_t i = 0; i < hist.size(); ++i) {
    float norm = std::log1p(hist[i]) / max_v;
    float bh = norm * inner_h;
    if (bh < 0.8f) continue;
    float x0 = p.x + 4 * sc + static_cast<float>(i) * bw;
    float x1 = std::max(x0 + 1.0f, x0 + bw);
    ImU32 bar_c = (i >= hist.size() - 2 && clipped_pct > 0.5f) ? col::Warn : IM_COL32(205, 205, 205, 195);
    dl->AddRectFilled({x0, base_y - bh}, {x1, base_y}, bar_c);
  }

  ImGui::PushFont(fonts().mono, size::Small * 0.84f);
  dl->AddText({p.x + 6 * sc, p.y + 3 * sc}, col::TextDim, "Luma");
  char clip_lbl[32];
  std::snprintf(clip_lbl, sizeof clip_lbl, "Clip %.2f%%", clipped_pct);
  float tw = ImGui::CalcTextSize(clip_lbl).x;
  dl->AddText({p.x + w - tw - 6 * sc, p.y + 3 * sc}, clipped_pct > 1.0f ? col::Warn : col::TextDim, clip_lbl);
  ImGui::PopFont();
}

// Publication-style frame pacing figure with proper top clearance, WCAG-AA axes, and mobile-safe legend.
void draw_pacing_figure(const std::vector<float>& dts, float w, float h, float sc, bool compact) {
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::Dummy({w, h});
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, {p.x + w, p.y + h}, IM_COL32(10, 10, 10, 255), 6 * sc);
  dl->AddRect(p, {p.x + w, p.y + h}, col::Line, 6 * sc, 0, 1.0f);
  if (dts.size() < 2) return;

  float dmin = dts[0], dmax = dts[0], dsum = 0.0f;
  for (float v : dts) { dmin = std::min(dmin, v); dmax = std::max(dmax, v); dsum += v; }
  float davg = dsum / static_cast<float>(dts.size());
  float ymax = std::max(55.0f, dmax * 1.12f);

  float gx0 = p.x + 48 * sc, gx1 = p.x + w - 12 * sc;
  float gy0 = p.y + 24 * sc, gy1 = p.y + h - 10 * sc;  // generous 24px top clearance!
  float gw = std::max(1.0f, gx1 - gx0);
  float gh = std::max(1.0f, gy1 - gy0);

  auto y_of = [&](float v) { return gy1 - std::clamp(v / ymax, 0.0f, 1.0f) * gh; };

  // Axes
  dl->AddLine({gx0, gy0}, {gx0, gy1}, IM_COL32(72, 72, 72, 255), 1.0f);
  dl->AddLine({gx0, gy1}, {gx1, gy1}, IM_COL32(72, 72, 72, 255), 1.0f);

  // Target 41.67 ms (24p) dashed reference line
  float y24 = y_of(41.67f);
  for (float x = gx0; x < gx1; x += 8 * sc) {
    dl->AddLine({x, y24}, {std::min(x + 4 * sc, gx1), y24}, IM_COL32(80, 210, 130, 180), 1.2f);
  }

  // Axis ticks & WCAG-AA readable labels
  ImGui::PushFont(fonts().mono, size::Small * 0.85f);
  char yhi[16];
  std::snprintf(yhi, sizeof yhi, "%.0fms", ymax);
  dl->AddText({p.x + 6 * sc, gy0 - 5 * sc}, col::TextDim, yhi);
  dl->AddText({p.x + 6 * sc, y24 - 6 * sc}, col::Ok, "24p");
  dl->AddText({p.x + 12 * sc, gy1 - 10 * sc}, col::TextDim, "0");

  char hdr[112];
  if (compact) {
    std::snprintf(hdr, sizeof hdr, "dt (ms)   med %.1f   max %.1f", davg, dmax);
  } else {
    std::snprintf(hdr, sizeof hdr, "Frame Interval dt (ms)   min %.1f   mean %.1f   max %.1f   (dashed = 41.7 ms / 24p)",
                  dmin, davg, dmax);
  }
  dl->PushClipRect({gx0, p.y + 2 * sc}, {gx1, gy0}, true);
  dl->AddText({gx0, p.y + 6 * sc}, col::TextDim, hdr);
  dl->PopClipRect();
  ImGui::PopFont();

  // Polyline
  int n = static_cast<int>(dts.size());
  for (int i = 1; i < n; ++i) {
    float x0 = gx0 + gw * (static_cast<float>(i - 1) / static_cast<float>(std::max(1, n - 1)));
    float x1 = gx0 + gw * (static_cast<float>(i) / static_cast<float>(std::max(1, n - 1)));
    dl->AddLine({x0, y_of(dts[i - 1])}, {x1, y_of(dts[i])}, col::Accent, 1.5f * sc);
  }
}

uint16_t wav_u16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}
uint32_t wav_u32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

// Parse standard PCM / IEEE-float RIFF WAVE file into interleaved S16 stereo/mono PCM.
// Also repairs legacy 4-channel split-page S5 II WAVs (2048B CH1/2 + 2048B dual-mono CH3/4
// per 4096B DMA page) so existing recordings play in exact 1:1 lip sync!
std::optional<RawAudioPcm> load_wav_pcm(const fs::path& path, double expected_vid_sec) {
  if (path.empty()) return std::nullopt;
  std::vector<uint8_t> buf;
  if (auto* b = card_backend(path)) {
    auto r = b->read(path.generic_string(), 256ULL * 1024 * 1024);
    if (!r || r->size() < 44) return std::nullopt;
    buf.assign(r->begin(), r->end());
  } else {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return std::nullopt;
    auto fsz = static_cast<size_t>(f.tellg());
    if (fsz < 44 || fsz > 256ULL * 1024 * 1024) return std::nullopt;
    f.seekg(0);
    buf.resize(fsz);
    if (!f.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(fsz))) return std::nullopt;
  }
  const size_t fsz = buf.size();
  if (std::memcmp(buf.data(), "RIFF", 4) != 0 || std::memcmp(buf.data() + 8, "WAVE", 4) != 0) return std::nullopt;

  uint16_t audio_fmt = 0, ch = 0, bps = 0;
  uint32_t srate = 0;
  const uint8_t* data_ptr = nullptr;
  size_t data_len = 0;

  size_t pos = 12;
  while (pos + 8 <= fsz) {
    uint32_t csz = wav_u32(buf.data() + pos + 4);
    size_t body = pos + 8;
    if (body > fsz) break;
    size_t avail = std::min<size_t>(csz, fsz - body);
    if (std::memcmp(buf.data() + pos, "fmt ", 4) == 0 && avail >= 16) {
      audio_fmt = wav_u16(buf.data() + body + 0);
      ch        = wav_u16(buf.data() + body + 2);
      srate     = wav_u32(buf.data() + body + 4);
      bps       = wav_u16(buf.data() + body + 14);
    } else if (std::memcmp(buf.data() + pos, "data", 4) == 0) {
      data_ptr = buf.data() + body;
      data_len = avail;
    }
    pos = body + csz + (csz & 1U);
  }
  if (!data_ptr || data_len < 4 || ch == 0 || srate < 8000 || srate > 192000) return std::nullopt;

  RawAudioPcm out;
  out.path = path;
  out.sample_rate = srate;
  out.channels = (ch >= 2) ? 2 : 1;

  size_t bytes_per_sample = bps / 8;
  if (bytes_per_sample == 0) return std::nullopt;
  size_t frame_stride = bytes_per_sample * ch;
  size_t nframes = data_len / frame_stride;
  out.samples.resize(nframes * out.channels);

  if (audio_fmt == 1 && bps == 16 && ch == out.channels) {
    std::memcpy(out.samples.data(), data_ptr, nframes * out.channels * sizeof(int16_t));
  } else if (audio_fmt == 1 && bps == 16) {
    for (size_t i = 0; i < nframes; ++i) {
      const uint8_t* fr = data_ptr + i * frame_stride;
      for (uint16_t c = 0; c < out.channels; ++c) {
        out.samples[i * out.channels + c] = static_cast<int16_t>(wav_u16(fr + c * 2));
      }
    }
  } else if (audio_fmt == 1 && bps == 24) {
    for (size_t i = 0; i < nframes; ++i) {
      const uint8_t* fr = data_ptr + i * frame_stride;
      for (uint16_t c = 0; c < out.channels; ++c) {
        const uint8_t* s = fr + c * 3;
        int32_t v = static_cast<int32_t>(s[0]) | (static_cast<int32_t>(s[1]) << 8) |
                    (static_cast<int32_t>(static_cast<int8_t>(s[2])) << 16);
        out.samples[i * out.channels + c] = static_cast<int16_t>(v >> 8);
      }
    }
  } else if (audio_fmt == 3 && bps == 32) {
    for (size_t i = 0; i < nframes; ++i) {
      const uint8_t* fr = data_ptr + i * frame_stride;
      for (uint16_t c = 0; c < out.channels; ++c) {
        float fv = 0.0f;
        std::memcpy(&fv, fr + c * 4, 4);
        fv = std::clamp(fv, -1.0f, 1.0f);
        out.samples[i * out.channels + c] = static_cast<int16_t>(std::lround(fv * 32767.0f));
      }
    }
  } else {
    return std::nullopt;
  }

  // Detect & compact legacy S5 II 4-ch split-page WAV (2x duration, 1024-frame blocks where
  // second half [512..1023] is dual-mono L==R CH3/4 and first half [0..511] is CH1/2 stereo).
  if (out.channels == 2 && out.sample_rate == 48000 && expected_vid_sec >= 1.0 &&
      nframes >= 2048 && (nframes % 1024) == 0) {
    double ratio = out.duration_sec() / expected_vid_sec;
    if (ratio >= 1.80 && ratio <= 2.20) {
      size_t nblk = nframes / 1024;
      size_t h2_eq = 0, h2_tot = 0, h1_diff = 0, h1_tot = 0;
      size_t step = std::max<size_t>(1, nblk / 64);
      for (size_t b = 0; b < nblk; b += step) {
        const int16_t* bp = out.samples.data() + b * 2048;
        for (size_t k = 0; k < 512; k += 4) {
          if (bp[k * 2] != bp[k * 2 + 1]) ++h1_diff;
          ++h1_tot;
          if (bp[1024 + k * 2] == bp[1024 + k * 2 + 1]) ++h2_eq;
          ++h2_tot;
        }
      }
      if (h2_tot > 0 && h1_tot > 0 &&
          (h2_eq * 100 >= h2_tot * 95) && (h1_diff * 100 >= h1_tot * 20)) {
        for (size_t b = 1; b < nblk; ++b) {
          std::memmove(out.samples.data() + b * 1024, out.samples.data() + b * 2048, 1024 * sizeof(int16_t));
        }
        out.samples.resize(nblk * 1024);
      }
    }
  }
  return out;
}

}  // namespace

void draw_compact_sd_panel(const SdBenchReport& sb, float sc, bool narrow, const char* card_id) {
  SectionLabel(lb::ui::tr("SD CARD SPEED & 64 MiB ENDURANCE", "SD 卡速度與 64 MiB 持續寫入"));
  BeginCard(card_id);

  ImU32 gcol = (sb.grade == SdCardGrade::ExcellentV90 || sb.grade == SdCardGrade::GreatV60 ||
                sb.grade == SdCardGrade::GoodV30) ? col::Ok
             : (sb.grade == SdCardGrade::FairBasic ? col::Warn : col::Bad);

  // Clean wrapping summary header (never clips on mobile!)
  ImGui::PushFont(fonts().mono, size::Body);
  TextColored(gcol, "%.1f MB/s", sb.best_mbps);
  ImGui::PopFont();
  ImGui::SameLine(0, 10 * sc);
  ImGui::PushFont(fonts().bold, size::Body);
  ImGui::TextUnformatted(sb.grade_badge.c_str());
  ImGui::PopFont();
  if (sb.has_64m_endurance) {
    TextSmallWrappedDim("64 MiB endurance: avg %.1f MB/s   post-SLC %.1f MB/s   min %.1f MB/s (max %u ms)%s",
                        sb.sustained_64m_mbps, sb.sustained_tail_mbps,
                        sb.sustained_min_chunk_mbps, static_cast<unsigned>(sb.sustained_max_ms),
                        sb.slc_drop_detected ? "   SLC drop detected" : "");
  } else {
    TextSmallWrappedDim("16 MiB sweep @ %u KiB chunks   worst chunk %u ms",
                        static_cast<unsigned>(sb.best_chunk_kib), static_cast<unsigned>(sb.max_stall_ms));
  }
  VSpace(4);
  draw_hairline();

  int cols = narrow ? 1 : 2;
  if (ImGui::BeginTable("##sd_split", cols, ImGuiTableFlags_SizingStretchSame)) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);

    // Vertically centered chunk-size throughput bars (fixes bar misalignment!)
    if (!sb.sweeps.empty()) {
      float row_h = 22 * sc;
      float lbl_w = 48 * sc;
      float val_w = 78 * sc;
      float avail = ImGui::GetContentRegionAvail().x;
      float bar_w = std::max(60 * sc, avail - lbl_w - val_w - 14 * sc);
      auto* dl = ImGui::GetWindowDrawList();
      ImGui::PushFont(fonts().mono, size::Small);
      float th = ImGui::GetTextLineHeight();
      for (const auto& sw : sb.sweeps) {
        ImVec2 rp = ImGui::GetCursorScreenPos();
        ImGui::Dummy({avail, row_h});
        float cy = rp.y + row_h * 0.5f;
        dl->AddText({rp.x, cy - th * 0.5f}, col::TextDim, sw.label.c_str());
        float bx0 = rp.x + lbl_w;
        float bh = 7 * sc;
        float frac = static_cast<float>(std::clamp(sw.mbps / 100.0, 0.0, 1.0));
        dl->AddRectFilled({bx0, cy - bh * 0.5f}, {bx0 + bar_w, cy + bh * 0.5f}, IM_COL32(32, 32, 32, 255), 3 * sc);
        dl->AddRectFilled({bx0, cy - bh * 0.5f}, {bx0 + std::max(4 * sc, bar_w * frac), cy + bh * 0.5f}, col::Accent, 3 * sc);
        char vbuf[24];
        std::snprintf(vbuf, sizeof vbuf, "%4.1f MB/s", sw.mbps);
        float vw = ImGui::CalcTextSize(vbuf).x;
        dl->AddText({rp.x + avail - vw, cy - th * 0.5f}, col::Text, vbuf);
      }
      ImGui::PopFont();
    }
    VSpace(4);
    TextSmallWrappedDim("%s", sb.advice.c_str());

    if (!narrow) ImGui::TableSetColumnIndex(1);
    else { ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0); VSpace(8); }

    // Clean 6-row mode readiness matrix (coherent body font for labels, mono for status)
    if (!sb.modes.empty() && ImGui::BeginTable("##sd_modes", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("Mode (24p)", ImGuiTableColumnFlags_WidthStretch, 3.5f);
      ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 70 * sc);
      for (const auto& m : sb.modes) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::PushFont(fonts().body, size::Small);
        if (m.continuous_ok) ImGui::TextUnformatted(m.label.c_str());
        else TextSmallDim("%s", m.label.c_str());
        ImGui::PopFont();
        ImGui::TableSetColumnIndex(1);
        right_aligned_mono(m.continuous_ok ? "OK" : "Burst", m.continuous_ok ? col::Ok : col::TextDim);
      }
      ImGui::EndTable();
    }
    ImGui::EndTable();
  }
  EndCard();
}

RawExportOptions App::raw_export_options(bool whole_clip) const {
  RawExportOptions opt;
  auto [fn, fd] = export_fps_preset(raw_export_fps_idx_);
  opt.fps_num = fn;
  opt.fps_den = fd;
  if (!whole_clip) {
    opt.start_frame = static_cast<uint32_t>(raw_trim_in_);
    opt.end_frame   = static_cast<uint32_t>(raw_trim_out_ + 1);
    opt.audio_wav_path = raw_attached_wav_;  // the clip's own audio unless a WAV was attached
    opt.wb_gain_r = raw_preview_.wb_gain_r;  // what the player shows is what Resolve gets as shot
    opt.wb_gain_b = raw_preview_.wb_gain_b;
  } else if (raw_wb_preset_ == 1) {
    auto g = s5m2_tungsten_gains();
    opt.wb_gain_r = g.first;
    opt.wb_gain_b = g.second;
  }
  opt.write_audio = raw_export_audio_;
  opt.fill_gaps = raw_export_fill_gaps_;
  opt.dng_bits = static_cast<uint8_t>(raw_export_dng_bits_);
  opt.dng_lj92 = raw_export_dng_lj92_;
  opt.deband = raw_deband_;
  opt.antialias = static_cast<uint8_t>(std::clamp(settings_.raw_export_antialias, 0, 2));
  opt.iso = static_cast<uint32_t>(std::max(0, settings_.raw_export_iso));
  opt.folder_name = settings_.raw_export_folder;
  return opt;
}

void App::release_raw_texture() {
  if (raw_gl_tex_ != 0) {
    const auto& gl = gl_api();
    if (gl.del_tex) gl.del_tex(1, &raw_gl_tex_);
    raw_gl_tex_ = 0;
    raw_gl_w_ = 0;
    raw_gl_h_ = 0;
  }
}

void App::raw_stop_audio() {
  if (raw_audio_stream_) {
    SDL_PauseAudioStreamDevice(raw_audio_stream_);
    SDL_ClearAudioStream(raw_audio_stream_);
  }
}

void App::release_raw_audio() {
  raw_stop_audio();
  if (raw_audio_stream_) {
    SDL_DestroyAudioStream(raw_audio_stream_);
    raw_audio_stream_ = nullptr;
    raw_audio_stream_rate_ = 0;
    raw_audio_stream_ch_ = 0;
  }
  raw_audio_.reset();
  raw_audio_cursor_ = 0;
}

// Seconds from frame 0 to this frame, from the recorded frame times (dropped frames keep real time).
double App::raw_clip_time_sec(int idx) const {
  if (!raw_clip_ || raw_clip_->frames.empty()) return 0.0;
  idx = std::clamp(idx, 0, static_cast<int>(raw_clip_->frames.size()) - 1);
  double hz = raw_clip_->info.cntvct_hz ? static_cast<double>(raw_clip_->info.cntvct_hz) : 24e6;
  return static_cast<double>(raw_clip_->frames[static_cast<size_t>(idx)].ticks - raw_clip_->frames.front().ticks) / hz;
}

double App::raw_frame_period_sec() const {
  if (!raw_clip_) return 1.0 / 24.0;
  const auto& i = raw_clip_->info;
  if (i.fps_num > 0 && i.fps_den > 0) return static_cast<double>(i.fps_den) / i.fps_num;
  return i.fps_measured > 0.5 ? 1.0 / i.fps_measured : 1.0 / 24.0;
}

namespace {
// Audio recorded into the clip, aligned so sample 0 plays with frame 0 and read from the
// card as it plays. Gaps where the camera lost audio play as silence.
std::optional<RawAudioPcm> clip_audio_pcm(const RawClipDetail& det, double period_sec) {
  if (!det.info.audio_in_clip || det.audio.empty() || det.frames.empty()) return std::nullopt;
  auto rd = RawFileReader::open(det.info.path);
  if (!rd) return std::nullopt;
  std::shared_ptr<RawFileReader> reader = std::move(*rd);
  auto clip = std::make_shared<RawClipDetail>();
  clip->info = det.info;
  clip->audio = det.audio;
  double hz = det.info.cntvct_hz ? static_cast<double>(det.info.cntvct_hz) : 24e6;
  double dur = static_cast<double>(det.frames.back().ticks - det.frames.front().ticks) / hz + period_sec;
  int64_t s0 = std::llround(raw_audio_sample_at_ticks(det.info, det.frames.front().ticks));
  RawAudioPcm pcm;
  pcm.path = det.info.path;
  pcm.sample_rate = kRawAudioRate;
  pcm.channels = 2;
  pcm.fill_frames = static_cast<size_t>(std::max(0.0, dur) * kRawAudioRate);
  pcm.fill = [reader, clip, s0](size_t first, size_t n, int16_t* out) {
    read_clip_audio(*clip, *reader, s0 + static_cast<int64_t>(first), n, out);
  };
  return pcm;
}
}  // namespace

void App::raw_sync_audio_feed() {
  if (!raw_playing_ || !raw_audio_ || !raw_audio_stream_ || raw_audio_->empty() || !raw_clip_) return;
  const uint16_t ch = raw_audio_->channels;
  const uint32_t sr = raw_audio_->sample_rate;
  if (ch == 0 || sr == 0) return;

  // Keep ~0.5 s queued ahead in SDL_AudioStream, ending where the Out frame ends.
  double out_sec = raw_clip_time_sec(std::min<int>(raw_trim_out_, static_cast<int>(raw_clip_->frames.size()) - 1)) +
                   raw_frame_period_sec();
  size_t end_sample = std::min(raw_audio_->total_samples(),
                               static_cast<size_t>(std::llround(out_sec * static_cast<double>(sr))) * ch);
  end_sample -= (end_sample % ch);

  const int target_bytes = static_cast<int>(sr * ch * sizeof(int16_t) / 2);  // ~0.5 s
  const size_t chunk_samples = static_cast<size_t>(sr / 10) * ch;           // ~0.1 s chunks
  while (raw_audio_cursor_ < end_sample && SDL_GetAudioStreamQueued(raw_audio_stream_) < target_bytes) {
    size_t n = std::min(chunk_samples, end_sample - raw_audio_cursor_);
    n -= (n % ch);
    if (n == 0) break;
    if (raw_audio_->fill) {
      static thread_local std::vector<int16_t> tmp;
      tmp.resize(n);
      raw_audio_->fill(raw_audio_cursor_ / ch, n / ch, tmp.data());
      SDL_PutAudioStreamData(raw_audio_stream_, tmp.data(), static_cast<int>(n * sizeof(int16_t)));
    } else {
      SDL_PutAudioStreamData(raw_audio_stream_, raw_audio_->samples.data() + raw_audio_cursor_,
                             static_cast<int>(n * sizeof(int16_t)));
    }
    raw_audio_cursor_ += n;
  }
}

void App::raw_set_playing(bool playing) {
  if (!playing || !raw_clip_ || raw_clip_->frames.size() < 2) {
    if (raw_playing_ && raw_deband_) raw_look_dirty_ = true;  // the paused frame gets de-banded
    raw_playing_ = false;
    raw_stop_audio();
    return;
  }
  int max_idx = std::max(0, static_cast<int>(raw_clip_->frames.size()) - 1);
  if (raw_frame_idx_ < raw_trim_in_ || raw_frame_idx_ >= raw_trim_out_) {
    raw_frame_idx_ = std::clamp(raw_trim_in_, 0, max_idx);
  }
  raw_playing_ = true;
  raw_play_start_frame_ = raw_frame_idx_;
  raw_play_start_ticks_ = raw_clip_->frames[static_cast<size_t>(raw_frame_idx_)].ticks;
  raw_play_start_wall_ = Clock::now();
  raw_last_step_ = raw_play_start_wall_;

  if (raw_audio_ && !raw_audio_->empty() && SDL_WasInit(SDL_INIT_AUDIO)) {
    if (!raw_audio_stream_ || raw_audio_stream_rate_ != raw_audio_->sample_rate ||
        raw_audio_stream_ch_ != raw_audio_->channels) {
      if (raw_audio_stream_) SDL_DestroyAudioStream(raw_audio_stream_);
      SDL_AudioSpec spec{};
      spec.format = SDL_AUDIO_S16;
      spec.channels = static_cast<int>(raw_audio_->channels);
      spec.freq = static_cast<int>(raw_audio_->sample_rate);
      raw_audio_stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
      raw_audio_stream_rate_ = raw_audio_stream_ ? raw_audio_->sample_rate : 0;
      raw_audio_stream_ch_ = raw_audio_stream_ ? raw_audio_->channels : 0;
    }
    if (raw_audio_stream_) {
      double real_fps = raw_clip_->info.fps_measured > 0.5 ? raw_clip_->info.fps_measured : 24.0;
      float ratio = (raw_play_fps_mode_ == 1)
                        ? static_cast<float>(std::clamp(24.0 / real_fps, 0.25, 4.0))
                        : 1.0f;
      SDL_SetAudioStreamFrequencyRatio(raw_audio_stream_, ratio);
      SDL_SetAudioStreamGain(raw_audio_stream_, raw_audio_muted_ ? 0.0f : raw_audio_volume_);
      SDL_ClearAudioStream(raw_audio_stream_);

      double start_sec = raw_clip_time_sec(raw_frame_idx_);
      size_t start_sample = static_cast<size_t>(std::max(0.0, start_sec) * static_cast<double>(raw_audio_->sample_rate)) *
                            raw_audio_->channels;
      start_sample -= (start_sample % raw_audio_->channels);
      raw_audio_cursor_ = std::min(start_sample, raw_audio_->total_samples());
      raw_sync_audio_feed();
      SDL_ResumeAudioStreamDevice(raw_audio_stream_);
    }
  }
}

void App::raw_load_audio_async(const fs::path& wav_path, double expected_vid_sec) {
  uint64_t gen = raw_load_gen_;
  raw_stop_audio();
  raw_audio_.reset();
  if (wav_path.empty()) return;
  raw_io_.submit(
      "Loading audio " + wav_path.filename().string(),
      [this, gen, wav_path, expected_vid_sec](JobContext& ctx) -> Status {
        auto pcm = load_wav_pcm(wav_path, expected_vid_sec);
        ctx.post([this, gen, pcm = std::move(pcm)]() mutable {
          if (gen != raw_load_gen_) return;
          raw_audio_ = std::move(pcm);
          if (raw_playing_) raw_set_playing(true);
        });
        return {};
      },
      true);
}

void App::open_raw_clip(const fs::path& clip_path) {
  raw_set_playing(false);
  raw_prefetch_->set_clip(nullptr);
  raw_clip_error_.clear();
  raw_attached_wav_.clear();
  raw_audio_.reset();
  last_raw_export_.reset();

  const uint64_t gen = ++raw_load_gen_;
  raw_loading_ = true;
  raw_loading_name_ = display_file_name(clip_path.filename().string());
  const float ev = raw_exposure_ev_;
  const int wb = raw_wb_preset_;
  const int vm = raw_view_mode_;
  const bool deband = raw_deband_;
  const uint8_t aa = static_cast<uint8_t>(std::clamp(settings_.raw_export_antialias, 0, 2));

  // Fully asynchronous clip inspect + frame 0 decode + demosaic + WAV load:
  // ZERO UI freezes even on 400+ MB clips over USB SD card readers!
  raw_io_.submit(
      "Loading " + raw_loading_name_,
      [this, gen, clip_path, ev, wb, vm, deband, aa](JobContext& ctx) -> Status {
        auto det = inspect_s5rv_clip_detailed(clip_path);
        if (!det) {
          std::string msg = det.error();
          ctx.post([this, gen, msg] {
            if (gen != raw_load_gen_) return;
            raw_loading_ = false;
            raw_clip_.reset();
            raw_clip_error_ = msg;
          });
          return {};
        }

        std::vector<uint16_t> f0_u16;
        RawPreviewImage f0_prev;
        std::string f0_err;
        if (!det->frames.empty()) {
          uint32_t curve = 0;
          auto pix = decode_s5rv_frame_at(*det, 0, nullptr, &curve);
          if (pix) {
            f0_u16 = std::move(*pix);
            if (deband) s5rv_deband(f0_u16.data(), curve, det->info.width, det->info.height);
            if (aa)
              s5rv_antialias(f0_u16.data(), curve, det->info.width, det->info.height, det->info.black_level,
                             det->info.cfa_phase, aa, 2);
            f0_prev = demosaic_bayer_preview(f0_u16.data(), det->info.width, det->info.height,
                                             det->info.black_level, det->info.cfa_phase, ev, wb, vm,
                                             s5rv_white_level(curve));
          } else {
            f0_err = pix.error();
          }
        }

        double real_fps = det->info.fps_measured > 0.5 ? det->info.fps_measured : 24.0;
        double vid_sec = det->frames.size() >= 2 ? static_cast<double>(det->frames.size() - 1) / real_fps : 0.0;
        std::optional<RawAudioPcm> wav;
        if (det->info.audio_in_clip) {
          double period = det->info.fps_num > 0 ? static_cast<double>(det->info.fps_den) / det->info.fps_num
                                                : 1.0 / real_fps;
          wav = clip_audio_pcm(*det, period);
        } else if (!det->info.audio_wav_path.empty()) {
          wav = load_wav_pcm(det->info.audio_wav_path, vid_sec);
        }

        struct LoadedClip {
          RawClipDetail det;
          std::vector<uint16_t> f0_u16;
          RawPreviewImage f0_prev;
          std::string f0_err;
          std::optional<RawAudioPcm> wav;
        };
        auto bundle = std::make_shared<LoadedClip>(
            LoadedClip{std::move(*det), std::move(f0_u16), std::move(f0_prev), std::move(f0_err), std::move(wav)});

        ctx.post([this, gen, ev, wb, vm, deband, aa, bundle] {
          if (gen != raw_load_gen_) return;
          raw_loading_ = false;
          raw_clip_ = std::move(bundle->det);
          raw_frame_idx_ = 0;
          raw_trim_in_ = 0;
          raw_trim_out_ = std::max(0, static_cast<int>(raw_clip_->frames.size()) - 1);
          raw_last_step_ = Clock::now();
          raw_audio_ = std::move(bundle->wav);
          raw_prefetch_->set_clip(std::make_shared<const RawClipDetail>(*raw_clip_));

          raw_dt_plot_.clear();
          raw_dt_plot_.reserve(raw_clip_->frames.size());
          for (size_t i = 1; i < raw_clip_->frames.size(); ++i) {
            raw_dt_plot_.push_back(raw_clip_->frames[i].dt_ms);
          }

          if (!bundle->f0_u16.empty()) {
            raw_decoded_idx_ = 0;
            if (ev == raw_exposure_ev_ && wb == raw_wb_preset_ && vm == raw_view_mode_ && deband == raw_deband_ &&
                aa == settings_.raw_export_antialias && !bundle->f0_prev.rgba.empty()) {
              raw_preview_ = std::move(bundle->f0_prev);
              upload_rgba_texture(raw_gl_tex_, raw_gl_w_, raw_gl_h_, raw_preview_);
              raw_hist_plot_.resize(raw_preview_.hist_luma.size());
              for (size_t i = 0; i < raw_preview_.hist_luma.size(); ++i) {
                raw_hist_plot_[i] = static_cast<float>(raw_preview_.hist_luma[i]);
              }
              raw_look_dirty_ = false;
            } else {
              raw_look_dirty_ = true;
            }
          } else {
            raw_decoded_idx_ = -1;
            raw_look_dirty_ = true;
            if (!bundle->f0_err.empty()) raw_clip_error_ = bundle->f0_err;
          }
        });
        return {};
      },
      true);
}

void App::pick_raw_clip() {
  show_dialog(false, [](App& a, std::string path) {
    if (!path.empty()) a.open_raw_clip(fs::path(path));
  });
}

#ifdef _WIN32
namespace {
// WinFsp (winfsp.dev) provides the file system driver behind the virtual drive on Windows.
constexpr const char* kWinFspUrl = "https://github.com/winfsp/winfsp/releases/download/v2.2/winfsp-2.2.26323.msi";
constexpr const char* kWinFspSha = "36ce01f9eedbbe6842b7fb4bedc79d7d4f71983e8aceb6877b46a07b331c7e19";

bool winfsp_installed() {
  for (const wchar_t* key : {L"SOFTWARE\\WOW6432Node\\WinFsp", L"SOFTWARE\\WinFsp"}) {
    wchar_t dir[MAX_PATH];
    DWORD n = sizeof dir;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"InstallDir", RRF_RT_REG_SZ, nullptr, dir, &n) != ERROR_SUCCESS) continue;
    std::error_code ec;
    if (fs::exists(fs::path(dir) / "bin" / "winfsp-x64.dll", ec)) return true;
  }
  return false;
}

// Resolve sees a drive letter like any disk. Late letters first, away from USB sticks and cards.
std::string free_drive_letter() {
  DWORD used = GetLogicalDrives();
  for (char c : std::string("LMNOPQRSTUVWXYZKJIHG")) {
    if (!(used & (1u << (c - 'A')))) return std::string(1, c) + ":";
  }
  return {};
}

std::string last_line(const fs::path& p) {
  std::ifstream f(p);
  std::string line, last;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty()) last = line;
  }
  const std::string pre = "lightbulb-vdng: ";
  if (last.rfind(pre, 0) == 0) last = last.substr(pre.size());
  return last;
}
}  // namespace

void App::install_winfsp() {
  if (winfsp_busy_) return;
  winfsp_busy_ = true;
  vdng_status_.clear();
  net_.submit("Downloading WinFsp", [this](JobContext& ctx) -> Status {
    fs::path msi = platform::data_dir() / "winfsp-2.2.msi";
    Status s = platform::http_download(kWinFspUrl, msi, 16u * 1024 * 1024);
    if (s) {
      auto h = sha256_file(msi);
      if (!h || *h != kWinFspSha) s = err("The WinFsp download is damaged.");
    }
    if (s) {
      // msiexec asks for administrator rights itself; WinFsp installs a driver.
      std::wstring args = L"/i \"" + msi.wstring() + L"\"";
      auto r = reinterpret_cast<intptr_t>(ShellExecuteW(nullptr, L"open", L"msiexec.exe", args.c_str(), nullptr, SW_SHOWNORMAL));
      if (r <= 32) s = err("Could not start the WinFsp installer.");
    }
    ctx.post([this, s] {
      winfsp_busy_ = false;
      vdng_status_ = s ? "Finish the WinFsp installer, then press Mount." : s.error();
    });
    return s;
  });
}
#endif

fs::path App::vdng_binary() const {
#ifdef __ANDROID__
  return {};
#else
  fs::path exe = platform::executable_dir();
#ifdef _WIN32
  const char* name = "lightbulb-vdng.exe";
#else
  const char* name = "lightbulb-vdng";
#endif
  for (auto p : {exe / name, exe / ".." / "bin" / name}) {
    std::error_code ec;
    if (fs::exists(p, ec)) return p;
  }
  return {};
#endif
}

void App::vdng_unmount() {
#if defined(__ANDROID__)
  return;
#elif defined(_WIN32)
  if (vdng_proc_handle_ != -1) {
    HANDLE h = reinterpret_cast<HANDLE>(static_cast<intptr_t>(vdng_proc_handle_));
    TerminateProcess(h, 0);
    WaitForSingleObject(h, 2000);
    CloseHandle(h);
    vdng_proc_handle_ = -1;
  }
  vdng_mounted_ = false;
  vdng_status_.clear();
#else
  if (!vdng_mount_dir_.empty() && vdng_mounted_) {
    std::string m = vdng_mount_dir_.string();
#if defined(__APPLE__)
    (void)platform::run_process({"umount", m}, {}, std::chrono::milliseconds(3000));
#else
    if (!platform::run_process({"fusermount3", "-u", m}, {}, std::chrono::milliseconds(3000))) {
      (void)platform::run_process({"fusermount", "-u", m}, {}, std::chrono::milliseconds(3000));
    }
#endif
  }
  if (vdng_proc_handle_ > 0) {
    pid_t pid = static_cast<pid_t>(vdng_proc_handle_);
    ::kill(pid, SIGTERM);
    int st = 0;
    for (int i = 0; i < 20; ++i) {
      if (::waitpid(pid, &st, WNOHANG) != 0) break;
      ::usleep(50000);
    }
    vdng_proc_handle_ = -1;
  }
  vdng_mounted_ = false;
  vdng_status_.clear();
#endif
}

void App::vdng_mount(const fs::path& source_dir, const fs::path& mount_dir) {
#if defined(__ANDROID__)
  (void)source_dir; (void)mount_dir;
  return;
#else
  vdng_unmount();
  fs::path bin = vdng_binary();
  if (bin.empty()) {
#if defined(_WIN32)
    vdng_status_ = "lightbulb-vdng.exe not found (install WinFsp and rebuild Studio)";
#elif defined(__APPLE__)
    vdng_status_ = "lightbulb-vdng not found (install macFUSE and rebuild Studio)";
#else
    vdng_status_ = "lightbulb-vdng not found (install fuse3 and rebuild Studio)";
#endif
    return;
  }
  static const char* kFmts[] = {"12", "lj92-12", "lj92-10", "16", "8"};
  const char* fmt = kFmts[std::clamp(vdng_format_idx_, 0, 4)];
  std::error_code ec;
#if !defined(_WIN32)
  fs::create_directories(mount_dir, ec);
  if (ec) {
    vdng_status_ = "Could not create mount folder: " + ec.message();
    return;
  }
  pid_t pid = ::fork();
  if (pid < 0) {
    vdng_status_ = "Could not spawn lightbulb-vdng";
    return;
  }
  if (pid == 0) {
    std::vector<std::string> args = {bin.string(), "--foreground", "--format", fmt};
    if (!raw_deband_) args.push_back("--no-deband");
    if (settings_.raw_export_antialias > 0) {
      args.push_back("--antialias");
      args.push_back(antialias_name(static_cast<uint8_t>(settings_.raw_export_antialias)));
    }
    if (!raw_export_fill_gaps_) args.push_back("--no-fill-gaps");
    if (settings_.raw_export_iso > 0) {
      args.push_back("--iso");
      args.push_back(std::to_string(settings_.raw_export_iso));
    }
    args.push_back(source_dir.string());
    args.push_back(mount_dir.string());
    std::vector<char*> argv;
    for (auto& s : args) argv.push_back(s.data());
    argv.push_back(nullptr);
    ::execv(bin.c_str(), argv.data());
    ::_exit(127);
  }
  vdng_proc_handle_ = static_cast<int64_t>(pid);
  // Brief check that FUSE mounted cleanly without exiting immediately
  ::usleep(250000);
  int st = 0;
  if (::waitpid(pid, &st, WNOHANG) != 0) {
    vdng_proc_handle_ = -1;
    vdng_mounted_ = false;
    vdng_status_ = "Mount exited early (is fuse3 / macFUSE available and mount folder empty?)";
    return;
  }
  vdng_mount_dir_ = mount_dir;
  vdng_mounted_ = true;
  vdng_status_ = "Mounted (" + std::string(fmt) + ")";
  log_ok("Virtual CinemaDNG mounted at " + mount_dir.string());
#else
  if (!winfsp_installed()) {
    vdng_status_ = "The virtual drive needs WinFsp. Install it first.";
    return;
  }
  // WinFsp mounts on a drive letter, or on a folder that does not exist yet (it creates it).
  fs::path target = mount_dir;
  if (target.empty()) {
    std::string letter = free_drive_letter();
    if (letter.empty()) {
      vdng_status_ = "No free drive letter. Use Mount in folder.";
      return;
    }
    target = letter;
  } else {
    target = mount_dir / "LightbulbRAW";
    for (int i = 2; fs::exists(target, ec); ++i) target = mount_dir / ("LightbulbRAW_" + std::to_string(i));
  }
  fs::path log = platform::data_dir() / "vdng.log";
  fs::create_directories(log.parent_path(), ec);
  std::string cmd = "\"" + bin.string() + "\" --foreground --format " + fmt;
  if (!raw_deband_) cmd += " --no-deband";
  if (settings_.raw_export_antialias > 0)
    cmd += std::string(" --antialias ") + antialias_name(static_cast<uint8_t>(settings_.raw_export_antialias));
  if (!raw_export_fill_gaps_) cmd += " --no-fill-gaps";
  if (settings_.raw_export_iso > 0) cmd += " --iso " + std::to_string(settings_.raw_export_iso);
  // A trailing backslash would escape the closing quote ("C:\" -> C:").
  std::string src = source_dir.string();
  while (src.size() > 3 && (src.back() == '\\' || src.back() == '/')) src.pop_back();
  if (src.size() == 3 && src[1] == ':') src.pop_back();
  cmd += " \"" + src + "\" \"" + target.string() + "\"";
  // The helper's messages go to a log, so a failed mount can say why.
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE out = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
  STARTUPINFOA si{};
  si.cb = sizeof(si);
  if (out != INVALID_HANDLE_VALUE) {
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = out;
    si.hStdError = out;
  }
  PROCESS_INFORMATION pi{};
  std::vector<char> buf(cmd.begin(), cmd.end());
  buf.push_back('\0');
  BOOL ok = CreateProcessA(nullptr, buf.data(), nullptr, nullptr, out != INVALID_HANDLE_VALUE, CREATE_NO_WINDOW,
                           nullptr, nullptr, &si, &pi);
  if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
  if (!ok) {
    vdng_status_ = "Could not start lightbulb-vdng.exe";
    return;
  }
  CloseHandle(pi.hThread);
  // Wait until the drive shows up, or the helper gives up.
  bool up = false;
  for (int i = 0; i < 50 && !up; ++i) {
    if (WaitForSingleObject(pi.hProcess, 100) == WAIT_OBJECT_0) {
      DWORD code = 0;
      GetExitCodeProcess(pi.hProcess, &code);
      CloseHandle(pi.hProcess);
      std::string why = last_line(log);
      vdng_status_ = code == 3 ? "The virtual drive needs WinFsp. Install it first."
                   : why.empty() ? "The mount stopped (code " + std::to_string(code) + ")." : "Mount failed: " + why;
      return;
    }
    up = fs::exists(target / "", ec);
  }
  vdng_proc_handle_ = static_cast<int64_t>(reinterpret_cast<intptr_t>(pi.hProcess));
  vdng_mount_dir_ = target.string().size() == 2 ? fs::path(target.string() + "\\") : target;
  vdng_mounted_ = true;
  vdng_status_ = "Mounted (" + std::string(fmt) + ")";
  log_ok("Virtual CinemaDNG mounted at " + vdng_mount_dir_.string());
#endif
#endif
}

void App::draw_raw_fullscreen() {
  if (!raw_clip_ || raw_gl_tex_ == 0 || raw_gl_w_ == 0 || raw_gl_h_ == 0) {
    raw_fullscreen_ = false;
    return;
  }
  // Immersive: the window itself goes fullscreen (on Android this also hides the system bars).
  if (!raw_fs_window_) {
    if (SDL_Window* w = SDL_GL_GetCurrentWindow()) SDL_SetWindowFullscreen(w, true);
    raw_fs_window_ = true;
    raw_fs_touched_ = Clock::now();
    raw_fs_zoom_ = 1.f;
    raw_fs_pan_ = {0, 0};
  }
  float sc = ImGui::GetStyle().FontScaleDpi;
  ImGuiIO& io = ImGui::GetIO();
  bool touch = TouchUi();
  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->Pos);
  ImGui::SetNextWindowSize(vp->Size);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 255));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
  if (ImGui::Begin("##raw_fs", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                       ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
    const auto& info = raw_clip_->info;
    int max_idx = std::max(0, static_cast<int>(raw_clip_->frames.size()) - 1);
    double real_fps = info.fps_measured > 0.5 ? info.fps_measured : 24.0;
    ImVec2 a0 = vp->Pos, as = vp->Size;
    ImVec2 ac{a0.x + as.x * 0.5f, a0.y + as.y * 0.5f};
    auto* dl = ImGui::GetWindowDrawList();

    // Any pointer movement or key brings the controls back; while playing they hide after 3 s.
    if (io.MouseDelta.x != 0 || io.MouseDelta.y != 0 || ImGui::IsAnyMouseDown() || io.InputQueueCharacters.Size > 0)
      if (!touch) raw_fs_touched_ = Clock::now();
    float idle_s = std::chrono::duration<float>(Clock::now() - raw_fs_touched_).count();
    bool controls = !raw_playing_ || idle_s < 3.0f;
    if (!controls && !touch) ImGui::SetMouseCursor(ImGuiMouseCursor_None);

    // Picture: fit to the screen, then zoom (wheel, pinch, double-tap) and pan (drag while zoomed).
    float aspect = static_cast<float>(raw_gl_h_) / static_cast<float>(raw_gl_w_);
    float fit_w = as.x, fit_h = fit_w * aspect;
    if (fit_h > as.y) { fit_h = as.y; fit_w = fit_h / aspect; }
    // Zoom 1 = fit; the limit is 16 screen pixels per sensor pixel (at least 8x the fit).
    const float fb_scale = std::max(1.0f, io.DisplayFramebufferScale.x);
    const float px_per_sensor_fit = fit_w * fb_scale / static_cast<float>(info.width);
    const float z_max = std::max(8.f, 16.f / px_per_sensor_fit);
    const float z_one = 1.f / px_per_sensor_fit;  // one screen pixel per sensor pixel
    auto zoom_at = [&](float mul, ImVec2 at) {
      float z = std::clamp(raw_fs_zoom_ * mul, 1.f, z_max);
      float k = z / raw_fs_zoom_;
      ImVec2 c{ac.x + raw_fs_pan_.x, ac.y + raw_fs_pan_.y};
      c = {at.x - (at.x - c.x) * k, at.y - (at.y - c.y) * k};
      raw_fs_pan_ = {c.x - ac.x, c.y - ac.y};
      raw_fs_zoom_ = z;
    };
    ImGui::SetCursorScreenPos(a0);
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##fs_canvas", as);
    bool canvas_hov = ImGui::IsItemHovered();
    if (canvas_hov && io.MouseWheel != 0.f) zoom_at(std::pow(1.15f, io.MouseWheel), io.MousePos);
    float pinch = 1.f;
    ImVec2 pinch_at{};
    bool pinching = TakePinch(&pinch, &pinch_at);
    if (pinching) zoom_at(pinch, pinch_at);
    if (ImGui::IsItemActive() && raw_fs_zoom_ > 1.001f && ImGui::IsMouseDragging(0, 4 * sc)) {
      raw_fs_pan_.x += io.MouseDelta.x;
      raw_fs_pan_.y += io.MouseDelta.y;
    }
    static bool fs_skip_release = false;
    if (canvas_hov && ImGui::IsMouseDoubleClicked(0)) {
      fs_skip_release = true;
      if (touch) {
        if (raw_fs_zoom_ > 1.001f) { raw_fs_zoom_ = 1.f; raw_fs_pan_ = {0, 0}; }
        else zoom_at(std::max(2.f, z_one), io.MousePos);  // 100%: one sensor pixel per screen pixel
      } else {
        raw_fullscreen_ = false;  // a mouse double-click leaves, like most players
      }
    } else if (ImGui::IsItemDeactivated()) {
      bool tap = io.MouseDragMaxDistanceSqr[0] < (8 * sc) * (8 * sc) && !pinching;
      if (tap && !fs_skip_release) {
        if (touch) {
          // A tap shows or hides the controls; the play button is in them.
          if (controls && raw_playing_) raw_fs_touched_ = Clock::now() - std::chrono::seconds(10);
          else raw_fs_touched_ = Clock::now();
        } else {
          raw_set_playing(!raw_playing_);
        }
      }
      fs_skip_release = false;
    }
    if (raw_fs_zoom_ <= 1.001f) raw_fs_pan_ = {0, 0};
    float img_w = fit_w * raw_fs_zoom_, img_h = fit_h * raw_fs_zoom_;
    // Never pan past the picture's edges.
    float max_px = std::max(0.f, (img_w - as.x) * 0.5f), max_py = std::max(0.f, (img_h - as.y) * 0.5f);
    raw_fs_pan_.x = std::clamp(raw_fs_pan_.x, -max_px, max_px);
    raw_fs_pan_.y = std::clamp(raw_fs_pan_.y, -max_py, max_py);
    ImVec2 i0{ac.x + raw_fs_pan_.x - img_w * 0.5f, ac.y + raw_fs_pan_.y - img_h * 0.5f};
    // Snap to whole screen pixels so magnified sensor pixels stay even squares.
    i0 = {std::round(i0.x * fb_scale) / fb_scale, std::round(i0.y * fb_scale) / fb_scale};
    if (raw_fs_full_ != (raw_fs_zoom_ > 1.001f)) {
      raw_fs_full_ = raw_fs_zoom_ > 1.001f;
      raw_look_dirty_ = true;  // decode the frame again at the other resolution
    }
    const float px_per_texel = img_w * fb_scale / static_cast<float>(raw_gl_w_);
    set_texture_sharp(raw_gl_tex_, px_per_texel >= 1.5f);
    dl->AddImage(static_cast<ImTextureID>(static_cast<uintptr_t>(raw_gl_tex_)), i0, {i0.x + img_w, i0.y + img_h});
    const int zoom_pct = static_cast<int>(std::lround(100.0 * raw_fs_zoom_ * px_per_sensor_fit));

    if (controls) {
      float m = 16 * sc;
      float ib = TouchSize(36);
      // Top: name and numbers (cut with "..." to fit). With a mouse the way out is here too; on a
      // phone it is at the bottom, since a tap at the top edge pulls down the notification shade.
      float top_m = touch ? 28 * sc : m;  // clear of the camera cutout
      dl->AddRectFilledMultiColor(a0, {a0.x + as.x, a0.y + ib + top_m + m}, IM_COL32(0, 0, 0, 170), IM_COL32(0, 0, 0, 170),
                                  IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0));
      float text_right = a0.x + as.x - m;
      if (!touch) {
        ImVec2 xp{a0.x + as.x - m - ib, a0.y + m};
        dl->AddRectFilled(xp, {xp.x + ib, xp.y + ib}, IM_COL32(255, 255, 255, 28), 10 * sc);
        ImGui::SetCursorScreenPos(xp);
        if (IconButton("##fs_exit", Icon::ExitFullscreen, "Exit fullscreen (Esc)", ib)) raw_fullscreen_ = false;
        text_right = xp.x - 12 * sc;
      }
      {
        // Pixel view: 100% is one sensor pixel per screen pixel (200% / 400% when the screen
        // is wider than the sensor); Fit goes back.
        const bool zoomed = raw_fs_zoom_ > 1.001f;
        float target = z_one;
        while (target < 1.5f) target *= 2.f;
        target = std::min(target, z_max);
        char zl[24];
        if (zoomed) std::snprintf(zl, sizeof zl, lb::ui::tr("Fit##fsz", "符合畫面##fsz"));
        else std::snprintf(zl, sizeof zl, "%d%%##fsz", static_cast<int>(std::lround(100.0 * target * px_per_sensor_fit)));
        ImGui::PushFont(fonts().bold, size::Small);
        float zw = ImGui::CalcTextSize("400%").x + 28 * sc;
        ImGui::PopFont();
        ImVec2 zp{text_right - zw, a0.y + top_m};
        ImGui::SetCursorScreenPos(zp);
        if (SecondaryButton(zl, {zw, ib})) {
          if (zoomed) {
            raw_fs_zoom_ = 1.f;
            raw_fs_pan_ = {0, 0};
          } else {
            zoom_at(target / raw_fs_zoom_, ac);
          }
        }
        if (ImGui::IsItemHovered())
          Tooltip("%s", zoomed ? lb::ui::tr("Fit the picture to the screen", "縮放以符合畫面") : lb::ui::tr("Sensor pixels at full size (or wheel / pinch to zoom)", "以原始像素大小顯示（也可用滾輪或雙指縮放）"));
        text_right = zp.x - 12 * sc;
      }
      float tx = a0.x + m;
      ImGui::PushFont(fonts().bold, size::Body);
      std::string name = Ellipsize(info.name.c_str(), text_right - tx);
      float nh = ImGui::GetTextLineHeight();
      float ty = a0.y + top_m + (ib - nh) * 0.5f;
      dl->AddText({tx, ty}, col::Text, name.c_str());
      float nw = ImGui::CalcTextSize(name.c_str()).x;
      ImGui::PopFont();
      char meta[160];
      char zoom_s[48] = "";
      if (raw_fs_zoom_ > 1.001f)
        std::snprintf(zoom_s, sizeof zoom_s, "   %d%%%s", zoom_pct,
                      raw_gl_w_ < info.width ? (raw_playing_ ? " (half res while playing)" : " (loading full res)") : "");
      std::snprintf(meta, sizeof meta, "%ux%u   %s   %s   %.2f fps%s", info.width, info.height, info.codec_name.c_str(),
                    raw_view_mode_ == 1 ? "V-Log" : "LUT", info.fps_measured, zoom_s);
      ImGui::PushFont(fonts().mono, size::Small);
      float mx = tx + nw + 14 * sc;
      if (text_right - mx > 60 * sc) {
        std::string mt = Ellipsize(meta, text_right - mx);
        dl->AddText({mx, ty + (nh - ImGui::GetTextLineHeight()) * 0.5f}, col::TextDim, mt.c_str());
      }
      ImGui::PopFont();

      // Bottom: scrubber, then time, transport and (with a keyboard and room) the shortcuts.
      float bar_h = TouchSize(32);
      float u = std::min(touch ? 48 * sc : 36 * sc, (as.x - 2 * 16 * sc) / 6.6f);  // never wider than the screen
      float scrub_h = touch ? 44 * sc : 28 * sc;
      float exit_row = touch ? ib + 6 * sc : 0;
      float gesture = touch ? 20 * sc : 0;  // the system's swipe-up zone
      float bottom_h = exit_row + scrub_h + bar_h + 2 * m + 6 * sc + gesture;
      float by = a0.y + as.y - bottom_h;
      dl->AddRectFilledMultiColor({a0.x, by - m}, {a0.x + as.x, a0.y + as.y}, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0),
                                  IM_COL32(0, 0, 0, 190), IM_COL32(0, 0, 0, 190));
      ImGui::SetCursorScreenPos({a0.x + m, by});
      ImGui::BeginChild("##fs_bottom", {as.x - 2 * m, bottom_h - m}, ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
      if (touch) {
        float rw = ImGui::GetContentRegionAvail().x;
        ImGui::PushFont(fonts().mono, size::Small);
        char tcl[48];
        std::snprintf(tcl, sizeof tcl, "%.2fs / %.2fs", static_cast<double>(raw_frame_idx_) / real_fps,
                      static_cast<double>(std::max(1, max_idx)) / real_fps);
        ImGui::SetCursorPos({0, (ib - ImGui::GetTextLineHeight()) * 0.5f});
        TextDim("%s", tcl);
        ImGui::PopFont();
        ImVec2 xp = ImGui::GetWindowPos();
        xp = {xp.x + rw - ib, xp.y};
        ImGui::GetWindowDrawList()->AddRectFilled(xp, {xp.x + ib, xp.y + ib}, IM_COL32(255, 255, 255, 28), 10 * sc);
        ImGui::SetCursorPos({rw - ib, 0});
        if (IconButton("##fs_exit", Icon::ExitFullscreen, "Exit fullscreen", ib)) raw_fullscreen_ = false;
        ImGui::SetCursorPos({0, ib + 6 * sc});
      }
      if (draw_timeline_scrubber("##fs_scrub", &raw_frame_idx_, max_idx, raw_trim_in_, raw_trim_out_, sc)) {
        raw_set_playing(false);
        raw_fs_touched_ = Clock::now();
      }
      float row_y = ImGui::GetCursorPosY() + 4 * sc;
      float row_w = ImGui::GetContentRegionAvail().x;
      bool has_aud = raw_audio_.has_value() && !raw_audio_->empty();
      StripCell xport[6] = {
          {"", u, false, false, "Jump to In (Home)", Icon::SkipBack},
          {"", u, false, false, "Previous frame (Left)", Icon::StepBack},
          {"", u * 1.4f, false, true, "Play / Pause (Space)", raw_playing_ ? Icon::Pause : Icon::Play},
          {"", u, false, false, "Next frame (Right)", Icon::StepFwd},
          {"", u, false, false, "Jump to Out (End)", Icon::SkipFwd},
          {"", u, !raw_audio_muted_, false, lb::ui::tr("Mute / unmute (M)", "靜音／取消靜音 (M)"), raw_audio_muted_ ? Icon::VolumeOff : Icon::VolumeOn},
      };
      int cnt = has_aud ? 6 : 5;
      float xp_w = u * (5.4f + (has_aud ? 1.f : 0.f));
      ImGui::PushFont(fonts().mono, size::Small);
      char tc[48];
      std::snprintf(tc, sizeof tc, "%.2fs / %.2fs", static_cast<double>(raw_frame_idx_) / real_fps,
                    static_cast<double>(std::max(1, max_idx)) / real_fps);
      float tc_w = ImGui::CalcTextSize(tc).x;
      if (!touch && (row_w - xp_w) * 0.5f > tc_w + 12 * sc) {
        ImGui::SetCursorPos({0, row_y + (bar_h - ImGui::GetTextLineHeight()) * 0.5f});
        TextDim("%s", tc);
      }
      ImGui::PopFont();
      ImGui::SetCursorPos({std::max(0.0f, (row_w - xp_w) * 0.5f), row_y});
      int xpc = draw_control_strip("##fs_xp", xport, cnt, bar_h, sc);
      if (xpc >= 0) raw_fs_touched_ = Clock::now();
      if (xpc == 0) { raw_set_playing(false); raw_frame_idx_ = raw_trim_in_; }
      else if (xpc == 1) { raw_set_playing(false); raw_frame_idx_ = std::max(0, raw_frame_idx_ - 1); }
      else if (xpc == 2) { raw_set_playing(!raw_playing_); }
      else if (xpc == 3) { raw_set_playing(false); raw_frame_idx_ = std::min(max_idx, raw_frame_idx_ + 1); }
      else if (xpc == 4) { raw_set_playing(false); raw_frame_idx_ = raw_trim_out_; }
      else if (xpc == 5) {
        raw_audio_muted_ = !raw_audio_muted_;
        if (raw_audio_stream_) SDL_SetAudioStreamGain(raw_audio_stream_, raw_audio_muted_ ? 0.0f : raw_audio_volume_);
      }
      // Keyboard shortcuts, only where there is a keyboard and room beside the transport.
      if (!touch) {
        const char* hint = "Space play   M mute   L look   I/O trim   Esc exit";
        ImGui::PushFont(fonts().body, size::Small);
        float hw = ImGui::CalcTextSize(hint).x;
        if ((row_w - xp_w) * 0.5f > hw + 12 * sc) {
          ImGui::SetCursorPos({row_w - hw, row_y + (bar_h - ImGui::GetTextLineHeight()) * 0.5f});
          TextSmallDim("%s", hint);
        }
        ImGui::PopFont();
      }
      ImGui::EndChild();
    }
  }
  ImGui::End();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
}

void App::tab_raw() {
  float sc = ImGui::GetStyle().FontScaleDpi;
  const SdCard* card = selected_card();
  const std::vector<RawClipInfo>* sd_clips = nullptr;
  const SdBenchReport* sd_bench = nullptr;
  if (card) {
    auto ci = card_raw_clips_.find(card->vol.mount.string());
    if (ci != card_raw_clips_.end()) sd_clips = &ci->second;
    auto bi = card_sdbench_.find(card->vol.mount.string());
    if (bi != card_sdbench_.end() && bi->second.exists) sd_bench = &bi->second;
  }

  // Previous / next clip: the card's list (newest first), or for a clip opened from elsewhere the
  // .BIN files in its folder, newest first like the card.
  std::vector<fs::path> nav_clips;
  if (raw_clip_) {
    const fs::path& cur = raw_clip_->info.path;
    if (sd_clips && std::any_of(sd_clips->begin(), sd_clips->end(), [&](const RawClipInfo& c) { return c.path == cur; })) {
      for (const auto& c : *sd_clips) nav_clips.push_back(c.path);
    } else {
      if (raw_dir_clips_for_ != cur.parent_path()) {
        raw_dir_clips_for_ = cur.parent_path();
        raw_dir_clips_.clear();
        std::error_code ec;
        std::vector<std::pair<fs::file_time_type, fs::path>> found;
        for (fs::directory_iterator it(raw_dir_clips_for_, ec), end; !ec && it != end; it.increment(ec)) {
          std::string ext = it->path().extension().string();
          for (auto& ch : ext) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
          if (ext != ".BIN" || !it->is_regular_file(ec)) continue;
          found.push_back({it->last_write_time(ec), it->path()});
        }
        std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second > b.second; });
        for (auto& f : found) raw_dir_clips_.push_back(f.second);
      }
      nav_clips = raw_dir_clips_;
    }
  }

  // Auto-open newest clip on SD card (list is sorted newest-first), and auto-switch when
  // a rescan discovers a newer recording on the card (async, never re-triggered while loading!).
  if (sd_clips && !sd_clips->empty() && !raw_loading_) {
    const std::string newest_path = sd_clips->front().path.string();
    if ((!raw_clip_ && raw_clip_error_.empty()) ||
        (!raw_last_seen_newest_.empty() && newest_path != raw_last_seen_newest_)) {
      raw_last_seen_newest_ = newest_path;
      open_raw_clip(sd_clips->front().path);
    } else if (raw_last_seen_newest_.empty()) {
      raw_last_seen_newest_ = newest_path;
    } else if (raw_clip_ && !raw_playing_ && !raw_fullscreen_) {
      // The open clip was read while still being copied: load it again once it has grown.
      for (const auto& cl : *sd_clips)
        if (cl.path == raw_clip_->info.path && cl.frame_count > raw_clip_->frames.size()) {
          open_raw_clip(cl.path);
          break;
        }
    }
  }

  if (opt_.raw_fullscreen && raw_clip_ && raw_gl_tex_ != 0) {
    opt_.raw_fullscreen = false;
    raw_fs_window_ = true;  // screenshots: leave the window as it is
    raw_fs_touched_ = Clock::now();
    raw_fullscreen_ = true;
    raw_fs_zoom_ = std::max(1.f, opt_.raw_zoom);
  }

  // Keyboard shortcuts when RAW player is active (and no popup/text box owns keyboard)
  if (raw_clip_ && !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) {
    int max_idx = std::max(0, static_cast<int>(raw_clip_->frames.size()) - 1);
    int step = ImGui::GetIO().KeyShift ? 10 : 1;
    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
      raw_set_playing(!raw_playing_);
    } else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true) || ImGui::IsKeyPressed(ImGuiKey_Comma, true)) {
      raw_set_playing(false);
      raw_frame_idx_ = std::max(0, raw_frame_idx_ - step);
    } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true) || ImGui::IsKeyPressed(ImGuiKey_Period, true)) {
      raw_set_playing(false);
      raw_frame_idx_ = std::min(max_idx, raw_frame_idx_ + step);
    } else if (ImGui::IsKeyPressed(ImGuiKey_Home, false)) {
      raw_set_playing(false);
      raw_frame_idx_ = raw_trim_in_;
    } else if (ImGui::IsKeyPressed(ImGuiKey_End, false)) {
      raw_set_playing(false);
      raw_frame_idx_ = raw_trim_out_;
    } else if (ImGui::IsKeyPressed(ImGuiKey_I, false)) {
      raw_trim_in_ = raw_frame_idx_;
      if (raw_trim_out_ < raw_trim_in_) raw_trim_out_ = raw_trim_in_;
    } else if (ImGui::IsKeyPressed(ImGuiKey_O, false)) {
      raw_trim_out_ = raw_frame_idx_;
      if (raw_trim_in_ > raw_trim_out_) raw_trim_in_ = raw_trim_out_;
    } else if (ImGui::IsKeyPressed(ImGuiKey_X, false)) {
      raw_trim_in_ = 0;
      raw_trim_out_ = max_idx;
    } else if (ImGui::IsKeyPressed(ImGuiKey_F, false)) {
      raw_fullscreen_ = !raw_fullscreen_;
    } else if (ImGui::IsKeyPressed(ImGuiKey_L, false)) {
      raw_view_mode_ = (raw_view_mode_ == 0) ? 1 : 0;
      raw_look_dirty_ = true;
    } else if (ImGui::IsKeyPressed(ImGuiKey_M, false)) {
      raw_audio_muted_ = !raw_audio_muted_;
      if (raw_audio_stream_) SDL_SetAudioStreamGain(raw_audio_stream_, raw_audio_muted_ ? 0.0f : raw_audio_volume_);
    } else if (raw_fullscreen_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      raw_fullscreen_ = false;
    } else if (nav_clips.size() > 1 && !raw_loading_ &&
               (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false) || ImGui::IsKeyPressed(ImGuiKey_DownArrow, false))) {
      int cur_i = -1;
      for (size_t i = 0; i < nav_clips.size(); ++i)
        if (nav_clips[i] == raw_clip_->info.path) cur_i = static_cast<int>(i);
      if (cur_i >= 0) {
        int dir = ImGui::IsKeyPressed(ImGuiKey_DownArrow, false) ? 1 : -1;
        int next_i = std::clamp(cur_i + dir, 0, static_cast<int>(nav_clips.size()) - 1);
        if (next_i != cur_i) open_raw_clip(nav_clips[static_cast<size_t>(next_i)]);
      }
    }
  }

  // Play head: wall time since Play, mapped onto the recorded frame times, so playback runs in
  // real time (in step with the audio) even where the camera dropped frames.
  if (raw_playing_ && raw_clip_ && raw_clip_->frames.size() >= 2) {
    const auto& fr = raw_clip_->frames;
    double real_fps = raw_clip_->info.fps_measured > 0.5 ? raw_clip_->info.fps_measured : 24.0;
    double speed = (raw_play_fps_mode_ == 1) ? std::clamp(24.0 / real_fps, 0.25, 4.0) : 1.0;
    double hz = raw_clip_->info.cntvct_hz ? static_cast<double>(raw_clip_->info.cntvct_hz) : 24e6;
    double elapsed_s = std::chrono::duration<double>(Clock::now() - raw_play_start_wall_).count();
    double target_ticks = static_cast<double>(raw_play_start_ticks_) + elapsed_s * speed * hz;
    int end_idx = std::min(raw_trim_out_, static_cast<int>(fr.size()) - 1);
    double end_ticks = static_cast<double>(fr[static_cast<size_t>(end_idx)].ticks) + raw_frame_period_sec() * hz;
    if (target_ticks >= end_ticks) {
      raw_frame_idx_ = raw_trim_in_;
      raw_set_playing(true);  // seamless A/V loop back to In point
    } else {
      auto it = std::upper_bound(fr.begin(), fr.end(), target_ticks,
                                 [](double t, const RawFrameEntry& e) { return t < static_cast<double>(e.ticks); });
      int target = static_cast<int>(it - fr.begin()) - 1;
      raw_frame_idx_ = std::clamp(target, raw_trim_in_, end_idx);
      raw_sync_audio_feed();
    }
  }

  // Frames are decoded and demosaicked on worker threads ahead of the play head; the UI only
  // uploads finished frames, so a slow card or CPU skips frames instead of stalling the player.
  if (raw_clip_ && !raw_clip_->frames.empty()) {
    const int n = static_cast<int>(raw_clip_->frames.size());
    raw_frame_idx_ = std::clamp(raw_frame_idx_, 0, n - 1);
    // De-band costs ~0.1 s per 3K frame: paused frames and the export get it, playback skips it.
    // Zoomed in fullscreen and paused: every sensor pixel, for checking focus and noise.
    // Anti-alias (an export setting) is shown on paused frames too, so it can be judged zoomed in.
    RawLook look{raw_exposure_ev_, raw_wb_preset_, raw_view_mode_, raw_deband_ && !raw_playing_,
                 static_cast<uint8_t>(raw_playing_ ? 0 : std::clamp(settings_.raw_export_antialias, 0, 2)),
                 raw_fullscreen_ && raw_fs_full_ && !raw_playing_};
    if (raw_gl_w_ > 0 && look.full != (raw_gl_w_ >= raw_clip_->info.width)) raw_look_dirty_ = true;
    if (raw_decoded_idx_ != raw_frame_idx_ || raw_look_dirty_ || raw_playing_) {
      std::vector<int> want{raw_frame_idx_};
      if (raw_playing_) {
        int end_idx = std::min(raw_trim_out_, n - 1);
        for (int k = 1; k <= 8 && raw_frame_idx_ + k <= end_idx; ++k) want.push_back(raw_frame_idx_ + k);
        for (int k = 0; k < 3 && raw_frame_idx_ + 8 >= end_idx && raw_trim_in_ + k <= end_idx; ++k)
          want.push_back(raw_trim_in_ + k);  // the loop back to In
      } else {
        if (raw_frame_idx_ + 1 < n) want.push_back(raw_frame_idx_ + 1);
        if (raw_frame_idx_ > 0) want.push_back(raw_frame_idx_ - 1);
      }
      raw_prefetch_->want(want, look);
      // Show the target frame, or while playing the newest ready frame since the one on screen.
      int lo = (raw_playing_ && !raw_look_dirty_ && raw_decoded_idx_ >= 0 && raw_decoded_idx_ < raw_frame_idx_)
                   ? raw_decoded_idx_ + 1
                   : raw_frame_idx_;
      if (auto got = raw_prefetch_->newest_ready(lo, raw_frame_idx_, look)) {
        raw_preview_ = std::move(got->second);
        raw_decoded_idx_ = got->first;
        upload_rgba_texture(raw_gl_tex_, raw_gl_w_, raw_gl_h_, raw_preview_);
        raw_hist_plot_.resize(raw_preview_.hist_luma.size());
        for (size_t i = 0; i < raw_preview_.hist_luma.size(); ++i) {
          raw_hist_plot_[i] = static_cast<float>(raw_preview_.hist_luma[i]);
        }
        if (raw_decoded_idx_ == raw_frame_idx_) raw_look_dirty_ = false;
      }
      std::string perr = raw_prefetch_->take_error();
      if (!perr.empty()) {
        // One bad frame holds the last good picture; playback goes on past it.
        raw_clip_error_ = perr;
      }
    }
  }

  // =========================================================================
  // 1. FEATURED CINEMA PLAYER (with non-blocking async loading indicator)
  // =========================================================================
  if (raw_loading_ && !raw_clip_) {
    BeginCard("raw_loading_card");
    Spinner(7);
    ImGui::SameLine(0, 10 * sc);
    TextDim(lb::ui::tr("Loading %s...", "正在載入 %s…"), raw_loading_name_.c_str());
    EndCard();
    VSpace(10);
  }
  if (raw_clip_) {
    const auto& info = raw_clip_->info;
    BeginCard("raw_monitor");
    if (raw_loading_) {
      Spinner(6);
      ImGui::SameLine(0, 8 * sc);
      TextSmallDim(lb::ui::tr("Loading %s...", "正在載入 %s…"), raw_loading_name_.c_str());
      VSpace(4);
    }

    // Header: the name with its CRC pill (a chip that never wraps), then the numbers, inline when they fit.
    bool crc_ok = info.has_footer && !info.truncated;
    bool has_aud = raw_audio_.has_value() && !raw_audio_->empty();
    // The numbers as separate pieces that wrap only between pieces ("WAV 48kHz" stays together).
    std::vector<std::string> meta;
    {
      char t[96];
      std::snprintf(t, sizeof t, "%ux%u", info.width, info.height); meta.push_back(t);
      std::snprintf(t, sizeof t, "%s (%.1f:1)", info.codec_name.c_str(), raw_clip_->compression_ratio); meta.push_back(t);
      if (raw_clip_->iso) { std::snprintf(t, sizeof t, "ISO %u", static_cast<unsigned>(raw_clip_->iso)); meta.push_back(t); }
      std::snprintf(t, sizeof t, "%.2f fps", info.fps_measured); meta.push_back(t);
      std::snprintf(t, sizeof t, "%.1f MB/s", raw_clip_->avg_mbps); meta.push_back(t);
      if (has_aud) { std::snprintf(t, sizeof t, "WAV %ukHz", static_cast<unsigned>(raw_audio_->sample_rate / 1000U)); meta.push_back(t); }
    }
    std::string meta_buf;
    for (const auto& m : meta) meta_buf += (meta_buf.empty() ? "" : "   ") + m;
    const char* crc_lbl = crc_ok ? "CRC OK" : "Partial";
    // Previous / next clip (nav_clips above), like the Up and Down keys.
    int clip_i = -1;
    for (size_t i = 0; i < nav_clips.size(); ++i)
      if (nav_clips[i] == info.path) clip_i = static_cast<int>(i);
    const bool clip_nav = clip_i >= 0 && nav_clips.size() > 1;
    const float nav_ib = TouchSize(ImGui::GetFrameHeight() / sc);
    const float nav_w = clip_nav ? 2 * nav_ib + 4 * sc + 10 * sc : 0.0f;
    {
      float y0 = ImGui::GetCursorPosY();
      ImGui::PushFont(fonts().bold, size::Body);
      float name_h = ImGui::GetTextLineHeight();
      ImGui::TextUnformatted(info.name.c_str());
      ImGui::PopFont();
      ImGui::SameLine(0, 10 * sc);
      ImGui::PushFont(fonts().bold, size::Small);
      float pill_h = ImGui::GetTextLineHeight() + 6 * sc;
      ImGui::PopFont();
      ImGui::SetCursorPosY(y0 + (name_h - pill_h) * 0.5f);
      Pill(crc_lbl, crc_ok ? col::Ok : col::Warn);
      if (ImGui::IsItemHovered())
        Tooltip("%s", crc_ok ? "The clip ends with its footer and every checksum matched." : "The clip was cut short: no footer, or a truncated last frame.");
      if (clip_nav) {
        // Right end of the name line; the metadata below never runs under them.
        ImVec2 back = ImGui::GetCursorPos();
        float ry = y0 + (name_h - nav_ib) * 0.5f;
        ImGui::SetCursorScreenPos({RightEdge() - 2 * nav_ib - 4 * sc, ImGui::GetWindowPos().y + ry - ImGui::GetScrollY()});
        const int n_clips = static_cast<int>(nav_clips.size());
        const bool can_prev = clip_i > 0, can_next = clip_i + 1 < n_clips;
        ImGui::BeginDisabled(!can_prev || raw_loading_);
        if (IconButton("##clip_prev", Icon::ChevronLeft, TouchUi() ? "Previous clip" : "Previous clip (Up)", nav_ib))
          open_raw_clip(nav_clips[static_cast<size_t>(clip_i - 1)]);
        ImGui::EndDisabled();
        ImGui::SameLine(0, 4 * sc);
        ImGui::BeginDisabled(!can_next || raw_loading_);
        if (IconButton("##clip_next", Icon::ChevronRight, TouchUi() ? "Next clip" : "Next clip (Down)", nav_ib))
          open_raw_clip(nav_clips[static_cast<size_t>(clip_i + 1)]);
        ImGui::EndDisabled();
        ImGui::SetCursorPos(back);
      }
      ImGui::PushFont(fonts().mono, size::Small);
      float meta_w = ImGui::CalcTextSize(meta_buf.c_str()).x;
      if (!narrow_ && ImGui::GetItemRectMax().x + 14 * sc + meta_w <= RightEdge() - nav_w) {
        ImGui::SameLine(0, 14 * sc);
        ImGui::SetCursorPosY(y0 + (name_h - ImGui::GetTextLineHeight()) * 0.5f);
        TextDim("%s", meta_buf.c_str());
      } else {
        ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), y0 + name_h + 4 * sc));
        float gap = ImGui::CalcTextSize("   ").x, right = RightEdge();
        ImGui::PushStyleColor(ImGuiCol_Text, col::TextDim);
        for (size_t i = 0; i < meta.size(); ++i) {
          float w = ImGui::CalcTextSize(meta[i].c_str()).x;
          if (i && ImGui::GetItemRectMax().x + gap + w <= right) ImGui::SameLine(0, gap);
          ImGui::TextUnformatted(meta[i].c_str());
        }
        ImGui::PopStyleColor();
      }
      ImGui::PopFont();
    }

    VSpace(6);
    // Aspect-locked preview: click plays and pauses, double-click (or the corner icon) goes fullscreen.
    // On a phone it stays compact so the panels below are in reach.
    if (raw_gl_tex_ != 0 && raw_gl_w_ > 0 && raw_gl_h_ > 0) {
      float avail_w = ImGui::GetContentRegionAvail().x;
      float aspect = static_cast<float>(raw_gl_h_) / static_cast<float>(raw_gl_w_);
      float img_w = avail_w;
      float img_h = img_w * aspect;
      float max_h = 490 * sc;
      if (bottom_nav_) max_h = std::min(max_h, ImGui::GetMainViewport()->WorkSize.y * 0.34f);
      if (img_h > max_h) {
        img_h = max_h;
        img_w = img_h / aspect;
      }
      float pad_x = std::max(0.0f, (avail_w - img_w) * 0.5f);
      if (pad_x > 1.0f) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad_x);
      ImVec2 p0 = ImGui::GetCursorScreenPos();
      ImVec2 p1 = {p0.x + img_w, p0.y + img_h};
      ImGui::SetNextItemAllowOverlap();
      ImGui::InvisibleButton("##raw_viewport", {img_w, img_h});
      bool vp_hov = ImGui::IsItemHovered();
      if (vp_hov && ImGui::IsMouseDoubleClicked(0)) {
        raw_fullscreen_ = true;
      } else if (ImGui::IsItemClicked()) {
        raw_set_playing(!raw_playing_);
      }
      auto* dl = ImGui::GetWindowDrawList();
      float vid_rad = 10.0f * sc;
      set_texture_sharp(raw_gl_tex_, false);
      dl->AddImageRounded(static_cast<ImTextureID>(static_cast<uintptr_t>(raw_gl_tex_)),
                          p0, p1, {0.0f, 0.0f}, {1.0f, 1.0f}, IM_COL32_WHITE, vid_rad);
      dl->AddRect(p0, p1, col::Line, vid_rad, 0, 1.0f);
      // Fullscreen: an icon in the corner of the picture (always there on touch, on hover with a mouse).
      float fd = TouchSize(32);
      ImVec2 fp{p1.x - fd - 8 * sc, p1.y - fd - 8 * sc};
      ImGui::SetCursorScreenPos(fp);
      bool show_fs = TouchUi() || vp_hov || ImGui::IsMouseHoveringRect(fp, {fp.x + fd, fp.y + fd});
      if (show_fs) dl->AddRectFilled(fp, {fp.x + fd, fp.y + fd}, IM_COL32(0, 0, 0, 140), 10 * sc);
      if (IconButton("##fs_open", show_fs ? Icon::Fullscreen : Icon::None, "Fullscreen (F or double-click)", fd))
        raw_fullscreen_ = true;
      ImGui::SetCursorScreenPos({p0.x - pad_x, p1.y});
      ImGui::Dummy({avail_w, 0});
    }

    VSpace(4);
    int max_idx = std::max(0, static_cast<int>(raw_clip_->frames.size()) - 1);
    if (draw_timeline_scrubber("##timeline", &raw_frame_idx_, max_idx, raw_trim_in_, raw_trim_out_, sc)) {
      raw_set_playing(false);
    }

    // Transport, centered under the picture; the time on the left and sound on the right when there is room.
    double real_fps = info.fps_measured > 0.5 ? info.fps_measured : 24.0;
    double cur_sec  = static_cast<double>(raw_frame_idx_) / real_fps;
    double tot_sec  = static_cast<double>(std::max(1, max_idx)) / real_fps;
    float bar_h = TouchSize(32);
    float u = std::min(TouchUi() ? 48 * sc : 36 * sc, ImGui::GetContentRegionAvail().x / 6.6f);
    float row1_x = ImGui::GetCursorPosX();
    float row1_y = ImGui::GetCursorPosY();
    float row1_w = ImGui::GetContentRegionAvail().x;

    StripCell xport[6] = {
        {"", u, false, false, "Jump to In point (Home)", Icon::SkipBack},
        {"", u, false, false, "Previous frame (Left)", Icon::StepBack},
        {"", u * 1.4f, false, true, "Play / Pause (Space)", raw_playing_ ? Icon::Pause : Icon::Play},
        {"", u, false, false, "Next frame (Right)", Icon::StepFwd},
        {"", u, false, false, "Jump to Out point (End)", Icon::SkipFwd},
        {"", u, !raw_audio_muted_, false, lb::ui::tr("Mute / unmute the clip's sound (M)", "靜音／取消片段靜音 (M)"), raw_audio_muted_ ? Icon::VolumeOff : Icon::VolumeOn},
    };
    float xp_w = u * 5.4f;
    float aud_w = has_aud ? u : 0.0f;

    char tc_buf[64];
    std::snprintf(tc_buf, sizeof tc_buf, "F %04d/%04d   %.2fs / %.2fs", raw_frame_idx_, max_idx, cur_sec, tot_sec);
    ImGui::PushFont(fonts().mono, size::Small);
    float tc_w = ImGui::CalcTextSize(tc_buf).x;
    float tc_h = ImGui::GetTextLineHeight();
    ImGui::PopFont();
    bool tc_beside = !narrow_ && ((row1_w - xp_w) * 0.5f > std::max(tc_w, aud_w) + 14 * sc);

    if (tc_beside) {
      ImGui::SetCursorPos({row1_x, row1_y + (bar_h - tc_h) * 0.5f});
      ImGui::PushFont(fonts().mono, size::Small);
      TextDim("%s", tc_buf);
      ImGui::PopFont();
    }
    // Sound is a setting, not transport: its own plain icon button at the right end of the row,
    // or after a clear gap when the time display has the row's left end.
    float mute_gap = 14 * sc;
    float group_w = xp_w + (!tc_beside && has_aud ? mute_gap + bar_h : 0.0f);
    float strip_x = row1_x + std::max(0.0f, (row1_w - group_w) * 0.5f);
    ImGui::SetCursorPos({strip_x, row1_y});
    int xp = draw_control_strip("##xport", xport, 5, bar_h, sc);
    if (has_aud) {
      ImGui::SetCursorPos({tc_beside ? row1_x + row1_w - bar_h : strip_x + xp_w + mute_gap, row1_y});
      if (IconButton("##mute", raw_audio_muted_ ? Icon::VolumeOff : Icon::VolumeOn, xport[5].tip, bar_h)) xp = 5;
    }
    if (xp == 0) { raw_set_playing(false); raw_frame_idx_ = raw_trim_in_; }
    else if (xp == 1) { raw_set_playing(false); raw_frame_idx_ = std::max(0, raw_frame_idx_ - 1); }
    else if (xp == 2) { raw_set_playing(!raw_playing_); }
    else if (xp == 3) { raw_set_playing(false); raw_frame_idx_ = std::min(max_idx, raw_frame_idx_ + 1); }
    else if (xp == 4) { raw_set_playing(false); raw_frame_idx_ = raw_trim_out_; }
    else if (xp == 5) {
      raw_audio_muted_ = !raw_audio_muted_;
      if (raw_audio_stream_) SDL_SetAudioStreamGain(raw_audio_stream_, raw_audio_muted_ ? 0.0f : raw_audio_volume_);
    }
    ImGui::SetCursorPos({row1_x, row1_y + bar_h});
    ImGui::Dummy({0, 0});

    // Second row: trim (In / Out / All) and playback rate.
    VSpace(6);
    if (!tc_beside) {
      ImGui::PushFont(fonts().mono, size::Small);
      float tw = ImGui::CalcTextSize(tc_buf).x;
      ImGui::SetCursorPosX(row1_x + std::max(0.0f, (row1_w - tw) * 0.5f));
      TextDim("%s", tc_buf);
      ImGui::PopFont();
      VSpace(4);
    }

    bool trimmed = (raw_trim_in_ > 0 || raw_trim_out_ < max_idx);
    char in_lbl[20], out_lbl[20];
    std::snprintf(in_lbl, sizeof in_lbl, "Set In: %d", raw_trim_in_);
    std::snprintf(out_lbl, sizeof out_lbl, "Set Out: %d", raw_trim_out_);
    ImGui::PushFont(fonts().body, size::Small);
    float trim_in_w = std::max(u * 1.4f, ImGui::CalcTextSize(in_lbl).x + 20 * sc);
    float trim_out_w = std::max(u * 1.5f, ImGui::CalcTextSize(out_lbl).x + 20 * sc);
    ImGui::PopFont();
    float rate_lbl_w = ImGui::CalcTextSize(lb::ui::tr("Rate", "速率")).x + 6 * sc;
    float rate_w = u * 2.6f;
    float right_w = rate_lbl_w + rate_w;

    // Separate buttons (they act), unlike the joined Real | 24p switch next to them (it chooses).
    const float bgap = 6 * sc;
    float all_w = std::max(u * 1.2f, ButtonWidth(lb::ui::tr("All", "全部")));
    float trims_w = trim_in_w + bgap + trim_out_w + (trimmed ? bgap + all_w : 0.0f);
    int tr = -1;
    {
      ImGui::PushFont(fonts().body, size::Small);
      float py = std::max(1.0f, (bar_h - ImGui::GetTextLineHeight()) * 0.5f);
      ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {8 * sc, py});
      if (SecondaryButton(in_lbl, {trim_in_w, bar_h})) tr = 0;
      if (ImGui::IsItemHovered()) Tooltip(lb::ui::tr("Set the export In point to this frame (I)", "將這一格設為匯出起點 (I)"));
      ImGui::SameLine(0, bgap);
      if (SecondaryButton(out_lbl, {trim_out_w, bar_h})) tr = 1;
      if (ImGui::IsItemHovered()) Tooltip(lb::ui::tr("Set the export Out point to this frame (O)", "將這一格設為匯出終點 (O)"));
      if (trimmed) {
        ImGui::SameLine(0, bgap);
        if (SecondaryButton(lb::ui::tr("All", "全部"), {all_w, bar_h})) tr = 2;
        if (ImGui::IsItemHovered()) Tooltip(lb::ui::tr("Export the whole clip again (X)", "重新匯出整段片段 (X)"));
      }
      ImGui::PopStyleVar();
      ImGui::PopFont();
    }
    if (tr == 0) {
      raw_trim_in_ = raw_frame_idx_;
      if (raw_trim_out_ < raw_trim_in_) raw_trim_out_ = raw_trim_in_;
    } else if (tr == 1) {
      raw_trim_out_ = raw_frame_idx_;
      if (raw_trim_in_ > raw_trim_out_) raw_trim_in_ = raw_trim_out_;
    } else if (tr == 2) {
      raw_trim_in_ = 0;
      raw_trim_out_ = max_idx;
    }

    if (ImGui::GetContentRegionAvail().x - trims_w > right_w + 10 * sc) {
      ImGui::SameLine();
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - right_w);
    } else {
      VSpace(4);
    }
    float ry0 = ImGui::GetCursorPosY();
    {  // drawn directly: the buttons beside it would shift a text item's baseline
      ImGui::PushFont(fonts().body, size::Small);
      ImVec2 p = ImGui::GetCursorScreenPos();
      ImVec2 ts = ImGui::CalcTextSize(lb::ui::tr("Rate", "速率"));
      ImGui::GetWindowDrawList()->AddText({p.x, p.y + (bar_h - ts.y) * 0.5f}, col::TextDim, lb::ui::tr("Rate", "速率"));
      ImGui::Dummy({ts.x, bar_h});
      ImGui::PopFont();
    }
    ImGui::SameLine(0, 6 * sc);
    ImGui::SetCursorPosY(ry0);
    StripCell rates[2] = {
        {"Real", u * 1.3f, raw_play_fps_mode_ == 0, false, "Play at the recorded frame rate"},
        {"24p",  u * 1.3f, raw_play_fps_mode_ == 1, false, "Play at 24.0 fps"},
    };
    int rt = draw_control_strip("##rate", rates, 2, bar_h, sc);
    if ((rt == 0 || rt == 1) && rt != raw_play_fps_mode_) {
      raw_play_fps_mode_ = rt;
      if (raw_playing_) raw_set_playing(true);  // seamlessly update A/V speed ratio
    }
    EndCard();
    VSpace(10);
  }

  // =========================================================================
  // 2. PANELS UNDER THE PLAYER: Grade | Clips | Export | Details
  // =========================================================================
  int panel = 1;
  if (raw_clip_) {
    const std::vector<const char*> kPanels{lb::ui::tr("Grade", "調色"), lb::ui::tr("Clips", "片段"), lb::ui::tr("Export", "匯出"), lb::ui::tr("Details", "詳細資料")};
    Segmented("##raw_panel", kPanels, &raw_panel_, -1);  // full width, like the cards below
    VSpace(8);
    panel = raw_panel_;
  }

  if (panel == 0 && raw_clip_) {
    // Look controls: a two-column grid with labels above the controls, or on a phone full-width
    // rows with the label on the left and the control on the right.
    BeginCard("raw_grade");
    float ctrl_h = TouchSize(30);
    float step_w = TouchUi() ? 48 * sc : 30 * sc;
    const uint8_t cid = raw_clip_->info.codec_id;
    const bool is_log = cid == 3 || cid == 4 || cid == 5 || cid == 7 || cid == 8;
    const bool can_deband = is_log || cid == 9 || (cid >= 11 && cid <= 14);
    const float ev_w = 70 * sc;
    const float exposure_w = step_w + 4 * sc + ev_w + 4 * sc + step_w;
    auto exposure_ctl = [&] {
      float y0 = ImGui::GetCursorPosY();
      StripCell ev_minus[1] = {{"-", step_w, false, false, "Darker preview (-0.25 EV)"}};
      if (draw_control_strip("##ev_minus", ev_minus, 1, ctrl_h, sc) == 0) {
        raw_exposure_ev_ = std::max(-3.0f, raw_exposure_ev_ - 0.25f);
        raw_look_dirty_ = true;
      }
      ImGui::SameLine(0, 4 * sc);
      ImGui::SetCursorPosY(y0);
      ImGui::PushFont(fonts().mono, size::Small);
      float ev_pad_y = std::max(1.0f, (ctrl_h - ImGui::GetTextLineHeight()) * 0.5f);
      ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {6 * sc, ev_pad_y});
      ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6 * sc);
      ImGui::SetNextItemWidth(ev_w);
      if (ImGui::DragFloat("##ev", &raw_exposure_ev_, 0.05f, -3.0f, 4.0f, "%+.2f EV")) raw_look_dirty_ = true;
      ImGui::PopStyleVar(2);
      ImGui::PopFont();
      if (ImGui::IsItemHovered()) Tooltip(lb::ui::tr("Drag sideways, or use - and +", "向左右拖曳，或按 - 和 +"));
      ImGui::SameLine(0, 4 * sc);
      ImGui::SetCursorPosY(y0);
      StripCell ev_plus[1] = {{"+", step_w, false, false, "Brighter preview (+0.25 EV)"}};
      if (draw_control_strip("##ev_plus", ev_plus, 1, ctrl_h, sc) == 0) {
        raw_exposure_ev_ = std::min(4.0f, raw_exposure_ev_ + 0.25f);
        raw_look_dirty_ = true;
      }
    };
    auto exposure_reset = [&] {
      if (std::fabs(raw_exposure_ev_) <= 0.01f) return;
      if (LinkButton(lb::ui::tr("Reset", "重設"), Icon::Refresh)) { raw_exposure_ev_ = 0.0f; raw_look_dirty_ = true; }
    };
    const float view_w = step_w * 4.4f;
    auto view_ctl = [&] {
      StripCell view_cells[2] = {
          {"LUT",   step_w * 2.0f, raw_view_mode_ == 0, false, "Rec.709 filmic preview LUT (L)"},
          {"V-Log", step_w * 2.4f, raw_view_mode_ == 1, false, "Flat Panasonic V-Log view (L)"},
      };
      int vm = draw_control_strip("##view_mode", view_cells, 2, ctrl_h, sc);
      if ((vm == 0 || vm == 1) && raw_view_mode_ != vm) {
        raw_view_mode_ = vm;
        raw_look_dirty_ = true;
      }
    };
    auto wb_ctl = [&](float w) {
      ImGui::PushFont(fonts().body, size::Small);
      float cb_pad_y = std::max(1.0f, (ctrl_h - ImGui::GetTextLineHeight()) * 0.5f);
      ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {10 * sc, cb_pad_y});
      ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6 * sc);
      ImGui::SetNextItemWidth(w);
      static const char* kWbOpts[] = {"Daylight", "Tungsten", "Auto WB"};
      if (ImGui::Combo("##wb", &raw_wb_preset_, kWbOpts, 3)) raw_look_dirty_ = true;
      ImGui::PopStyleVar(2);
      ImGui::PopFont();
    };
    // De-band: does something where the steps are coarser than the noise (LOG7/LOG6, LOG8
    // highlights, 10-bit linear shadows, S5RAW2 at a high k)
    const float deband_w = step_w * 3.6f;
    auto deband_ctl = [&] {
      StripCell db[2] = {
          {"Off", step_w * 1.8f, !raw_deband_, false, "Show the recorded codes as they are"},
          {"On",  step_w * 1.8f, raw_deband_, false,
           "Smooths steps that are coarser than the sensor noise (LOG7/LOG6 and 10-bit linear shadows, "
           "S5RAW2 when AUTO went to a high k): every pixel stays inside the value range its recorded "
           "code stands for. Shown on paused frames and used for the CinemaDNG export."},
      };
      int d = draw_control_strip("##deband", db, 2, ctrl_h, sc);
      if ((d == 0 || d == 1) && raw_deband_ != (d == 1)) {
        raw_deband_ = d == 1;
        settings_.raw_deband = raw_deband_;
        save_settings();
        raw_look_dirty_ = true;
      }
    };

    if (compact_) {
      // label ............ control
      auto row = [&](const char* label, float ctl_w, const std::function<void()>& ctl,
                     const std::function<void()>& after_label = {}) {
        float y0 = ImGui::GetCursorPosY();
        ImGui::SetCursorPosY(y0 + (ctrl_h - ImGui::GetTextLineHeight()) * 0.5f);
        ImGui::TextUnformatted(label);
        if (after_label) {
          ImGui::SameLine(0, 10 * sc);
          ImGui::SetCursorPosY(y0 + (ctrl_h - ImGui::GetFrameHeight()) * 0.5f);
          after_label();
        }
        ImGui::SameLine();
        RightAlign(ctl_w);
        ImGui::SetCursorPosY(y0);
        ctl();
        ImGui::SetCursorPosY(y0 + ctrl_h + 10 * sc);
      };
      row(lb::ui::tr("Exposure", "曝光"), exposure_w, exposure_ctl, exposure_reset);
      row("View", view_w, view_ctl);
      float wb_w = std::min(150 * sc, ImGui::GetContentRegionAvail().x * 0.5f);
      row(lb::ui::tr("White balance", "白平衡"), wb_w, [&] { wb_ctl(wb_w); });
      if (can_deband) row("De-band", deband_w, deband_ctl);
    } else if (ImGui::BeginTable("##grade", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX)) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      SectionLabel(lb::ui::tr("EXPOSURE", "曝光"));
      {
        float y0 = ImGui::GetCursorPosY();
        exposure_ctl();
        if (std::fabs(raw_exposure_ev_) > 0.01f) {
          ImGui::SameLine(0, 8 * sc);
          ImGui::SetCursorPosY(y0 + (ctrl_h - ImGui::GetFrameHeight()) * 0.5f);
          exposure_reset();
        }
      }
      ImGui::TableNextColumn();
      SectionLabel(lb::ui::tr("VIEW", "檢視"));
      view_ctl();

      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      VSpace(4);
      SectionLabel(lb::ui::tr("WHITE BALANCE", "白平衡"));
      wb_ctl(std::min(ImGui::GetContentRegionAvail().x, 180 * sc));
      ImGui::TableNextColumn();
      if (can_deband) {
        VSpace(4);
        SectionLabel(lb::ui::tr("DE-BAND", "減少條紋"));
        deband_ctl();
      }
      ImGui::EndTable();
    }
    VSpace(8);
    draw_luma_histogram(raw_hist_plot_, raw_preview_.clipped_pct, ImGui::GetContentRegionAvail().x, 52 * sc, sc);
    EndCard();
  }

  if (panel == 1) {
    SectionLabel(lb::ui::tr("CLIP LIBRARY", "片段庫"));
    BeginCard("raw_lib", {0, 0});
    {
      float ib = TouchSize(ImGui::GetFrameHeight() / sc);
      float y0 = ImGui::GetCursorPosY();
      ImGui::SetCursorPosY(y0 + (ib - ImGui::GetFrameHeight()) * 0.5f);
      if (SecondaryButton(compact_ ? lb::ui::tr("Open file", "開啟檔案") : lb::ui::tr("Open .BIN...", "開啟 .BIN…"), {0, 0}, !busy())) pick_raw_clip();
      ImGui::SameLine(0, 6 * sc);
      ImGui::SetCursorPosY(y0);
      ImGui::SetCursorPosY(y0 + (ib - ImGui::GetFrameHeight()) * 0.5f);
      if (IconTextButton(user_scan_ ? lb::ui::tr("Looking", "搜尋中") : lb::ui::tr("Rescan", "重新掃描"), Icon::Refresh, 0, !user_scan_)) scan_cards(false);
      if (ImGui::IsItemHovered()) Tooltip(lb::ui::tr("Look for clips again", "重新搜尋片段"));
      if (card) {
        std::string lbl = "Card: " + card->vol.label;
        ImGui::PushFont(fonts().body, size::Small);
        float w = ImGui::CalcTextSize(lbl.c_str()).x;
        ImGui::PopFont();
        if (ImGui::GetItemRectMax().x + 12 * sc + w <= RightEdge()) {
          ImGui::SameLine(0, 12 * sc);
          ImGui::SetCursorPosY(y0 + (ib - ImGui::GetTextLineHeight()) * 0.5f);
          TextSmallDim("%s", lbl.c_str());
        }
      }
    }
    if (!raw_clip_error_.empty()) {
      VSpace(4);
      TextColored(col::Bad, "%s", raw_clip_error_.c_str());
    }
    VSpace(6);
    if (sd_clips && !sd_clips->empty()) {
      // Deterministic table height — ZERO ScrollY feedback loop, ZERO sliced header row!
      bool need_scroll = sd_clips->size() > 6;
      ImGuiTableFlags kTbl = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                             ImGuiTableFlags_SizingStretchProp |
                             (need_scroll ? ImGuiTableFlags_ScrollY : ImGuiTableFlags_None);
      float tbl_h = need_scroll ? 180.0f * sc : 0.0f;
      // A phone shows clip, codec and size; raster and frame rate are in Details.
      const bool slim = compact_;
      // Rows fit the tick box; cells are centred on them.
      float row_h = TouchUi() ? 40 * sc : ImGui::GetFrameHeight() + 2 * sc;
      if (need_scroll) tbl_h = (row_h > 0 ? row_h + 2 * sc : 26 * sc) * 6.5f;
      // Ticked clips are what "Export selected" writes; a row click still opens the clip.
      std::erase_if(raw_export_sel_, [&](const std::string& p) {
        return std::none_of(sd_clips->begin(), sd_clips->end(), [&](const RawClipInfo& c) { return c.path.string() == p; });
      });
      // The first column has no outer padding: keep the box off the table's clipped edge.
      const float sel_w = ImGui::GetFrameHeight() + 16 * sc;
      if (ImGui::BeginTable("##clips_tbl", slim ? 4 : 6, kTbl, {0, tbl_h})) {
        if (need_scroll) ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("##sel",  ImGuiTableColumnFlags_WidthFixed, sel_w);
        ImGui::TableSetupColumn("Clip",   ImGuiTableColumnFlags_WidthStretch, 1.25f);
        if (!slim) ImGui::TableSetupColumn("Raster", ImGuiTableColumnFlags_WidthStretch, 1.35f);
        ImGui::TableSetupColumn(lb::ui::tr("Codec", "編解碼"),  ImGuiTableColumnFlags_WidthStretch, 1.15f);
        if (!slim) ImGui::TableSetupColumn("FPS",    ImGuiTableColumnFlags_WidthFixed, 56 * sc);
        ImGui::TableSetupColumn("Size",   ImGuiTableColumnFlags_WidthFixed, 82 * sc);
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < sd_clips->size(); ++i) {
          const auto& cl = (*sd_clips)[i];
          bool is_open = (raw_clip_ && raw_clip_->info.path == cl.path);
          ImGui::TableNextRow();
          if (is_open) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, accent_alpha(28));
          ImGui::TableSetColumnIndex(1);
          ImGui::PushFont(is_open ? fonts().bold : fonts().body, size::Small);
          char sel_lbl[32];
          std::snprintf(sel_lbl, sizeof sel_lbl, "##c%zu", i);
          const ImVec2 name_at = ImGui::GetCursorPos();
          const float text_h = ImGui::GetFontSize() * 1.2f;  // every cell is in the small size
          if (ImGui::Selectable(sel_lbl, is_open,
                                ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap, {0, row_h})) {
            open_raw_clip(cl.path);
          }
          ImGui::SameLine(0, 0);
          ImGui::SetCursorPos({name_at.x, name_at.y + (row_h - text_h) * 0.5f});
          ImGui::TextUnformatted(cl.name.c_str());
          ImGui::PopFont();
          // Other cells: text centered on the (taller, on touch) row.
          auto cell = [&](int col_idx) {
            ImGui::TableSetColumnIndex(col_idx);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (row_h - text_h) * 0.5f);
          };
          int ci = 2;
          if (!slim) {
            cell(ci++);
            ImGui::PushFont(fonts().mono, size::Small);
            ImGui::Text("%ux%u (%uf)", cl.width, cl.height, static_cast<unsigned>(cl.frame_count));
            ImGui::PopFont();
          }
          cell(ci++);
          ImGui::PushFont(fonts().body, size::Small);
          ImGui::TextUnformatted(cl.codec_name.c_str());
          ImGui::PopFont();
          if (!slim) {
            cell(ci++);
            char fps_s[16];
            std::snprintf(fps_s, sizeof fps_s, "%.1f", cl.fps_measured);
            right_aligned_mono(fps_s);
          }
          cell(ci++);
          right_aligned_mono(human_bytes(cl.file_bytes).c_str());
          // The tick box comes last: a framed widget lowers the text baseline of later cells.
          ImGui::TableSetColumnIndex(0);
          {
            const std::string key = cl.path.string();
            bool ticked = raw_export_sel_.count(key) > 0;
            ImGui::SetCursorPos({ImGui::GetCursorPosX() + std::max(4 * sc, (ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight()) * 0.5f),
                                 ImGui::GetCursorPosY() + (row_h - ImGui::GetFrameHeight()) * 0.5f});
            char cb_id[32];
            std::snprintf(cb_id, sizeof cb_id, "##sel%zu", i);
            if (ImGui::Checkbox(cb_id, &ticked)) {
              if (ticked) raw_export_sel_.insert(key);
              else raw_export_sel_.erase(key);
            }
            if (ImGui::IsItemHovered()) Tooltip(lb::ui::tr("Tick clips to export several at once", "勾選多個片段以批次匯出"));
          }
        }
        ImGui::EndTable();
      }
      // Batch: every clip on the card, whole, in the format chosen under Export.
      VSpace(6);
      auto jv = jobs_.view();
      const bool batch_running = jv.busy && jv.title.rfind("Exporting CinemaDNG (", 0) == 0 &&
                                 jv.title.find(" clips)") != std::string::npos;
      if (batch_running) {
        std::string st = jv.stage.empty() ? "Starting..." : jv.stage;
        TextSmallDim("%s", st.c_str());
        VSpace(3);
        Progress(jv.fraction, {ImGui::GetContentRegionAvail().x, 8 * sc});
        VSpace(4);
        if (SecondaryButton(lb::ui::tr("Cancel Export", "取消匯出"), {0, 0})) jobs_.cancel();
      } else {
        // The ticked clips in list order, or all of them when none is ticked.
        std::vector<RawClipInfo> batch;
        for (const auto& c : *sd_clips)
          if (raw_export_sel_.empty() || raw_export_sel_.count(c.path.string())) batch.push_back(c);
        const bool some = !raw_export_sel_.empty();
        char lbl[64];
        if (some) std::snprintf(lbl, sizeof lbl, "Export %zu selected clip%s...", batch.size(), batch.size() == 1 ? "" : "s");
        else std::snprintf(lbl, sizeof lbl, "Export all %zu clips...", batch.size());
        const char* why = busy() ? "Wait for the current job to finish" : nullptr;
        if (PrimaryButton(lbl, {ImGui::GetContentRegionAvail().x, 0}, !why))
          export_raw_batch(batch, raw_export_options(true));
        if (ImGui::IsItemHovered())
          Tooltip("Pick a folder once: each clip goes into its own <clip>_CinemaDNG folder there, in the "
                  "format set under Export. Clips already exported to that folder are skipped, so after "
                  "shooting more, run it again to add only the new ones.");
#ifdef __ANDROID__
        VSpace(4);
        if (SecondaryButton(some ? lb::ui::tr("Export selected to Downloads", "將選取片段匯出至下載資料夾") : lb::ui::tr("Export all to Downloads", "將所有片段匯出至下載資料夾"),
                            {ImGui::GetContentRegionAvail().x, 0}, !why, why))
          export_raw_batch(batch, raw_export_options(true), "/downloads/Lightbulb");
#endif
        VSpace(2);
        if (some) {
          if (LinkButton(lb::ui::tr("Clear selection", "清除選取"), Icon::Close)) raw_export_sel_.clear();
        } else {
          TextSmallDim(lb::ui::tr("Tick clips in the list to export only those.", "勾選清單中的片段，只匯出選取項目。"));
        }
        const char* fmt = raw_export_dng_bits_ == 16 ? "16-bit" :
                          raw_export_dng_bits_ == 8  ? "8-bit LOG" :
                          raw_export_dng_lj92_ ? (raw_export_dng_bits_ == 10 ? "10-bit LJ92" : "12-bit LJ92")
                                               : "12-bit packed";
        VSpace(2);
        TextSmallDim("Whole clips as %s%s%s%s", fmt, raw_export_audio_ ? ", with audio" : "",
                     raw_deband_ ? ", de-banded" : "",
                     settings_.raw_export_antialias == 2   ? ", anti-alias strong"
                     : settings_.raw_export_antialias == 1 ? ", anti-alias light"
                                                           : "");
        if (!raw_batch_note_.empty()) {
          VSpace(2);
          TextColored(col::Ok, "%s", raw_batch_note_.c_str());
        }
      }
    } else {
      TextSmallWrappedDim(lb::ui::tr("No RAW*.BIN clips on SD card yet. Record on camera in Lightbulb OS -> RAW VIDEO, or click Open .BIN...", "SD 卡上沒有 RAW*.BIN 片段。請在相機的 Lightbulb OS → RAW 錄影中錄製，或選擇開啟 .BIN 檔案。"));
    }
    EndCard();
  }

  if (panel == 2 && raw_clip_) {
    SectionLabel("DAVINCI RESOLVE CINEMADNG 1.4");
    BeginCard("raw_exp", {0, 0});
    if (raw_clip_) {
      const auto& info = raw_clip_->info;
      int n_sel = std::max(1, raw_trim_out_ - raw_trim_in_ + 1);
      double bpp_est = raw_export_dng_lj92_
                           ? (raw_export_dng_bits_ == 10 ? 0.42 : 0.58)
                           : (raw_export_dng_bits_ == 8 ? 1.0 : (raw_export_dng_bits_ == 12 ? 1.5 : 2.0));
      uint64_t est_bytes = static_cast<uint64_t>(static_cast<double>(n_sel) * info.width * info.height * bpp_est);

      if (ImGui::BeginTable("##exp_spec", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoPadOuterX)) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn(); TextSmallDim(lb::ui::tr("Trim Range", "裁切範圍"));
        ImGui::TableNextColumn();
        char rng[48];
        std::snprintf(rng, sizeof rng, "%d – %d (%d f)", raw_trim_in_, raw_trim_out_, n_sel);
        right_aligned_mono(rng);
        ImGui::TableNextRow();
        ImGui::TableNextColumn(); TextSmallDim(lb::ui::tr("Est. Output", "預估輸出大小"));
        ImGui::TableNextColumn();
        std::string osz = "~" + human_bytes(est_bytes);
        right_aligned_mono(osz.c_str());
        ImGui::EndTable();
      }
      VSpace(6);

      static const char* kFpsLabels[] = {
          "Auto (measured / snap)",
          "23.976 fps (24000/1001)",
          "24.000 fps (24/1)",
          "25.000 fps (25/1)",
          "29.970 fps (30000/1001)",
          "30.000 fps (30/1)",
      };
      TextSmallDim(lb::ui::tr("Export Frame Rate", "匯出影格率"));
      if (ImGui::IsItemHovered()) Tooltip(lb::ui::tr("Sets CinemaDNG TIFF FrameRate tag (51044) read by DaVinci Resolve", "設定 DaVinci Resolve 讀取的 CinemaDNG TIFF 影格率標籤（51044）。"));
      ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
      ImGui::Combo("##exp_fps", &raw_export_fps_idx_, kFpsLabels, 6);

      // Audio sidecar row (auto-detected RAWnnn.WAV or user-attached external WAV)
      fs::path active_wav = !raw_attached_wav_.empty() ? raw_attached_wav_ : info.audio_wav_path;
      double clip_fps = info.fps_measured > 0.5 ? info.fps_measured : 24.0;
      double clip_sec = raw_clip_->frames.size() >= 2 ? static_cast<double>(raw_clip_->frames.size() - 1) / clip_fps : 0.0;
      ImGui::AlignTextToFramePadding();
      if (info.audio_in_clip && raw_attached_wav_.empty()) {
        TextColored(col::Ok, "Audio: in clip (48 kHz%s)", info.audio_gaps ? ", with gaps" : "");
      } else if (!active_wav.empty()) {
        TextColored(col::Ok, "Audio: %s", display_file_name(active_wav.filename().string()).c_str());
        ImGui::SameLine(0, 8 * sc);
        if (!raw_attached_wav_.empty() && LinkButton("Clear")) {
          raw_attached_wav_.clear();
          raw_load_audio_async(info.audio_wav_path, clip_sec);
        }
      } else {
        TextSmallDim(lb::ui::tr("Audio: none", "沒有音訊"));
        ImGui::SameLine(0, 8 * sc);
        if (LinkButton(lb::ui::tr("Attach .WAV...", "附加 .WAV…"))) {
          show_dialog(false, [clip_sec](App& a, std::string p) {
            if (!p.empty()) {
              a.raw_attached_wav_ = fs::path(p);
              a.raw_load_audio_async(a.raw_attached_wav_, clip_sec);
            }
          });
        }
      }

      VSpace(4);
      if (SwitchRow(lb::ui::tr("Write audio (.wav)", "寫入音訊 (.wav)"), &raw_export_audio_)) {
        settings_.raw_export_audio = raw_export_audio_;
        save_settings();
      }
      if (ImGui::IsItemHovered()) Tooltip(lb::ui::tr("Cut to the exported frames, sample-aligned to the first one", "將音訊裁切至匯出範圍，並將取樣對齊至第一格。"));
      if (SwitchRow(lb::ui::tr("Fill dropped frames", "填補掉格"), &raw_export_fill_gaps_)) {
        settings_.raw_export_fill_gaps = raw_export_fill_gaps_;
        save_settings();
      }
      if (ImGui::IsItemHovered()) Tooltip(lb::ui::tr("Repeats the previous frame where the camera dropped one, so picture and sound stay in sync", "掉格時重複上一格，讓畫面與聲音保持同步。"));

      // ISO as shot: what the RAW module's ISO setting recorded in the clip, unless set here.
      VSpace(6);
      TextSmallDim(lb::ui::tr("ISO as shot (metadata)", "拍攝 ISO（中繼資料）"));
      if (ImGui::IsItemHovered())
        Tooltip("Written into every DNG (EXIF ISOSpeedRatings) so Resolve and other tools show it. "
                "\"As recorded\" uses the ISO Lightbulb read from the camera (or the RAW module's manual "
                "ISO) when the clip was shot; older clips have none. Pick a value to override it. "
                "It does not change the picture.");
      {
        // A choice, so a segmented control like the other toggles (white fill means an action).
        char rec_lbl[32];
        if (raw_clip_ && raw_clip_->iso)
          std::snprintf(rec_lbl, sizeof rec_lbl, compact_ ? "Clip (%u)" : "As recorded (%u)", static_cast<unsigned>(raw_clip_->iso));
        else
          std::snprintf(rec_lbl, sizeof rec_lbl, compact_ ? "Clip" : "As recorded");
        int& iso = settings_.raw_export_iso;
        int idx = raw_iso_other_ || (iso > 0 && iso != 640 && iso != 4000) ? 3 : iso == 640 ? 1 : iso == 4000 ? 2 : 0;
        if (Segmented("##iso", {rec_lbl, "640", "4000", "Other"}, &idx, -1)) {
          raw_iso_other_ = idx == 3;
          if (idx < 3) iso = idx == 1 ? 640 : idx == 2 ? 4000 : 0;
          save_settings();
        }
        if (idx == 3) {
          VSpace(4);
          ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x, 200 * sc));
          char other[12] = "";
          if (iso > 0) std::snprintf(other, sizeof other, "%d", iso);
          if (ImGui::InputTextWithHint("##iso_other", "ISO, e.g. 1250", other, sizeof other, ImGuiInputTextFlags_CharsDecimal)) {
            iso = std::clamp(std::atoi(other), 0, 409600);
            save_settings();
          }
        }
      }

      // Anti-alias: the S5 II has no optical low-pass filter; binned readouts alias on fine detail.
      VSpace(6);
      TextSmallDim(lb::ui::tr("Anti-alias (stair steps, false colour)", "反鋸齒（減少鋸齒與偽色）"));
      if (ImGui::IsItemHovered())
        Tooltip("The S5 II has no optical low-pass filter, so fine detail (cranes, wires, scaffolding, "
                "fabric) folds back as stair-stepped diagonals, false lines and coloured fringes that "
                "crawl when anything moves.\n"
                "Light: removes the false colour and most of the stair steps, a little softer at the "
                "finest detail. Strong: smooth edges like a camera with a low-pass filter, visibly softer.\n"
                "Only detail above the sensor noise is touched: skies, flat areas and grain stay as "
                "recorded. Shown on paused frames (zoom in to judge it). Not for 8-bit LOG.");
      {
        int& aa = settings_.raw_export_antialias;
        if (Segmented("##aa", {"Off", "Light", "Strong"}, &aa, -1)) {
          save_settings();
          raw_look_dirty_ = true;
        }
      }

      VSpace(6);
      TextSmallDim(lb::ui::tr("Folder name", "資料夾名稱"));
      if (ImGui::IsItemHovered()) Tooltip("{clip} becomes the clip name, e.g. RAW028. An existing folder is never written into: _2, _3 ... is added.");
      {
        char fbuf[128];
        std::snprintf(fbuf, sizeof fbuf, "%s", settings_.raw_export_folder.c_str());
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
        if (ImGui::InputTextWithHint("##exp_folder", "{clip}_CinemaDNG", fbuf, sizeof fbuf)) {
          settings_.raw_export_folder = fbuf;
          save_settings();
        }
      }
      VSpace(6);
      {
        const double mpx = static_cast<double>(info.width) * info.height / 1e6;
        // Short names in the box (they fit a phone), what each one is for in the list.
        static const char* kDepth[] = {"12-bit lossless (LJ92)", "10-bit lossless (LJ92)", "12-bit uncompressed",
                                       "16-bit uncompressed", "8-bit LOG + table"};
        static const char* kDepthWhy[] = {"Blackmagic CinemaDNG", "smallest; exact for LOSSLESS10", "packed",
                                          "opens everywhere", "LOG codes as recorded"};
        const double kMb[] = {mpx * 0.58, mpx * 0.42, mpx * 1.5, mpx * 2.0, mpx};
        int di = 0;
        if (raw_export_dng_lj92_ && raw_export_dng_bits_ == 12) di = 0;
        else if (raw_export_dng_lj92_ && raw_export_dng_bits_ == 10) di = 1;
        else if (!raw_export_dng_lj92_ && raw_export_dng_bits_ == 12) di = 2;
        else if (!raw_export_dng_lj92_ && raw_export_dng_bits_ == 16) di = 3;
        else if (!raw_export_dng_lj92_ && raw_export_dng_bits_ == 8) di = 4;
        TextSmallDim(lb::ui::tr("CinemaDNG Format", "CinemaDNG 格式"));
        if (ImGui::IsItemHovered())
          Tooltip("12-bit and 10-bit store a noise-matched curve with a LinearizationTable instead of cutting the "
                  "linear values, so the shadows keep their gradation: a 12-bit step is a fifth of the sensor "
                  "noise, a 10-bit step under it.\n"
                  "12-bit LJ92: Lossless JPEG (TIFF Compression 7), the Blackmagic CinemaDNG format, 50-70%% smaller.\n"
                  "10-bit LJ92: smallest; LOSSLESS10 recordings stay exactly as recorded unless de-banded.\n"
                  "12-bit packed: uncompressed, 25%% smaller than 16-bit.\n"
                  "16-bit uncompressed: linear, opens everywhere.\n"
                  "8-bit LOG + table (legacy LOG clips only): LOG8/7/6 codes as recorded.");
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
        char preview[96];
        std::snprintf(preview, sizeof preview, "%s  ~%.1f MB/f", kDepth[di], kMb[di]);
        bool picked = false;
        // 8-bit LOG + table only fits the legacy LOG codecs (LOG8/9 DPCM, LOG8 fast, LOG7, LOG6).
        const uint8_t cc = info.codec_id;
        const bool log_clip = cc == 3 || cc == 4 || cc == 5 || cc == 7 || cc == 8;
        if (ImGui::BeginCombo("##dng_bits", preview)) {
          for (int i = 0; i < 5; ++i) {
            if (i == 4 && !log_clip && di != 4) continue;
            char item[128];
            std::snprintf(item, sizeof item, "%s\n%s, ~%.1f MB/f", kDepth[i], kDepthWhy[i], kMb[i]);
            if (ImGui::Selectable(item, di == i)) { di = i; picked = true; }
          }
          ImGui::EndCombo();
        }
        if (picked) {
          if (di == 0)      { raw_export_dng_bits_ = 12; raw_export_dng_lj92_ = true; }
          else if (di == 1) { raw_export_dng_bits_ = 10; raw_export_dng_lj92_ = true; }
          else if (di == 2) { raw_export_dng_bits_ = 12; raw_export_dng_lj92_ = false; }
          else if (di == 3) { raw_export_dng_bits_ = 16; raw_export_dng_lj92_ = false; }
          else              { raw_export_dng_bits_ = 8;  raw_export_dng_lj92_ = false; }
          settings_.raw_export_dng_bits = raw_export_dng_bits_;
          settings_.raw_export_dng_lj92 = raw_export_dng_lj92_;
          save_settings();
        }
      }
      VSpace(6);
      auto jv = jobs_.view();
      bool exporting_raw = jv.busy && jv.title.rfind("Exporting CinemaDNG", 0) == 0;
      if (exporting_raw) {
        std::string st = jv.stage.empty() ? "Decoding Bayer frames..." : jv.stage;
        if (jv.fraction >= 0.0f) st += "  (" + std::to_string(int(jv.fraction * 100.0f)) + "%)";
        TextSmallDim("%s", st.c_str());
        VSpace(3);
        Progress(jv.fraction, {ImGui::GetContentRegionAvail().x, 8 * sc});
        VSpace(4);
        if (SecondaryButton(lb::ui::tr("Cancel Export", "取消匯出"), {0, 0})) jobs_.cancel();
      } else {
        // Where the sequence goes, in words: the button labels alone did not tell the two apart.
        std::string folder = cinemadng_folder_name(settings_.raw_export_folder, info.stem);
#ifdef __ANDROID__
        if (PrimaryButton(lb::ui::tr("Export to Downloads", "匯出至下載資料夾"), {ImGui::GetContentRegionAvail().x, 0}, !busy()))
          export_raw_clip(info, raw_export_options(false), "/downloads/Lightbulb");
        TextSmallWrappedDim(lb::ui::tr("Saves Download/Lightbulb/%s on the phone.", "儲存到手機的 Download/Lightbulb/%s。"), folder.c_str());
        VSpace(4);
        if (SecondaryButton(lb::ui::tr("Export to another folder...", "匯出至其他資料夾…"), {ImGui::GetContentRegionAvail().x, 0}, !busy()))
          export_raw_clip(info, raw_export_options(false));
#else
        if (PrimaryButton(lb::ui::tr("Export to folder...", "匯出至資料夾…"), {ImGui::GetContentRegionAvail().x, 0}, !busy()))
          export_raw_clip(info, raw_export_options(false));
        TextSmallWrappedDim(lb::ui::tr("Asks for a folder, then writes %s into it (adds _2, _3 ... if that name is taken).", "選擇資料夾後會在其中建立 %s。若名稱已存在，會加上 _2、_3 等後綴。"), folder.c_str());
#endif
      }

      if (last_raw_export_) {
        VSpace(4);
        TextColored(col::Ok, "Exported %u f (%d/%d fps%s, %s)",
                    static_cast<unsigned>(last_raw_export_->frames_exported),
                    last_raw_export_->fps_num, last_raw_export_->fps_den,
                    last_raw_export_->audio_copied ? " + WAV" : "",
                    human_bytes(last_raw_export_->bytes_written).c_str());
        if (last_raw_export_->frames_repeated > 0)
          TextSmallWrappedDim("%u dropped frame%s filled with the previous frame, so the sequence keeps real time.",
                              static_cast<unsigned>(last_raw_export_->frames_repeated),
                              last_raw_export_->frames_repeated == 1 ? "" : "s");
        ImGui::SameLine(0, 8 * sc);
        std::string out = last_raw_export_->out_dir.generic_string();
        if (out.rfind("/downloads/", 0) == 0) out = "Download/" + out.substr(11);  // the phone's Download folder
        if (LinkButton(lb::ui::tr("Copy path", "複製路徑"), Icon::Copy)) copy_text(out, "CinemaDNG folder path");
      }
    } else {
      TextSmallWrappedDim("Select a clip from the library or open a .BIN file to configure and export a DaVinci Resolve-ready Panasonic DC-S5M2 CinemaDNG 1.4 sequence.");
    }
    EndCard();

#ifndef __ANDROID__
    // =========================================================================
    // 2B. VIRTUAL CINEMADNG MOUNT (Linux FUSE3 / macOS macFUSE / Windows WinFsp)
    // =========================================================================
    VSpace(10);
    SectionLabel(lb::ui::tr("VIRTUAL CINEMADNG MOUNT (ZERO DISK COPY)", "掛載虛擬 CINEMADNG（無須複製）"));
    BeginCard("raw_vdng", {0, 0});
    TextSmallWrappedDim("Mounts .BIN masters directly as virtual CinemaDNG folders + Broadcast WAVs so DaVinci Resolve grades straight from compact clips without duplicating DNGs on disk.");
    VSpace(6);
    {
      static const char* kVdngFmts[] = {
          "12-bit packed (fastest)",
          "12-bit lossless (LJ92)",
          "10-bit lossless (LJ92)",
          "16-bit uncompressed",
          "8-bit LOG + table",
      };
      TextSmallDim(lb::ui::tr("Virtual DNG Format", "虛擬 DNG 格式"));
      ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
      ImGui::Combo("##vdng_fmt", &vdng_format_idx_, kVdngFmts, 5);
    }
    VSpace(6);
    {
      fs::path src_dir;
      if (card) src_dir = card->vol.mount;
      else if (raw_clip_) src_dir = raw_clip_->info.path.parent_path();
      bool have_bin = !vdng_binary().empty();
#ifdef _WIN32
      if (!vdng_mounted_ && have_bin && !winfsp_installed()) {
        TextSmallWrappedDim("The virtual drive needs WinFsp, a free file system driver (winfsp.dev). Its installer asks for administrator rights.");
        VSpace(4);
        if (PrimaryButton(winfsp_busy_ ? "Downloading WinFsp" : "Install WinFsp", {ImGui::GetContentRegionAvail().x, 0}, !winfsp_busy_)) install_winfsp();
        have_bin = false;
      }
      const char* no_bin = have_bin || winfsp_installed() ? "lightbulb-vdng.exe is missing. Reinstall Lightbulb Studio with the setup."
                                                         : "Install WinFsp first";
#elif defined(__APPLE__)
      const char* no_bin = "lightbulb-vdng was not built (needs macFUSE)";
#else
      const char* no_bin = "lightbulb-vdng was not built (needs fuse3)";
#endif
      if (!vdng_mounted_) {
        const char* why = !have_bin ? no_bin
                        : src_dir.empty() ? "Insert SD card or open a .BIN clip first" : nullptr;
        float half = (ImGui::GetContentRegionAvail().x - 8 * sc) * 0.5f;
        bool row = half >= ButtonWidth(lb::ui::tr("Mount in folder...", "掛載至資料夾…"));
        float bw = row ? half : ImGui::GetContentRegionAvail().x;
#ifdef _WIN32
        fs::path def_mnt;  // a free drive letter
        const char* mount_lbl = "Mount as drive";
#else
        fs::path def_mnt = platform::data_dir() / "VirtualDNG";
        const char* mount_lbl = "Mount";
#endif
        if (PrimaryButton(mount_lbl, {bw, 0}, !why, why)) vdng_mount(src_dir, def_mnt);
#ifndef _WIN32
        if (ImGui::IsItemHovered() && !why) Tooltip(lb::ui::tr("Mounts at %s", "掛載於 %s"), def_mnt.string().c_str());
#endif
        if (row) ImGui::SameLine(0, 8 * sc);
        if (SecondaryButton(lb::ui::tr("Mount in folder...", "掛載至資料夾…"), {bw, 0}, !why, why)) {
          folder_picked([src_dir](App& a, std::string picked) {
            if (!picked.empty()) a.vdng_mount(src_dir, fs::path(picked));
          });
        }
      } else {
        TextColored(col::Ok, "Mounted: %s", vdng_mount_dir_.string().c_str());
        VSpace(4);
        if (PrimaryButton(lb::ui::tr("Open Mounted Folder", "開啟掛載資料夾"))) platform::reveal_in_file_manager(vdng_mount_dir_);
        Flow(ButtonWidth(lb::ui::tr("Copy Path", "複製路徑")));
        if (SecondaryButton(lb::ui::tr("Copy Path", "複製路徑"))) copy_text(vdng_mount_dir_.string(), "virtual DNG mount path");
        Flow(ButtonWidth(lb::ui::tr("Unmount", "卸載")));
        if (DangerButton(lb::ui::tr("Unmount", "卸載"))) vdng_unmount();
      }
      if (!vdng_status_.empty() && !vdng_mounted_) {
        VSpace(4);
        TextColored(col::Warn, "%s", vdng_status_.c_str());
      }
    }
    EndCard();
#endif

  }

  if (panel == 3 && raw_clip_) {
    if (raw_clip_) {
      const auto& info = raw_clip_->info;
      SectionLabel(lb::ui::tr("CLIP TELEMETRY & FRAME PACING ANALYSIS", "片段遙測與影格間隔分析"));
      BeginCard("raw_sci");

      if (ImGui::BeginTable("##sci_tbl", narrow_ ? 2 : 4, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
        auto kv = [&](const char* k, const char* v) {
          ImGui::TableNextColumn();
          TextSmallDim("%s", k);
          ImGui::TableNextColumn();
          ImGui::PushFont(fonts().mono, size::Small);
          ImGui::TextUnformatted(v);
          ImGui::PopFont();
        };
        char b1[48], b2[48], b3[48], b4[48], b5[48], b6[48], b7[48], b8[48];
        std::snprintf(b1, sizeof b1, "%u × %u (%s)", info.width, info.height, info.cfa_name.c_str());
        if (raw_clip_->iso)
          std::snprintf(b2, sizeof b2, "%s (%.1f:1) ISO %u", info.codec_name.c_str(), raw_clip_->compression_ratio,
                        static_cast<unsigned>(raw_clip_->iso));
        else
          std::snprintf(b2, sizeof b2, "%s (%.1f:1)", info.codec_name.c_str(), raw_clip_->compression_ratio);
        std::snprintf(b3, sizeof b3, "%.2f fps (snap %d/%d)", info.fps_measured, info.fps_num, info.fps_den);
        std::snprintf(b4, sizeof b4, "%.1f MB/s (%s)", raw_clip_->avg_mbps, human_bytes(info.file_bytes).c_str());
        // The frame header stores encode time in 16 bits: 65.5 ms means "65.5 ms or more".
        if (raw_clip_->max_encode_ms >= 65.5)
          std::snprintf(b5, sizeof b5, "%s%.1f / >65 ms", raw_clip_->avg_encode_ms >= 65.5 ? ">" : "", std::min(raw_clip_->avg_encode_ms, 65.5));
        else
          std::snprintf(b5, sizeof b5, "%.1f / %.1f ms", raw_clip_->avg_encode_ms, raw_clip_->max_encode_ms);
        std::snprintf(b6, sizeof b6, "%u (%u dropped)", static_cast<unsigned>(info.frame_count), static_cast<unsigned>(info.dropped));
        std::snprintf(b7, sizeof b7, "%u (16-bit LE)", static_cast<unsigned>(info.black_level));
        if (info.sensor_hz > 1.0) {
          std::snprintf(b8, sizeof b8, "%s   %.2f Hz   %s", info.mode_name.c_str(), info.sensor_hz,
                        (info.has_footer && !info.truncated) ? "CRC OK" : "Partial");
        } else {
          std::snprintf(b8, sizeof b8, "%s   %s", info.mode_name.c_str(),
                        (info.has_footer && !info.truncated) ? "CRC OK" : "Partial");
        }

        ImGui::TableNextRow();
        kv("Geometry / CFA", b1);
        kv(lb::ui::tr("Codec / Ratio", "編解碼／壓縮比"),  b2);
        ImGui::TableNextRow();
        kv("Frame Rate",     b3);
        kv("Bitrate / Size", b4);
        ImGui::TableNextRow();
        kv("Encode avg/max", b5);
        kv(lb::ui::tr("Frames", "影格"),         b6);
        ImGui::TableNextRow();
        kv("Black Level",    b7);
        kv("Capture / CRC",  b8);
        ImGui::EndTable();
      }

      if (!raw_dt_plot_.empty()) {
        VSpace(8);
        draw_pacing_figure(raw_dt_plot_, ImGui::GetContentRegionAvail().x, 92 * sc, sc, compact_);
      }

      if (!raw_clip_->sidecar_txt.empty()) {
        VSpace(6);
        if (DisclosureRow("Recording log (.TXT)", &raw_sidecar_open_)) {
          ImGui::PushFont(fonts().mono, size::Small);
          ImGui::TextWrapped("%s", raw_clip_->sidecar_txt.c_str());
          ImGui::PopFont();
          VSpace(4);
          if (LinkButton(lb::ui::tr("Copy log", "複製記錄"), Icon::Copy)) copy_text(raw_clip_->sidecar_txt, "RAW telemetry");
        }
      }
      EndCard();
    }

  }

  // SD card speed: with the clip details, or under the library while no clip is open.
  if (sd_bench && (panel == 3 || !raw_clip_)) {
    VSpace(10);
    draw_compact_sd_panel(*sd_bench, sc, narrow_, "raw_sd_compact");
  }
}

}  // namespace lb::ui

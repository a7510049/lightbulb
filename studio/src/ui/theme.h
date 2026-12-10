// AMOLED theme: true black background, a single warm accent, high-contrast text.
#pragma once

#include "imgui.h"

namespace lb::ui {

namespace col {
constexpr ImU32 Black = IM_COL32(0, 0, 0, 255);           // text on accent buttons, video backdrop
constexpr ImU32 Canvas = IM_COL32(0, 0, 0, 255);          // true black: pixels off on OLED
constexpr ImU32 Surface = IM_COL32(10, 10, 10, 255);      // cards
constexpr ImU32 SurfaceHi = IM_COL32(20, 20, 20, 255);    // hover on cards
constexpr ImU32 Control = IM_COL32(24, 24, 24, 255);      // secondary buttons, fields
constexpr ImU32 ControlHi = IM_COL32(36, 36, 36, 255);
constexpr ImU32 Line = IM_COL32(30, 30, 30, 255);         // hairlines
constexpr ImU32 Text = IM_COL32(240, 240, 240, 255);
constexpr ImU32 TextDim = IM_COL32(174, 174, 174, 255);     // WCAG AA (>8.5:1 on black)
constexpr ImU32 TextFaint = IM_COL32(130, 130, 130, 255);   // WCAG AA (>5.0:1 on black)
inline ImU32 Accent = IM_COL32(246, 246, 246, 255);         // set by set_accent_kelvin(); default is monochrome white (6500 K)
inline ImU32 AccentHover = IM_COL32(212, 212, 212, 255);
constexpr ImU32 Ok = IM_COL32(61, 220, 132, 255);
constexpr ImU32 Warn = IM_COL32(255, 159, 67, 255);
constexpr ImU32 Bad = IM_COL32(255, 84, 89, 255);
}  // namespace col

struct Fonts {
  ImFont* body = nullptr;
  ImFont* bold = nullptr;
  ImFont* mono = nullptr;
};
Fonts& fonts();

namespace size {
constexpr float Body = 16.f;
constexpr float Small = 13.5f;
constexpr float Title = 21.f;
constexpr float Hero = 27.f;
}  // namespace size

void load_fonts();
void apply_theme(float scale);

// Accent as a light temperature: low is candle orange, 6500 is white, high is bluish.
// A hand-tuned ramp rather than true blackbody colors, so every step looks clean on black.
constexpr float kKelvinMin = 1800.f, kKelvinMax = 10000.f, kKelvinDefault = 6500.f;
ImU32 kelvin_color(float k);
void set_accent_kelvin(float k);
ImU32 accent_alpha(int alpha);

// The interface size can't change in the middle of a frame: request it here and the
// main loop applies it before the next one. 0 = follow the display.
void request_scale(float scale);
bool take_scale_request(float* scale);

}  // namespace lb::ui

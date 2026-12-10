#include "ui/widgets.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

#include "imgui_internal.h"
#include "ui/theme.h"

namespace lb::ui {

static void vtext(ImU32 color, float size, ImFont* font, bool wrap, const char* fmt, va_list ap) {
  char buf[2048];
  std::vsnprintf(buf, sizeof buf, fmt, ap);
  ImGui::PushFont(font ? font : fonts().body, size);
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  if (wrap) ImGui::TextWrapped("%s", buf);
  else ImGui::TextUnformatted(buf);
  ImGui::PopStyleColor();
  ImGui::PopFont();
}

void Tooltip(const char* fmt, ...) {
  auto& io = ImGui::GetIO();
  if (io.MouseSource == ImGuiMouseSource_TouchScreen && (!io.MouseDown[0] || io.MouseDownDuration[0] < 0.5f)) return;
  va_list ap;
  va_start(ap, fmt);
  ImGui::SetTooltipV(fmt, ap);
  va_end(ap);
}

void Title(const char* t) {
  ImGui::PushFont(fonts().bold, size::Title);
  ImGui::TextWrapped("%s", t);
  ImGui::PopFont();
}

void Hero(const char* t, ImU32 color) {
  ImGui::PushFont(fonts().bold, size::Hero);
  ImGui::PushStyleColor(ImGuiCol_Text, color ? color : col::Text);
  ImGui::TextWrapped("%s", t);
  ImGui::PopStyleColor();
  ImGui::PopFont();
}

void TextDim(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vtext(col::TextDim, size::Body, nullptr, false, fmt, ap); va_end(ap); }
void TextSmallDim(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vtext(col::TextDim, size::Small, nullptr, false, fmt, ap); va_end(ap); }
void TextSmallWrappedDim(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vtext(col::TextDim, size::Small, nullptr, true, fmt, ap); va_end(ap); }
void TextWrappedDim(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vtext(col::TextDim, size::Body, nullptr, true, fmt, ap); va_end(ap); }
void TextColored(ImU32 c, const char* fmt, ...) { va_list ap; va_start(ap, fmt); vtext(c, size::Body, nullptr, true, fmt, ap); va_end(ap); }

void SectionLabel(const char* t) {
  ImGui::PushFont(fonts().bold, size::Small);
  ImGui::PushStyleColor(ImGuiCol_Text, col::TextDim);
  ImGui::TextUnformatted(t);
  ImGui::PopStyleColor();
  ImGui::PopFont();
}

static bool styled_button(const char* label, ImVec2 size, bool enabled, const char* why, ImU32 bg, ImU32 bg_hover,
                          ImU32 fg, ImU32 border) {
  // Disabled buttons recede: on black, a dimmed light fill would still be the brightest thing
  // on screen. Every tier looks the same when disabled: near-black, a hairline, faint text.
  if (!enabled) {
    bg = bg_hover = IM_COL32(12, 12, 12, 255);
    fg = IM_COL32(96, 96, 96, 255);
    border = IM_COL32(34, 34, 34, 255);
    ImGui::BeginDisabled();
    ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.f);  // the colors above are already dim
  }
  ImGui::PushStyleColor(ImGuiCol_Button, bg);
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, bg_hover);
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, bg_hover);
  ImGui::PushStyleColor(ImGuiCol_Text, fg);
  ImGui::PushStyleColor(ImGuiCol_Border, border);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, border ? 1.f : 0.f);
  ImGui::PushFont(fonts().bold, 0.f);
  bool r = ImGui::Button(label, size);
  ImGui::PopFont();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor(5);
  if (!enabled) {
    ImGui::PopStyleVar();
    ImGui::EndDisabled();
    if (why && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) Tooltip("%s", why);
  }
  return r && enabled;
}

bool PrimaryButton(const char* l, ImVec2 s, bool e, const char* w) {
  return styled_button(l, s, e, w, col::Accent, col::AccentHover, col::Black, 0);
}
bool SecondaryButton(const char* l, ImVec2 s, bool e, const char* w) {
  return styled_button(l, s, e, w, IM_COL32(18, 18, 18, 255), IM_COL32(34, 34, 34, 255), col::Text, IM_COL32(44, 44, 44, 255));
}
bool DangerButton(const char* l, ImVec2 s, bool e, const char* w) {
  return styled_button(l, s, e, w, IM_COL32(18, 18, 18, 255), IM_COL32(48, 16, 18, 255), col::Bad, IM_COL32(80, 28, 30, 255));
}

bool LinkButton(const char* label) {
  // A real button, so it works from the keyboard too.
  float base = ImGui::GetCurrentWindow()->DC.CurrLineTextBaseOffset;
  ImVec2 ts = ImGui::CalcTextSize(label);
  ImVec2 p = ImGui::GetCursorScreenPos();
  bool clicked = ImGui::InvisibleButton(label, {ts.x, ts.y + base});
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddText({p.x, p.y + base}, col::Accent, label);
  if (ImGui::IsItemHovered()) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    dl->AddLine({p.x, p.y + base + ts.y}, {p.x + ts.x, p.y + base + ts.y}, col::Accent);
  }
  return clicked;
}

bool KelvinSlider(const char* id, float* kelvin) {
  float sc = ImGui::GetStyle().FontScaleDpi;
  float w = ImGui::GetContentRegionAvail().x, h = ImGui::GetFrameHeight();
  ImVec2 p = ImGui::GetCursorScreenPos();
  for (int i : {ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive, ImGuiCol_SliderGrab, ImGuiCol_SliderGrabActive, ImGuiCol_Border})
    ImGui::PushStyleColor(ImGuiCol(i), ImVec4(0, 0, 0, 0));
  ImGui::SetNextItemWidth(w);
  bool changed = ImGui::SliderFloat(id, kelvin, kKelvinMin, kKelvinMax, "", ImGuiSliderFlags_AlwaysClamp);
  ImGui::PopStyleColor(6);
  if (changed) *kelvin = std::round(*kelvin / 50.f) * 50.f;
  auto* dl = ImGui::GetWindowDrawList();
  // Same travel as ImGui's grab, so the knob sits under the mouse.
  float inset = 2.f + ImGui::GetStyle().GrabMinSize * 0.5f;
  float x0 = p.x + inset, x1 = p.x + w - inset, cy = p.y + h * 0.5f, r = 5 * sc;
  constexpr int kSteps = 48;
  auto at = [&](int i) { return kKelvinMin + (kKelvinMax - kKelvinMin) * float(i) / kSteps; };
  dl->AddCircleFilled({x0, cy}, r, kelvin_color(kKelvinMin));
  dl->AddCircleFilled({x1, cy}, r, kelvin_color(kKelvinMax));
  for (int i = 0; i < kSteps; ++i) {
    ImU32 a = kelvin_color(at(i)), b = kelvin_color(at(i + 1));
    dl->AddRectFilledMultiColor({x0 + (x1 - x0) * i / kSteps, cy - r}, {x0 + (x1 - x0) * (i + 1) / kSteps, cy + r}, a, b, b, a);
  }
  float t = (std::clamp(*kelvin, kKelvinMin, kKelvinMax) - kKelvinMin) / (kKelvinMax - kKelvinMin);
  ImVec2 k{x0 + (x1 - x0) * t, cy};
  dl->AddCircleFilled(k, 11 * sc, col::Black);
  dl->AddCircleFilled(k, 9 * sc, kelvin_color(*kelvin));
  if (ImGui::IsItemHovered() || ImGui::IsItemActive()) dl->AddCircle(k, 12 * sc, IM_COL32_WHITE, 0, 1.5f * sc);
  return changed;
}

float CheckWidth(const char* label) { return 28 * ImGui::GetStyle().FontScaleDpi + ImGui::CalcTextSize(label).x; }

bool Check(const char* label, bool* on) {
  float sc = ImGui::GetStyle().FontScaleDpi, h = ImGui::GetFrameHeight(), b = 18 * sc;
  ImVec2 p = ImGui::GetCursorScreenPos();
  bool hit = ImGui::InvisibleButton(label, {CheckWidth(label), h});
  if (hit) *on = !*on;
  auto* dl = ImGui::GetWindowDrawList();
  ImVec2 a{p.x, p.y + (h - b) * 0.5f};
  bool hov = ImGui::IsItemHovered() || ImGui::IsItemFocused();
  dl->AddRectFilled(a, {a.x + b, a.y + b}, *on ? col::Accent : col::Control, 5 * sc);
  if (!*on) dl->AddRect(a, {a.x + b, a.y + b}, hov ? IM_COL32(120, 120, 120, 255) : IM_COL32(70, 70, 70, 255), 5 * sc);
  if (*on) {
    ImVec2 pts[3] = {{a.x + b * .24f, a.y + b * .52f}, {a.x + b * .43f, a.y + b * .70f}, {a.x + b * .77f, a.y + b * .32f}};
    dl->AddPolyline(pts, 3, col::Black, 0, 2.2f * sc);
  }
  dl->AddText({p.x + 28 * sc, p.y + (h - ImGui::GetTextLineHeight()) * 0.5f}, col::Text, label);
  return hit;
}

bool SwitchRow(const char* label, bool* on) {
  float sc = ImGui::GetStyle().FontScaleDpi, w = ImGui::GetContentRegionAvail().x;
  ImGui::PushFont(fonts().bold, 0);
  float sw = 36 * sc, sh = 20 * sc;
  float tw = w - sw - 16 * sc;
  float th = ImGui::CalcTextSize(label, nullptr, false, tw).y;
  float h = std::max(th, TouchUi() ? 44 * sc : 26 * sc);
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::PushID(label);
  bool hit = ImGui::InvisibleButton("switch", {w, h});
  ImGui::PopID();
  if (hit) *on = !*on;
  bool hov = ImGui::IsItemHovered() || ImGui::IsItemFocused();
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), {p.x, p.y + (h - th) * 0.5f}, col::Text, label, nullptr, tw);
  ImGui::PopFont();
  ImVec2 a{p.x + w - sw, p.y + (h - sh) * 0.5f};
  dl->AddRectFilled(a, {a.x + sw, a.y + sh}, *on ? (hov ? col::AccentHover : col::Accent) : (hov ? IM_COL32(66, 66, 66, 255) : IM_COL32(48, 48, 48, 255)), sh * 0.5f);
  dl->AddCircleFilled({*on ? a.x + sw - sh * 0.5f : a.x + sh * 0.5f, a.y + sh * 0.5f}, sh * 0.5f - 3 * sc, *on ? col::Black : IM_COL32(190, 190, 190, 255));
  if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  return hit;
}

void Dot(ImU32 color, float r, bool frame) {
  r *= ImGui::GetStyle().FontScaleDpi;
  ImVec2 p = ImGui::GetCursorScreenPos();
  float lh = ImGui::GetTextLineHeight();
  float h = frame ? std::max(ImGui::GetFrameHeight(), lh) : lh;
  if (frame) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    win->DC.CurrLineTextBaseOffset = std::max(win->DC.CurrLineTextBaseOffset, (h - lh) * 0.5f);
  }
  ImGui::GetWindowDrawList()->AddCircleFilled({p.x + r, p.y + h * 0.5f}, r, color);
  ImGui::Dummy({r * 2, h});
}

void Badge(const char* text, ImU32 color) {
  ImGui::PushFont(fonts().bold, size::Small);
  ImVec2 ts = ImGui::CalcTextSize(text);
  float sc = ImGui::GetStyle().FontScaleDpi;
  ImVec2 pad{8 * sc, 3 * sc};
  ImVec2 p = ImGui::GetCursorScreenPos();
  float line = ImGui::GetFrameHeight();
  float y = p.y + (line - (ts.y + pad.y * 2)) * 0.5f;
  ImGui::GetWindowDrawList()->AddText({p.x, y + pad.y}, color, text);  // colored text, no chip
  ImGui::Dummy({ts.x, line});
  ImGui::PopFont();
}

void Spinner(float radius, ImU32 color) {
  float sc = ImGui::GetStyle().FontScaleDpi;
  float r = radius * sc;
  float stroke = 2.5f * sc;
  float d = r * 2.f + stroke;
  float lh = ImGui::GetTextLineHeight();
  float h = std::max({ImGui::GetFrameHeight(), lh, d});
  // Align following SameLine() text vertically with the spinner's center on every row.
  ImGuiWindow* win = ImGui::GetCurrentWindow();
  win->DC.CurrLineTextBaseOffset = std::max(win->DC.CurrLineTextBaseOffset, (h - lh) * 0.5f);
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImVec2 c{p.x + d * 0.5f, p.y + h * 0.5f};
  float t = float(ImGui::GetTime()) * 6.f;
  auto* dl = ImGui::GetWindowDrawList();
  dl->PathArcTo(c, r, t, t + 4.4f, 24);
  dl->PathStroke(color ? color : col::Accent, 0, stroke);
  ImGui::Dummy({d, h});
}

void Progress(float f, ImVec2 size, const char* overlay) {
  ImVec2 p = ImGui::GetCursorScreenPos();
  float w = size.x > 0 ? size.x : ImGui::GetContentRegionAvail().x;
  float h = size.y > 0 ? size.y : 6 * ImGui::GetStyle().FontScaleDpi;
  auto* dl = ImGui::GetWindowDrawList();
  float r = 2 * ImGui::GetStyle().FontScaleDpi;
  dl->AddRectFilled(p, {p.x + w, p.y + h}, IM_COL32(30, 30, 30, 255), r);
  if (f < 0) {  // indeterminate: a sliding segment
    float t = float(std::fmod(ImGui::GetTime() * 0.8, 1.0));
    float seg = w * 0.3f;
    float x0 = p.x + (w + seg) * t - seg;
    dl->PushClipRect(p, {p.x + w, p.y + h}, true);
    dl->AddRectFilled({x0, p.y}, {x0 + seg, p.y + h}, col::Accent, r);
    dl->PopClipRect();
  } else {
    dl->AddRectFilled(p, {p.x + std::max(r * 2, w * std::min(f, 1.f)), p.y + h}, col::Accent, r);
  }
  ImGui::Dummy({w, h});
  if (overlay) TextSmallDim("%s", overlay);
}

bool BeginCard(const char* id, ImVec2 size, bool highlight) {
  float sc = ImGui::GetStyle().FontScaleDpi;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {18 * sc, 16 * sc});
  ImGui::PushStyleColor(ImGuiCol_Border, highlight ? accent_alpha(110) : col::Line);
  bool r = ImGui::BeginChild(id, size,
                             ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding |
                                 (size.y == 0 ? ImGuiChildFlags_AutoResizeY : 0),
                             ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();
  return r;
}
void EndCard() { ImGui::EndChild(); }

bool SegmentedTabs(const char* id, const std::vector<const char*>& labels, int* current, float height, float gap) {
  ImGui::PushID(id);
  bool changed = false;
  float sc = ImGui::GetStyle().FontScaleDpi;
  auto* dl = ImGui::GetWindowDrawList();
  ImGui::PushFont(fonts().bold, size::Body + 1);
  for (int i = 0; i < int(labels.size()); ++i) {
    if (i) ImGui::SameLine(0, gap > 0 ? gap : 28 * sc);
    ImVec2 ts = ImGui::CalcTextSize(labels[i]);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(i);
    // Switch on press for mouse, on release for touch (so horizontal tab swipes don't accidentally switch tabs).
    ImGuiButtonFlags flags = (ImGui::GetIO().MouseSource == ImGuiMouseSource_TouchScreen)
                                 ? static_cast<ImGuiButtonFlags>(ImGuiButtonFlags_None)
                                 : static_cast<ImGuiButtonFlags>(ImGuiButtonFlags_PressedOnClick);
    if (ImGui::InvisibleButton("tab", {ts.x, height}, flags)) { *current = i; changed = true; }
    bool hov = ImGui::IsItemHovered();
    ImGui::PopID();
    bool sel = *current == i;
    ImU32 c = sel ? col::Text : (hov ? IM_COL32(190, 190, 190, 255) : col::TextDim);
    dl->AddText({p.x, p.y + (height - ts.y) * 0.5f - 2 * sc}, c, labels[i]);
    if (sel) dl->AddRectFilled({p.x, p.y + height - 3 * sc}, {p.x + ts.x, p.y + height}, col::Accent, 2 * sc);
  }
  ImGui::PopFont();
  ImGui::PopID();
  return changed;
}

bool Segmented(const char* id, const std::vector<const char*>& labels, int* current, float width) {
  ImGui::PushID(id);
  float sc = ImGui::GetStyle().FontScaleDpi;
  auto* dl = ImGui::GetWindowDrawList();
  ImVec2 start = ImGui::GetCursorScreenPos();
  float pad = 4 * sc;
  float h = ImGui::GetFrameHeight();
  std::vector<float> widths;
  float total = pad;
  for (auto* l : labels) { widths.push_back(ImGui::CalcTextSize(l).x + 28 * sc); total += widths.back() + pad; }
  if (width < 0) width = ImGui::GetContentRegionAvail().x;
  if (width > total && !labels.empty()) {  // stretch: equal segments across the given width
    float each = (width - pad * float(labels.size() + 1)) / float(labels.size());
    float widest = *std::max_element(widths.begin(), widths.end());
    if (each >= widest) std::fill(widths.begin(), widths.end(), each);
    else {  // keep each label's room, share out the rest
      float extra = (width - total) / float(labels.size());
      for (auto& w : widths) w += extra;
    }
    total = width;
  }
  dl->AddRectFilled(start, {start.x + total, start.y + h + pad * 2}, IM_COL32(18, 18, 18, 255), 10 * sc);
  dl->AddRect(start, {start.x + total, start.y + h + pad * 2}, IM_COL32(44, 44, 44, 255), 10 * sc);
  bool changed = false;
  float x = start.x + pad;
  for (int i = 0; i < int(labels.size()); ++i) {
    ImGui::SetCursorScreenPos({x, start.y + pad});
    ImGui::PushID(i);
    if (ImGui::InvisibleButton("seg", {widths[i], h})) { *current = i; changed = true; }
    bool hov = ImGui::IsItemHovered();
    ImGui::PopID();
    bool sel = *current == i;
    if (sel) dl->AddRectFilled({x, start.y + pad}, {x + widths[i], start.y + pad + h}, IM_COL32(44, 44, 44, 255), 8 * sc);
    ImVec2 ts = ImGui::CalcTextSize(labels[i]);
    dl->AddText({x + (widths[i] - ts.x) * 0.5f, start.y + pad + (h - ts.y) * 0.5f},
                sel ? col::Text : (hov ? IM_COL32(200, 200, 200, 255) : col::TextDim), labels[i]);
    x += widths[i] + pad;
  }
  ImGui::SetCursorScreenPos(start);
  ImGui::Dummy({total, h + pad * 2});
  ImGui::PopID();
  return changed;
}

float RightAlign(float width) {
  float x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - width;
  ImGui::SetCursorPosX(x);
  return x;
}

float ButtonWidth(const char* label, float min_w) {
  ImGui::PushFont(fonts().bold, 0.f);
  const char* end = ImGui::FindRenderedTextEnd(label);
  float w = ImGui::CalcTextSize(label, end).x + ImGui::GetStyle().FramePadding.x * 2;
  ImGui::PopFont();
  return std::max(w, min_w);
}

float RightEdge() { return ImGui::GetCurrentWindowRead()->WorkRect.Max.x; }

void Flow(float next_w) {
  float right = RightEdge();
  float x = ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x;
  if (x + next_w <= right + 0.5f) ImGui::SameLine();
}

float TextWidth(const char* text, float size) {
  ImGui::PushFont(fonts().bold, size);
  float w = ImGui::CalcTextSize(text).x;
  ImGui::PopFont();
  return w;
}

// ---------------------------------------------------------------- icons and touch

static bool g_force_touch = false;
void ForceTouchUi(bool on) { g_force_touch = on; }

bool TouchUi() {
#ifdef __ANDROID__
  return true;
#else
  return g_force_touch || ImGui::GetIO().MouseSource == ImGuiMouseSource_TouchScreen;
#endif
}

float TouchSize(float desktop) {
  float sc = ImGui::GetStyle().FontScaleDpi;
  return (TouchUi() ? std::max(48.f, desktop) : desktop) * sc;
}

void DrawIcon(ImDrawList* dl, Icon icon, ImVec2 c, float s, ImU32 col) {
  float h = s * 0.5f;                       // half side
  float t = std::max(1.2f, s * 0.085f);     // stroke
  auto P = [&](float x, float y) { return ImVec2{c.x + x * h, c.y + y * h}; };  // -1..1 box
  switch (icon) {
    case Icon::None: break;
    case Icon::Play: dl->AddTriangleFilled(P(-0.55f, -0.75f), P(0.75f, 0.f), P(-0.55f, 0.75f), col); break;
    case Icon::Pause:
      dl->AddRectFilled(P(-0.6f, -0.7f), P(-0.15f, 0.7f), col, s * 0.05f);
      dl->AddRectFilled(P(0.15f, -0.7f), P(0.6f, 0.7f), col, s * 0.05f);
      break;
    case Icon::StepBack:
      dl->AddRectFilled(P(-0.62f, -0.6f), P(-0.42f, 0.6f), col);
      dl->AddTriangleFilled(P(0.55f, -0.6f), P(0.55f, 0.6f), P(-0.32f, 0.f), col);
      break;
    case Icon::StepFwd:
      dl->AddRectFilled(P(0.42f, -0.6f), P(0.62f, 0.6f), col);
      dl->AddTriangleFilled(P(-0.55f, -0.6f), P(0.32f, 0.f), P(-0.55f, 0.6f), col);
      break;
    case Icon::SkipBack:
      dl->AddRectFilled(P(-0.75f, -0.6f), P(-0.57f, 0.6f), col);
      dl->AddTriangleFilled(P(0.05f, -0.6f), P(0.05f, 0.6f), P(-0.52f, 0.f), col);
      dl->AddTriangleFilled(P(0.7f, -0.6f), P(0.7f, 0.6f), P(0.1f, 0.f), col);
      break;
    case Icon::SkipFwd:
      dl->AddRectFilled(P(0.57f, -0.6f), P(0.75f, 0.6f), col);
      dl->AddTriangleFilled(P(-0.05f, -0.6f), P(0.52f, 0.f), P(-0.05f, 0.6f), col);
      dl->AddTriangleFilled(P(-0.7f, -0.6f), P(-0.1f, 0.f), P(-0.7f, 0.6f), col);
      break;
    case Icon::Fullscreen:
    case Icon::ExitFullscreen: {
      float a = 0.72f, b = 0.3f;
      for (int sx : {-1, 1})
        for (int sy : {-1, 1}) {
          if (icon == Icon::Fullscreen) {
            ImVec2 pts[3] = {P(sx * a, sy * (a - b)), P(sx * a, sy * a), P(sx * (a - b), sy * a)};
            dl->AddPolyline(pts, 3, col, 0, t);
          } else {
            float m = 0.2f;
            ImVec2 pts[3] = {P(sx * m, sy * (m + b)), P(sx * m, sy * m), P(sx * (m + b), sy * m)};
            dl->AddPolyline(pts, 3, col, 0, t);
          }
        }
      break;
    }
    case Icon::Close:
      dl->AddLine(P(-0.55f, -0.55f), P(0.55f, 0.55f), col, t);
      dl->AddLine(P(-0.55f, 0.55f), P(0.55f, -0.55f), col, t);
      break;
    case Icon::Refresh: {
      dl->PathArcTo(c, h * 0.62f, -2.6f, 2.2f, 20);
      dl->PathStroke(col, 0, t);
      ImVec2 e{c.x + std::cos(-2.6f) * h * 0.62f, c.y + std::sin(-2.6f) * h * 0.62f};
      dl->AddTriangleFilled({e.x - h * 0.32f, e.y - h * 0.05f}, {e.x + h * 0.22f, e.y - h * 0.22f},
                            {e.x + h * 0.02f, e.y + h * 0.32f}, col);
      break;
    }
    case Icon::Copy:
      dl->AddRect(P(-0.25f, -0.25f), P(0.7f, 0.7f), col, s * 0.06f, 0, t);
      {
        ImVec2 pts[3] = {P(-0.7f, 0.3f), P(-0.7f, -0.7f), P(0.3f, -0.7f)};
        dl->AddPolyline(pts, 3, col, 0, t);
      }
      break;
    case Icon::Download:
      dl->AddLine(P(0.f, -0.75f), P(0.f, 0.25f), col, t);
      {
        ImVec2 a[3] = {P(-0.4f, -0.12f), P(0.f, 0.28f), P(0.4f, -0.12f)};
        dl->AddPolyline(a, 3, col, 0, t);
        ImVec2 b[4] = {P(-0.7f, 0.35f), P(-0.7f, 0.72f), P(0.7f, 0.72f), P(0.7f, 0.35f)};
        dl->AddPolyline(b, 4, col, 0, t);
      }
      break;
    case Icon::ChevronLeft: {
      ImVec2 pts[3] = {P(0.2f, -0.5f), P(-0.3f, 0.f), P(0.2f, 0.5f)};
      dl->AddPolyline(pts, 3, col, 0, t);
      break;
    }
    case Icon::ChevronRight: {
      ImVec2 pts[3] = {P(-0.2f, -0.5f), P(0.3f, 0.f), P(-0.2f, 0.5f)};
      dl->AddPolyline(pts, 3, col, 0, t);
      break;
    }
    case Icon::ChevronDown: {
      ImVec2 pts[3] = {P(-0.5f, -0.2f), P(0.f, 0.3f), P(0.5f, -0.2f)};
      dl->AddPolyline(pts, 3, col, 0, t);
      break;
    }
    case Icon::Folder: {
      ImVec2 pts[6] = {P(-0.75f, 0.6f), P(-0.75f, -0.6f), P(-0.2f, -0.6f), P(0.f, -0.38f), P(0.75f, -0.38f), P(0.75f, 0.6f)};
      dl->AddPolyline(pts, 6, col, ImDrawFlags_Closed, t);
      break;
    }
    case Icon::Gear: {
      for (int i = 0; i < 8; ++i) {
        float a = float(i) * 3.14159265f / 4.f;
        ImVec2 d{std::cos(a), std::sin(a)};
        dl->AddLine({c.x + d.x * h * 0.5f, c.y + d.y * h * 0.5f}, {c.x + d.x * h * 0.82f, c.y + d.y * h * 0.82f}, col, t * 1.5f);
      }
      dl->AddCircle(c, h * 0.5f, col, 20, t);
      dl->AddCircle(c, h * 0.18f, col, 12, t);
      break;
    }
    case Icon::Card: {
      ImVec2 pts[5] = {P(-0.6f, -0.78f), P(0.3f, -0.78f), P(0.6f, -0.48f), P(0.6f, 0.78f), P(-0.6f, 0.78f)};
      dl->AddPolyline(pts, 5, col, ImDrawFlags_Closed, t);
      for (float x : {-0.3f, -0.05f, 0.2f}) dl->AddLine(P(x, -0.55f), P(x, -0.25f), col, t);
      break;
    }
    case Icon::Camera:
      dl->AddRect(P(-0.8f, -0.42f), P(0.8f, 0.62f), col, s * 0.08f, 0, t);
      dl->AddLine(P(-0.3f, -0.42f), P(-0.18f, -0.65f), col, t);
      dl->AddLine(P(-0.18f, -0.65f), P(0.18f, -0.65f), col, t);
      dl->AddLine(P(0.18f, -0.65f), P(0.3f, -0.42f), col, t);
      dl->AddCircle(P(0.f, 0.1f), h * 0.3f, col, 16, t);
      break;
    case Icon::Sliders:
      for (int i = 0; i < 3; ++i) {
        float y = -0.55f + 0.55f * float(i);
        float k = i == 1 ? 0.3f : -0.3f;
        dl->AddLine(P(-0.75f, y), P(0.75f, y), col, t);
        dl->AddCircleFilled(P(k, y), h * 0.17f, col);
      }
      break;
    case Icon::Film:
      dl->AddRect(P(-0.8f, -0.6f), P(0.8f, 0.6f), col, s * 0.06f, 0, t);
      dl->AddTriangleFilled(P(-0.22f, -0.3f), P(0.32f, 0.f), P(-0.22f, 0.3f), col);
      break;
    case Icon::Pulse: {
      ImVec2 pts[6] = {P(-0.8f, 0.05f), P(-0.35f, 0.05f), P(-0.15f, -0.55f), P(0.15f, 0.6f), P(0.35f, 0.05f), P(0.8f, 0.05f)};
      dl->AddPolyline(pts, 6, col, 0, t);
      break;
    }
    case Icon::Flask: {
      ImVec2 pts[6] = {P(-0.22f, -0.75f), P(-0.22f, -0.15f), P(-0.65f, 0.72f), P(0.65f, 0.72f), P(0.22f, -0.15f), P(0.22f, -0.75f)};
      dl->AddPolyline(pts, 6, col, 0, t);
      dl->AddLine(P(-0.35f, -0.75f), P(0.35f, -0.75f), col, t);
      break;
    }
    case Icon::VolumeOn:
    case Icon::VolumeOff: {
      ImVec2 body[6] = {P(-0.75f, -0.25f), P(-0.4f, -0.25f), P(0.f, -0.65f), P(0.f, 0.65f), P(-0.4f, 0.25f), P(-0.75f, 0.25f)};
      dl->AddConvexPolyFilled(body, 6, col);
      if (icon == Icon::VolumeOn) {
        dl->PathArcTo(P(0.05f, 0.f), h * 0.4f, -0.8f, 0.8f, 10);
        dl->PathStroke(col, 0, t);
        dl->PathArcTo(P(0.05f, 0.f), h * 0.72f, -0.8f, 0.8f, 12);
        dl->PathStroke(col, 0, t);
      } else {
        dl->AddLine(P(0.25f, -0.3f), P(0.8f, 0.3f), col, t);
        dl->AddLine(P(0.25f, 0.3f), P(0.8f, -0.3f), col, t);
      }
      break;
    }
  }
}

bool IconButton(const char* id, Icon icon, const char* tooltip, float side, bool active) {
  float sc = ImGui::GetStyle().FontScaleDpi;
  float d = side > 0 ? side : TouchSize(ImGui::GetFrameHeight() / sc);
  ImVec2 p = ImGui::GetCursorScreenPos();
  bool hit = ImGui::InvisibleButton(id, {d, d});
  // Inside BeginDisabled: the icon fades (draw-list colours ignore the style's disabled alpha).
  const bool off = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
  bool hov = !off && ImGui::IsItemHovered(), down = ImGui::IsItemActive(), focus = ImGui::IsItemFocused();
  auto* dl = ImGui::GetWindowDrawList();
  if (active || down || hov || focus)
    dl->AddRectFilled(p, {p.x + d, p.y + d}, down ? IM_COL32(56, 56, 60, 255) : active ? IM_COL32(44, 44, 48, 255) : IM_COL32(36, 36, 40, 255), 10 * sc);
  if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  ImU32 ic = off ? IM_COL32(80, 80, 84, 255) : hov || active ? col::Text : IM_COL32(200, 200, 204, 255);
  DrawIcon(dl, icon, {p.x + d * 0.5f, p.y + d * 0.5f}, std::min(d * 0.5f, 20 * sc), ic);
  if (tooltip && hov) Tooltip("%s", tooltip);
  return hit;
}

bool IconTextButton(const char* label, Icon icon, float height, bool enabled) {
  float sc = ImGui::GetStyle().FontScaleDpi;
  float h = height > 0 ? height : ImGui::GetFrameHeight();
  float is = ImGui::GetTextLineHeight() * 0.85f, gap = 8 * sc, padx = 12 * sc;
  const char* end = ImGui::FindRenderedTextEnd(label);
  ImGui::PushFont(fonts().bold, 0.f);
  ImVec2 ts = ImGui::CalcTextSize(label, end);
  ImGui::PopFont();
  float w = padx + is + (ts.x > 0 ? gap + ts.x : 0) + padx;
  ImVec2 p = ImGui::GetCursorScreenPos();
  if (!enabled) ImGui::BeginDisabled();
  bool hit = ImGui::InvisibleButton(label, {w, h});
  if (!enabled) ImGui::EndDisabled();
  bool hov = enabled && ImGui::IsItemHovered(), down = enabled && ImGui::IsItemActive();
  auto* dl = ImGui::GetWindowDrawList();
  float r = ImGui::GetStyle().FrameRounding;
  dl->AddRectFilled(p, {p.x + w, p.y + h}, !enabled ? IM_COL32(12, 12, 12, 255) : down || hov ? IM_COL32(34, 34, 34, 255) : IM_COL32(18, 18, 18, 255), r);
  dl->AddRect(p, {p.x + w, p.y + h}, enabled ? IM_COL32(44, 44, 44, 255) : IM_COL32(34, 34, 34, 255), r);
  ImU32 c = enabled ? col::Text : IM_COL32(96, 96, 96, 255);
  DrawIcon(dl, icon, {p.x + padx + is * 0.5f, p.y + h * 0.5f}, is, c);
  ImGui::PushFont(fonts().bold, 0.f);
  dl->AddText({p.x + padx + is + gap, p.y + (h - ts.y) * 0.5f}, c, label, end);
  ImGui::PopFont();
  if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  return hit && enabled;
}

float IconTextButtonWidth(const char* label) {
  float sc = ImGui::GetStyle().FontScaleDpi;
  ImGui::PushFont(fonts().bold, 0.f);
  float tw = ImGui::CalcTextSize(label, ImGui::FindRenderedTextEnd(label)).x;
  ImGui::PopFont();
  return 24 * sc + ImGui::GetTextLineHeight() * 0.85f + (tw > 0 ? 8 * sc + tw : 0);
}

bool LinkButton(const char* label, Icon icon) {
  float sc = ImGui::GetStyle().FontScaleDpi;
  float is = ImGui::GetTextLineHeight() * 0.9f;
  float gap = 6 * sc;
  ImVec2 ts = ImGui::CalcTextSize(label, ImGui::FindRenderedTextEnd(label));
  float h = std::max(ImGui::GetFrameHeight(), TouchUi() ? 40 * sc : 0.f);
  ImVec2 p = ImGui::GetCursorScreenPos();
  bool hit = ImGui::InvisibleButton(label, {is + gap + ts.x + 4 * sc, h});
  bool hov = ImGui::IsItemHovered();
  auto* dl = ImGui::GetWindowDrawList();
  ImU32 c = hov ? col::AccentHover : col::Accent;
  DrawIcon(dl, icon, {p.x + is * 0.5f, p.y + h * 0.5f}, is, c);
  ImGui::PushFont(fonts().bold, 0.f);
  dl->AddText({p.x + is + gap, p.y + (h - ts.y) * 0.5f}, c, label, ImGui::FindRenderedTextEnd(label));
  ImGui::PopFont();
  if (hov) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    float uy = p.y + (h + ts.y) * 0.5f;
    dl->AddLine({p.x + is + gap, uy}, {p.x + is + gap + ts.x, uy}, c);
  }
  return hit;
}

float PillWidth(const char* text) {
  ImGui::PushFont(fonts().bold, size::Small);
  float w = ImGui::CalcTextSize(text).x;
  ImGui::PopFont();
  return w;
}

void Pill(const char* text, ImU32 color) {
  ImGui::PushFont(fonts().bold, size::Small);
  float sc = ImGui::GetStyle().FontScaleDpi;
  ImVec2 ts = ImGui::CalcTextSize(text);
  float ph = ts.y + 6 * sc, pw = ts.x + 16 * sc;
  float line = std::max(ImGui::GetTextLineHeight(), ph);
  ImVec2 p = ImGui::GetCursorScreenPos();
  float y = p.y + (line - ph) * 0.5f;
  // Status in colored text only: a tinted chip behind it adds noise, not meaning.
  ImGui::GetWindowDrawList()->AddText({p.x, y + 3 * sc}, color, text);
  pw = ts.x;
  ImGui::Dummy({pw, line});
  ImGui::PopFont();
}

bool DisclosureRow(const char* label, bool* open) {
  float sc = ImGui::GetStyle().FontScaleDpi;
  float w = ImGui::GetContentRegionAvail().x;
  float h = TouchSize(40);
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::PushID(label);
  if (ImGui::InvisibleButton("row", {w, h})) *open = !*open;
  ImGui::PopID();
  bool hov = ImGui::IsItemHovered();
  auto* dl = ImGui::GetWindowDrawList();
  if (hov) dl->AddRectFilled(p, {p.x + w, p.y + h}, IM_COL32(255, 255, 255, 10), 8 * sc);
  ImGui::PushFont(fonts().bold, 0.f);
  float th = ImGui::GetTextLineHeight();
  dl->AddText({p.x, p.y + (h - th) * 0.5f}, col::Text, label);
  ImGui::PopFont();
  DrawIcon(dl, *open ? Icon::ChevronDown : Icon::ChevronRight, {p.x + w - 12 * sc, p.y + h * 0.5f}, 14 * sc, col::TextDim);
  if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  return *open;
}

static float g_pinch_mul = 1.f;
static ImVec2 g_pinch_center{};
static bool g_pinch = false;
void FeedPinch(float mul, ImVec2 center) {
  g_pinch_mul *= mul;
  g_pinch_center = center;
  g_pinch = true;
}
bool TakePinch(float* mul, ImVec2* center) {
  if (!g_pinch) return false;
  *mul = g_pinch_mul;
  *center = g_pinch_center;
  g_pinch_mul = 1.f;
  g_pinch = false;
  return true;
}

std::string Ellipsize(const char* text, float max_w) {
  std::string s = text;
  if (ImGui::CalcTextSize(s.c_str()).x <= max_w) return s;
  float dots = ImGui::CalcTextSize("...").x;
  while (!s.empty() && ImGui::CalcTextSize(s.c_str()).x + dots > max_w) {
    s.pop_back();
    while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();  // whole UTF-8 characters
  }
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s.empty() ? std::string() : s + "...";
}

static bool g_title_in_bar = false;
void SetPageTitleInBar(bool in_bar) { g_title_in_bar = in_bar; }
void PageTitle(const char* text) {
  if (!g_title_in_bar) Hero(text);
}

void VSpace(float px) { ImGui::Dummy({1, px * ImGui::GetStyle().FontScaleDpi}); }

}  // namespace lb::ui

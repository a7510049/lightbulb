// Small, opinionated widget set on top of Dear ImGui.
#pragma once

#include <string>
#include <vector>

#include "imgui.h"

namespace lb::ui {

// Text
void Tooltip(const char* fmt, ...);  // with a finger: only on a long press
void Title(const char* text);
void Hero(const char* text, ImU32 color = 0);
void TextDim(const char* fmt, ...) IM_FMTARGS(1);
void TextSmallDim(const char* fmt, ...) IM_FMTARGS(1);
void TextWrappedDim(const char* fmt, ...) IM_FMTARGS(1);
void TextSmallWrappedDim(const char* fmt, ...) IM_FMTARGS(1);
void TextColored(ImU32 c, const char* fmt, ...) IM_FMTARGS(2);
void SectionLabel(const char* text);  // small caps-ish label above a card

// Buttons. Disabled buttons show `why_disabled` as a tooltip.
bool PrimaryButton(const char* label, ImVec2 size = {0, 0}, bool enabled = true, const char* why_disabled = nullptr);
bool SecondaryButton(const char* label, ImVec2 size = {0, 0}, bool enabled = true, const char* why_disabled = nullptr);
bool DangerButton(const char* label, ImVec2 size = {0, 0}, bool enabled = true, const char* why_disabled = nullptr);
bool LinkButton(const char* label);
// Slider drawn over the color ramp it picks from. True while the value changes.
bool KelvinSlider(const char* id, float* kelvin);

// A small box with its label; the whole row can be clicked.
bool Check(const char* label, bool* on);
float CheckWidth(const char* label);
// On/off switch at the right end of a row that starts with `label`. The whole row can be clicked.
bool SwitchRow(const char* label, bool* on);

// Status
// frame=true centers on a frame-height row (next to AlignTextToFramePadding text or buttons).
void Dot(ImU32 color, float radius = 5.f, bool frame = true);
void Badge(const char* text, ImU32 color);
void Spinner(float radius = 8.f, ImU32 color = 0);
void Progress(float fraction, ImVec2 size, const char* overlay = nullptr);

// Layout
bool BeginCard(const char* id, ImVec2 size = {0, 0}, bool highlight = false);
void EndCard();
bool SegmentedTabs(const char* id, const std::vector<const char*>& labels, int* current, float height, float gap = 0);
// width: 0 = as wide as the labels, -1 = the full available width, > 0 = that width (segments share it).
bool Segmented(const char* id, const std::vector<const char*>& labels, int* current, float width = 0);
float RightAlign(float width);  // moves the cursor so `width` ends at the right edge

// Vector icons, drawn with lines and shapes so they stay crisp at any scale.
enum class Icon {
  None, Play, Pause, StepBack, StepFwd, SkipBack, SkipFwd, Fullscreen, ExitFullscreen, Close, Refresh,
  Copy, Download, ChevronLeft, ChevronRight, ChevronDown, Folder, Gear, Card, Camera, Sliders, Film, Pulse, Flask,
  VolumeOn, VolumeOff
};
// Draws `icon` into a square of side `size` centered on `c`.
void DrawIcon(ImDrawList* dl, Icon icon, ImVec2 c, float size, ImU32 color);
// A square icon button (side `side`, 0 = touch-sized). The tooltip doubles as the accessible name.
bool IconButton(const char* id, Icon icon, const char* tooltip, float side = 0, bool active = false);
// Accent-colored text button with a leading icon: the tertiary tier, for links like "Copy full hash".
bool LinkButton(const char* label, Icon icon);
// Secondary-tier button with a leading icon, e.g. "Rescan" with the refresh arrow.
bool IconTextButton(const char* label, Icon icon, float height = 0, bool enabled = true);
float IconTextButtonWidth(const char* label);
// Status text in its color (no chip behind it) that never wraps.
void Pill(const char* text, ImU32 color);
float PillWidth(const char* text);
// A borderless list row with a chevron that opens and closes a section. True while open.
bool DisclosureRow(const char* label, bool* open);
// Page title at the top of a tab. Skipped when the app bar already shows it (phone layout).
void PageTitle(const char* text);
void SetPageTitleInBar(bool in_bar);

// True when the last pointer input came from a finger (always on Android): bigger targets,
// no keyboard hints.
bool TouchUi();
void ForceTouchUi(bool on);  // --touch: lay out for fingers on a desktop (screenshots)
// Minimum height of a touch target: 48 dp on touch, `desktop` px otherwise (both scaled).
float TouchSize(float desktop);

// Two-finger pinch, fed from the SDL event loop: the zoom factor since the last take, around `center`.
void FeedPinch(float mul, ImVec2 center);
bool TakePinch(float* mul, ImVec2* center);
// `text` cut with "..." so it fits in `max_w` at the current font.
std::string Ellipsize(const char* text, float max_w);

// Responsive helpers.
// Width a styled button will take for `label` (at least min_w).
float ButtonWidth(const char* label, float min_w = 0);
// Call before every item after the first in a row: stays on the line if `next_w`
// still fits, otherwise wraps to the next line. Rows reflow when the window shrinks.
void Flow(float next_w);
// Text width at the bold UI font, for layout decisions.
float TextWidth(const char* text, float size = 0);
// Screen-space x of the right edge of the current layout area.
float RightEdge();
void VSpace(float px);

}  // namespace lb::ui

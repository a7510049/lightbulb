// Lightbulb Studio 2: SDL3 + OpenGL (ES on Android) + Dear ImGui shell.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>


#include "core/log.h"
#include "core/settings.h"
#include "platform/platform.h"
#include "core/shutdown.h"
#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_sdl3.h"
#include "imgui_internal.h"
#if defined(__ANDROID__)
#include "platform/platform_android.h"
#endif
#include "ui/app.h"
#include "ui/screenshot.h"
#include "ui/widgets.h"
#include "ui/theme.h"

namespace {

struct Args {
  lb::ui::AppOptions app;
  std::string screenshot;
  int width = 1180, height = 860;
  float scale = 0;
  int frames = 45;
};

Args parse(int argc, char** argv) {
  Args a;
  for (int i = 1; i < argc; ++i) {
    std::string s = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (s == "--demo") a.app.force_demo = true;
    else if (s == "--demo-boot") a.app.demo_boot = true;
    else if (s == "--experimental") a.app.patch_page = 1;
    else if (s == "--demo-patches") a.app.demo_patches = true;
    else if (s == "--demo-deploy") a.app.demo_deploy = true;
    else if (s == "--settings") a.app.open_settings = true;
    else if (s == "--activity") a.app.show_activity = true;
    else if (s == "--raw-fullscreen") a.app.raw_fullscreen = true;
    else if (s == "--raw-zoom") a.app.raw_zoom = static_cast<float>(std::atof(next().c_str()));
    else if (s == "--raw-panel") a.app.raw_panel = std::atoi(next().c_str());
    else if (s == "--touch") lb::ui::ForceTouchUi(true);
    else if (s == "--tab") {
      std::string t = next();
      a.app.initial_tab = t == "start" || t == "camera" ? lb::ui::TabStart
                        : t == "patches"                ? lb::ui::TabPatches
                        : t == "raw"                    ? lb::ui::TabRaw
                        : t == "diagnostics"            ? lb::ui::TabDiag
                        : t == "testing" || t == "stability" || t == "dev" ? lb::ui::TabDev
                                                        : lb::ui::TabSd;
    } else if (s == "--screenshot") a.screenshot = next();
    else if (s == "--size") std::sscanf(next().c_str(), "%dx%d", &a.width, &a.height);
    else if (s == "--scale") a.scale = std::stof(next());
    else if (s == "--frames") a.frames = std::stoi(next());
    else if (s == "--version") {
      std::printf("Lightbulb Studio %s\n", LB_VERSION);
      std::exit(0);
    } else if (s == "--help" || s == "-h") {
      std::printf("lightbulb-studio [--demo] [--tab sd|camera|patches|raw|diagnostics] [--screenshot out.png --size WxH --scale F]\n");
      std::exit(0);
    }
  }
  return a;
}

float display_scale(SDL_Window* window) {
  float display = SDL_GetWindowDisplayScale(window);
  float density = SDL_GetWindowPixelDensity(window);
  return (display > 0 && density > 0) ? std::max(1.f, display / density) : 1.f;
}

// True while the frame just built is not final yet: a new popup or card is still
// hidden because ImGui needs a frame to measure it, or a card's height is out of date.
bool layout_unsettled() {
  for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
    if (!w->Active) continue;
    if (w->HiddenFramesCannotSkipItems > 0) return true;
    if (w->SkipItems) continue;
    bool auto_height = (w->ChildFlags & ImGuiChildFlags_AutoResizeY) || (w->Flags & ImGuiWindowFlags_AlwaysAutoResize);
    if (auto_height && std::fabs(std::trunc(w->DC.CursorMaxPos.y - w->DC.CursorStartPos.y) - w->ContentSize.y) > 1.5f)  // 1 px is rounding
      return true;
  }
  return false;
}

// Finger scrolling: a drag that starts on content moves it (vertically or horizontally),
// then glides to a stop. Sliders and text boxes keep the drag. While scrolling, nothing under
// the finger reacts: the touch is taken away from ImGui.
struct TouchScroll {
  bool pressed = false, dragging = false, horiz = false, fresh = false, clear_hover = false;
  ImVec2 start{}, pos{};
  float last_v = 0, velocity = 0;  // velocity in px/s along the active axis
  ImGuiID window = 0, active_before = 0;
  struct Sample { Uint64 t; float x, y; };
  std::vector<Sample> samples;
  Uint64 glide_t = 0;

  // The nearest window a finger may scroll (horizontally or vertically): windows that refuse
  // the mouse wheel (cards, the root with its pinned header and footer) refuse a finger too.
  static ImGuiWindow* scrollable(ImGuiWindow* w) {
    auto can = [](ImGuiWindow* x) {
      return (x->ScrollMax.y > 0 || x->ScrollMax.x > 0) && !(x->Flags & ImGuiWindowFlags_NoScrollWithMouse);
    };
    while (w && !can(w) && (w->Flags & ImGuiWindowFlags_ChildWindow)) w = w->ParentWindow;
    return w && can(w) ? w : nullptr;
  }
  bool moving() const { return pressed || velocity != 0; }

  // True: ImGui must not see this event.
  bool event(const SDL_Event& e) {
    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.which == SDL_TOUCH_MOUSEID) {
      pressed = fresh = true;
      dragging = false;
      horiz = false;
      clear_hover = false;
      velocity = 0;
      start = pos = {e.button.x, e.button.y};
      // SDL sends no motion for a tap on the same spot as the last one, but hover() cleared the position.
      ImGui::GetIO().AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
      ImGui::GetIO().AddMousePosEvent(pos.x, pos.y);
      last_v = pos.y;
      window = 0;
      samples.assign(1, {SDL_GetTicksNS(), pos.x, pos.y});
    } else if (e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SDL_TOUCH_MOUSEID && pressed) {
      pos = {e.motion.x, e.motion.y};
      samples.push_back({SDL_GetTicksNS(), pos.x, pos.y});
      return dragging;
    } else if (e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.which == SDL_TOUCH_MOUSEID) {
      pressed = false;
      clear_hover = true;
      Uint64 now = SDL_GetTicksNS();
      if (dragging) {  // speed over the last 0.1 s of movement
        size_t i = 0;
        while (i + 1 < samples.size() && now - samples[i].t > 100'000'000) ++i;
        double dt = (now - samples[i].t) / 1e9;
        float dv = horiz ? (samples.back().x - samples[i].x) : (samples.back().y - samples[i].y);
        velocity = dt > 0.005 ? float(-dv / dt) : 0;
        if (std::fabs(velocity) < 80) velocity = 0;
        glide_t = now;
      }
    }
    return false;
  }

  // Once per frame, after NewFrame().
  void update() {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGuiIO& io = g.IO;
    if (io.MouseSource != ImGuiMouseSource_TouchScreen) return;
    if (fresh && ImGui::IsMouseClicked(0)) {
      fresh = false;
      active_before = g.ActiveId;  // a box that was already being edited keeps its drags
      if (ImGuiWindow* w = scrollable(g.HoveredWindow)) window = w->ID;
    }
    ImGuiWindow* w = window ? ImGui::FindWindowByID(window) : nullptr;
    if (!w) { velocity = 0; return hover(); }
    auto scroll_by = [&](float d) {
      if (horiz) {
        float to = std::clamp(w->Scroll.x + d, 0.f, w->ScrollMax.x);
        bool stuck = to == w->Scroll.x;
        ImGui::SetScrollX(w, to);
        return !stuck;
      }
      float to = std::clamp(w->Scroll.y + d, 0.f, w->ScrollMax.y);
      bool stuck = to == w->Scroll.y;
      ImGui::SetScrollY(w, to);
      return !stuck;
    };
    if (pressed) {
      float dx = pos.x - start.x, dy = pos.y - start.y, slop = 8 * g.Style.FontScaleDpi;
      bool owned = g.ActiveId && ((g.InputTextState.ID == g.ActiveId && active_before == g.ActiveId) ||
                                  g.ActiveId == ImGui::GetWindowScrollbarID(w, ImGuiAxis_Y) ||
                                  g.ActiveId == ImGui::GetWindowScrollbarID(w, ImGuiAxis_X));
      if (!dragging && !owned && !fresh) {
        if (w->ScrollMax.x > 0 && std::fabs(dx) > slop && std::fabs(dx) > std::fabs(dy)) {
          dragging = true;
          horiz = true;
          last_v = start.x + (dx > 0 ? slop : -slop);
          ImGui::ClearActiveID();
          io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        } else if (w->ScrollMax.y > 0 && std::fabs(dy) > slop && std::fabs(dy) > std::fabs(dx)) {
          dragging = true;
          horiz = false;
          last_v = start.y + (dy > 0 ? slop : -slop);
          ImGui::ClearActiveID();
          io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        }
      }
      if (dragging) {
        g.HoveredWindow = nullptr;
        float cur = horiz ? pos.x : pos.y;
        scroll_by(last_v - cur);
        last_v = cur;
      }
    } else if (velocity != 0) {
      Uint64 now = SDL_GetTicksNS();
      float dt = std::min(0.05f, float((now - glide_t) / 1e9));
      glide_t = now;
      glide_rest += velocity * dt;  // ImGui scrolls by whole pixels; keep the rest
      float whole = std::trunc(glide_rest);
      glide_rest -= whole;
      velocity *= std::exp(-3.2f * dt);
      if ((whole != 0 && !scroll_by(whole)) || std::fabs(velocity) < 15) velocity = 0;
    }
    hover();
  }

  // A lifted finger hovers nothing. Waits until the tap has been handled.
  void hover() {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (clear_hover && !pressed && !g.IO.MouseDown[0] && !g.IO.MouseReleased[0] && g.InputEventsQueue.empty()) {
      clear_hover = false;
      g.IO.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    }
  }
  float glide_rest = 0;
};

// Ctrl+C / kill: the first one closes normally, the second one ends the program at once.
std::atomic<int> g_signals{0};
void on_signal(int sig) {
  if (g_signals++) std::_Exit(128 + sig);
#if defined(_WIN32)
  std::signal(sig, on_signal);  // Windows resets the handler
#endif
}

// Closing must never hang on a camera, card or driver that stopped answering.
void start_quit_deadline(int rc) {
  std::thread([rc] {
    std::this_thread::sleep_for(std::chrono::seconds(4));
    std::_Exit(rc);
  }).detach();
}

}  // namespace

int main(int argc, char** argv) {
  Args args = parse(argc, argv);

#if defined(__linux__) && !defined(__ANDROID__)
  // Wayland first, X11 as a fallback. SDL_VIDEO_DRIVER in the environment still wins.
  if (!SDL_getenv("SDL_VIDEO_DRIVER")) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland,x11");
#endif
#if defined(__ANDROID__)
  SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
  SDL_SetHint(SDL_HINT_ORIENTATIONS, "Portrait PortraitUpsideDown LandscapeLeft LandscapeRight");
  if (const char* dir = SDL_GetAndroidInternalStoragePath()) setenv("LB_ANDROID_DATA_DIR", dir, 1);
#endif
  lb::platform::clean_old_update();
  SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);
  SDL_SetAppMetadata("Lightbulb Studio", LB_VERSION, "org.s5iiunlock.LightbulbStudio");
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
    return 1;
  }
  if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    std::fprintf(stderr, "SDL audio unavailable (continuing silent): %s\n", SDL_GetError());
  }

#if defined(IMGUI_IMPL_OPENGL_ES3)
  const char* glsl = "#version 300 es";
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#elif defined(__APPLE__)
  const char* glsl = "#version 150";
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
#else
  const char* glsl = "#version 130";
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#endif
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

  SDL_WindowFlags flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN;
  SDL_Window* window = SDL_CreateWindow("Lightbulb Studio", args.width, args.height, flags);
  if (!window) {
    std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
    return 1;
  }
  SDL_SetWindowMinimumSize(window, 360, 480);  // the layout reflows down to phone width
  SDL_GLContext gl = SDL_GL_CreateContext(window);
  if (!gl) {
    std::fprintf(stderr, "OpenGL context failed: %s\n", SDL_GetError());
    return 1;
  }
  SDL_GL_MakeCurrent(window, gl);
#if defined(__ANDROID__)
  SDL_GL_SetSwapInterval(0);  // paced by android_wait_vsync()
#else
  SDL_GL_SetSwapInterval(1);
#endif
  SDL_ShowWindow(window);
  std::fprintf(stderr, "Video driver: %s\n", SDL_GetCurrentVideoDriver());

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.IniFilename = nullptr;  // no imgui.ini clutter; the layout is fixed

  // UI scale in window coordinates: display scale divided by pixel density
  // (Wayland/macOS HiDPI already use logical points; Windows uses pixels).
  float scale = args.scale;
  if (scale <= 0) {
    float s = lb::Settings::load().ui_scale;
    if (s > 0) scale = std::clamp(s, 0.5f, 3.f) * display_scale(window);  // relative to the normal size
  }
  if (scale <= 0) scale = display_scale(window);
  lb::ui::load_fonts();
  lb::ui::apply_theme(scale);

  ImGui_ImplSDL3_InitForOpenGL(window, gl);
  ImGui_ImplOpenGL3_Init(glsl);

  int rc = 0;
  {
    lb::ui::App app(window, args.app);

    using Viewport = void (*)(int, int, int, int);
    using ClearColor = void (*)(float, float, float, float);
    using Clear = void (*)(unsigned);
    auto glViewport_ = reinterpret_cast<Viewport>(SDL_GL_GetProcAddress("glViewport"));
    auto glClearColor_ = reinterpret_cast<ClearColor>(SDL_GL_GetProcAddress("glClearColor"));
    auto glClear_ = reinterpret_cast<Clear>(SDL_GL_GetProcAddress("glClear"));

    // One full frame. Also called from the event watch below while the OS runs a
    // modal live-resize loop (Windows/macOS), so the layout reflows as you drag.
    struct Frame {
      lb::ui::App* app;
      SDL_Window* window;
      Viewport vp;
      ClearColor cc;
      Clear clr;
      bool in_frame = false;
      TouchScroll touch{};
      void render() {
        if (in_frame) return;
        in_frame = true;
#ifdef LB_FRAME_STATS
        Uint64 t0 = SDL_GetTicksNS();
        static int n = 0, passes = 0; static double lay = 0, draw = 0, lay_max = 0; static Uint64 prev = 0; static double gap_max = 0;
        if (prev && (t0 - prev) / 1e6 < 200) gap_max = std::max(gap_max, (t0 - prev) / 1e6);
        prev = t0;
#endif
        // Lay out again (without showing it) until everything has its final size, so
        // tabs and dropdowns appear complete at once. Building a frame is cheap.
        if (float s; lb::ui::take_scale_request(&s)) lb::ui::apply_theme((s > 0 ? s : 1.f) * display_scale(window));
        for (int pass = 0;; ++pass) {
          ImGui_ImplOpenGL3_NewFrame();
          ImGui_ImplSDL3_NewFrame();
          // Keep clear of the status bar, camera cutout and gesture bar.
          SDL_Rect safe;
          int ww = 0, wh = 0;
          SDL_GetWindowSize(window, &ww, &wh);
          if (SDL_GetWindowSafeArea(window, &safe)) {
            if (wh > ww) { safe.x = 0; safe.w = ww; }  // portrait: the sides are only gesture zones
            auto* vp = static_cast<ImGuiViewportP*>(ImGui::GetMainViewport());
            vp->BuildWorkInsetMin = {float(safe.x), float(safe.y)};
            vp->BuildWorkInsetMax = {float(std::max(0, ww - safe.x - safe.w)), float(std::max(0, wh - safe.y - safe.h))};
          }
          ImGui::NewFrame();
          if (pass == 0) touch.update();
          ImGuiErrorRecoveryState before;
          ImGui::ErrorRecoveryStoreState(&before);
          try {
            app->frame();
          } catch (const std::exception& e) {  // a bug in one screen must not end the program
            ImGui::ErrorRecoveryTryToRecoverState(&before);
            static std::string last;
            if (last != e.what()) lb::log_error("Display error: " + (last = e.what()));
          }
          // Darken behind dialogs at once instead of ImGui's slow fade.
          ImGui::GetCurrentContext()->DimBgRatio = ImGui::GetTopMostAndVisiblePopupModal() ? 1.f : 0.f;
          ImGui::Render();
#ifdef LB_FRAME_STATS
          ++passes;
          if (pass > 0 || layout_unsettled())
            for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
              if (w->Active && (w->HiddenFramesCannotSkipItems > 0 || (!w->SkipItems && (w->ChildFlags & ImGuiChildFlags_AutoResizeY) && std::fabs(std::trunc(w->DC.CursorMaxPos.y - w->DC.CursorStartPos.y) - w->ContentSize.y) >= 1.f)))
                SDL_Log("unsettled pass %d %s hidden %d %.1f %.1f", pass, w->Name, w->HiddenFramesCannotSkipItems, w->DC.CursorMaxPos.y - w->DC.CursorStartPos.y, w->ContentSize.y);
#endif
          if (pass >= 4 || !(layout_unsettled() || app->take_relayout())) break;
          for (ImTextureData* tex : ImGui::GetPlatformIO().Textures)  // new glyphs from the hidden pass
            if (tex->Status != ImTextureStatus_OK) ImGui_ImplOpenGL3_UpdateTexture(tex);
        }
#ifdef LB_FRAME_STATS
        Uint64 t1 = SDL_GetTicksNS();
#endif
        int fw = 0, fh = 0;
        SDL_GetWindowSizeInPixels(window, &fw, &fh);
        vp(0, 0, fw, fh);
        cc(0, 0, 0, 1);  // true black
        clr(0x00004000 /*GL_COLOR_BUFFER_BIT*/);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
#ifdef LB_FRAME_STATS
        lay += (t1 - t0) / 1e6; lay_max = std::max(lay_max, (t1 - t0) / 1e6); draw += (SDL_GetTicksNS() - t1) / 1e6;
        if (++n == 60) { SDL_Log("stats: passes %.2f layout %.2f ms (max %.1f) draw %.2f ms gap max %.1f verts %d", passes / 60., lay / 60, lay_max, draw / 60, gap_max, ImGui::GetDrawData()->TotalVtxCount); n = passes = 0; lay = draw = lay_max = gap_max = 0; }
#endif
        in_frame = false;
      }
    } fr{&app, window, glViewport_, glClearColor_, glClear_};

    SDL_EventFilter watch = [](void* ud, SDL_Event* ev) -> bool {
      auto* f = static_cast<Frame*>(ud);
      bool live = ev->type == SDL_EVENT_WINDOW_EXPOSED && ev->window.data1 == 1;  // live resize timer
#if defined(_WIN32)
      // Windows shows each new window size at once and stretches the last frame to fill it until
      // the next one arrives (SDL's live-resize timer only fires every ~10 ms, often later). A
      // frame drawn right here, while Windows is still handling the size change, has the new
      // size, so nothing is ever shown stretched.
      live = live || ev->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED;
#endif
      if (live) {
        if (f->in_frame) return true;
        f->render();
        f->in_frame = true;
        SDL_GL_SwapWindow(f->window);
        f->in_frame = false;
      }
      return true;
    };
#if !defined(__ANDROID__)
    SDL_AddEventWatch(watch, &fr);
#endif

#if defined(__ANDROID__)
    constexpr int kActiveWait = 0;  // the vsync wait below sets the pace
#else
    constexpr int kActiveWait = 16;
#endif
    // Two fingers: pinch to zoom (the fullscreen player reads it).
    struct Pinch {
      struct F { SDL_FingerID id; float x, y; };
      std::vector<F> fingers;
      float last_d = 0;
      void event(const SDL_Event& e) {
        if (e.type != SDL_EVENT_FINGER_DOWN && e.type != SDL_EVENT_FINGER_UP && e.type != SDL_EVENT_FINGER_MOTION &&
            e.type != SDL_EVENT_FINGER_CANCELED)
          return;
        ImVec2 ds = ImGui::GetIO().DisplaySize;
        float x = e.tfinger.x * ds.x, y = e.tfinger.y * ds.y;
        auto it = std::find_if(fingers.begin(), fingers.end(), [&](const F& f) { return f.id == e.tfinger.fingerID; });
        if (e.type == SDL_EVENT_FINGER_DOWN) {
          if (it == fingers.end()) fingers.push_back({e.tfinger.fingerID, x, y});
        } else if (e.type == SDL_EVENT_FINGER_MOTION) {
          if (it != fingers.end()) { it->x = x; it->y = y; }
        } else if (it != fingers.end()) {
          fingers.erase(it);
        }
        if (fingers.size() != 2) { last_d = 0; return; }
        float d = std::hypot(fingers[0].x - fingers[1].x, fingers[0].y - fingers[1].y);
        if (last_d > 1 && d > 1) lb::ui::FeedPinch(d / last_d, {(fingers[0].x + fingers[1].x) * 0.5f, (fingers[0].y + fingers[1].y) * 0.5f});
        last_d = d;
      }
    } pinch;

    bool done = false;
    int frame = 0, idle_run = 0;
    int follow_up = 3;  // frames still to draw right away
    Uint64 start = SDL_GetTicks();
    while (!done) {
      // Sleep while idle so the app costs nothing in the background.
      SDL_Event ev;
#if defined(__ANDROID__)
      if (follow_up > 0 || fr.touch.moving() || app.animating()) lb::platform::android_wait_vsync();
#endif
      bool got = args.screenshot.empty() ? 
                     SDL_WaitEventTimeout(&ev, follow_up > 0 ? 0 : app.animating() || fr.touch.moving() ? kActiveWait : 250) : SDL_PollEvent(&ev);
      // ImGui reacts over several frames (hover, press, popup), so never sleep right after input.
      follow_up = got ? 3 : std::max(0, follow_up - 1);
      while (got) {
        pinch.event(ev);
        if (!fr.touch.event(ev)) ImGui_ImplSDL3_ProcessEvent(&ev);
        bool close = ev.type == SDL_EVENT_QUIT ||
                     (ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && ev.window.windowID == SDL_GetWindowID(window)) ||
                     (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_Q && (ev.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) && !ev.key.repeat);
        if (ev.type == SDL_EVENT_KEY_UP && ev.key.key == SDLK_AC_BACK && !app.go_back()) close = true;
        if (close && app.request_quit()) done = true;
        got = SDL_PollEvent(&ev);
      }
      if (g_signals || app.wants_quit()) done = true;
      if (done) break;
      if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) { follow_up = 0; continue; }

      fr.render();
      ++frame;
      if (ImGui::GetCurrentContext()->InputEventsQueue.Size > 0) follow_up = std::max(follow_up, 2);  // a fast click spans frames
      // A job's result is applied on the frame after it ends: wait until a few frames in a row were idle.
      idle_run = app.idle() ? idle_run + 1 : 0;
      if (!args.screenshot.empty() && frame >= args.frames && (idle_run >= 3 || SDL_GetTicks() - start > 8000)) {
        int fw = 0, fh = 0;
        SDL_GetWindowSizeInPixels(window, &fw, &fh);
        if (!lb::ui::save_framebuffer_png(args.screenshot, fw, fh)) {
          std::fprintf(stderr, "screenshot failed\n");
          rc = 1;
        } else {
          std::fprintf(stderr, "wrote %s (%dx%d)\n", args.screenshot.c_str(), fw, fh);
        }
        done = true;
      }
      fr.in_frame = true;  // a resize event during the swap must not draw again
      SDL_GL_SwapWindow(window);
      fr.in_frame = false;
    }
    SDL_RemoveEventWatch(watch, &fr);
    // Gone from the screen at once; the rest gets a few seconds to finish cleanly.
    lb::g_stopping = true;
    start_quit_deadline(rc);
    SDL_HideWindow(window);
  }

  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  SDL_GL_DestroyContext(gl);
  SDL_DestroyWindow(window);
  SDL_Quit();
  lb::platform::restart_if_prepared();
  return rc;
}

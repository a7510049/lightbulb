cmake_minimum_required(VERSION 3.22)
project(lightbulb_studio VERSION 2.5.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_CXX_MODULE_STD OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(LB_BUILD_TESTS "Build the core unit tests" ON)
option(LB_FETCH_SDL3  "Download SDL3 if no system SDL3 is found" ON)

if(MINGW)  # one self-contained .exe
  add_link_options(-static)
endif()

if(ANDROID)  # keep the app small
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
  set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG")
  set(CMAKE_CXX_FLAGS_RELEASE "-Os -DNDEBUG")
  set(CMAKE_CXX_VISIBILITY_PRESET hidden)
  set(CMAKE_C_VISIBILITY_PRESET hidden)
  set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
  add_link_options(-Wl,--gc-sections -Wl,--exclude-libs,ALL -Wl,--icf=safe)
  foreach(x JOYSTICK HAPTIC HIDAPI SENSOR CAMERA GPU RENDER POWER VULKAN)
    set(SDL_${x} OFF CACHE BOOL "" FORCE)
  endforeach()
  set(SDL_AUDIO ON CACHE BOOL "" FORCE)  # clip sound (older build folders had it off)
endif()

include(cmake/Embed.cmake)

# ---------------------------------------------------------------------------
# SDL3: prefer the system package, fall back to building it from source.
# ---------------------------------------------------------------------------
find_package(SDL3 CONFIG QUIET)
if(NOT SDL3_FOUND)
  if(NOT LB_FETCH_SDL3)
    message(FATAL_ERROR "SDL3 not found. Install it or configure with -DLB_FETCH_SDL3=ON")
  endif()
  message(STATUS "SDL3 not found on the system, fetching release-3.4.22")
  include(FetchContent)
  set(SDL_TESTS OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  if(ANDROID)  # SDL's Java side loads libSDL3.so itself
    set(SDL_SHARED ON CACHE BOOL "" FORCE)
    set(SDL_STATIC OFF CACHE BOOL "" FORCE)
  else()
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
  endif()
  FetchContent_Declare(SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG release-3.4.22
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(SDL3)
endif()

# ---------------------------------------------------------------------------
# Embedded assets (patch catalog + fonts) so the binary is self-contained.
# ---------------------------------------------------------------------------
lb_embed_files(lb_assets
  NAMESPACE lb::assets
  FILES
    catalog_json    ${CMAKE_CURRENT_SOURCE_DIR}/assets/catalog/patches.json
    modes_json      ${CMAKE_CURRENT_SOURCE_DIR}/assets/catalog/modes.json
    test_plan_json  ${CMAKE_CURRENT_SOURCE_DIR}/../docs/testing/plan.json
    loader          ${CMAKE_CURRENT_SOURCE_DIR}/assets/loader/lantern_loader_payload.bin
    font_ui         ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/Inter-Medium.otf
    font_ui_bold    ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/Inter-SemiBold.otf
    font_mono       ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/JetBrainsMono-Regular.ttf
    font_cjk        ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/LightbulbTC-Regular.otf)

# ---------------------------------------------------------------------------
# Platform layer: the ONLY place with OS-specific code.
# ---------------------------------------------------------------------------
set(LB_PLATFORM_SOURCES)
if(ANDROID)
  list(APPEND LB_PLATFORM_SOURCES src/platform/posix/process_posix.cpp src/platform/posix/fs_posix.cpp)
elseif(WIN32)
  list(APPEND LB_PLATFORM_SOURCES src/platform/windows/platform_windows.cpp)
  enable_language(RC)
elseif(APPLE)
  list(APPEND LB_PLATFORM_SOURCES src/platform/macos/platform_macos.cpp src/platform/posix/update_posix.cpp src/platform/posix/process_posix.cpp src/platform/posix/fs_posix.cpp)
else()
  list(APPEND LB_PLATFORM_SOURCES src/platform/linux/platform_linux.cpp src/platform/posix/update_posix.cpp src/platform/posix/process_posix.cpp src/platform/posix/fs_posix.cpp)
endif()

# ---------------------------------------------------------------------------
# Core: pure C++ (no UI, no SDL). Everything testable lives here.
# ---------------------------------------------------------------------------
add_library(lb_core STATIC
  ../s5ii_os/kernel/s5raw2_codec.c
  src/core/catalog.cpp
  src/core/modes.cpp
  src/core/camera_modes.cpp
  src/core/guardrails.cpp
  src/core/mock_transport.cpp
  src/core/helper_transport.cpp
  src/core/s5_protocol.cpp
  src/core/native_usb_link.cpp
  src/core/native_boot.cpp
  src/core/camera.cpp
  src/core/sd_card.cpp
  src/core/lj92.cpp
  src/core/raw_dng.cpp
  src/core/raw_prefetch.cpp
  src/core/virtual_dng.cpp
  src/core/bulbcfg.cpp
  src/core/sha256.cpp
  src/core/support_bundle.cpp
  src/core/test_harness.cpp
  src/core/settings.cpp
  src/core/updates.cpp
  src/core/jobs.cpp
  src/core/log.cpp
  ${LB_PLATFORM_SOURCES})
target_include_directories(lb_core PUBLIC src third_party ../s5ii_os/include)
target_compile_definitions(lb_core PRIVATE LB_STUDIO_BUILD)

# Native USB (libusb-1.0). Without it the app still builds and uses the Python helper.
if(WIN32)
  target_compile_definitions(lb_core PUBLIC _WIN32_WINNT=0x0A00)
  target_link_libraries(lb_core PUBLIC winhttp)
endif()
option(LB_NATIVE_USB "Talk to the camera with libusb instead of the Python helper" ON)
set(LB_HAVE_LIBUSB OFF)
if(LB_NATIVE_USB)
  find_package(PkgConfig QUIET)
  if(ANDROID OR (WIN32 AND NOT MSVC))
    include(cmake/Libusb.cmake)
    set(LB_HAVE_LIBUSB ON)
    target_link_libraries(lb_core PUBLIC lb_libusb)
  elseif(PkgConfig_FOUND)
    pkg_check_modules(LIBUSB IMPORTED_TARGET libusb-1.0)
  endif()
  if(LB_HAVE_LIBUSB)
  elseif(LIBUSB_FOUND)
    set(LB_HAVE_LIBUSB ON)
    target_link_libraries(lb_core PUBLIC PkgConfig::LIBUSB)
  else()
    find_path(LIBUSB_INCLUDE_DIR libusb.h PATH_SUFFIXES libusb-1.0)
    find_library(LIBUSB_LIBRARY NAMES usb-1.0 libusb-1.0)
    if(LIBUSB_INCLUDE_DIR AND LIBUSB_LIBRARY)
      set(LB_HAVE_LIBUSB ON)
      target_include_directories(lb_core SYSTEM PUBLIC ${LIBUSB_INCLUDE_DIR})
      target_link_libraries(lb_core PUBLIC ${LIBUSB_LIBRARY})
    endif()
  endif()
endif()
if(LB_HAVE_LIBUSB)
  target_sources(lb_core PRIVATE src/platform/usb/usb_libusb.cpp)
  message(STATUS "Native USB: libusb")
else()
  target_sources(lb_core PRIVATE src/platform/usb/usb_none.cpp)
  message(WARNING "libusb-1.0 not found: native USB disabled, the app will use the Python USB helper")
endif()
target_link_libraries(lb_core PUBLIC lb_assets)
find_package(Threads REQUIRED)
target_link_libraries(lb_core PUBLIC Threads::Threads)
target_compile_definitions(lb_core PRIVATE LB_VERSION="${PROJECT_VERSION}")
# Nightly builds (the nightly branch) take Lightbulb OS from nightly prereleases too.
option(LB_NIGHTLY "Nightly build: also download Lightbulb OS from nightly prereleases" OFF)
if(LB_NIGHTLY)
  target_compile_definitions(lb_core PRIVATE LB_NIGHTLY)
endif()
if(MSVC)
  target_compile_options(lb_core PRIVATE /W4 /utf-8)
else()
  target_compile_options(lb_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---------------------------------------------------------------------------
# Dear ImGui (vendored, SDL3 + OpenGL3/GLES3 backends)
# ---------------------------------------------------------------------------
add_library(imgui STATIC
  third_party/imgui/imgui.cpp
  third_party/imgui/imgui_draw.cpp
  third_party/imgui/imgui_tables.cpp
  third_party/imgui/imgui_widgets.cpp
  $<$<NOT:$<BOOL:${ANDROID}>>:third_party/imgui/imgui_demo.cpp>
  third_party/imgui/backends/imgui_impl_sdl3.cpp
  third_party/imgui/backends/imgui_impl_opengl3.cpp)
target_include_directories(imgui PUBLIC third_party/imgui third_party/imgui/backends)
target_link_libraries(imgui PUBLIC SDL3::SDL3)
target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
if(ANDROID)
  target_compile_definitions(imgui PUBLIC IMGUI_IMPL_OPENGL_ES3 IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS)
  target_compile_options(imgui PRIVATE -O2)
  target_link_libraries(imgui PUBLIC android log)
  target_link_libraries(imgui PUBLIC GLESv3 EGL)
endif()

# ---------------------------------------------------------------------------
# The app
# ---------------------------------------------------------------------------
set(LB_APP_SOURCES
  src/main.cpp
  src/ui/app.cpp
  src/ui/i18n.cpp
  src/ui/theme.cpp
  src/ui/widgets.cpp
  src/ui/updates_ui.cpp
  src/ui/tab_sd.cpp
  src/ui/tab_start.cpp
  src/ui/tab_patches.cpp
  src/ui/tab_raw.cpp
  src/ui/tab_dev.cpp
  src/ui/screenshot.cpp)

if(ANDROID)
  # SDL's Android Java activity loads libmain.so
  add_library(main SHARED ${LB_APP_SOURCES} src/platform/android/platform_android.cpp src/platform/android/vsync_android.cpp)
  target_link_libraries(main PRIVATE android log)  # sources are here so its JNI functions are exported
  set(LB_APP_TARGET main)
else()
  add_executable(lightbulb-studio WIN32 ${LB_APP_SOURCES})
  if(WIN32)
    target_sources(lightbulb-studio PRIVATE packaging/windows/lightbulb.rc)
  endif()
  set(LB_APP_TARGET lightbulb-studio)
endif()
target_link_libraries(${LB_APP_TARGET} PRIVATE lb_core imgui SDL3::SDL3)
target_compile_definitions(${LB_APP_TARGET} PRIVATE LB_VERSION="${PROJECT_VERSION}")
if(MSVC)
  target_compile_options(${LB_APP_TARGET} PRIVATE /utf-8)
endif()
# Release builds may replace themselves with a newer release. Your own builds only tell you about it.
option(LB_SELF_UPDATE "Let the app install its own updates (official releases)" OFF)
if(LB_SELF_UPDATE)
  target_compile_definitions(${LB_APP_TARGET} PRIVATE LB_SELF_UPDATE)
endif()
if(APPLE)
  set_target_properties(${LB_APP_TARGET} PROPERTIES MACOSX_BUNDLE TRUE)
endif()

if(NOT ANDROID AND NOT WIN32 AND NOT APPLE)
  include(GNUInstallDirs)
  install(TARGETS lightbulb-studio RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(FILES helper/lb_usb_helper.py DESTINATION ${CMAKE_INSTALL_DATADIR}/lightbulb-studio)
  install(FILES packaging/linux/org.s5iiunlock.LightbulbStudio.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
endif()

# ---------------------------------------------------------------------------
# Virtual CinemaDNG Mount Daemon (Linux FUSE3/2, macOS macFUSE, Windows WinFsp)
# ---------------------------------------------------------------------------
option(LB_BUILD_VDNG "Build the lightbulb-vdng Virtual CinemaDNG filesystem helper" ON)
if(LB_BUILD_VDNG AND NOT ANDROID)
  set(LB_HAVE_FUSE OFF)
  if(WIN32)
    # The WinFsp install, or on Linux the files from scripts/get_winfsp.sh (cross-builds).
    set(WINFSP_ROOT "$ENV{ProgramFiles\(x86\)}/WinFsp" CACHE PATH "WinFsp installation directory")
    find_path(WINFSP_INCLUDE_DIR fuse.h PATHS "${WINFSP_ROOT}/inc/fuse" "C:/Program Files (x86)/WinFsp/inc/fuse"
              NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
    find_file(WINFSP_LIBRARY NAMES winfsp-x64.lib PATHS "${WINFSP_ROOT}/lib" "C:/Program Files (x86)/WinFsp/lib"
              NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
    if(WINFSP_INCLUDE_DIR AND WINFSP_LIBRARY)
      add_executable(lightbulb-vdng src/vdng/vdng_main.cpp packaging/windows/vdng.rc)
      target_include_directories(lightbulb-vdng PRIVATE "${WINFSP_INCLUDE_DIR}")
      # Loaded from the WinFsp folder at run time (vdng_main.cpp), so the program starts without it.
      target_link_libraries(lightbulb-vdng PRIVATE lb_core "${WINFSP_LIBRARY}" -Wl,-delayload=winfsp-x64.dll)
      set(LB_HAVE_FUSE ON)
      message(STATUS "Virtual CinemaDNG (lightbulb-vdng): WinFsp")
    endif()
  elseif(APPLE)
    find_path(MACFUSE_INCLUDE_DIR fuse.h PATHS /usr/local/include/fuse /opt/homebrew/include/fuse /Library/Frameworks/macFUSE.framework/Headers)
    find_library(MACFUSE_LIBRARY NAMES fuse macfuse PATHS /usr/local/lib /opt/homebrew/lib /Library/Frameworks)
    if(MACFUSE_INCLUDE_DIR AND MACFUSE_LIBRARY)
      add_executable(lightbulb-vdng src/vdng/vdng_main.cpp)
      target_include_directories(lightbulb-vdng PRIVATE "${MACFUSE_INCLUDE_DIR}")
      target_link_libraries(lightbulb-vdng PRIVATE lb_core "${MACFUSE_LIBRARY}")
      set(LB_HAVE_FUSE ON)
      message(STATUS "Virtual CinemaDNG (lightbulb-vdng): macFUSE")
    endif()
  else()
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
      pkg_check_modules(FUSE3 IMPORTED_TARGET fuse3)
      if(FUSE3_FOUND)
        add_executable(lightbulb-vdng src/vdng/vdng_main.cpp)
        target_compile_definitions(lightbulb-vdng PRIVATE LB_VDNG_FUSE3)
        target_link_libraries(lightbulb-vdng PRIVATE lb_core PkgConfig::FUSE3)
        set(LB_HAVE_FUSE ON)
        message(STATUS "Virtual CinemaDNG (lightbulb-vdng): libfuse3")
      else()
        pkg_check_modules(FUSE2 IMPORTED_TARGET fuse)
        if(FUSE2_FOUND)
          add_executable(lightbulb-vdng src/vdng/vdng_main.cpp)
          target_link_libraries(lightbulb-vdng PRIVATE lb_core PkgConfig::FUSE2)
          set(LB_HAVE_FUSE ON)
          message(STATUS "Virtual CinemaDNG (lightbulb-vdng): libfuse2")
        endif()
      endif()
    endif()
  endif()
  if(LB_HAVE_FUSE AND NOT WIN32 AND NOT APPLE)
    install(TARGETS lightbulb-vdng RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  elseif(NOT LB_HAVE_FUSE)
    message(STATUS "Virtual CinemaDNG (lightbulb-vdng): skipped (install fuse3 / macFUSE / WinFsp to enable)")
  endif()
endif()

if(NOT ANDROID)
# Copy the USB helper next to the binary so a build-tree run finds it.
add_custom_command(TARGET ${LB_APP_TARGET} POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          ${CMAKE_CURRENT_SOURCE_DIR}/helper/lb_usb_helper.py
          $<TARGET_FILE_DIR:${LB_APP_TARGET}>/lb_usb_helper.py)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(LB_BUILD_TESTS AND NOT ANDROID)
  enable_testing()
  add_executable(lb_core_tests tests/core_tests.cpp)
  target_link_libraries(lb_core_tests PRIVATE lb_core)
  target_compile_definitions(lb_core_tests PRIVATE LB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
  add_test(NAME core COMMAND lb_core_tests)
endif()

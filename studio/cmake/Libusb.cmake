# Builds libusb from its release sources (Windows and Android, where there is no
# system package). Defines the static library target `lb_libusb`.
include(FetchContent)
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(libusb_src
  URL https://github.com/libusb/libusb/releases/download/v1.0.30/libusb-1.0.30.tar.bz2
  URL_HASH SHA256=fea36f34f9156400209595e300840767ab1a385ede1dc7ee893015aea9c6dbaf
  SOURCE_SUBDIR none)
FetchContent_MakeAvailable(libusb_src)
set(U ${libusb_src_SOURCE_DIR}/libusb)
set(src ${U}/core.c ${U}/descriptor.c ${U}/hotplug.c ${U}/io.c ${U}/strerror.c ${U}/sync.c)
if(WIN32)
  list(APPEND src ${U}/os/events_windows.c ${U}/os/threads_windows.c ${U}/os/windows_common.c
       ${U}/os/windows_usbdk.c ${U}/os/windows_winusb.c)
  set(cfg ${CMAKE_CURRENT_BINARY_DIR}/libusb_config)
  file(WRITE ${cfg}/config.h "#define DEFAULT_VISIBILITY\n#define ENABLE_LOGGING 1\n#define PLATFORM_WINDOWS 1\n#define PRINTF_FORMAT(a, b)\n#define _WIN32_WINNT 0x0A00\n")
else()
  list(APPEND src ${U}/os/events_posix.c ${U}/os/threads_posix.c ${U}/os/linux_usbfs.c ${U}/os/linux_netlink.c)
  set(cfg ${libusb_src_SOURCE_DIR}/android)
endif()
add_library(lb_libusb STATIC ${src})
target_include_directories(lb_libusb SYSTEM PUBLIC ${U} PRIVATE ${U}/os ${cfg})
if(ANDROID)
  target_link_libraries(lb_libusb PUBLIC log)
endif()
target_compile_options(lb_libusb PRIVATE -w)

// Android-only extras behind platform_android.cpp.
#pragma once
#include <functional>
#include <string>

namespace lb::platform {
void android_pick_card(std::function<void(std::string)> done);  // called on another thread with a /saf/ path
bool android_needs_card_permission();  // "All files access" is not granted yet
void android_ask_card_permission();    // opens the system page for it
std::string android_unreadable_volume();  // mounted removable volume blocked from POSIX access (needs SAF)
int android_open_content_fd(const std::string& uri);  // read-only fd for content:// URI, or -1
// Paths under /downloads/ are written to the phone's Download folder (write-only). This is where
// the last one went, e.g. "Download/Lightbulb/BULB.TXT" (Android may have renamed it).
std::string android_last_download();
void android_wait_vsync();  // sleeps until the next screen refresh (40 ms at most)
int android_usb_open();  // fd, -1 not plugged in, -2 waiting for permission, -3 failed
void android_usb_close();
void android_usb_ask_again();
}  // namespace lb::platform

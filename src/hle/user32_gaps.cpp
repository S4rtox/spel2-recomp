// Clean-room Win64 HLE64 implementations for user32.dll imports not present
// in SwARc (MonitorFromWindow, GetMonitorInfoA, FlashWindowEx,
// IsClipboardFormatAvailable).

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "win32/hle.h"
#include "win32/input_state.h"
#include "win32/user32_window.h"

namespace recomp::hle {
namespace {

constexpr const char* kDll = "user32.dll";
constexpr uint32_t kPrimaryMonitor = 0x00050001u;
constexpr uint32_t kMonitorInfoFPrimary = 1u;

struct WinRect {
  int32_t left;
  int32_t top;
  int32_t right;
  int32_t bottom;
};
static_assert(sizeof(WinRect) == 16);

struct WinMonitorInfo {
  uint32_t cbSize;
  WinRect rcMonitor;
  WinRect rcWork;
  uint32_t dwFlags;
};
static_assert(sizeof(WinMonitorInfo) == 40);
static_assert(offsetof(WinMonitorInfo, rcMonitor) == 4);
static_assert(offsetof(WinMonitorInfo, rcWork) == 20);
static_assert(offsetof(WinMonitorInfo, dwFlags) == 36);

struct WinMonitorInfoExA {
  WinMonitorInfo base;
  char szDevice[32];
};
static_assert(sizeof(WinMonitorInfoExA) == 72);
static_assert(offsetof(WinMonitorInfoExA, szDevice) == 40);

// HMONITOR MonitorFromWindow(HWND hwnd, DWORD dwFlags)
HLE64(kDll, MonitorFromWindow, 2) {
  return HandleRet(kPrimaryMonitor);
}

// BOOL GetMonitorInfoA(HMONITOR hMonitor, LPMONITORINFO lpmi)
HLE64(kDll, GetMonitorInfoA, 2) {
  const gaddr lpmi = Arg(c, 1);
  if (!lpmi) return 0;

  const uint32_t cb = Rd32(lpmi);
  if (cb != sizeof(WinMonitorInfo) && cb != sizeof(WinMonitorInfoExA)) {
    return 0;
  }

  WinRect mon{0, 0, g_display_w > 0 ? g_display_w : 1280,
              g_display_h > 0 ? g_display_h : 720};
  WinRect work = mon;

#ifndef __ANDROID__
  if (OnMainThread()) {
    EnsureSdlVideo();
    SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    if (primary) {
      SDL_Rect b{};
      if (SDL_GetDisplayBounds(primary, &b)) {
        mon = {b.x, b.y, b.x + b.w, b.y + b.h};
        work = mon;
      }
      SDL_Rect usable{};
      if (SDL_GetDisplayUsableBounds(primary, &usable)) {
        work = {usable.x, usable.y, usable.x + usable.w, usable.y + usable.h};
      }
    }
  }
#endif

  WinMonitorInfo mi{};
  mi.cbSize = cb;
  mi.rcMonitor = mon;
  mi.rcWork = work;
  mi.dwFlags = kMonitorInfoFPrimary;
  std::memcpy(GPtr(lpmi), &mi, sizeof(mi));

  if (cb == sizeof(WinMonitorInfoExA)) {
    char dev[32] = {};
    std::strncpy(dev, "\\\\.\\DISPLAY1", sizeof(dev) - 1);
    std::memcpy(GPtr(lpmi + offsetof(WinMonitorInfoExA, szDevice)), dev, sizeof(dev));
  }
  return 1;
}

// BOOL FlashWindowEx(PFLASHWINFO pfwi)
HLE64(kDll, FlashWindowEx, 1) {
  return 0;
}

// BOOL IsClipboardFormatAvailable(UINT format)
HLE64(kDll, IsClipboardFormatAvailable, 1) {
  return 0;
}

}  // namespace
}  // namespace recomp::hle

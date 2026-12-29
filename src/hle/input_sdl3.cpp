// Clean-room Win64 SDL3 input bridge for Spelunky 2 (M4):
// - xinput9_1_0.dll: XInputGetState, XInputSetState backed by SDL3 gamepads
// - dinput8.dll: DirectInput8Create + Win64 COM IDirectInput8A /
//   IDirectInputDevice8A (keyboard/mouse via SwARc raw input; never
//   double-enumerates controllers already claimed by XInput)
//
// Includes single_pad duplicate-player guard (SPEL2_SINGLE_PAD=1 caps XInput
// to slot 0 and always filters XInput-claimed pads out of DirectInput8).

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

#include "runtime/log.h"
#include "win32/hle.h"
#include "win32/input_state.h"
#include "win32/kernel32_state.h"
#include "win32/process.h"
#include "win32/user32_window.h"

namespace recomp::hle {
namespace {

constexpr const char* kXInputDll = "xinput9_1_0.dll";
constexpr const char* kDInputDll = "dinput8.dll";

constexpr uint32_t kErrorSuccess = 0;
constexpr uint32_t kErrorBadArguments = 160;
constexpr uint32_t kErrorDeviceNotConnected = 1167;

constexpr uint32_t kDiOk = 0;
constexpr uint32_t kDiBufferOverflow = 1;
constexpr uint32_t kDiErrInvalidParam = 0x80070057u;
constexpr uint32_t kDiErrNoInterface = 0x80004002u;
constexpr uint32_t kDiErrDeviceNotReg = 0x80040154u;
constexpr uint32_t kDiErrNotAcquired = 0x8007000Cu;
constexpr uint32_t kDiErrUnsupported = 0x80004001u;

constexpr uint32_t kDi8DevClassAll = 0;
constexpr uint32_t kDi8DevClassPointer = 2;
constexpr uint32_t kDi8DevClassKeyboard = 3;
constexpr uint32_t kDi8DevTypeMouse = 0x12u | (2u << 8);
constexpr uint32_t kDi8DevTypeKeyboard = 0x13u | (4u << 8);
constexpr uint32_t kDidcAttached = 0x1u;
constexpr uint32_t kDipropBufferSize = 1;
constexpr uint32_t kDipropAxisMode = 2;
constexpr uint32_t kDiGddPeek = 1;

constexpr uint32_t kDiOfsX = 0;
constexpr uint32_t kDiOfsY = 4;
constexpr uint32_t kDiOfsZ = 8;
constexpr uint32_t kDiOfsButton0 = 12;

struct WinGuid {
  uint32_t data1;
  uint16_t data2;
  uint16_t data3;
  uint8_t data4[8];
};
static_assert(sizeof(WinGuid) == 16);

inline bool GuidEq(const WinGuid& a, const WinGuid& b) {
  return std::memcmp(&a, &b, sizeof(WinGuid)) == 0;
}

constexpr WinGuid kGuidSysMouse = {
    0x6F1D2B60u, 0xD5A0u, 0x11CFu, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
constexpr WinGuid kGuidSysKeyboard = {
    0x6F1D2B61u, 0xD5A0u, 0x11CFu, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
constexpr WinGuid kIidIUnknown = {
    0x00000000u, 0x0000u, 0x0000u, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
constexpr WinGuid kIidIDirectInput8A = {
    0xBF798030u, 0x483Au, 0x4DA2u, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
constexpr WinGuid kIidIDirectInputDevice8A = {
    0x54D41080u, 0xDC15u, 0x4833u, {0xA4, 0x1B, 0x74, 0x8F, 0x73, 0xA3, 0x81, 0x79}};

// ---- XInput Win64 structs ---------------------------------------------------

struct WinXInputGamepad {
  uint16_t wButtons;
  uint8_t bLeftTrigger;
  uint8_t bRightTrigger;
  int16_t sThumbLX;
  int16_t sThumbLY;
  int16_t sThumbRX;
  int16_t sThumbRY;
};
static_assert(sizeof(WinXInputGamepad) == 12);
static_assert(offsetof(WinXInputGamepad, sThumbLX) == 4);

struct WinXInputState {
  uint32_t dwPacketNumber;
  WinXInputGamepad Gamepad;
};
static_assert(sizeof(WinXInputState) == 16);
static_assert(offsetof(WinXInputState, Gamepad) == 4);

struct WinXInputVibration {
  uint16_t wLeftMotorSpeed;
  uint16_t wRightMotorSpeed;
};
static_assert(sizeof(WinXInputVibration) == 4);

// ---- DirectInput8 Win64 structs ---------------------------------------------

struct WinDiDevCaps {
  uint32_t dwSize;
  uint32_t dwFlags;
  uint32_t dwDevType;
  uint32_t dwAxes;
  uint32_t dwButtons;
  uint32_t dwPOVs;
  uint32_t dwFFSamplePeriod;
  uint32_t dwFFMinTimeResolution;
  uint32_t dwFirmwareRevision;
  uint32_t dwHardwareRevision;
  uint32_t dwFFDriverVersion;
};
static_assert(sizeof(WinDiDevCaps) == 44);

struct WinDiDeviceInstanceA {
  uint32_t dwSize;
  WinGuid guidInstance;
  WinGuid guidProduct;
  uint32_t dwDevType;
  char tszInstanceName[260];
  char tszProductName[260];
  WinGuid guidFFDriver;
  uint16_t wUsagePage;
  uint16_t wUsage;
};
static_assert(sizeof(WinDiDeviceInstanceA) == 580);
static_assert(offsetof(WinDiDeviceInstanceA, guidInstance) == 4);
static_assert(offsetof(WinDiDeviceInstanceA, tszInstanceName) == 40);
static_assert(offsetof(WinDiDeviceInstanceA, tszProductName) == 300);

struct WinDiDeviceObjectData64 {
  uint32_t dwOfs;
  uint32_t dwData;
  uint32_t dwTimeStamp;
  uint32_t dwSequence;
  uint64_t uAppData;
};
static_assert(sizeof(WinDiDeviceObjectData64) == 24);
static_assert(offsetof(WinDiDeviceObjectData64, uAppData) == 16);

// ---- XInput state -----------------------------------------------------------

struct PadSlot {
  SDL_Gamepad* gp = nullptr;
  SDL_JoystickID id = 0;
  uint32_t packet = 0;
  WinXInputGamepad last{};
};

std::mutex g_xinput_mu;
bool g_gamepad_init = false;
PadSlot g_pads[4];
std::set<SDL_JoystickID> g_xinput_claimed_ids;

std::atomic<int> g_deadzone_pct{0};
std::once_flag g_deadzone_init_once;
std::atomic<bool> g_touch_enabled{false};
std::atomic<uint32_t> g_touch_buttons{0};
std::atomic<uint32_t> g_touch_axes{0};
std::atomic<uint32_t> g_touch_triggers{0};
std::atomic<bool> g_has_physical_pad{false};

WinXInputGamepad g_slot0_last{};
uint32_t g_slot0_packet = 0;

int StickDeadzonePct() {
  std::call_once(g_deadzone_init_once, [] {
    if (const char* e = std::getenv("SPEL2_DEADZONE"); e && *e) {
      int v = std::atoi(e);
      v = std::clamp(v, 0, 50);
      g_deadzone_pct.store(v, std::memory_order_relaxed);
    }
  });
  return g_deadzone_pct.load(std::memory_order_relaxed);
}

void ApplyRadialDeadzone(int16_t& x, int16_t& y, int dz_pct) {
  if (dz_pct <= 0) return;
  const float dz = float(std::clamp(dz_pct, 0, 50)) / 100.0f;
  const float fx = float(x) / 32767.0f;
  const float fy = float(y) / 32767.0f;
  const float mag = std::sqrt(fx * fx + fy * fy);
  if (mag <= dz) {
    x = 0;
    y = 0;
    return;
  }
  const float scaled = std::min(1.0f, (mag - dz) / (1.0f - dz));
  const float factor = scaled / mag;
  x = int16_t(std::clamp(int(std::lround(fx * factor * 32767.0f)), -32767, 32767));
  y = int16_t(std::clamp(int(std::lround(fy * factor * 32767.0f)), -32767, 32767));
}

WinXInputGamepad SampleTouchGamepad() {
  WinXInputGamepad g{};
  const uint32_t btns = g_touch_buttons.load(std::memory_order_relaxed);
  const uint32_t axes = g_touch_axes.load(std::memory_order_relaxed);
  const uint32_t trigs = g_touch_triggers.load(std::memory_order_relaxed);
  g.wButtons = uint16_t(btns & 0xFFFFu);
  g.bLeftTrigger = uint8_t(trigs & 0xFFu);
  g.bRightTrigger = uint8_t((trigs >> 8) & 0xFFu);
  g.sThumbLX = int16_t(uint16_t(axes & 0xFFFFu));
  g.sThumbLY = int16_t(uint16_t((axes >> 16) & 0xFFFFu));
  return g;
}

extern "C" void spel2_set_stick_deadzone(int pct) {
  int clamped = std::clamp(pct, 0, 50);
  int prev = g_deadzone_pct.exchange(clamped, std::memory_order_relaxed);
  if (prev != clamped) {
    std::fprintf(stderr, "[input] stick deadzone -> %d%%\n", clamped);
  }
}

extern "C" void spel2_touch_set_enabled(bool enabled) {
  bool prev = g_touch_enabled.exchange(enabled, std::memory_order_relaxed);
  if (!enabled && prev) {
    g_touch_buttons.store(0, std::memory_order_relaxed);
    g_touch_axes.store(0, std::memory_order_relaxed);
    g_touch_triggers.store(0, std::memory_order_relaxed);
  }
}

extern "C" void spel2_touch_set_state(uint32_t buttons, int16_t lx, int16_t ly,
                                      uint8_t lt, uint8_t rt) {
  g_touch_buttons.store(buttons & 0xFFFFu, std::memory_order_relaxed);
  const uint32_t packed_axes =
      uint32_t(uint16_t(lx)) | (uint32_t(uint16_t(ly)) << 16);
  g_touch_axes.store(packed_axes, std::memory_order_relaxed);
  const uint32_t packed_trigs = uint32_t(lt) | (uint32_t(rt) << 8);
  g_touch_triggers.store(packed_trigs, std::memory_order_relaxed);
}

extern "C" bool spel2_has_physical_gamepad() {
  return g_has_physical_pad.load(std::memory_order_relaxed);
}

#ifdef __ANDROID__
extern "C" void spel2_android_on_gamepad_changed(bool connected);
#endif

void NotifyPhysicalGamepadLocked(bool any_pad) {
  const bool prev_pad = g_has_physical_pad.exchange(any_pad, std::memory_order_relaxed);
#ifdef __ANDROID__
  if (any_pad != prev_pad) {
    spel2_android_on_gamepad_changed(any_pad);
  }
#else
  (void)prev_pad;
#endif
}

uint32_t MaxPadSlots() {
  static const uint32_t n = [] {
    const char* e = std::getenv("SPEL2_SINGLE_PAD");
    return (e && std::strcmp(e, "1") == 0) ? 1u : 4u;
  }();
  return n;
}

void RefreshPadsLocked() {
  if (!g_gamepad_init) {
    if (!OnMainThread() || Background()) return;
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
      WarnF("[input] SDL_INIT_GAMEPAD failed: %s\n", SDL_GetError());
      return;
    }
    g_gamepad_init = true;
  }

  for (PadSlot& p : g_pads) {
    if (p.gp && !SDL_GamepadConnected(p.gp)) {
      g_xinput_claimed_ids.erase(p.id);
      SDL_CloseGamepad(p.gp);
      p = PadSlot{};
    }
  }

  bool any_pad = false;
  for (const PadSlot& p : g_pads) {
    if (p.gp) {
      any_pad = true;
      break;
    }
  }

  const auto now = std::chrono::steady_clock::now();
  static std::chrono::steady_clock::time_point last_scan{};
  static bool scanned_once = false;
  if (scanned_once && (now - last_scan) < std::chrono::milliseconds(500)) {
    NotifyPhysicalGamepadLocked(any_pad);
    return;
  }
  last_scan = now;
  scanned_once = true;

  const uint32_t max_slots = MaxPadSlots();
  int count = 0;
  SDL_JoystickID* ids = SDL_GetGamepads(&count);
  for (int i = 0; ids && i < count; ++i) {
    if (g_xinput_claimed_ids.count(ids[i])) continue;
    for (uint32_t s = 0; s < max_slots; ++s) {
      if (g_pads[s].gp) continue;
      SDL_Gamepad* gp = SDL_OpenGamepad(ids[i]);
      if (gp) {
        g_pads[s].gp = gp;
        g_pads[s].id = ids[i];
        g_xinput_claimed_ids.insert(ids[i]);
        any_pad = true;
        std::fprintf(stderr, "[input] XInput slot %u <- SDL gamepad '%s' (id=%u)\n",
                     s, SDL_GetGamepadName(gp), unsigned(ids[i]));
      }
      break;
    }
  }
  SDL_free(ids);
  NotifyPhysicalGamepadLocked(any_pad);
}

int16_t ReadStick(SDL_Gamepad* gp, SDL_GamepadAxis axis, bool flip) {
  int v = SDL_GetGamepadAxis(gp, axis);
  if (flip) v = -v;
  return int16_t(std::clamp(v, -32768, 32767));
}

uint8_t ReadTrigger(SDL_Gamepad* gp, SDL_GamepadAxis axis) {
  int v = SDL_GetGamepadAxis(gp, axis);
  return uint8_t(std::clamp(v, 0, 32767) * 255 / 32767);
}

WinXInputGamepad SampleGamepad(SDL_Gamepad* gp) {
  static constexpr std::pair<SDL_GamepadButton, uint16_t> kMap[] = {
      {SDL_GAMEPAD_BUTTON_DPAD_UP, 0x0001u},
      {SDL_GAMEPAD_BUTTON_DPAD_DOWN, 0x0002u},
      {SDL_GAMEPAD_BUTTON_DPAD_LEFT, 0x0004u},
      {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, 0x0008u},
      {SDL_GAMEPAD_BUTTON_START, 0x0010u},
      {SDL_GAMEPAD_BUTTON_BACK, 0x0020u},
      {SDL_GAMEPAD_BUTTON_LEFT_STICK, 0x0040u},
      {SDL_GAMEPAD_BUTTON_RIGHT_STICK, 0x0080u},
      {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, 0x0100u},
      {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, 0x0200u},
      {SDL_GAMEPAD_BUTTON_SOUTH, 0x1000u},
      {SDL_GAMEPAD_BUTTON_EAST, 0x2000u},
      {SDL_GAMEPAD_BUTTON_WEST, 0x4000u},
      {SDL_GAMEPAD_BUTTON_NORTH, 0x8000u},
  };
  WinXInputGamepad g{};
  for (const auto& [btn, bit] : kMap) {
    if (SDL_GetGamepadButton(gp, btn)) g.wButtons |= bit;
  }
  g.bLeftTrigger = ReadTrigger(gp, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
  g.bRightTrigger = ReadTrigger(gp, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
  g.sThumbLX = ReadStick(gp, SDL_GAMEPAD_AXIS_LEFTX, false);
  g.sThumbLY = ReadStick(gp, SDL_GAMEPAD_AXIS_LEFTY, true);
  g.sThumbRX = ReadStick(gp, SDL_GAMEPAD_AXIS_RIGHTX, false);
  g.sThumbRY = ReadStick(gp, SDL_GAMEPAD_AXIS_RIGHTY, true);
  const int dz = StickDeadzonePct();
  if (dz > 0) {
    ApplyRadialDeadzone(g.sThumbLX, g.sThumbLY, dz);
    ApplyRadialDeadzone(g.sThumbRX, g.sThumbRY, dz);
  }
  return g;
}

HLE64(kXInputDll, XInputGetState, 2) {
  const uint32_t idx = uint32_t(Arg(c, 0));
  const gaddr out = Arg(c, 1);
  if (idx >= MaxPadSlots()) return kErrorDeviceNotConnected;
  if (!out) return kErrorBadArguments;
  std::lock_guard<std::mutex> l(g_xinput_mu);
  RefreshPadsLocked();
  PadSlot& p = g_pads[idx];
  const bool touch_on = (idx == 0) && g_touch_enabled.load(std::memory_order_relaxed);
  if (!p.gp && !touch_on) return kErrorDeviceNotConnected;

  if (idx == 0) {
    WinXInputGamepad gp{};
    if (p.gp) gp = SampleGamepad(p.gp);
    if (touch_on) {
      const WinXInputGamepad t = SampleTouchGamepad();
      gp.wButtons |= t.wButtons;
      gp.bLeftTrigger = std::max(gp.bLeftTrigger, t.bLeftTrigger);
      gp.bRightTrigger = std::max(gp.bRightTrigger, t.bRightTrigger);
      if (t.sThumbLX != 0 || t.sThumbLY != 0) {
        gp.sThumbLX = t.sThumbLX;
        gp.sThumbLY = t.sThumbLY;
      }
    }
    if (std::memcmp(&gp, &g_slot0_last, sizeof(gp)) != 0) {
      g_slot0_last = gp;
      ++g_slot0_packet;
    }
    WinXInputState st{g_slot0_packet, gp};
    std::memcpy(GPtr(out), &st, sizeof(st));
    return kErrorSuccess;
  }

  WinXInputGamepad gp = SampleGamepad(p.gp);
  if (std::memcmp(&gp, &p.last, sizeof(gp)) != 0) {
    p.last = gp;
    ++p.packet;
  }
  WinXInputState st{p.packet, gp};
  std::memcpy(GPtr(out), &st, sizeof(st));
  return kErrorSuccess;
}

HLE64(kXInputDll, XInputSetState, 2) {
  const uint32_t idx = uint32_t(Arg(c, 0));
  const gaddr vib_va = Arg(c, 1);
  if (idx >= MaxPadSlots()) return kErrorDeviceNotConnected;
  if (!vib_va) return kErrorBadArguments;
  std::lock_guard<std::mutex> l(g_xinput_mu);
  RefreshPadsLocked();
  PadSlot& p = g_pads[idx];
  if (!p.gp) return kErrorDeviceNotConnected;
  WinXInputVibration vib{};
  std::memcpy(&vib, GPtr(vib_va), sizeof(vib));
  SDL_RumbleGamepad(p.gp, vib.wLeftMotorSpeed, vib.wRightMotorSpeed, 0xFFFFFFFFu);
  return kErrorSuccess;
}

// ---- DirectInput8 Win64 COM -------------------------------------------------

struct DiObject {
  bool is_device = false;
  bool keyboard = false;
  uint32_t refs = 1;
  bool acquired = false;
  bool absolute = false;
  uint32_t data_size = 0;
  uint32_t buffer_size = 0;
  bool overflow = false;
  std::deque<WinDiDeviceObjectData64> buffer;
  int32_t axis[3] = {};
  uint8_t buttons[8] = {};
  uint8_t keys[256] = {};
};

std::mutex g_di_mu;
std::unordered_map<gaddr, DiObject*> g_di_objs;
std::set<DiObject*> g_di_acquired;
bool g_raw_hook_installed = false;
uint32_t g_di_seq = 0;

void OnRawInput(const RawInput& in) {
  std::lock_guard<std::mutex> l(g_di_mu);
  for (DiObject* d : g_di_acquired) {
    if (d->keyboard) {
      if (in.kind != RawInput::Key || in.code >= 256) continue;
      uint8_t v = in.value ? 0x80 : 0;
      if (d->keys[in.code] == v) continue;
      d->keys[in.code] = v;
      if (d->buffer_size) {
        if (d->buffer.size() >= d->buffer_size) {
          d->buffer.pop_front();
          d->overflow = true;
        }
        d->buffer.push_back({in.code, v, in.time_ms, ++g_di_seq, 0});
      }
      continue;
    }
    switch (in.kind) {
      case RawInput::MouseX:
      case RawInput::MouseY:
      case RawInput::Wheel: {
        int a = in.kind == RawInput::MouseX ? 0 : (in.kind == RawInput::MouseY ? 1 : 2);
        d->axis[a] += in.value;
        if (d->buffer_size) {
          if (d->buffer.size() >= d->buffer_size) {
            d->buffer.pop_front();
            d->overflow = true;
          }
          uint32_t ofs = a == 0 ? kDiOfsX : (a == 1 ? kDiOfsY : kDiOfsZ);
          uint32_t data = uint32_t(d->absolute ? d->axis[a] : in.value);
          d->buffer.push_back({ofs, data, in.time_ms, ++g_di_seq, 0});
        }
        break;
      }
      case RawInput::MouseButton:
        if (in.code < 8) {
          d->buttons[in.code] = in.value ? 0x80 : 0;
          if (d->buffer_size) {
            if (d->buffer.size() >= d->buffer_size) {
              d->buffer.pop_front();
              d->overflow = true;
            }
            d->buffer.push_back({kDiOfsButton0 + in.code, d->buttons[in.code], in.time_ms,
                                 ++g_di_seq, 0});
          }
        }
        break;
      default:
        break;
    }
  }
}

void EnsureRawHookLocked() {
  if (!g_raw_hook_installed) {
    SetRawInputSink(&OnRawInput);
    g_raw_hook_installed = true;
  }
}

DiObject* LookupDi(gaddr obj) {
  std::lock_guard<std::mutex> l(g_di_mu);
  auto it = g_di_objs.find(obj);
  return it != g_di_objs.end() ? it->second : nullptr;
}

void FillDeviceInstance(WinDiDeviceInstanceA* out, bool keyboard) {
  std::memset(out, 0, sizeof(*out));
  out->dwSize = sizeof(*out);
  out->guidInstance = keyboard ? kGuidSysKeyboard : kGuidSysMouse;
  out->guidProduct = out->guidInstance;
  out->dwDevType = keyboard ? kDi8DevTypeKeyboard : kDi8DevTypeMouse;
  std::strncpy(out->tszInstanceName, keyboard ? "Keyboard" : "Mouse",
               sizeof(out->tszInstanceName) - 1);
  std::strncpy(out->tszProductName, keyboard ? "Keyboard" : "Mouse",
               sizeof(out->tszProductName) - 1);
  out->wUsagePage = 1;
  out->wUsage = keyboard ? 6 : 2;
}

gaddr AllocDiObj(DiObject* d, gaddr vtbl) {
  gaddr p = HeapAllocProcess(16, true);
  Wr64(p, vtbl);
  Wr64(p + 8, 0x385455504E4944ull);  // 'DINPUT8'
  std::lock_guard<std::mutex> l(g_di_mu);
  g_di_objs[p] = d;
  return p;
}

// Forward declarations for vtables.
gaddr GetDi8Vtbl();
gaddr GetDiDev8Vtbl();

HLE64(kDInputDll, __di_qi, kCdecl) {
  const gaddr self = Arg(c, 0);
  const gaddr riid_va = Arg(c, 1);
  const gaddr ppv = Arg(c, 2);
  if (!ppv) return kDiErrInvalidParam;
  Wr64(ppv, 0);
  DiObject* d = LookupDi(self);
  if (!d || !riid_va) return kDiErrInvalidParam;
  WinGuid iid{};
  std::memcpy(&iid, GPtr(riid_va), sizeof(iid));
  bool match = GuidEq(iid, kIidIUnknown) ||
               (!d->is_device && GuidEq(iid, kIidIDirectInput8A)) ||
               (d->is_device && GuidEq(iid, kIidIDirectInputDevice8A));
  if (!match) return kDiErrNoInterface;
  std::lock_guard<std::mutex> l(g_di_mu);
  ++d->refs;
  Wr64(ppv, self);
  return kDiOk;
}

HLE64(kDInputDll, __di_addref, kCdecl) {
  std::lock_guard<std::mutex> l(g_di_mu);
  auto it = g_di_objs.find(Arg(c, 0));
  return it != g_di_objs.end() ? ++it->second->refs : 0;
}

HLE64(kDInputDll, __di_release, kCdecl) {
  const gaddr self = Arg(c, 0);
  DiObject* dead = nullptr;
  uint32_t left = 0;
  {
    std::lock_guard<std::mutex> l(g_di_mu);
    auto it = g_di_objs.find(self);
    if (it == g_di_objs.end()) return 0;
    left = --it->second->refs;
    if (left == 0) {
      dead = it->second;
      g_di_acquired.erase(dead);
      g_di_objs.erase(it);
      Wr64(self, 0);
      Wr64(self + 8, 0);
      HeapFreeProcess(self);
    }
  }
  delete dead;
  return left;
}

// IDirectInput8A::CreateDevice(rguid, lplpDevice, pUnkOuter)
HLE64(kDInputDll, __di8_create_device, kCdecl) {
  const gaddr rguid_va = Arg(c, 1);
  const gaddr ppv = Arg(c, 2);
  if (!ppv || !rguid_va) return kDiErrInvalidParam;
  Wr64(ppv, 0);
  WinGuid guid{};
  std::memcpy(&guid, GPtr(rguid_va), sizeof(guid));
  bool is_kb = GuidEq(guid, kGuidSysKeyboard);
  bool is_mouse = GuidEq(guid, kGuidSysMouse);
  if (!is_kb && !is_mouse) return kDiErrDeviceNotReg;
  auto* d = new DiObject();
  d->is_device = true;
  d->keyboard = is_kb;
  Wr64(ppv, AllocDiObj(d, GetDiDev8Vtbl()));
  return kDiOk;
}

// IDirectInput8A::EnumDevices(dwDevType, lpCallback, pvRef, dwFlags)
HLE64(kDInputDll, __di8_enum_devices, kCdecl) {
  const uint32_t dev_type = uint32_t(Arg(c, 1));
  const gaddr cb = Arg(c, 2);
  const gaddr pvref = Arg(c, 3);
  if (!cb) return kDiErrInvalidParam;

  // single_pad guard: never enumerate gamepads already handled via XInput9_1_0.
  auto invoke = [&](bool keyboard) {
    gaddr inst_va = HeapAllocProcess(sizeof(WinDiDeviceInstanceA), true);
    WinDiDeviceInstanceA inst{};
    FillDeviceInstance(&inst, keyboard);
    std::memcpy(GPtr(inst_va), &inst, sizeof(inst));
    uint64_t r = CallGuest(c, cb, {inst_va, pvref});
    HeapFreeProcess(inst_va);
    return r != 0;  // DIENUM_CONTINUE = 1
  };
  if (dev_type == kDi8DevClassAll || dev_type == kDi8DevClassKeyboard) {
    if (!invoke(true)) return kDiOk;
  }
  if (dev_type == kDi8DevClassAll || dev_type == kDi8DevClassPointer) {
    invoke(false);
  }
  return kDiOk;
}

HLE64(kDInputDll, __di8_initialize, kCdecl) { return kDiOk; }
HLE64(kDInputDll, __di8_get_device_status, kCdecl) {
  const gaddr rguid_va = Arg(c, 1);
  if (!rguid_va) return kDiErrInvalidParam;
  WinGuid guid{};
  std::memcpy(&guid, GPtr(rguid_va), sizeof(guid));
  return (GuidEq(guid, kGuidSysKeyboard) || GuidEq(guid, kGuidSysMouse))
             ? kDiOk
             : kDiErrDeviceNotReg;
}

// IDirectInputDevice8A methods
HLE64(kDInputDll, __didev_get_caps, kCdecl) {
  DiObject* d = LookupDi(Arg(c, 0));
  const gaddr out = Arg(c, 1);
  if (!d || !out) return kDiErrInvalidParam;
  WinDiDevCaps caps{};
  caps.dwSize = sizeof(caps);
  caps.dwFlags = kDidcAttached;
  if (d->keyboard) {
    caps.dwDevType = kDi8DevTypeKeyboard;
    caps.dwButtons = 256;
  } else {
    caps.dwDevType = kDi8DevTypeMouse;
    caps.dwAxes = 3;
    caps.dwButtons = 8;
  }
  std::memcpy(GPtr(out), &caps, sizeof(caps));
  return kDiOk;
}

HLE64(kDInputDll, __didev_enum_objects, kCdecl) { return kDiOk; }
HLE64(kDInputDll, __didev_get_property, kCdecl) { return kDiErrUnsupported; }

HLE64(kDInputDll, __didev_set_property, kCdecl) {
  DiObject* d = LookupDi(Arg(c, 0));
  const gaddr rguid = Arg(c, 1);
  const gaddr prop = Arg(c, 2);
  if (!d || !prop) return kDiErrInvalidParam;
  const uint32_t data = Rd32(prop + 16);
  // DIPROPHEADER on Win64: dwSize(4), dwHeaderSize(4), dwObj(4), dwHow(4) = 16 bytes -> dwData at +16.
  if (rguid == kDipropBufferSize) {
    std::lock_guard<std::mutex> l(g_di_mu);
    d->buffer_size = data;
    return kDiOk;
  }
  if (rguid == kDipropAxisMode) {
    std::lock_guard<std::mutex> l(g_di_mu);
    d->absolute = (data == 0);
    return kDiOk;
  }
  return kDiOk;
}

HLE64(kDInputDll, __didev_acquire, kCdecl) {
  DiObject* d = LookupDi(Arg(c, 0));
  if (!d) return kDiErrInvalidParam;
  std::lock_guard<std::mutex> l(g_di_mu);
  EnsureRawHookLocked();
  d->acquired = true;
  g_di_acquired.insert(d);
  return kDiOk;
}

HLE64(kDInputDll, __didev_unacquire, kCdecl) {
  DiObject* d = LookupDi(Arg(c, 0));
  if (!d) return kDiErrInvalidParam;
  std::lock_guard<std::mutex> l(g_di_mu);
  d->acquired = false;
  g_di_acquired.erase(d);
  return kDiOk;
}

HLE64(kDInputDll, __didev_get_state, kCdecl) {
  DiObject* d = LookupDi(Arg(c, 0));
  const uint32_t cb = uint32_t(Arg(c, 1));
  const gaddr out = Arg(c, 2);
  if (!d || !out) return kDiErrInvalidParam;
  std::lock_guard<std::mutex> l(g_di_mu);
  if (!d->acquired) return kDiErrNotAcquired;
  if (d->keyboard) {
    std::memcpy(GPtr(out), d->keys, std::min<uint32_t>(cb, 256));
    return kDiOk;
  }
  std::memset(GPtr(out), 0, cb);
  if (cb >= 16) {
    std::memcpy(GPtr(out), d->axis, 12);
    std::memcpy(GPtr(out + 12), d->buttons, std::min<uint32_t>(cb - 12, 8));
  }
  if (!d->absolute) d->axis[0] = d->axis[1] = d->axis[2] = 0;
  return kDiOk;
}

HLE64(kDInputDll, __didev_get_data, kCdecl) {
  DiObject* d = LookupDi(Arg(c, 0));
  const uint32_t cb_obj = uint32_t(Arg(c, 1));
  const gaddr out = Arg(c, 2);
  const gaddr pcount = Arg(c, 3);
  const uint32_t flags = uint32_t(Arg(c, 4));
  if (!d || !pcount || (cb_obj != 16 && cb_obj != 24)) return kDiErrInvalidParam;
  std::lock_guard<std::mutex> l(g_di_mu);
  if (!d->acquired) return kDiErrNotAcquired;
  uint32_t cap = Rd32(pcount);
  uint32_t n = std::min<uint32_t>(cap, uint32_t(d->buffer.size()));
  if (out) {
    for (uint32_t i = 0; i < n; ++i) {
      const auto& ev = d->buffer[i];
      if (cb_obj == 24) {
        std::memcpy(GPtr(out + uint64_t(i) * 24), &ev, 24);
      } else {
        std::memcpy(GPtr(out + uint64_t(i) * 16), &ev, 16);
      }
    }
  }
  if (!(flags & kDiGddPeek)) {
    for (uint32_t i = 0; i < n; ++i) d->buffer.pop_front();
  }
  Wr32(pcount, n);
  bool ov = d->overflow;
  if (!(flags & kDiGddPeek)) d->overflow = false;
  return ov ? kDiBufferOverflow : kDiOk;
}

HLE64(kDInputDll, __didev_set_data_format, kCdecl) {
  DiObject* d = LookupDi(Arg(c, 0));
  const gaddr fmt = Arg(c, 1);
  if (!d || !fmt) return kDiErrInvalidParam;
  d->data_size = Rd32(fmt + 12);  // DIDATAFORMAT::dwDataSize
  return kDiOk;
}

HLE64(kDInputDll, __didev_set_event_notif, kCdecl) { return kDiOk; }
HLE64(kDInputDll, __didev_set_coop_level, kCdecl) { return kDiOk; }
HLE64(kDInputDll, __didev_poll, kCdecl) { return kDiOk; }
HLE64(kDInputDll, __didev_get_device_info, kCdecl) {
  DiObject* d = LookupDi(Arg(c, 0));
  const gaddr out = Arg(c, 1);
  if (!d || !out) return kDiErrInvalidParam;
  WinDiDeviceInstanceA inst{};
  FillDeviceInstance(&inst, d->keyboard);
  std::memcpy(GPtr(out), &inst, sizeof(inst));
  return kDiOk;
}

gaddr GetDi8Vtbl() {
  static gaddr vtbl = [] {
    constexpr uint32_t kSlots = 11;
    gaddr t = HeapAllocProcess(kSlots * 8, true);
    for (uint32_t i = 0; i < kSlots; ++i)
      Wr64(t + uint64_t(i) * 8, ThunkFor(kDInputDll, "IDirectInput8A::slot" + std::to_string(i)));
    Wr64(t + 0 * 8, ThunkFor(kDInputDll, "__di_qi"));
    Wr64(t + 1 * 8, ThunkFor(kDInputDll, "__di_addref"));
    Wr64(t + 2 * 8, ThunkFor(kDInputDll, "__di_release"));
    Wr64(t + 3 * 8, ThunkFor(kDInputDll, "__di8_create_device"));
    Wr64(t + 4 * 8, ThunkFor(kDInputDll, "__di8_enum_devices"));
    Wr64(t + 5 * 8, ThunkFor(kDInputDll, "__di8_get_device_status"));
    Wr64(t + 7 * 8, ThunkFor(kDInputDll, "__di8_initialize"));
    return t;
  }();
  return vtbl;
}

gaddr GetDiDev8Vtbl() {
  static gaddr vtbl = [] {
    constexpr uint32_t kSlots = 32;
    gaddr t = HeapAllocProcess(kSlots * 8, true);
    for (uint32_t i = 0; i < kSlots; ++i)
      Wr64(t + uint64_t(i) * 8,
           ThunkFor(kDInputDll, "IDirectInputDevice8A::slot" + std::to_string(i)));
    Wr64(t + 0 * 8, ThunkFor(kDInputDll, "__di_qi"));
    Wr64(t + 1 * 8, ThunkFor(kDInputDll, "__di_addref"));
    Wr64(t + 2 * 8, ThunkFor(kDInputDll, "__di_release"));
    Wr64(t + 3 * 8, ThunkFor(kDInputDll, "__didev_get_caps"));
    Wr64(t + 4 * 8, ThunkFor(kDInputDll, "__didev_enum_objects"));
    Wr64(t + 5 * 8, ThunkFor(kDInputDll, "__didev_get_property"));
    Wr64(t + 6 * 8, ThunkFor(kDInputDll, "__didev_set_property"));
    Wr64(t + 7 * 8, ThunkFor(kDInputDll, "__didev_acquire"));
    Wr64(t + 8 * 8, ThunkFor(kDInputDll, "__didev_unacquire"));
    Wr64(t + 9 * 8, ThunkFor(kDInputDll, "__didev_get_state"));
    Wr64(t + 10 * 8, ThunkFor(kDInputDll, "__didev_get_data"));
    Wr64(t + 11 * 8, ThunkFor(kDInputDll, "__didev_set_data_format"));
    Wr64(t + 12 * 8, ThunkFor(kDInputDll, "__didev_set_event_notif"));
    Wr64(t + 13 * 8, ThunkFor(kDInputDll, "__didev_set_coop_level"));
    Wr64(t + 15 * 8, ThunkFor(kDInputDll, "__didev_get_device_info"));
    Wr64(t + 25 * 8, ThunkFor(kDInputDll, "__didev_poll"));
    return t;
  }();
  return vtbl;
}

// DirectInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter)
HLE64(kDInputDll, DirectInput8Create, 5) {
  const gaddr ppv = Arg(c, 3);
  if (!ppv) return kDiErrInvalidParam;
  auto* d = new DiObject();
  d->is_device = false;
  Wr64(ppv, AllocDiObj(d, GetDi8Vtbl()));
  return kDiOk;
}

}  // namespace
}  // namespace recomp::hle

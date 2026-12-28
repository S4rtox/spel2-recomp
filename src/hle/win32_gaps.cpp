// Clean-room HLE64 implementations of kernel32.dll exports missing from SwARc.

#include <cstddef>
#include <cstdint>
#include <thread>

#include "win32/hle.h"
#include "x86/runtime.h"

namespace recomp::hle {
namespace {

// Win64 OSVERSIONINFOEXW layout check.
struct WinOsVersionInfoExW {
  uint32_t dwOSVersionInfoSize;
  uint32_t dwMajorVersion;
  uint32_t dwMinorVersion;
  uint32_t dwBuildNumber;
  uint32_t dwPlatformId;
  uint16_t szCSDVersion[128];
  uint16_t wServicePackMajor;
  uint16_t wServicePackMinor;
  uint16_t wSuiteMask;
  uint8_t wProductType;
  uint8_t wReserved;
};
static_assert(sizeof(WinOsVersionInfoExW) == 284);
static_assert(offsetof(WinOsVersionInfoExW, dwMajorVersion) == 4);
static_assert(offsetof(WinOsVersionInfoExW, dwMinorVersion) == 8);
static_assert(offsetof(WinOsVersionInfoExW, dwBuildNumber) == 12);
static_assert(offsetof(WinOsVersionInfoExW, dwPlatformId) == 16);
static_assert(offsetof(WinOsVersionInfoExW, wServicePackMajor) == 276);
static_assert(offsetof(WinOsVersionInfoExW, wServicePackMinor) == 278);
static_assert(offsetof(WinOsVersionInfoExW, wSuiteMask) == 280);
static_assert(offsetof(WinOsVersionInfoExW, wProductType) == 282);

// BOOL SwitchToThread(void)
HLE64("kernel32.dll", SwitchToThread, 0) {
  GuestSyncPoint sync;
  std::this_thread::yield();
  return 1;
}

// BOOL SetProcessWorkingSetSizeEx(hProcess, dwMinimumWorkingSetSize,
//                                 dwMaximumWorkingSetSize, Flags)
HLE64("kernel32.dll", SetProcessWorkingSetSizeEx, 4) {
  return 1;
}

// int GetUserDefaultLocaleName(LPWSTR lpLocaleName, int cchLocaleName)
HLE64("kernel32.dll", GetUserDefaultLocaleName, 2) {
  return PutCounted(Arg(c, 0), uint32_t(Arg(c, 1)), "en-US", true);
}

// ULONGLONG VerSetConditionMask(ULONGLONG ConditionMask, DWORD TypeMask,
//                               BYTE Condition)
HLE64("kernel32.dll", VerSetConditionMask, 3) {
  uint64_t mask = Arg(c, 0);
  uint32_t type = uint32_t(Arg(c, 1));
  uint64_t cond = Arg(c, 2) & 7ull;
  // Matches Windows VerSetConditionMask bit layout (3 bits per VER_* bit).
  for (uint32_t bit = 0; bit < 8; ++bit) {
    if (type & (1u << bit)) {
      const uint32_t shift = bit * 3;
      mask = (mask & ~(7ull << shift)) | (cond << shift);
    }
  }
  return mask;
}

// BOOL VerifyVersionInfoW(LPOSVERSIONINFOEXW lpVersionInformation,
//                         DWORD dwTypeMask, DWORDLONG dwlConditionMask)
// Report Windows 10 (10.0.19045) to match SwARc's x64 PEB.
HLE64("kernel32.dll", VerifyVersionInfoW, 3) {
  const gaddr vi = Arg(c, 0);
  const uint32_t type = uint32_t(Arg(c, 1));
  const uint64_t cond_mask = Arg(c, 2);
  if (!vi || Rd32(vi) < sizeof(WinOsVersionInfoExW)) return 0;

  auto cmp = [](uint64_t actual, uint64_t expected, uint32_t op) -> bool {
    switch (op) {
      case 1: return actual == expected;  // VER_EQUAL
      case 2: return actual > expected;   // VER_GREATER
      case 3: return actual >= expected;  // VER_GREATER_EQUAL
      case 4: return actual < expected;   // VER_LESS
      case 5: return actual <= expected;  // VER_LESS_EQUAL
      default: return true;
    }
  };
  auto op_for = [&](uint32_t bit) -> uint32_t {
    return uint32_t((cond_mask >> (bit * 3)) & 7ull);
  };

  // VER_MINORVERSION=0x01 (bit 0), VER_MAJORVERSION=0x02 (bit 1),
  // VER_BUILDNUMBER=0x04 (bit 2), VER_PLATFORMID=0x08 (bit 3).
  if ((type & 0x02) && !cmp(10, Rd32(vi + offsetof(WinOsVersionInfoExW, dwMajorVersion)), op_for(1)))
    return 0;
  if ((type & 0x01) && !cmp(0, Rd32(vi + offsetof(WinOsVersionInfoExW, dwMinorVersion)), op_for(0)))
    return 0;
  if ((type & 0x04) && !cmp(19045, Rd32(vi + offsetof(WinOsVersionInfoExW, dwBuildNumber)), op_for(2)))
    return 0;
  if ((type & 0x08) && !cmp(2, Rd32(vi + offsetof(WinOsVersionInfoExW, dwPlatformId)), op_for(3)))
    return 0;
  return 1;
}

#ifdef __ANDROID__
// Satisfy Spel2.exe's sole dbghelp.dll import without linking LLVM demangler on Android.
HLE64("dbghelp.dll", MiniDumpWriteDump, 7) {
  return 0;
}
#endif

}  // namespace
}  // namespace recomp::hle

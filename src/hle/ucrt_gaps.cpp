// Clean-room HLE64 implementations of ucrtbase.dll string, ctype, math,
// convert, filesystem, and runtime exports missing from SwARc.

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <string>

#include "runtime/log.h"
#include "win32/hle.h"
#include "win32/kernel32_state.h"
#include "x86/runtime.h"

namespace recomp::hle {
namespace {

constexpr const char* kUcrt = "ucrtbase.dll";

size_t WStrLen(gaddr s) {
  size_t n = 0;
  while (Rd16(s + 2 * n) != 0) ++n;
  return n;
}

// ---- runtime ----

HLE64(kUcrt, _Exit, kCdecl) {
  std::fflush(stdout);
  std::fflush(stderr);
  std::_Exit(int(Arg(c, 0)));
}

HLE64(kUcrt, abort, kCdecl) {
  FatalF("guest called ucrtbase.dll!abort()");
}

HLE64(kUcrt, _endthreadex, kCdecl) {
  throw GuestThreadExit{uint32_t(Arg(c, 0))};
}

// ---- strings (narrow) ----

HLE64(kUcrt, strlen, kCdecl) {
  return std::strlen(g_proc->mem.ptr<const char>(Arg(c, 0)));
}

HLE64(kUcrt, strcpy, kCdecl) {
  const gaddr dst = Arg(c, 0);
  const gaddr src = Arg(c, 1);
  std::strcpy(g_proc->mem.ptr<char>(dst), g_proc->mem.ptr<const char>(src));
  return dst;
}

HLE64(kUcrt, strcpy_s, kCdecl) {
  const gaddr dst = Arg(c, 0);
  const uint64_t cap = Arg(c, 1);
  const gaddr src = Arg(c, 2);
  if (!dst || !cap) return EINVAL;
  char* d = g_proc->mem.ptr<char>(dst);
  if (!src) {
    d[0] = '\0';
    return EINVAL;
  }
  const char* s = g_proc->mem.ptr<const char>(src);
  const size_t n = std::strlen(s);
  if (n + 1 > cap) {
    d[0] = '\0';
    return ERANGE;
  }
  std::memcpy(d, s, n + 1);
  return 0;
}

HLE64(kUcrt, strcat, kCdecl) {
  const gaddr dst = Arg(c, 0);
  const gaddr src = Arg(c, 1);
  std::strcat(g_proc->mem.ptr<char>(dst), g_proc->mem.ptr<const char>(src));
  return dst;
}

HLE64(kUcrt, strncat, kCdecl) {
  const gaddr dst = Arg(c, 0);
  const gaddr src = Arg(c, 1);
  const size_t n = size_t(Arg(c, 2));
  std::strncat(g_proc->mem.ptr<char>(dst), g_proc->mem.ptr<const char>(src), n);
  return dst;
}

// ---- strings (wide, UTF-16LE) ----

HLE64(kUcrt, wcslen, kCdecl) {
  return WStrLen(Arg(c, 0));
}

HLE64(kUcrt, wcscpy, kCdecl) {
  const gaddr dst = Arg(c, 0);
  const gaddr src = Arg(c, 1);
  size_t i = 0;
  for (;;) {
    const uint16_t ch = Rd16(src + 2 * i);
    Wr16(dst + 2 * i, ch);
    if (!ch) break;
    ++i;
  }
  return dst;
}

HLE64(kUcrt, wcscpy_s, kCdecl) {
  const gaddr dst = Arg(c, 0);
  const uint64_t cap = Arg(c, 1);
  const gaddr src = Arg(c, 2);
  if (!dst || !cap) return EINVAL;
  if (!src) {
    Wr16(dst, 0);
    return EINVAL;
  }
  const size_t n = WStrLen(src);
  if (n + 1 > cap) {
    Wr16(dst, 0);
    return ERANGE;
  }
  std::memcpy(GPtr(dst), GPtr(src), (n + 1) * 2);
  return 0;
}

HLE64(kUcrt, wcscat, kCdecl) {
  const gaddr dst = Arg(c, 0);
  const gaddr src = Arg(c, 1);
  size_t d = WStrLen(dst);
  size_t i = 0;
  for (;;) {
    const uint16_t ch = Rd16(src + 2 * i);
    Wr16(dst + 2 * (d + i), ch);
    if (!ch) break;
    ++i;
  }
  return dst;
}

HLE64(kUcrt, wcscmp, kCdecl) {
  const gaddr a = Arg(c, 0);
  const gaddr b = Arg(c, 1);
  for (size_t i = 0;; ++i) {
    const uint16_t ca = Rd16(a + 2 * i);
    const uint16_t cb = Rd16(b + 2 * i);
    if (ca != cb) return ca < cb ? uint64_t(int64_t(-1)) : 1;
    if (!ca) return 0;
  }
}

HLE64(kUcrt, wcsncmp, kCdecl) {
  const gaddr a = Arg(c, 0);
  const gaddr b = Arg(c, 1);
  const size_t n = size_t(Arg(c, 2));
  for (size_t i = 0; i < n; ++i) {
    const uint16_t ca = Rd16(a + 2 * i);
    const uint16_t cb = Rd16(b + 2 * i);
    if (ca != cb) return ca < cb ? uint64_t(int64_t(-1)) : 1;
    if (!ca) return 0;
  }
  return 0;
}

// ---- ctype / convert ----

HLE64(kUcrt, isalpha, kCdecl) {
  const int ch = int(Arg(c, 0));
  return ch == EOF ? 0 : std::isalpha(static_cast<unsigned char>(ch)) != 0;
}

HLE64(kUcrt, towlower, kCdecl) {
  const uint16_t ch = uint16_t(Arg(c, 0));
  return uint16_t(std::towlower(static_cast<wint_t>(ch)));
}

HLE64(kUcrt, towupper, kCdecl) {
  const uint16_t ch = uint16_t(Arg(c, 0));
  return uint16_t(std::towupper(static_cast<wint_t>(ch)));
}

HLE64(kUcrt, wctob, kCdecl) {
  const uint16_t ch = uint16_t(Arg(c, 0));
  return ch <= 0x7F ? uint64_t(ch) : uint64_t(int64_t(-1));
}

// errno_t wcstombs_s(size_t* pReturnValue, char* mbstr, size_t sizeInBytes,
//                    const wchar_t* wcstr, size_t count)
HLE64(kUcrt, wcstombs_s, kCdecl) {
  const gaddr ret_p = Arg(c, 0);
  const gaddr dst = Arg(c, 1);
  const size_t dst_cap = size_t(Arg(c, 2));
  const gaddr src = Arg(c, 3);
  const size_t count = size_t(Arg(c, 4));
  if (!src || (dst && dst_cap == 0) || (!dst && dst_cap > 0)) return EINVAL;

  const size_t src_len = WStrLen(src);
  const size_t to_copy = (count == SIZE_MAX || count > src_len) ? src_len : count;
  if (ret_p) Wr64(ret_p, to_copy + 1);
  if (!dst) return 0;

  size_t limit = dst_cap;
  bool trunc = false;
  if (to_copy + 1 > dst_cap) {
    if (count == SIZE_MAX) {
      Wr8(dst, 0);
      return ERANGE;
    }
    trunc = true;
    limit = dst_cap - 1;
  } else {
    limit = to_copy;
  }
  for (size_t i = 0; i < limit; ++i) {
    const uint16_t w = Rd16(src + 2 * i);
    Wr8(dst + i, w <= 0xFF ? uint8_t(w) : '?');
  }
  Wr8(dst + limit, 0);
  return trunc ? 80 /* STRUNCATE */ : 0;
}

// ---- filesystem ----

HLE64(kUcrt, remove, kCdecl) {
  const std::string h = HostPath(GStr(Arg(c, 0)), PathAccess::kWrite);
  return std::remove(h.c_str()) == 0 ? 0 : uint64_t(int64_t(-1));
}

HLE64(kUcrt, rename, kCdecl) {
  const std::string from = HostPath(GStr(Arg(c, 0)), PathAccess::kWrite);
  const std::string to = HostPath(GStr(Arg(c, 1)), PathAccess::kWrite);
  return std::rename(from.c_str(), to.c_str()) == 0 ? 0 : uint64_t(int64_t(-1));
}

}  // namespace
}  // namespace recomp::hle

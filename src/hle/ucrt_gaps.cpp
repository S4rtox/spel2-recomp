// Clean-room HLE64 implementations of ucrtbase.dll string, ctype, math,
// convert, filesystem, and runtime exports missing from SwARc.

#include <cctype>
#include <cerrno>
#include <climits>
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

// ---- wide printf / scanf ----

std::string WideToUtf8Simple(gaddr s, size_t max_chars = SIZE_MAX) {
  std::string out;
  for (size_t i = 0; i < max_chars; ++i) {
    uint16_t ch = Rd16(s + 2 * i);
    if (!ch) break;
    if (ch < 0x80) {
      out.push_back(char(ch));
    } else if (ch < 0x800) {
      out.push_back(char(0xC0 | (ch >> 6)));
      out.push_back(char(0x80 | (ch & 0x3F)));
    } else {
      out.push_back(char(0xE0 | (ch >> 12)));
      out.push_back(char(0x80 | ((ch >> 6) & 0x3F)));
      out.push_back(char(0x80 | (ch & 0x3F)));
    }
  }
  return out;
}

std::u16string Utf8ToUtf16(const std::string& s) {
  std::u16string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    uint8_t b = uint8_t(s[i]);
    if (b < 0x80) {
      out.push_back(char16_t(b));
      ++i;
    } else if ((b & 0xE0) == 0xC0 && i + 1 < s.size()) {
      char16_t cp = char16_t(((b & 0x1F) << 6) | (uint8_t(s[i + 1]) & 0x3F));
      out.push_back(cp);
      i += 2;
    } else if ((b & 0xF0) == 0xE0 && i + 2 < s.size()) {
      char16_t cp = char16_t(((b & 0x0F) << 12) | ((uint8_t(s[i + 1]) & 0x3F) << 6) |
                             (uint8_t(s[i + 2]) & 0x3F));
      out.push_back(cp);
      i += 3;
    } else {
      out.push_back(char16_t('?'));
      ++i;
    }
  }
  return out;
}

std::string FormatWideVa(const std::string& fmt, gaddr va) {
  size_t idx = 0;
  auto next64 = [&]() -> uint64_t {
    uint64_t v = Rd64(va + idx * 8);
    ++idx;
    return v;
  };
  auto host = [&](const std::string& f, auto v) {
    int n = std::snprintf(nullptr, 0, f.c_str(), v);
    if (n <= 0) return std::string{};
    std::string r(size_t(n), '\0');
    std::snprintf(r.data(), size_t(n) + 1, f.c_str(), v);
    return r;
  };

  std::string out;
  for (size_t i = 0; i < fmt.size(); ++i) {
    if (fmt[i] != '%') {
      out.push_back(fmt[i]);
      continue;
    }
    ++i;
    std::string flags;
    while (i < fmt.size() && std::strchr("-+ #0", fmt[i])) flags.push_back(fmt[i++]);
    int64_t width = -1, prec = -1;
    auto parse_num = [&](int64_t* dst) {
      *dst = 0;
      while (i < fmt.size() && std::isdigit(uint8_t(fmt[i]))) {
        *dst = *dst * 10 + (fmt[i++] - '0');
      }
    };
    if (i < fmt.size() && fmt[i] == '*') {
      width = int32_t(next64());
      if (width < 0) {
        flags.push_back('-');
        width = -width;
      }
      ++i;
    } else if (i < fmt.size() && std::isdigit(uint8_t(fmt[i]))) {
      parse_num(&width);
    }
    if (i < fmt.size() && fmt[i] == '.') {
      ++i;
      if (i < fmt.size() && fmt[i] == '*') {
        prec = int32_t(next64());
        ++i;
      } else {
        parse_num(&prec);
      }
    }
    int bits = 32;
    bool is_narrow = false;
    bool is_wide = false;
    while (i < fmt.size()) {
      char ch = fmt[i];
      if (ch == 'h') {
        if (i + 1 < fmt.size() && fmt[i + 1] == 'h') {
          bits = 8;
          i += 2;
        } else {
          bits = 16;
          is_narrow = true;
          ++i;
        }
      } else if (ch == 'l') {
        if (i + 1 < fmt.size() && fmt[i + 1] == 'l') {
          bits = 64;
          i += 2;
        } else {
          is_wide = true;
          ++i;
        }
      } else if (ch == 'z' || ch == 't' || ch == 'j' || ch == 'L') {
        bits = 64;
        ++i;
      } else if (ch == 'w') {
        is_wide = true;
        ++i;
      } else if (ch == 'I') {
        if (fmt.compare(i, 3, "I64") == 0) {
          bits = 64;
          i += 3;
        } else if (fmt.compare(i, 3, "I32") == 0) {
          bits = 32;
          i += 3;
        } else {
          bits = 64;
          ++i;
        }
      } else {
        break;
      }
    }
    if (i >= fmt.size()) break;
    char conv = fmt[i];
    std::string spec = "%" + flags + (width >= 0 ? std::to_string(width) : "") +
                       (prec >= 0 ? "." + std::to_string(prec) : "");
    switch (conv) {
      case '%':
        out.push_back('%');
        break;
      case 'd':
      case 'i': {
        uint64_t v = next64();
        long long s = bits == 64 ? int64_t(v)
                      : bits == 16 ? int16_t(v)
                      : bits == 8  ? int8_t(v)
                                   : int32_t(v);
        out += host(spec + "lld", s);
        break;
      }
      case 'u':
      case 'o':
      case 'x':
      case 'X': {
        uint64_t v = next64();
        unsigned long long u = bits == 64 ? v
                               : bits == 16 ? uint16_t(v)
                               : bits == 8  ? uint8_t(v)
                                            : uint32_t(v);
        out += host(spec + "ll" + conv, u);
        break;
      }
      case 'p': {
        uint64_t v = next64();
        out += host(spec + "p", reinterpret_cast<void*>(uintptr_t(v)));
        break;
      }
      case 'f':
      case 'F':
      case 'e':
      case 'E':
      case 'g':
      case 'G':
      case 'a':
      case 'A': {
        uint64_t raw = next64();
        double d = 0.0;
        std::memcpy(&d, &raw, 8);
        out += host(spec + conv, d);
        break;
      }
      case 'c':
      case 'C': {
        uint64_t v = next64();
        std::string ch;
        bool narrow_c = (conv == 'C') || is_narrow;
        if (conv == 'C' && is_wide) narrow_c = false;
        if (narrow_c) {
          ch.push_back(char(v & 0xFF));
        } else {
          uint16_t w = uint16_t(v);
          if (w < 0x80) ch.push_back(char(w));
          else if (w < 0x800) {
            ch.push_back(char(0xC0 | (w >> 6)));
            ch.push_back(char(0x80 | (w & 0x3F)));
          } else {
            ch.push_back(char(0xE0 | (w >> 12)));
            ch.push_back(char(0x80 | ((w >> 6) & 0x3F)));
            ch.push_back(char(0x80 | (w & 0x3F)));
          }
        }
        out += ch;
        break;
      }
      case 's':
      case 'S': {
        gaddr p = next64();
        bool use_narrow = (conv == 'S' && !is_wide) || (conv == 's' && is_narrow);
        std::string s;
        if (!p) {
          s = "(null)";
        } else if (use_narrow) {
          s = GStr(p);
          if (prec >= 0 && size_t(prec) < s.size()) s.resize(size_t(prec));
        } else {
          s = WideToUtf8Simple(p, prec >= 0 ? size_t(prec) : SIZE_MAX);
        }
        out += s;
        break;
      }
      default:
        out.push_back(conv);
        break;
    }
  }
  return out;
}

// int __stdio_common_vswprintf_s(options, buf, buf_count, fmt, locale, va_list)
HLE64(kUcrt, __stdio_common_vswprintf_s, kCdecl) {
  const gaddr dst = Arg(c, 1);
  const size_t cap = size_t(Arg(c, 2));
  const gaddr fmt_va = Arg(c, 3);
  const gaddr va = Arg(c, 5);
  if (!dst || !cap || !fmt_va) return uint64_t(int64_t(-1));
  std::u16string res = Utf8ToUtf16(FormatWideVa(WideToUtf8Simple(fmt_va), va));
  if (res.size() + 1 > cap) {
    Wr16(dst, 0);
    return uint64_t(int64_t(-1));
  }
  std::memcpy(GPtr(dst), res.data(), res.size() * 2);
  Wr16(dst + res.size() * 2, 0);
  return uint64_t(res.size());
}

// int __stdio_common_vswprintf(options, buf, buf_count, fmt, locale, va_list)
HLE64(kUcrt, __stdio_common_vswprintf, kCdecl) {
  const uint64_t opts = Arg(c, 0);
  const gaddr dst = Arg(c, 1);
  const size_t cap = size_t(Arg(c, 2));
  const gaddr fmt_va = Arg(c, 3);
  const gaddr va = Arg(c, 5);
  if (!fmt_va) return uint64_t(int64_t(-1));
  std::u16string res = Utf8ToUtf16(FormatWideVa(WideToUtf8Simple(fmt_va), va));
  if (!dst || cap == 0) return uint64_t(res.size());
  size_t copy = std::min(res.size(), cap - 1);
  if (copy) std::memcpy(GPtr(dst), res.data(), copy * 2);
  Wr16(dst + copy * 2, 0);
  if ((opts & 1u) == 0 && res.size() >= cap) return uint64_t(int64_t(-1));
  return uint64_t(res.size());
}

// int __stdio_common_vsscanf(options, buffer, buffer_count, format, locale, va_list)
int ScanNarrowVa(const std::string& input, const std::string& fmt, gaddr va) {
  size_t pi = 0, fi = 0, ai = 0;
  int assigned = 0;
  auto next_ptr = [&]() -> gaddr {
    gaddr p = Rd64(va + ai * 8);
    ++ai;
    return p;
  };
  while (fi < fmt.size()) {
    if (std::isspace(uint8_t(fmt[fi]))) {
      while (fi < fmt.size() && std::isspace(uint8_t(fmt[fi]))) ++fi;
      while (pi < input.size() && std::isspace(uint8_t(input[pi]))) ++pi;
      continue;
    }
    if (fmt[fi] != '%') {
      if (pi >= input.size() || input[pi] != fmt[fi]) break;
      ++pi;
      ++fi;
      continue;
    }
    ++fi;
    if (fi < fmt.size() && fmt[fi] == '%') {
      if (pi >= input.size() || input[pi] != '%') break;
      ++pi;
      ++fi;
      continue;
    }
    bool suppress = false;
    if (fi < fmt.size() && fmt[fi] == '*') {
      suppress = true;
      ++fi;
    }
    size_t width = 0;
    while (fi < fmt.size() && std::isdigit(uint8_t(fmt[fi]))) {
      width = width * 10 + size_t(fmt[fi++] - '0');
    }
    int bits = 32;
    while (fi < fmt.size()) {
      if (fmt[fi] == 'h') {
        if (fi + 1 < fmt.size() && fmt[fi + 1] == 'h') { bits = 8; fi += 2; }
        else { bits = 16; ++fi; }
      } else if (fmt[fi] == 'l') {
        if (fi + 1 < fmt.size() && fmt[fi + 1] == 'l') { bits = 64; fi += 2; }
        else { bits = 32; ++fi; }
      } else if (fmt[fi] == 'I' && fmt.compare(fi, 3, "I64") == 0) {
        bits = 64; fi += 3;
      } else break;
    }
    if (fi >= fmt.size()) break;
    char conv = fmt[fi++];
    if (conv != 'c' && conv != '[') {
      while (pi < input.size() && std::isspace(uint8_t(input[pi]))) ++pi;
    }
    if (pi >= input.size()) break;
    const char* start = input.c_str() + pi;
    char* end = nullptr;
    if (conv == 'd' || conv == 'i') {
      int base = (conv == 'i') ? 0 : 10;
      std::string slice = width ? input.substr(pi, width) : input.substr(pi);
      long long v = std::strtoll(slice.c_str(), &end, base);
      size_t consumed = size_t(end - slice.c_str());
      if (consumed == 0) break;
      pi += consumed;
      if (!suppress) {
        gaddr dst = next_ptr();
        if (bits == 64) Wr64(dst, uint64_t(v));
        else if (bits == 16) Wr16(dst, uint16_t(v));
        else if (bits == 8) Wr8(dst, uint8_t(v));
        else Wr32(dst, uint32_t(v));
        ++assigned;
      }
    } else if (conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o') {
      int base = (conv == 'u') ? 10 : (conv == 'o' ? 8 : 16);
      std::string slice = width ? input.substr(pi, width) : input.substr(pi);
      unsigned long long v = std::strtoull(slice.c_str(), &end, base);
      size_t consumed = size_t(end - slice.c_str());
      if (consumed == 0) break;
      pi += consumed;
      if (!suppress) {
        gaddr dst = next_ptr();
        if (bits == 64) Wr64(dst, v);
        else if (bits == 16) Wr16(dst, uint16_t(v));
        else if (bits == 8) Wr8(dst, uint8_t(v));
        else Wr32(dst, uint32_t(v));
        ++assigned;
      }
    } else if (conv == 'f' || conv == 'F' || conv == 'g' || conv == 'G' || conv == 'e' || conv == 'E') {
      std::string slice = width ? input.substr(pi, width) : input.substr(pi);
      double d = std::strtod(slice.c_str(), &end);
      size_t consumed = size_t(end - slice.c_str());
      if (consumed == 0) break;
      pi += consumed;
      if (!suppress) {
        gaddr dst = next_ptr();
        if (bits == 64) {
          uint64_t raw; std::memcpy(&raw, &d, 8); Wr64(dst, raw);
        } else {
          float f = float(d); uint32_t raw; std::memcpy(&raw, &f, 4); Wr32(dst, raw);
        }
        ++assigned;
      }
    } else if (conv == 's') {
      size_t limit = width ? width : SIZE_MAX;
      std::string tok;
      while (pi < input.size() && !std::isspace(uint8_t(input[pi])) && tok.size() < limit)
        tok.push_back(input[pi++]);
      if (tok.empty()) break;
      if (!suppress) {
        gaddr dst = next_ptr();
        std::memcpy(GPtr(dst), tok.c_str(), tok.size() + 1);
        ++assigned;
      }
    } else if (conv == 'c') {
      size_t n = width ? width : 1;
      if (pi + n > input.size()) break;
      if (!suppress) {
        gaddr dst = next_ptr();
        std::memcpy(GPtr(dst), start, n);
        ++assigned;
      }
      pi += n;
    } else {
      break;
    }
  }
  return assigned == 0 && pi >= input.size() ? EOF : assigned;
}

HLE64(kUcrt, __stdio_common_vsscanf, kCdecl) {
  const gaddr buf_va = Arg(c, 1);
  const size_t buf_len = size_t(Arg(c, 2));
  const gaddr fmt_va = Arg(c, 3);
  const gaddr va = Arg(c, 5);
  if (!buf_va || !fmt_va) return uint64_t(int64_t(EOF));
  std::string input = (buf_len == SIZE_MAX)
                          ? GStr(buf_va)
                          : std::string(reinterpret_cast<const char*>(GPtr(buf_va)),
                                        strnlen(reinterpret_cast<const char*>(GPtr(buf_va)), buf_len));
  return uint64_t(int64_t(ScanNarrowVa(input, GStr(fmt_va), va)));
}

HLE64(kUcrt, __stdio_common_vswscanf, kCdecl) {
  const gaddr buf_va = Arg(c, 1);
  const size_t buf_len = size_t(Arg(c, 2));
  const gaddr fmt_va = Arg(c, 3);
  const gaddr va = Arg(c, 5);
  if (!buf_va || !fmt_va) return uint64_t(int64_t(EOF));
  std::string input = WideToUtf8Simple(buf_va, buf_len);
  return uint64_t(int64_t(ScanNarrowVa(input, WideToUtf8Simple(fmt_va), va)));
}

}  // namespace
}  // namespace recomp::hle

// Clean-room HLE64 implementations of MSVC v140 x64 MSVCP140.dll iostreams
// and locale exports missing from SwARc.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cwctype>
#include <string>

#include "runtime/log.h"
#include "win32/hle.h"
#include "win32/kernel32_state.h"
#include "win32/ucrt.h"
#include "x86/runtime.h"

namespace recomp::hle {
namespace {

constexpr const char* kDll = "msvcp140.dll";

// ---- Win64 MSVC v140 STL ABI layouts ----

struct MsvcIosBase {
  uint64_t vftable;
  uint64_t stdstr;
  int32_t mystate;
  int32_t except;
  int32_t fmtfl;
  int32_t pad;
  int64_t prec;
  int64_t wide;
  uint64_t arr;
  uint64_t calls;
  uint64_t ploc;
};
static_assert(sizeof(MsvcIosBase) == 0x48);
static_assert(offsetof(MsvcIosBase, mystate) == 0x10);
static_assert(offsetof(MsvcIosBase, except) == 0x14);
static_assert(offsetof(MsvcIosBase, fmtfl) == 0x18);
static_assert(offsetof(MsvcIosBase, prec) == 0x20);
static_assert(offsetof(MsvcIosBase, wide) == 0x28);
static_assert(offsetof(MsvcIosBase, ploc) == 0x40);

struct MsvcBasicIos {
  MsvcIosBase base;
  uint64_t mystrbuf;
  uint64_t tiestr;
  uint16_t fillch;
  uint16_t pad[3];
};
static_assert(sizeof(MsvcBasicIos) == 0x60);
static_assert(offsetof(MsvcBasicIos, mystrbuf) == 0x48);
static_assert(offsetof(MsvcBasicIos, tiestr) == 0x50);
static_assert(offsetof(MsvcBasicIos, fillch) == 0x58);

struct MsvcStreambuf {
  uint64_t vftable;
  uint64_t gfirst;
  uint64_t pfirst;
  uint64_t igfirst;
  uint64_t ipfirst;
  uint64_t gnext;
  uint64_t pnext;
  uint64_t ignext;
  uint64_t ipnext;
  int32_t gcount;
  int32_t pcount;
  uint64_t igcount;
  uint64_t ipcount;
  uint64_t plocale;
};
static_assert(sizeof(MsvcStreambuf) == 0x68);
static_assert(offsetof(MsvcStreambuf, gfirst) == 0x08);
static_assert(offsetof(MsvcStreambuf, pfirst) == 0x10);
static_assert(offsetof(MsvcStreambuf, igfirst) == 0x18);
static_assert(offsetof(MsvcStreambuf, ipfirst) == 0x20);
static_assert(offsetof(MsvcStreambuf, gnext) == 0x28);
static_assert(offsetof(MsvcStreambuf, pnext) == 0x30);
static_assert(offsetof(MsvcStreambuf, ignext) == 0x38);
static_assert(offsetof(MsvcStreambuf, ipnext) == 0x40);
static_assert(offsetof(MsvcStreambuf, gcount) == 0x48);
static_assert(offsetof(MsvcStreambuf, pcount) == 0x4C);
static_assert(offsetof(MsvcStreambuf, igcount) == 0x50);
static_assert(offsetof(MsvcStreambuf, ipcount) == 0x58);
static_assert(offsetof(MsvcStreambuf, plocale) == 0x60);

struct MsvcFacet {
  uint64_t vftable;
  uint32_t refs;
  uint32_t pad;
};
static_assert(sizeof(MsvcFacet) == 0x10);
static_assert(offsetof(MsvcFacet, refs) == 0x08);

struct MsvcLocimp {
  MsvcFacet base;
  uint64_t facetvec;
  uint64_t facetcount;
  int32_t catmask;
  uint8_t xparent;
  uint8_t pad0[3];
  uint64_t name_ptr;
  uint8_t name_nul;
  uint8_t pad1[7];
};
static_assert(sizeof(MsvcLocimp) == 0x38);
static_assert(offsetof(MsvcLocimp, facetvec) == 0x10);
static_assert(offsetof(MsvcLocimp, facetcount) == 0x18);
static_assert(offsetof(MsvcLocimp, catmask) == 0x20);
static_assert(offsetof(MsvcLocimp, name_ptr) == 0x28);

struct MsvcCtypeVec {
  uint32_t page;
  uint32_t pad0;
  uint64_t table;
  int32_t delfl;
  uint32_t pad1;
  uint64_t locale_name;
};
static_assert(sizeof(MsvcCtypeVec) == 0x20);
static_assert(offsetof(MsvcCtypeVec, table) == 0x08);

struct MsvcCtypeChar {
  MsvcFacet base;
  MsvcCtypeVec ctype;
};
static_assert(sizeof(MsvcCtypeChar) == 0x30);
static_assert(offsetof(MsvcCtypeChar, ctype) == 0x10);

struct MsvcCollvec {
  uint32_t page;
  uint32_t pad;
  uint64_t locale_name;
};
static_assert(sizeof(MsvcCollvec) == 0x10);
static_assert(offsetof(MsvcCollvec, locale_name) == 0x08);

struct MsvcOstreambufIter {
  uint8_t failed;
  uint8_t pad[7];
  uint64_t strbuf;
};
static_assert(sizeof(MsvcOstreambufIter) == 0x10);
static_assert(offsetof(MsvcOstreambufIter, strbuf) == 0x08);

// MSVC v140 std::locale has _Locimp* _Ptr at +0x08 (16 bytes total).
struct MsvcLocale {
  uint64_t reserved;
  uint64_t ptr;
};
static_assert(sizeof(MsvcLocale) == 0x10);
static_assert(offsetof(MsvcLocale, ptr) == 0x08);

// ---- Data exports ----

void InitU32(gaddr a, uint32_t v) { Wr32(a, v); }
void InitU64(gaddr a, uint64_t v) { Wr64(a, v); }

DataExport g_id_cnt{kDll, "?_Id_cnt@id@locale@std@@0HA", 4, [](gaddr a) { InitU32(a, 8); }};
DataExport g_ctype_id{kDll, "?id@?$ctype@D@std@@2V0locale@2@A", 8, [](gaddr a) { InitU64(a, 1); }};
DataExport g_codecvt_id{kDll, "?id@?$codecvt@DDU_Mbstatet@@@std@@2V0locale@2@A", 8, [](gaddr a) { InitU64(a, 2); }};
DataExport g_collate_id{kDll, "?id@?$collate@D@std@@2V0locale@2@A", 8, [](gaddr a) { InitU64(a, 3); }};
DataExport g_timeput_id{
    kDll,
    "?id@?$time_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@2V0locale@2@A",
    8,
    [](gaddr a) { InitU64(a, 4); }};

// ---- Helpers ----

constexpr uint32_t kGoodBit = 0;
constexpr uint32_t kEofBit = 1;
constexpr uint32_t kFailBit = 2;
constexpr uint32_t kBadBit = 4;
constexpr uint32_t kFmtSkipws = 0x01;
constexpr uint32_t kFmtUnitbuf = 0x02;

// MSVC classic C ctype bitmasks.
constexpr uint16_t kUpper = 0x0001;
constexpr uint16_t kLower = 0x0002;
constexpr uint16_t kDigit = 0x0004;
constexpr uint16_t kSpace = 0x0008;
constexpr uint16_t kPunct = 0x0010;
constexpr uint16_t kControl = 0x0020;
constexpr uint16_t kBlank = 0x0040;
constexpr uint16_t kHex = 0x0080;

gaddr VtblCall(Ctx& c, gaddr obj, uint32_t slot, std::initializer_list<uint64_t> args) {
  const gaddr vtbl = Rd64(obj);
  const gaddr fn = Rd64(vtbl + uint64_t(slot) * 8);
  return CallGuest(c, fn, args);
}

// basic_streambuf vtable slot indices (MSVC v140 x64).
constexpr uint32_t kSbOverflow = 3;
constexpr uint32_t kSbUnderflow = 6;
constexpr uint32_t kSbUflow = 7;
constexpr uint32_t kSbSync = 13;

gaddr IosFromStream(gaddr stream) {
  const gaddr vbptr = Rd64(stream);
  const int32_t off = int32_t(Rd32(vbptr + 4));
  return stream + uint64_t(int64_t(off));
}

// Build a guest vtable of `count` slots initialized via ThunkFor.
gaddr MakeStubVtable(const char* prefix, uint32_t count) {
  gaddr vtbl = HeapAllocProcess(uint64_t(count) * 8, true);
  for (uint32_t i = 0; i < count; ++i) {
    const std::string name = std::string(prefix) + "_slot" + std::to_string(i);
    Wr64(vtbl + uint64_t(i) * 8, ThunkFor(kDll, name));
  }
  return vtbl;
}

// Classic-C facet singletons (immortal: _Refs = 0).
gaddr FacetDtorNoop(Ctx&) { return 0; }
HLE64(kDll, __spel2_facet_dtor_noop, kCdecl) { return 0; }
HLE64(kDll, __spel2_facet_incref, kCdecl) {
  const gaddr self = Arg(c, 0);
  if (self && Rd32(self + offsetof(MsvcFacet, refs)) != 0)
    Wr32(self + offsetof(MsvcFacet, refs), Rd32(self + offsetof(MsvcFacet, refs)) + 1);
  return 0;
}
HLE64(kDll, __spel2_facet_decref, kCdecl) {
  const gaddr self = Arg(c, 0);
  if (!self) return 0;
  uint32_t r = Rd32(self + offsetof(MsvcFacet, refs));
  if (r == 0) return 0;
  --r;
  Wr32(self + offsetof(MsvcFacet, refs), r);
  return r == 0 ? self : 0;
}

// ctype<char> virtuals (slots 0..10):
// 0: dtor, 1: _Incref, 2: _Decref, 3: do_tolower(ch), 4: do_tolower(first,last),
// 5: do_toupper(ch), 6: do_toupper(first,last), 7: do_widen(ch),
// 8: do_widen(first,last,dest), 9: do_narrow(ch,dflt), 10: do_narrow(first,last,dflt,dest)
HLE64(kDll, __spel2_ctype_tolower1, kCdecl) { return uint8_t(std::tolower(uint8_t(Arg(c, 1)))); }
HLE64(kDll, __spel2_ctype_tolowerN, kCdecl) {
  const gaddr first = Arg(c, 1), last = Arg(c, 2);
  for (gaddr p = first; p < last; ++p) Wr8(p, uint8_t(std::tolower(Rd8(p))));
  return last;
}
HLE64(kDll, __spel2_ctype_toupper1, kCdecl) { return uint8_t(std::toupper(uint8_t(Arg(c, 1)))); }
HLE64(kDll, __spel2_ctype_toupperN, kCdecl) {
  const gaddr first = Arg(c, 1), last = Arg(c, 2);
  for (gaddr p = first; p < last; ++p) Wr8(p, uint8_t(std::toupper(Rd8(p))));
  return last;
}
HLE64(kDll, __spel2_ctype_widen1, kCdecl) { return uint8_t(Arg(c, 1)); }
HLE64(kDll, __spel2_ctype_widenN, kCdecl) {
  const gaddr first = Arg(c, 1), last = Arg(c, 2), dest = Arg(c, 3);
  if (last > first) std::memcpy(GPtr(dest), GPtr(first), last - first);
  return last;
}
HLE64(kDll, __spel2_ctype_narrow1, kCdecl) { return uint8_t(Arg(c, 1)); }
HLE64(kDll, __spel2_ctype_narrowN, kCdecl) {
  const gaddr first = Arg(c, 1), last = Arg(c, 2), dest = Arg(c, 4);
  if (last > first) std::memcpy(GPtr(dest), GPtr(first), last - first);
  return last;
}

// codecvt<char,char,mbstate_t> virtuals (common: always_noconv=true -> 1).
HLE64(kDll, __spel2_codecvt_always_noconv, kCdecl) { return 1; }
HLE64(kDll, __spel2_codecvt_max_length, kCdecl) { return 1; }
HLE64(kDll, __spel2_codecvt_encoding, kCdecl) { return 1; }
HLE64(kDll, __spel2_codecvt_unshift, kCdecl) {
  if (gaddr mid = Arg(c, 4)) Wr64(mid, Arg(c, 2));
  return 3;  // noconv
}

gaddr ClassicCtypeTable() {
  static gaddr table = [] {
    gaddr t = HeapAllocProcess(256 * sizeof(uint16_t), true);
    for (int i = 0; i < 256; ++i) {
      uint16_t m = 0;
      if (std::isupper(i)) m |= kUpper;
      if (std::islower(i)) m |= kLower;
      if (std::isdigit(i)) m |= kDigit;
      if (std::isspace(i)) m |= kSpace;
      if (std::ispunct(i)) m |= kPunct;
      if (std::iscntrl(i)) m |= kControl;
      if (i == ' ' || i == '\t') m |= kBlank;
      if (std::isxdigit(i)) m |= kHex;
      Wr16(t + uint64_t(i) * 2, m);
    }
    return t;
  }();
  return table;
}

gaddr ClassicCtypeFacet() {
  static gaddr f = [] {
    gaddr vtbl = HeapAllocProcess(11 * 8, true);
    Wr64(vtbl + 0 * 8, ThunkFor(kDll, "__spel2_facet_dtor_noop"));
    Wr64(vtbl + 1 * 8, ThunkFor(kDll, "__spel2_facet_incref"));
    Wr64(vtbl + 2 * 8, ThunkFor(kDll, "__spel2_facet_decref"));
    Wr64(vtbl + 3 * 8, ThunkFor(kDll, "__spel2_ctype_tolower1"));
    Wr64(vtbl + 4 * 8, ThunkFor(kDll, "__spel2_ctype_tolowerN"));
    Wr64(vtbl + 5 * 8, ThunkFor(kDll, "__spel2_ctype_toupper1"));
    Wr64(vtbl + 6 * 8, ThunkFor(kDll, "__spel2_ctype_toupperN"));
    Wr64(vtbl + 7 * 8, ThunkFor(kDll, "__spel2_ctype_widen1"));
    Wr64(vtbl + 8 * 8, ThunkFor(kDll, "__spel2_ctype_widenN"));
    Wr64(vtbl + 9 * 8, ThunkFor(kDll, "__spel2_ctype_narrow1"));
    Wr64(vtbl + 10 * 8, ThunkFor(kDll, "__spel2_ctype_narrowN"));
    gaddr obj = HeapAllocProcess(sizeof(MsvcCtypeChar), true);
    Wr64(obj + offsetof(MsvcCtypeChar, base.vftable), vtbl);
    Wr32(obj + offsetof(MsvcCtypeChar, base.refs), 0);
    Wr64(obj + offsetof(MsvcCtypeChar, ctype.table), ClassicCtypeTable());
    return obj;
  }();
  return f;
}

gaddr ClassicCodecvtFacet() {
  static gaddr f = [] {
    gaddr vtbl = MakeStubVtable("__spel2_codecvt", 10);
    Wr64(vtbl + 0 * 8, ThunkFor(kDll, "__spel2_facet_dtor_noop"));
    Wr64(vtbl + 1 * 8, ThunkFor(kDll, "__spel2_facet_incref"));
    Wr64(vtbl + 2 * 8, ThunkFor(kDll, "__spel2_facet_decref"));
    Wr64(vtbl + 3 * 8, ThunkFor(kDll, "__spel2_codecvt_always_noconv"));
    Wr64(vtbl + 4 * 8, ThunkFor(kDll, "__spel2_codecvt_max_length"));
    Wr64(vtbl + 5 * 8, ThunkFor(kDll, "__spel2_codecvt_encoding"));
    // Slots 6..9: do_in/do_out/do_unshift/do_length -> keep safe stubs/unshift
    Wr64(vtbl + 8 * 8, ThunkFor(kDll, "__spel2_codecvt_unshift"));
    gaddr obj = HeapAllocProcess(sizeof(MsvcFacet), true);
    Wr64(obj + offsetof(MsvcFacet, vftable), vtbl);
    Wr32(obj + offsetof(MsvcFacet, refs), 0);
    return obj;
  }();
  return f;
}

gaddr ClassicCollateFacet() {
  static gaddr f = [] {
    gaddr vtbl = MakeStubVtable("__spel2_collate", 8);
    Wr64(vtbl + 0 * 8, ThunkFor(kDll, "__spel2_facet_dtor_noop"));
    Wr64(vtbl + 1 * 8, ThunkFor(kDll, "__spel2_facet_incref"));
    Wr64(vtbl + 2 * 8, ThunkFor(kDll, "__spel2_facet_decref"));
    gaddr obj = HeapAllocProcess(sizeof(MsvcFacet), true);
    Wr64(obj + offsetof(MsvcFacet, vftable), vtbl);
    Wr32(obj + offsetof(MsvcFacet, refs), 0);
    return obj;
  }();
  return f;
}

gaddr ClassicTimePutFacet() {
  static gaddr f = [] {
    gaddr vtbl = MakeStubVtable("__spel2_timeput", 6);
    Wr64(vtbl + 0 * 8, ThunkFor(kDll, "__spel2_facet_dtor_noop"));
    Wr64(vtbl + 1 * 8, ThunkFor(kDll, "__spel2_facet_incref"));
    Wr64(vtbl + 2 * 8, ThunkFor(kDll, "__spel2_facet_decref"));
    gaddr obj = HeapAllocProcess(sizeof(MsvcFacet), true);
    Wr64(obj + offsetof(MsvcFacet, vftable), vtbl);
    Wr32(obj + offsetof(MsvcFacet, refs), 0);
    return obj;
  }();
  return f;
}

gaddr ClassicLocimp() {
  static gaddr loc = [] {
    gaddr vtbl = MakeStubVtable("__spel2_locimp", 4);
    Wr64(vtbl + 0 * 8, ThunkFor(kDll, "__spel2_facet_dtor_noop"));
    Wr64(vtbl + 1 * 8, ThunkFor(kDll, "__spel2_facet_incref"));
    Wr64(vtbl + 2 * 8, ThunkFor(kDll, "__spel2_facet_decref"));

    constexpr uint64_t kCount = 8;
    gaddr vec = HeapAllocProcess(kCount * 8, true);
    Wr64(vec + 1 * 8, ClassicCtypeFacet());
    Wr64(vec + 2 * 8, ClassicCodecvtFacet());
    Wr64(vec + 3 * 8, ClassicCollateFacet());
    Wr64(vec + 4 * 8, ClassicTimePutFacet());

    gaddr name = HeapAllocProcess(4, true);
    PutStr(name, "C");

    gaddr imp = HeapAllocProcess(sizeof(MsvcLocimp), true);
    Wr64(imp + offsetof(MsvcLocimp, base.vftable), vtbl);
    Wr32(imp + offsetof(MsvcLocimp, base.refs), 0);
    Wr64(imp + offsetof(MsvcLocimp, facetvec), vec);
    Wr64(imp + offsetof(MsvcLocimp, facetcount), kCount);
    Wr32(imp + offsetof(MsvcLocimp, catmask), 0x3F);
    Wr64(imp + offsetof(MsvcLocimp, name_ptr), name);
    return imp;
  }();
  return loc;
}

// streambuf helper operations
uint64_t SbSputcChar(Ctx& c, gaddr sb, uint8_t ch) {
  const gaddr pnext = Rd64(sb + offsetof(MsvcStreambuf, ipnext));
  const gaddr pcount = Rd64(sb + offsetof(MsvcStreambuf, ipcount));
  const gaddr ptr = pnext ? Rd64(pnext) : 0;
  const int32_t cnt = pcount ? int32_t(Rd32(pcount)) : 0;
  if (ptr && cnt > 0) {
    Wr8(ptr, ch);
    Wr64(pnext, ptr + 1);
    Wr32(pcount, uint32_t(cnt - 1));
    return ch;
  }
  return VtblCall(c, sb, kSbOverflow, {sb, uint64_t(ch)});
}

uint64_t SbSgetcW(Ctx& c, gaddr sb) {
  const gaddr gnext = Rd64(sb + offsetof(MsvcStreambuf, ignext));
  const gaddr gcount = Rd64(sb + offsetof(MsvcStreambuf, igcount));
  const gaddr ptr = gnext ? Rd64(gnext) : 0;
  const int32_t cnt = gcount ? int32_t(Rd32(gcount)) : 0;
  if (ptr && cnt > 0) return Rd16(ptr);
  return uint16_t(VtblCall(c, sb, kSbUnderflow, {sb}));
}

uint64_t SbSbumpcW(Ctx& c, gaddr sb) {
  const gaddr gnext = Rd64(sb + offsetof(MsvcStreambuf, ignext));
  const gaddr gcount = Rd64(sb + offsetof(MsvcStreambuf, igcount));
  const gaddr ptr = gnext ? Rd64(gnext) : 0;
  const int32_t cnt = gcount ? int32_t(Rd32(gcount)) : 0;
  if (ptr && cnt > 0) {
    const uint16_t ch = Rd16(ptr);
    Wr64(gnext, ptr + 2);
    Wr32(gcount, uint32_t(cnt - 1));
    return ch;
  }
  return uint16_t(VtblCall(c, sb, kSbUflow, {sb}));
}

uint64_t SbUflowImpl(Ctx& c, gaddr sb, uint32_t elem_size, uint32_t eof_val) {
  const uint64_t res = VtblCall(c, sb, kSbUnderflow, {sb});
  const uint32_t masked = elem_size == 2 ? uint16_t(res) : uint32_t(res);
  if (masked == eof_val) return eof_val;
  const gaddr gnext = Rd64(sb + offsetof(MsvcStreambuf, ignext));
  const gaddr gcount = Rd64(sb + offsetof(MsvcStreambuf, igcount));
  if (gnext && gcount) {
    const gaddr ptr = Rd64(gnext);
    const int32_t cnt = int32_t(Rd32(gcount));
    if (ptr && cnt > 0) {
      Wr64(gnext, ptr + elem_size);
      Wr32(gcount, uint32_t(cnt - 1));
    }
  }
  return masked;
}

uint64_t SbXsgetnImpl(Ctx& c, gaddr sb, gaddr dest, int64_t count, uint32_t elem_size, uint32_t eof_val) {
  if (count <= 0) return 0;
  int64_t got = 0;
  const gaddr gnext = Rd64(sb + offsetof(MsvcStreambuf, ignext));
  const gaddr gcount = Rd64(sb + offsetof(MsvcStreambuf, igcount));
  while (got < count) {
    const gaddr ptr = gnext ? Rd64(gnext) : 0;
    const int32_t avail = gcount ? int32_t(Rd32(gcount)) : 0;
    if (ptr && avail > 0) {
      const int64_t chunk = std::min<int64_t>(count - got, avail);
      std::memcpy(GPtr(dest + uint64_t(got) * elem_size), GPtr(ptr), size_t(chunk) * elem_size);
      Wr64(gnext, ptr + uint64_t(chunk) * elem_size);
      Wr32(gcount, uint32_t(avail - int32_t(chunk)));
      got += chunk;
    } else {
      const uint64_t ch = VtblCall(c, sb, kSbUflow, {sb});
      const uint32_t masked = elem_size == 2 ? uint16_t(ch) : uint32_t(ch);
      if (masked == eof_val) break;
      if (elem_size == 2)
        Wr16(dest + uint64_t(got) * 2, uint16_t(masked));
      else
        Wr8(dest + uint64_t(got), uint8_t(masked));
      ++got;
    }
  }
  return uint64_t(got);
}

uint64_t SbXsputnImpl(Ctx& c, gaddr sb, gaddr src, int64_t count, uint32_t elem_size, uint32_t eof_val) {
  if (count <= 0) return 0;
  int64_t put = 0;
  const gaddr pnext = Rd64(sb + offsetof(MsvcStreambuf, ipnext));
  const gaddr pcount = Rd64(sb + offsetof(MsvcStreambuf, ipcount));
  while (put < count) {
    const gaddr ptr = pnext ? Rd64(pnext) : 0;
    const int32_t avail = pcount ? int32_t(Rd32(pcount)) : 0;
    if (ptr && avail > 0) {
      const int64_t chunk = std::min<int64_t>(count - put, avail);
      std::memcpy(GPtr(ptr), GPtr(src + uint64_t(put) * elem_size), size_t(chunk) * elem_size);
      Wr64(pnext, ptr + uint64_t(chunk) * elem_size);
      Wr32(pcount, uint32_t(avail - int32_t(chunk)));
      put += chunk;
    } else {
      const uint64_t val =
          elem_size == 2 ? Rd16(src + uint64_t(put) * 2) : Rd8(src + uint64_t(put));
      const uint64_t res = VtblCall(c, sb, kSbOverflow, {sb, val});
      const uint32_t masked = elem_size == 2 ? uint16_t(res) : uint32_t(res);
      if (masked == eof_val) break;
      ++put;
    }
  }
  return uint64_t(put);
}

// ---- ios_base / basic_ios ----

HLE_NAMED_X(kDll, "??0ios_base@std@@IEAA@XZ", IosBaseCtor, kCdecl, true) {
  const gaddr self = Arg(c, 0);
  std::memset(GPtr(self), 0, sizeof(MsvcIosBase));
  return self;
}

HLE_NAMED_X(kDll, "??1ios_base@std@@UEAA@XZ", IosBaseDtor, kCdecl, true) {
  const gaddr self = Arg(c, 0);
  const gaddr ploc = Rd64(self + offsetof(MsvcIosBase, ploc));
  if (ploc) {
    HeapFreeProcess(ploc);
    Wr64(self + offsetof(MsvcIosBase, ploc), 0);
  }
  return 0;
}

void BasicIosInit(gaddr self, gaddr sb, bool /*is_std*/) {
  const gaddr ploc = HeapAllocProcess(sizeof(MsvcLocale), true);
  Wr64(ploc + offsetof(MsvcLocale, ptr), ClassicLocimp());
  Wr64(self + offsetof(MsvcIosBase, stdstr), 0);
  Wr32(self + offsetof(MsvcIosBase, mystate), sb ? kGoodBit : kBadBit);
  Wr32(self + offsetof(MsvcIosBase, except), 0);
  Wr32(self + offsetof(MsvcIosBase, fmtfl), 0x201);  // skipws | dec
  Wr64(self + offsetof(MsvcIosBase, prec), 6);
  Wr64(self + offsetof(MsvcIosBase, wide), 0);
  Wr64(self + offsetof(MsvcIosBase, arr), 0);
  Wr64(self + offsetof(MsvcIosBase, calls), 0);
  Wr64(self + offsetof(MsvcIosBase, ploc), ploc);
  Wr64(self + offsetof(MsvcBasicIos, mystrbuf), sb);
  Wr64(self + offsetof(MsvcBasicIos, tiestr), 0);
  Wr16(self + offsetof(MsvcBasicIos, fillch), uint16_t(' '));
}

HLE_NAMED_X(kDll, "?init@?$basic_ios@DU?$char_traits@D@std@@@std@@IEAAXPEAV?$basic_streambuf@DU?$char_traits@D@std@@@2@_N@Z",
            BasicIosCharInit, kCdecl, true) {
  BasicIosInit(Arg(c, 0), Arg(c, 1), Arg(c, 2) != 0);
  return 0;
}

HLE_NAMED_X(kDll, "?init@?$basic_ios@_WU?$char_traits@_W@std@@@std@@IEAAXPEAV?$basic_streambuf@_WU?$char_traits@_W@std@@@2@_N@Z",
            BasicIosWCharInit, kCdecl, true) {
  BasicIosInit(Arg(c, 0), Arg(c, 1), Arg(c, 2) != 0);
  return 0;
}

void BasicIosClear(gaddr self, uint32_t state, bool /*reraise*/) {
  const gaddr sb = Rd64(self + offsetof(MsvcBasicIos, mystrbuf));
  Wr32(self + offsetof(MsvcIosBase, mystate), sb ? state : (state | kBadBit));
}

HLE_NAMED_X(kDll, "?clear@?$basic_ios@DU?$char_traits@D@std@@@std@@QEAAXH_N@Z",
            BasicIosCharClear, kCdecl, true) {
  BasicIosClear(Arg(c, 0), uint32_t(Arg(c, 1)), Arg(c, 2) != 0);
  return 0;
}

HLE_NAMED_X(kDll, "?clear@?$basic_ios@_WU?$char_traits@_W@std@@@std@@QEAAXH_N@Z",
            BasicIosWCharClear, kCdecl, true) {
  BasicIosClear(Arg(c, 0), uint32_t(Arg(c, 1)), Arg(c, 2) != 0);
  return 0;
}

HLE_NAMED_X(kDll, "?good@ios_base@std@@QEBA_NXZ", IosBaseGood, kCdecl, true) {
  return Rd32(Arg(c, 0) + offsetof(MsvcIosBase, mystate)) == kGoodBit;
}
HLE_NAMED_X(kDll, "?eof@ios_base@std@@QEBA_NXZ", IosBaseEof, kCdecl, true) {
  return (Rd32(Arg(c, 0) + offsetof(MsvcIosBase, mystate)) & kEofBit) != 0;
}
HLE_NAMED_X(kDll, "?fail@ios_base@std@@QEBA_NXZ", IosBaseFail, kCdecl, true) {
  return (Rd32(Arg(c, 0) + offsetof(MsvcIosBase, mystate)) & (kFailBit | kBadBit)) != 0;
}

// Win64 hidden sret: rcx = this, rdx = std::locale* out
HLE_NAMED_X(kDll, "?getloc@ios_base@std@@QEBA?AVlocale@2@XZ", IosBaseGetloc, kCdecl, true) {
  const gaddr self = Arg(c, 0);
  const gaddr out = Arg(c, 1);
  const gaddr ploc = Rd64(self + offsetof(MsvcIosBase, ploc));
  const gaddr imp = ploc ? Rd64(ploc + offsetof(MsvcLocale, ptr)) : 0;
  Wr64(out, 0);
  Wr64(out + offsetof(MsvcLocale, ptr), imp ? imp : ClassicLocimp());
  return out;
}

HLE_NAMED_X(kDll, "?widen@?$basic_ios@DU?$char_traits@D@std@@@std@@QEBADD@Z",
            BasicIosCharWiden, kCdecl, true) {
  return uint8_t(Arg(c, 1));
}
HLE_NAMED_X(kDll, "?widen@?$basic_ios@_WU?$char_traits@_W@std@@@std@@QEBA_WD@Z",
            BasicIosWCharWiden, kCdecl, true) {
  return uint16_t(uint8_t(Arg(c, 1)));
}

// ---- basic_streambuf<char> & basic_streambuf<wchar_t> ----

gaddr StreambufCtor(gaddr self) {
  std::memset(GPtr(self), 0, sizeof(MsvcStreambuf));
  Wr64(self + offsetof(MsvcStreambuf, igfirst), self + offsetof(MsvcStreambuf, gfirst));
  Wr64(self + offsetof(MsvcStreambuf, ipfirst), self + offsetof(MsvcStreambuf, pfirst));
  Wr64(self + offsetof(MsvcStreambuf, ignext), self + offsetof(MsvcStreambuf, gnext));
  Wr64(self + offsetof(MsvcStreambuf, ipnext), self + offsetof(MsvcStreambuf, pnext));
  Wr64(self + offsetof(MsvcStreambuf, igcount), self + offsetof(MsvcStreambuf, gcount));
  Wr64(self + offsetof(MsvcStreambuf, ipcount), self + offsetof(MsvcStreambuf, pcount));
  const gaddr ploc = HeapAllocProcess(sizeof(MsvcLocale), true);
  Wr64(ploc + offsetof(MsvcLocale, ptr), ClassicLocimp());
  Wr64(self + offsetof(MsvcStreambuf, plocale), ploc);
  return self;
}

void StreambufDtor(gaddr self) {
  const gaddr ploc = Rd64(self + offsetof(MsvcStreambuf, plocale));
  if (ploc) {
    HeapFreeProcess(ploc);
    Wr64(self + offsetof(MsvcStreambuf, plocale), 0);
  }
}

void StreambufImbue(gaddr self, gaddr loc_ptr) {
  const gaddr ploc = Rd64(self + offsetof(MsvcStreambuf, plocale));
  if (ploc && loc_ptr)
    Wr64(ploc + offsetof(MsvcLocale, ptr), Rd64(loc_ptr + offsetof(MsvcLocale, ptr)));
}

HLE_NAMED_X(kDll, "??0?$basic_streambuf@DU?$char_traits@D@std@@@std@@IEAA@XZ", SbCharCtor, kCdecl, true) {
  return StreambufCtor(Arg(c, 0));
}
HLE_NAMED_X(kDll, "??0?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@IEAA@XZ", SbWCharCtor, kCdecl, true) {
  return StreambufCtor(Arg(c, 0));
}
HLE_NAMED_X(kDll, "??1?$basic_streambuf@DU?$char_traits@D@std@@@std@@UEAA@XZ", SbCharDtor, kCdecl, true) {
  StreambufDtor(Arg(c, 0));
  return 0;
}
HLE_NAMED_X(kDll, "??1?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@UEAA@XZ", SbWCharDtor, kCdecl, true) {
  StreambufDtor(Arg(c, 0));
  return 0;
}
HLE_NAMED_X(kDll, "?_Lock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UEAAXXZ", SbCharLock, kCdecl, true) {
  return 0;
}
HLE_NAMED_X(kDll, "?_Lock@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@UEAAXXZ", SbWCharLock, kCdecl, true) {
  return 0;
}
HLE_NAMED_X(kDll, "?_Unlock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UEAAXXZ", SbCharUnlock, kCdecl, true) {
  return 0;
}
HLE_NAMED_X(kDll, "?_Unlock@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@UEAAXXZ", SbWCharUnlock, kCdecl, true) {
  return 0;
}
// Win64 hidden sret: rcx = this, rdx = std::locale* out
HLE_NAMED_X(kDll, "?getloc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QEBA?AVlocale@2@XZ",
            SbCharGetloc, kCdecl, true) {
  const gaddr self = Arg(c, 0);
  const gaddr out = Arg(c, 1);
  const gaddr ploc = Rd64(self + offsetof(MsvcStreambuf, plocale));
  const gaddr imp = ploc ? Rd64(ploc + offsetof(MsvcLocale, ptr)) : 0;
  Wr64(out, 0);
  Wr64(out + offsetof(MsvcLocale, ptr), imp ? imp : ClassicLocimp());
  return out;
}
HLE_NAMED_X(kDll, "?imbue@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAAXAEBVlocale@2@@Z",
            SbCharImbue, kCdecl, true) {
  StreambufImbue(Arg(c, 0), Arg(c, 1));
  return 0;
}
HLE_NAMED_X(kDll, "?imbue@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MEAAXAEBVlocale@2@@Z",
            SbWCharImbue, kCdecl, true) {
  StreambufImbue(Arg(c, 0), Arg(c, 1));
  return 0;
}
HLE_NAMED_X(kDll, "?setbuf@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAAPEAV12@PEAD_J@Z",
            SbCharSetbuf, kCdecl, true) {
  return Arg(c, 0);
}
HLE_NAMED_X(kDll, "?setbuf@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MEAAPEAV12@PEA_W_J@Z",
            SbWCharSetbuf, kCdecl, true) {
  return Arg(c, 0);
}
HLE_NAMED_X(kDll, "?showmanyc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAA_JXZ",
            SbCharShowmanyc, kCdecl, true) {
  return 0;
}
HLE_NAMED_X(kDll, "?showmanyc@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MEAA_JXZ",
            SbWCharShowmanyc, kCdecl, true) {
  return 0;
}
HLE_NAMED_X(kDll, "?sync@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAAHXZ",
            SbCharSync, kCdecl, true) {
  return 0;
}
HLE_NAMED_X(kDll, "?sync@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MEAAHXZ",
            SbWCharSync, kCdecl, true) {
  return 0;
}
HLE_NAMED_X(kDll, "?uflow@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAAHXZ",
            SbCharUflow, kCdecl, true) {
  return SbUflowImpl(c, Arg(c, 0), 1, 0xFFFFFFFFu);
}
HLE_NAMED_X(kDll, "?uflow@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MEAAGXZ",
            SbWCharUflow, kCdecl, true) {
  return SbUflowImpl(c, Arg(c, 0), 2, 0xFFFFu);
}
HLE_NAMED_X(kDll, "?sgetc@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@QEAAGXZ",
            SbWCharSgetc, kCdecl, true) {
  return SbSgetcW(c, Arg(c, 0));
}
HLE_NAMED_X(kDll, "?sbumpc@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@QEAAGXZ",
            SbWCharSbumpc, kCdecl, true) {
  return SbSbumpcW(c, Arg(c, 0));
}
HLE_NAMED_X(kDll, "?snextc@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@QEAAGXZ",
            SbWCharSnextc, kCdecl, true) {
  const gaddr sb = Arg(c, 0);
  if (SbSbumpcW(c, sb) == 0xFFFFu) return 0xFFFFu;
  return SbSgetcW(c, sb);
}
HLE_NAMED_X(kDll, "?sputc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QEAAHD@Z",
            SbCharSputc, kCdecl, true) {
  return SbSputcChar(c, Arg(c, 0), uint8_t(Arg(c, 1)));
}
HLE_NAMED_X(kDll, "?xsgetn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAA_JPEAD_J@Z",
            SbCharXsgetn, kCdecl, true) {
  return SbXsgetnImpl(c, Arg(c, 0), Arg(c, 1), int64_t(Arg(c, 2)), 1, 0xFFFFFFFFu);
}
HLE_NAMED_X(kDll, "?xsgetn@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MEAA_JPEA_W_J@Z",
            SbWCharXsgetn, kCdecl, true) {
  return SbXsgetnImpl(c, Arg(c, 0), Arg(c, 1), int64_t(Arg(c, 2)), 2, 0xFFFFu);
}
HLE_NAMED_X(kDll, "?xsputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAA_JPEBD_J@Z",
            SbCharXsputn, kCdecl, true) {
  return SbXsputnImpl(c, Arg(c, 0), Arg(c, 1), int64_t(Arg(c, 2)), 1, 0xFFFFFFFFu);
}
HLE_NAMED_X(kDll, "?xsputn@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MEAA_JPEB_W_J@Z",
            SbWCharXsputn, kCdecl, true) {
  return SbXsputnImpl(c, Arg(c, 0), Arg(c, 1), int64_t(Arg(c, 2)), 2, 0xFFFFu);
}

// ---- basic_ostream / basic_istream / _Fiopen ----

HLE_NAMED_X(kDll, "?_Fiopen@std@@YAPEAU_iobuf@@PEBDHH@Z", Fiopen, kCdecl, true) {
  const std::string path = GStr(Arg(c, 0));
  const int mode = int(Arg(c, 1));
  // ios_base::openmode bits: in=1, out=2, ate=4, app=8, trunc=0x10, binary=0x20
  const int core = mode & ~0x04 & ~0x20 & ~0x40;  // strip ate/binary/_Nocreate
  const char* base = nullptr;
  switch (core) {
    case 0x01: base = "r"; break;
    case 0x02:
    case 0x12: base = "w"; break;
    case 0x08:
    case 0x0A: base = "a"; break;
    case 0x03: base = "r+"; break;
    case 0x13: base = "w+"; break;
    case 0x09:
    case 0x0B: base = "a+"; break;
    default: return 0;
  }
  std::string fmode = base;
  if (mode & 0x20) fmode += 'b';
  const gaddr fp = OpenUcrtFile(path, fmode);
  if (!fp) return 0;
  if (mode & 0x04) {  // ate
    const gaddr fseek_thunk = ThunkFor("ucrtbase.dll", "fseek");
    CallGuest(c, fseek_thunk, {fp, 0, 2 /* SEEK_END */});
  }
  return fp;
}

HLE_NAMED_X(kDll, "?_Osfx@?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAXXZ",
            OstreamCharOsfx, kCdecl, true) {
  const gaddr self = Arg(c, 0);
  const gaddr ios = IosFromStream(self);
  if ((Rd32(ios + offsetof(MsvcIosBase, fmtfl)) & kFmtUnitbuf) != 0 &&
      Rd32(ios + offsetof(MsvcIosBase, mystate)) == kGoodBit) {
    if (gaddr sb = Rd64(ios + offsetof(MsvcBasicIos, mystrbuf))) {
      VtblCall(c, sb, kSbSync, {sb});
    }
  }
  return 0;
}

HLE_NAMED_X(kDll, "?flush@?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAAEAV12@XZ",
            OstreamCharFlush, kCdecl, true) {
  const gaddr self = Arg(c, 0);
  const gaddr ios = IosFromStream(self);
  if (gaddr sb = Rd64(ios + offsetof(MsvcBasicIos, mystrbuf))) {
    if (int32_t(VtblCall(c, sb, kSbSync, {sb})) == -1) {
      Wr32(ios + offsetof(MsvcIosBase, mystate),
           Rd32(ios + offsetof(MsvcIosBase, mystate)) | kBadBit);
    }
  }
  return self;
}

HLE_NAMED_X(kDll, "?put@?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAAEAV12@D@Z",
            OstreamCharPut, kCdecl, true) {
  const gaddr self = Arg(c, 0);
  const uint8_t ch = uint8_t(Arg(c, 1));
  const gaddr ios = IosFromStream(self);
  if (Rd32(ios + offsetof(MsvcIosBase, mystate)) == kGoodBit) {
    const gaddr sb = Rd64(ios + offsetof(MsvcBasicIos, mystrbuf));
    if (!sb || int32_t(SbSputcChar(c, sb, ch)) == -1) {
      Wr32(ios + offsetof(MsvcIosBase, mystate),
           Rd32(ios + offsetof(MsvcIosBase, mystate)) | kBadBit);
    }
  }
  return self;
}

HLE_NAMED_X(kDll, "?_Ipfx@?$basic_istream@_WU?$char_traits@_W@std@@@std@@QEAA_N_N@Z",
            IstreamWCharIpfx, kCdecl, true) {
  const gaddr self = Arg(c, 0);
  const bool noskip = Arg(c, 1) != 0;
  const gaddr ios = IosFromStream(self);
  if (Rd32(ios + offsetof(MsvcIosBase, mystate)) != kGoodBit) return 0;
  if (!noskip && (Rd32(ios + offsetof(MsvcIosBase, fmtfl)) & kFmtSkipws)) {
    const gaddr sb = Rd64(ios + offsetof(MsvcBasicIos, mystrbuf));
    if (!sb) {
      Wr32(ios + offsetof(MsvcIosBase, mystate), kBadBit);
      return 0;
    }
    for (;;) {
      const uint16_t ch = uint16_t(SbSgetcW(c, sb));
      if (ch == 0xFFFFu) {
        Wr32(ios + offsetof(MsvcIosBase, mystate),
             Rd32(ios + offsetof(MsvcIosBase, mystate)) | kEofBit);
        break;
      }
      if (!std::iswspace(wint_t(ch))) break;
      SbSbumpcW(c, sb);
    }
  }
  return Rd32(ios + offsetof(MsvcIosBase, mystate)) == kGoodBit;
}

// ---- locale / facet / _Locinfo / time_put / collate ----

HLE_NAMED_X(kDll, "??0_Locinfo@std@@QEAA@PEBD@Z", LocinfoCtor, kCdecl, true) {
  const gaddr self = Arg(c, 0);
  std::memset(GPtr(self), 0, 16);
  return self;
}
HLE_NAMED_X(kDll, "??1_Locinfo@std@@QEAA@XZ", LocinfoDtor, kCdecl, true) { return 0; }

// Win64 hidden sret: rcx = this, rdx = _Collvec* out
HLE_NAMED_X(kDll, "?_Getcoll@_Locinfo@std@@QEBA?AU_Collvec@@XZ", LocinfoGetcoll, kCdecl, true) {
  const gaddr out = Arg(c, 1);
  std::memset(GPtr(out), 0, sizeof(MsvcCollvec));
  return out;
}

HLE_NAMED_X(kDll, "??0facet@locale@std@@IEAA@_K@Z", FacetCtor, kCdecl, true) {
  const gaddr self = Arg(c, 0);
  Wr64(self + offsetof(MsvcFacet, vftable), 0);
  Wr32(self + offsetof(MsvcFacet, refs), uint32_t(Arg(c, 1)));
  return self;
}
HLE_NAMED_X(kDll, "??1facet@locale@std@@MEAA@XZ", FacetDtor, kCdecl, true) { return 0; }
HLE_NAMED_X(kDll, "?_Incref@facet@locale@std@@UEAAXXZ", FacetIncref, kCdecl, true) {
  const gaddr self = Arg(c, 0);
  if (self && Rd32(self + offsetof(MsvcFacet, refs)) != 0)
    Wr32(self + offsetof(MsvcFacet, refs), Rd32(self + offsetof(MsvcFacet, refs)) + 1);
  return 0;
}
HLE_NAMED_X(kDll, "?_Decref@facet@locale@std@@UEAAPEAV_Facet_base@3@XZ", FacetDecref, kCdecl, true) {
  const gaddr self = Arg(c, 0);
  if (!self) return 0;
  uint32_t r = Rd32(self + offsetof(MsvcFacet, refs));
  if (r == 0) return 0;
  --r;
  Wr32(self + offsetof(MsvcFacet, refs), r);
  return r == 0 ? self : 0;
}

HLE_NAMED_X(kDll, "?_Getgloballocale@locale@std@@CAPEAV_Locimp@12@XZ",
            LocaleGetGlobal, kCdecl, true) {
  return ClassicLocimp();
}
HLE_NAMED_X(kDll, "?_Init@locale@std@@CAPEAV_Locimp@12@_N@Z", LocaleInit, kCdecl, true) {
  return ClassicLocimp();
}

HLE_NAMED_X(kDll, "?_Getcat@?$ctype@D@std@@SA_KPEAPEBVfacet@locale@2@PEBV42@@Z",
            CtypeCharGetcat, kCdecl, true) {
  const gaddr pf = Arg(c, 0);
  if (pf && !Rd64(pf)) Wr64(pf, ClassicCtypeFacet());
  return 2;  // ctype category
}
HLE_NAMED_X(kDll, "?_Getcat@?$codecvt@DDU_Mbstatet@@@std@@SA_KPEAPEBVfacet@locale@2@PEBV42@@Z",
            CodecvtCharGetcat, kCdecl, true) {
  const gaddr pf = Arg(c, 0);
  if (pf && !Rd64(pf)) Wr64(pf, ClassicCodecvtFacet());
  return 2;  // ctype category
}
HLE_NAMED_X(kDll, "?_Getcat@?$time_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@SA_KPEAPEBVfacet@locale@2@PEBV42@@Z",
            TimePutCharGetcat, kCdecl, true) {
  const gaddr pf = Arg(c, 0);
  if (pf && !Rd64(pf)) Wr64(pf, ClassicTimePutFacet());
  return 0x20;  // time category
}

// Win64 ABI: rcx=this, rdx=sret out*, r8=const dest_iter* (16B passed by ref),
//            r9=ios_base*, [4]=fill, [5]=const tm*, [6]=fmt_first, [7]=fmt_last
HLE_NAMED_X(kDll, "?put@?$time_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEBA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@AEAVios_base@2@DPEBUtm@@PEBD3@Z",
            TimePutCharPut, kCdecl, true) {
  const gaddr out = Arg(c, 1);
  const gaddr dest_ptr = Arg(c, 2);
  const gaddr tm_ptr = Arg(c, 5);
  const gaddr fmt_first = Arg(c, 6);
  const gaddr fmt_last = Arg(c, 7);

  uint8_t failed = Rd8(dest_ptr + offsetof(MsvcOstreambufIter, failed));
  const gaddr sb = Rd64(dest_ptr + offsetof(MsvcOstreambufIter, strbuf));

  if (tm_ptr && fmt_first && fmt_last > fmt_first && sb && !failed) {
    std::string fmt(g_proc->mem.ptr<const char>(fmt_first), size_t(fmt_last - fmt_first));
    std::tm t{};
    t.tm_sec = int32_t(Rd32(tm_ptr + 0));
    t.tm_min = int32_t(Rd32(tm_ptr + 4));
    t.tm_hour = int32_t(Rd32(tm_ptr + 8));
    t.tm_mday = int32_t(Rd32(tm_ptr + 12));
    t.tm_mon = int32_t(Rd32(tm_ptr + 16));
    t.tm_year = int32_t(Rd32(tm_ptr + 20));
    t.tm_wday = int32_t(Rd32(tm_ptr + 24));
    t.tm_yday = int32_t(Rd32(tm_ptr + 28));
    t.tm_isdst = int32_t(Rd32(tm_ptr + 32));
    char buf[256];
    const size_t n = std::strftime(buf, sizeof(buf), fmt.c_str(), &t);
    for (size_t i = 0; i < n; ++i) {
      if (int32_t(SbSputcChar(c, sb, uint8_t(buf[i]))) == -1) {
        failed = 1;
        break;
      }
    }
  }
  std::memset(GPtr(out), 0, sizeof(MsvcOstreambufIter));
  Wr8(out + offsetof(MsvcOstreambufIter, failed), failed);
  Wr64(out + offsetof(MsvcOstreambufIter, strbuf), sb);
  return out;
}

HLE64(kDll, _Strcoll, kCdecl) {
  const gaddr f1 = Arg(c, 0), l1 = Arg(c, 1), f2 = Arg(c, 2), l2 = Arg(c, 3);
  const size_t n1 = l1 > f1 ? size_t(l1 - f1) : 0;
  const size_t n2 = l2 > f2 ? size_t(l2 - f2) : 0;
  const size_t n = std::min(n1, n2);
  const int r = n ? std::memcmp(GPtr(f1), GPtr(f2), n) : 0;
  if (r != 0) return uint64_t(int64_t(r));
  if (n1 < n2) return uint64_t(int64_t(-1));
  if (n1 > n2) return 1;
  return 0;
}

HLE64(kDll, _Strxfrm, kCdecl) {
  const gaddr f1 = Arg(c, 0), l1 = Arg(c, 1), f2 = Arg(c, 2), l2 = Arg(c, 3);
  const size_t cap = l1 > f1 ? size_t(l1 - f1) : 0;
  const size_t src_len = l2 > f2 ? size_t(l2 - f2) : 0;
  const size_t n = std::min(cap, src_len);
  if (n) std::memcpy(GPtr(f1), GPtr(f2), n);
  return src_len;
}

HLE_NAMED_X(kDll, "?_Xregex_error@std@@YAXW4error_type@regex_constants@1@@Z",
            XregexError, kCdecl, true) {
  FatalF("guest C++: std::regex_error(%d)", int32_t(Arg(c, 0)));
}

}  // namespace
}  // namespace recomp::hle

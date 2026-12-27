// Clean-room HLE64 implementations of vcruntime140.dll exports missing from SwARc.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "win32/hle.h"
#include "x86/lifted.h"
#include "x86/runtime.h"

namespace recomp::hle {
namespace {

struct Win64JumpBuffer {
  uint64_t frame;
  uint64_t rbx;
  uint64_t rsp;
  uint64_t rbp;
  uint64_t rsi;
  uint64_t rdi;
  uint64_t r12;
  uint64_t r13;
  uint64_t r14;
  uint64_t r15;
  uint64_t rip;
  uint32_t mxcsr;
  uint16_t fpcsr;
  uint16_t spare;
  uint8_t xmm[10][16];  // xmm6..xmm15
};
static_assert(sizeof(Win64JumpBuffer) == 0x100);
static_assert(offsetof(Win64JumpBuffer, rsp) == 0x10);
static_assert(offsetof(Win64JumpBuffer, rip) == 0x50);
static_assert(offsetof(Win64JumpBuffer, mxcsr) == 0x58);
static_assert(offsetof(Win64JumpBuffer, xmm) == 0x60);

// _se_translator_function _set_se_translator(_se_translator_function fn)
// Stores the per-thread translator pointer and returns the previous one.
HLE64("vcruntime140.dll", _set_se_translator, kCdecl) {
  static thread_local gaddr t_translator = 0;
  const gaddr prev = t_translator;
  t_translator = Arg(c, 0);
  return prev;
}

// int __intrinsic_setjmp(_JUMP_BUFFER* buf, void* frame)
HLE64("vcruntime140.dll", __intrinsic_setjmp, kCdecl) {
  const gaddr buf = Arg(c, 0);
  const uint64_t frame = Arg(c, 1);
  if (!buf) return 0;
  Win64JumpBuffer jb{};
  jb.frame = frame;
  jb.rbx = c.rbx;
  jb.rsp = c.rsp + 8;
  jb.rbp = c.rbp;
  jb.rsi = c.rsi;
  jb.rdi = c.rdi;
  jb.r12 = c.r12;
  jb.r13 = c.r13;
  jb.r14 = c.r14;
  jb.r15 = c.r15;
  jb.rip = Rd64(c.rsp);
  jb.mxcsr = c.mxcsr;
  jb.fpcsr = 0x027F;
  jb.spare = 0;
  for (int i = 0; i < 10; ++i) {
    std::memcpy(jb.xmm[i], c.xmm[6 + i].b, 16);
  }
  std::memcpy(GPtr(buf), &jb, sizeof(jb));
  return 0;
}

// [[noreturn]] void longjmp(_JUMP_BUFFER* buf, int val)
HLE64("vcruntime140.dll", longjmp, kCdecl) {
  const gaddr buf = Arg(c, 0);
  const int32_t val = int32_t(Arg(c, 1));
  const uint64_t orig_ret = Rd64(c.rsp);
  Win64JumpBuffer jb{};
  std::memcpy(&jb, GPtr(buf), sizeof(jb));
  c.rbx = jb.rbx;
  c.rsp = jb.rsp;
  c.rbp = jb.rbp;
  c.rsi = jb.rsi;
  c.rdi = jb.rdi;
  c.r12 = jb.r12;
  c.r13 = jb.r13;
  c.r14 = jb.r14;
  c.r15 = jb.r15;
  c.mxcsr = jb.mxcsr;
  for (int i = 0; i < 10; ++i) {
    std::memcpy(c.xmm[6 + i].b, jb.xmm[i], 16);
  }
  c.rax = (val == 0) ? 1u : uint64_t(int64_t(val));
  throw ::recomp::GuestResume{jb.rip, jb.rsp, orig_ret};
}

}  // namespace
}  // namespace recomp::hle

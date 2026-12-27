#include "hle/memory_39bit.h"

#include <atomic>
#include <cstdio>

#include "win32/process.h"

namespace spel2 {

static_assert(recomp::kTebLo64 < kAndroid39BitVaCeiling,
              "x64 guest arena must fit within 39-bit Android VA space");

recomp::gaddr ClampVirtualAllocHint(recomp::gaddr addr, uint64_t size, uint32_t /*type*/) {
  if (!addr) return 0;

  // Reject hints at or above the guest VA ceiling (or wrapping past it).
  const bool over_arena = addr >= recomp::kTebLo64 || size > recomp::kTebLo64 ||
                          addr > recomp::kTebLo64 - size;
  if (!over_arena) return addr;

  static std::atomic<uint32_t> logged{0};
  const uint32_t n = logged.fetch_add(1, std::memory_order_relaxed);
  if (n < 16) {
    std::fprintf(stderr,
                 "[memory_39bit] clamped VirtualAlloc hint 0x%llx (size=0x%llx) -> 0\n",
                 static_cast<unsigned long long>(addr),
                 static_cast<unsigned long long>(size));
  }
  return 0;
}

}  // namespace spel2

#pragma once
// 39-bit VA compatibility helper for Spel2.exe VirtualAlloc(MEM_RESERVE) hints.

#include <cstdint>

#include "runtime/guest_memory.h"

namespace spel2 {

// Android ARM64 commonly uses a 39-bit (512 GiB) userspace VA space.
inline constexpr uint64_t kAndroid39BitVaCeiling = 1ull << 39;

// Clamps high lpAddress reservation hints (e.g. Spel2.exe's 7–8 TiB heap
// hints) to 0 so the allocator places them inside SwARc's 64 GiB arena
// ([kUserLo64, kTebLo64)), which sits safely below the 39-bit ceiling.
recomp::gaddr ClampVirtualAllocHint(recomp::gaddr addr, uint64_t size, uint32_t type);

}  // namespace spel2

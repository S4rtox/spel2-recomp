// Minimal cross-platform GuestMemory implementation for standalone recomp_lift
// (supports both Linux POSIX and Windows Win32 without SDL3, LLVM, or runtime DLLs).

#include "runtime/guest_memory.h"

#include <cstdio>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace recomp {

bool GuestMemory::Reserve(unsigned bits) {
#ifdef _WIN32
  SYSTEM_INFO si{};
  GetSystemInfo(&si);
  host_page_ = si.dwPageSize;
  const uint64_t size = 1ull << bits;
  void* p = VirtualAlloc(nullptr, static_cast<SIZE_T>(size), MEM_RESERVE, PAGE_NOACCESS);
  if (!p) {
    std::fprintf(stderr, "GuestMemory::Reserve VirtualAlloc failed (err=%lu)\n",
                 static_cast<unsigned long>(GetLastError()));
    return false;
  }
#else
  host_page_ = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  const uint64_t size = 1ull << bits;
  void* p = mmap(nullptr, static_cast<size_t>(size), PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (p == MAP_FAILED) {
    std::perror("GuestMemory::Reserve mmap");
    return false;
  }
#endif
  base_ = static_cast<uint8_t*>(p);
  size_ = size;
  pages_.assign(size / kPageSize, 0);
  return true;
}

void GuestMemory::HostRange(gaddr va, uint64_t size, uint64_t* start,
                            uint64_t* end) const {
  const uint64_t mask = host_page_ - 1;
  *start = uint64_t(va) & ~mask;
  *end = (uint64_t(va) + size + mask) & ~mask;
}

bool GuestMemory::HostPageInUse(uint64_t host_off) const {
  for (uint64_t g = host_off / kPageSize, n = host_page_ / kPageSize; n--; g++) {
    if (pages_[g] & kCommitted) return true;
  }
  return false;
}

bool GuestMemory::Commit(gaddr va, uint64_t size, Prot prot) {
  if (!size) return true;
  if (!InRange(va, size)) return false;
  uint64_t s = 0, e = 0;
  HostRange(va, size, &s, &e);
#ifdef _WIN32
  if (!VirtualAlloc(base_ + s, static_cast<SIZE_T>(e - s), MEM_COMMIT, PAGE_READWRITE)) {
    std::fprintf(stderr, "GuestMemory::Commit VirtualAlloc failed (err=%lu)\n",
                 static_cast<unsigned long>(GetLastError()));
    return false;
  }
#else
  if (mprotect(base_ + s, static_cast<size_t>(e - s), PROT_READ | PROT_WRITE) != 0) {
    std::perror("GuestMemory::Commit mprotect");
    return false;
  }
#endif
  const uint64_t first = va / kPageSize;
  const uint64_t last = (uint64_t(va) + size - 1) / kPageSize;
  for (uint64_t g = first; g <= last; ++g) {
    pages_[g] = kCommitted | static_cast<uint8_t>(prot);
  }
  return true;
}

bool GuestMemory::Protect(gaddr va, uint64_t size, Prot prot) {
  if (!size) return true;
  if (!InRange(va, size)) return false;
  const uint64_t first = va / kPageSize;
  const uint64_t last = (uint64_t(va) + size - 1) / kPageSize;
  for (uint64_t g = first; g <= last; ++g) {
    if (!(pages_[g] & kCommitted)) return false;
  }
  for (uint64_t g = first; g <= last; ++g) {
    pages_[g] = kCommitted | static_cast<uint8_t>(prot);
  }
  return true;
}

void GuestMemory::Decommit(gaddr va, uint64_t size, bool zero) {
  if (!size || !InRange(va, size)) return;
  const uint64_t first = va / kPageSize;
  const uint64_t last = (uint64_t(va) + size - 1) / kPageSize;
  for (uint64_t g = first; g <= last; ++g) {
    if (zero && (pages_[g] & kCommitted)) {
      std::memset(base_ + g * kPageSize, 0, kPageSize);
    }
    pages_[g] = 0;
  }
}

bool GuestMemory::IsCommitted(gaddr va) const {
  return va < size_ && (pages_[va / kPageSize] & kCommitted);
}

Prot GuestMemory::QueryProt(gaddr va) const {
  return va < size_ ? static_cast<Prot>(pages_[va / kPageSize] & 0x7) : Prot::None;
}

}  // namespace recomp

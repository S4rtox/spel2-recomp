// Clean-room minimal DXGI stub for M3 headless boot (replaced by dxvk-native
// in M4 and SDL_GPU in M5). Reports one headless adapter so Spel2.exe proceeds
// to window creation and D3D11CreateDevice.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "win32/hle.h"
#include "win32/kernel32_state.h"
#include "x86/runtime.h"

namespace recomp::hle {
namespace {

constexpr const char* kDll = "dxgi.dll";
constexpr uint32_t kSOk = 0;
constexpr uint32_t kDxgiErrorNotFound = 0x887A0002u;

struct WinLuid {
  uint32_t low_part;
  int32_t high_part;
};
static_assert(sizeof(WinLuid) == 8);

struct WinDxgiAdapterDesc {
  uint16_t description[128];
  uint32_t vendor_id;
  uint32_t device_id;
  uint32_t sub_sys_id;
  uint32_t revision;
  uint64_t dedicated_video_memory;
  uint64_t dedicated_system_memory;
  uint64_t shared_system_memory;
  WinLuid adapter_luid;
};
static_assert(sizeof(WinDxgiAdapterDesc) == 0x130);
static_assert(offsetof(WinDxgiAdapterDesc, vendor_id) == 0x100);
static_assert(offsetof(WinDxgiAdapterDesc, dedicated_video_memory) == 0x110);
static_assert(offsetof(WinDxgiAdapterDesc, adapter_luid) == 0x128);

HLE64(kDll, __dxgi_addref, kCdecl) { return 1; }
HLE64(kDll, __dxgi_release, kCdecl) { return 0; }
HLE64(kDll, __dxgi_enum_outputs, kCdecl) {
  if (gaddr out = Arg(c, 2)) Wr64(out, 0);
  return kDxgiErrorNotFound;
}
HLE64(kDll, __dxgi_adapter_get_desc, kCdecl) {
  const gaddr desc = Arg(c, 1);
  if (!desc) return 0x80070057u;  // E_INVALIDARG
  std::memset(GPtr(desc), 0, sizeof(WinDxgiAdapterDesc));
  PutWStr(desc + offsetof(WinDxgiAdapterDesc, description), "SwARc Headless Adapter");
  Wr32(desc + offsetof(WinDxgiAdapterDesc, vendor_id), 0x1414);
  Wr32(desc + offsetof(WinDxgiAdapterDesc, device_id), 0x008C);
  Wr64(desc + offsetof(WinDxgiAdapterDesc, dedicated_video_memory), 256ull << 20);
  Wr64(desc + offsetof(WinDxgiAdapterDesc, shared_system_memory), 1024ull << 20);
  return kSOk;
}

gaddr StubAdapter() {
  static gaddr adapter = [] {
    gaddr vtbl = HeapAllocProcess(10 * 8, true);
    for (uint32_t i = 0; i < 10; ++i)
      Wr64(vtbl + uint64_t(i) * 8, ThunkFor(kDll, "IDXGIAdapter::slot" + std::to_string(i)));
    Wr64(vtbl + 1 * 8, ThunkFor(kDll, "__dxgi_addref"));
    Wr64(vtbl + 2 * 8, ThunkFor(kDll, "__dxgi_release"));
    Wr64(vtbl + 7 * 8, ThunkFor(kDll, "__dxgi_enum_outputs"));
    Wr64(vtbl + 8 * 8, ThunkFor(kDll, "__dxgi_adapter_get_desc"));
    gaddr obj = HeapAllocProcess(8, true);
    Wr64(obj, vtbl);
    return obj;
  }();
  return adapter;
}

HLE64(kDll, __dxgi_enum_adapters, kCdecl) {
  const uint32_t idx = uint32_t(Arg(c, 1));
  const gaddr out = Arg(c, 2);
  if (!out) return 0x80070057u;
  if (idx == 0) {
    Wr64(out, StubAdapter());
    return kSOk;
  }
  Wr64(out, 0);
  return kDxgiErrorNotFound;
}

gaddr StubFactory() {
  static gaddr factory = [] {
    gaddr vtbl = HeapAllocProcess(14 * 8, true);
    for (uint32_t i = 0; i < 14; ++i)
      Wr64(vtbl + uint64_t(i) * 8, ThunkFor(kDll, "IDXGIFactory::slot" + std::to_string(i)));
    Wr64(vtbl + 1 * 8, ThunkFor(kDll, "__dxgi_addref"));
    Wr64(vtbl + 2 * 8, ThunkFor(kDll, "__dxgi_release"));
    Wr64(vtbl + 7 * 8, ThunkFor(kDll, "__dxgi_enum_adapters"));
    gaddr obj = HeapAllocProcess(8, true);
    Wr64(obj, vtbl);
    return obj;
  }();
  return factory;
}

HLE64(kDll, CreateDXGIFactory, kCdecl) {
  const gaddr out = Arg(c, 1);
  if (!out) return 0x80070057u;
  Wr64(out, StubFactory());
  return kSOk;
}

}  // namespace
}  // namespace recomp::hle

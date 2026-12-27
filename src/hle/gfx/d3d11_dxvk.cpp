// Clean-room Win64 COM <-> dxvk-native D3D11/DXGI & libvkd3d-shader D3DCompile
// HLE64 bridge for Spelunky 2 (M4 desktop Linux oracle).
//
// Bridges:
//   - dxgi.dll:          CreateDXGIFactory
//   - d3d11.dll:         D3D11CreateDevice, D3D11CreateDeviceAndSwapChain
//   - d3dcompiler_47.dll: D3DCompile (via libvkd3d-shader HLSL -> DXBC_TPF)
//
// All Win64 structs containing pointers or WCHARs are marshaled explicitly
// with static_assert(sizeof/offsetof) checks (dxvk-native uses 4-byte wchar_t
// on Linux whereas Win64 WCHAR is 2-byte UTF-16).

#define WIN32_LEAN_AND_MEAN
#include <d3d11.h>
#include <d3dcommon.h>
#include <dxgi.h>
#include <wsi/native_sdl3.h>
#include <vkd3d_shader.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "runtime/log.h"
#include "win32/hle.h"
#include "win32/kernel32_state.h"
#include "win32/process.h"
#include "win32/user32_window.h"

namespace recomp::hle {
namespace {

constexpr const char* kDxgiDll = "dxgi.dll";
constexpr const char* kD3d11Dll = "d3d11.dll";
constexpr const char* kCompilerDll = "d3dcompiler_47.dll";

constexpr uint32_t kSOk = 0;
constexpr uint32_t kEFail = 0x80004005u;
constexpr uint32_t kENoInterface = 0x80004002u;
constexpr uint32_t kEInvalidArg = 0x80070057u;
constexpr uint32_t kEOutOfMemory = 0x8007000Eu;
constexpr uint64_t kComMagic = 0x313144334B565844ull;  // 'DXVK3D11'

// ---- Win64 ABI structs ------------------------------------------------------

struct WinGuid {
  uint32_t data1;
  uint16_t data2;
  uint16_t data3;
  uint8_t data4[8];
};
static_assert(sizeof(WinGuid) == 16);

inline bool WinGuidEq(const WinGuid& a, const GUID& b) {
  return std::memcmp(&a, &b, 16) == 0;
}

inline WinGuid ReadWinGuid(gaddr va) {
  WinGuid g{};
  std::memcpy(&g, GPtr(va), 16);
  return g;
}

inline void WcharToUtf16(const WCHAR* src, size_t max_chars, uint16_t* dst) {
  size_t i = 0;
  for (; i + 1 < max_chars && src[i] != 0; ++i) {
    uint32_t cp = uint32_t(src[i]);
    dst[i] = cp <= 0xFFFFu ? uint16_t(cp) : uint16_t('?');
  }
  if (i < max_chars) dst[i] = 0;
}

inline void AsciiToUtf16(const char* src, size_t max_chars, uint16_t* dst) {
  size_t i = 0;
  for (; i + 1 < max_chars && src[i] != 0; ++i) dst[i] = uint8_t(src[i]);
  if (i < max_chars) dst[i] = 0;
}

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

struct WinDxgiOutputDesc {
  uint16_t device_name[32];
  int32_t desktop_left;
  int32_t desktop_top;
  int32_t desktop_right;
  int32_t desktop_bottom;
  int32_t attached_to_desktop;
  uint32_t rotation;
  uint64_t monitor;
};
static_assert(sizeof(WinDxgiOutputDesc) == 0x60);
static_assert(offsetof(WinDxgiOutputDesc, desktop_left) == 0x40);
static_assert(offsetof(WinDxgiOutputDesc, attached_to_desktop) == 0x50);
static_assert(offsetof(WinDxgiOutputDesc, monitor) == 0x58);

struct WinDxgiSwapChainDesc {
  DXGI_MODE_DESC buffer_desc;
  DXGI_SAMPLE_DESC sample_desc;
  uint32_t buffer_usage;
  uint32_t buffer_count;
  uint32_t _pad0;
  uint64_t output_window;
  int32_t windowed;
  uint32_t swap_effect;
  uint32_t flags;
  uint32_t _pad1;
};
static_assert(sizeof(WinDxgiSwapChainDesc) == 0x48);
static_assert(offsetof(WinDxgiSwapChainDesc, sample_desc) == 28);
static_assert(offsetof(WinDxgiSwapChainDesc, buffer_usage) == 36);
static_assert(offsetof(WinDxgiSwapChainDesc, buffer_count) == 40);
static_assert(offsetof(WinDxgiSwapChainDesc, output_window) == 48);
static_assert(offsetof(WinDxgiSwapChainDesc, windowed) == 56);
static_assert(offsetof(WinDxgiSwapChainDesc, swap_effect) == 60);
static_assert(offsetof(WinDxgiSwapChainDesc, flags) == 64);

struct WinD3d11InputElementDesc {
  gaddr semantic_name;
  uint32_t semantic_index;
  uint32_t format;
  uint32_t input_slot;
  uint32_t aligned_byte_offset;
  uint32_t input_slot_class;
  uint32_t instance_data_step_rate;
};
static_assert(sizeof(WinD3d11InputElementDesc) == 32);
static_assert(offsetof(WinD3d11InputElementDesc, semantic_index) == 8);
static_assert(offsetof(WinD3d11InputElementDesc, instance_data_step_rate) == 28);

struct WinD3d11SubresourceData {
  gaddr sys_mem;
  uint32_t sys_mem_pitch;
  uint32_t sys_mem_slice_pitch;
};
static_assert(sizeof(WinD3d11SubresourceData) == 16);
static_assert(offsetof(WinD3d11SubresourceData, sys_mem_pitch) == 8);
static_assert(offsetof(WinD3d11SubresourceData, sys_mem_slice_pitch) == 12);

struct WinD3d11MappedSubresource {
  gaddr data;
  uint32_t row_pitch;
  uint32_t depth_pitch;
};
static_assert(sizeof(WinD3d11MappedSubresource) == 16);
static_assert(offsetof(WinD3d11MappedSubresource, row_pitch) == 8);
static_assert(offsetof(WinD3d11MappedSubresource, depth_pitch) == 12);

struct WinD3dShaderMacro {
  gaddr name;
  gaddr definition;
};
static_assert(sizeof(WinD3dShaderMacro) == 16);

// ---- COM Wrapper Registry ---------------------------------------------------

enum class ComKind {
  Unknown,
  DxgiFactory,
  DxgiAdapter,
  DxgiOutput,
  DxgiSwapChain,
  DxgiDevice,
  D3dDevice,
  D3dContext,
  D3dBuffer,
  D3dTexture1D,
  D3dTexture2D,
  D3dTexture3D,
  D3dSrv,
  D3dRtv,
  D3dDsv,
  D3dInputLayout,
  D3dVertexShader,
  D3dPixelShader,
  D3dGeometryShader,
  D3dBlendState,
  D3dRasterizerState,
  D3dDepthStencilState,
  D3dSamplerState,
  D3dQuery,
  D3dBlob,
};

struct MappedShadow {
  gaddr guest_buf = 0;
  size_t size = 0;
  D3D11_MAP map_type = D3D11_MAP_WRITE_DISCARD;
  void* host_ptr = nullptr;
  uint32_t row_pitch = 0;
  uint32_t depth_pitch = 0;
  bool active = false;
};

struct ComEntry {
  IUnknown* native = nullptr;
  ComKind kind = ComKind::Unknown;
  gaddr guest = 0;
  // For D3dBlob: guest-owned buffer holding DXBC or error text.
  gaddr blob_buf = 0;
  size_t blob_size = 0;
  uint32_t blob_refs = 1;
  // For Map/Unmap shadow buffers (only used on resources).
  std::unordered_map<uint32_t, MappedShadow> shadows;
};

std::recursive_mutex g_mu;
std::unordered_map<gaddr, ComEntry> g_by_guest;
// Cache (native_ptr, kind) -> guest wrapper so repeated GetDevice/GetResource
// calls return stable wrapper pointers.
std::unordered_map<uint64_t, gaddr> g_by_native;

inline uint64_t NativeKey(IUnknown* p, ComKind k) {
  return uint64_t(reinterpret_cast<uintptr_t>(p)) ^ (uint64_t(k) * 0x9E3779B97F4A7C15ull);
}

std::atomic<uint64_t> g_frame_count{0};
uint64_t MaxFrames() {
  static const uint64_t n = [] {
    const char* e = std::getenv("SPEL2_MAX_FRAMES");
    return (e && *e) ? std::strtoull(e, nullptr, 10) : 0ull;
  }();
  return n;
}

void EnsureWsiEnv() {
  if (!std::getenv("DXVK_WSI_DRIVER")) {
    setenv("DXVK_WSI_DRIVER", "SDL3", 1);
  }
}

gaddr VtblFor(ComKind kind);

gaddr WrapCom(IUnknown* native, ComKind kind) {
  if (!native) return 0;
  std::lock_guard<std::recursive_mutex> l(g_mu);
  uint64_t key = NativeKey(native, kind);
  auto it = g_by_native.find(key);
  if (it != g_by_native.end()) {
    // Caller already gave us a ref via Create*/Get*/QueryInterface; keep wrapper alive.
    return it->second;
  }
  gaddr obj = HeapAllocProcess(16, true);
  Wr64(obj, VtblFor(kind));
  Wr64(obj + 8, kComMagic);
  ComEntry e;
  e.native = native;
  e.kind = kind;
  e.guest = obj;
  g_by_guest.emplace(obj, std::move(e));
  g_by_native[key] = obj;
  return obj;
}

gaddr WrapBlob(const void* data, size_t size) {
  gaddr buf = HeapAllocProcess(size ? size : 1, false);
  if (data && size) std::memcpy(GPtr(buf), data, size);
  gaddr obj = HeapAllocProcess(16, true);
  Wr64(obj, VtblFor(ComKind::D3dBlob));
  Wr64(obj + 8, kComMagic);
  ComEntry e;
  e.kind = ComKind::D3dBlob;
  e.guest = obj;
  e.blob_buf = buf;
  e.blob_size = size;
  e.blob_refs = 1;
  std::lock_guard<std::recursive_mutex> l(g_mu);
  g_by_guest.emplace(obj, std::move(e));
  return obj;
}

template <typename T>
T* Unwrap(gaddr guest) {
  if (!guest) return nullptr;
  std::lock_guard<std::recursive_mutex> l(g_mu);
  auto it = g_by_guest.find(guest);
  if (it == g_by_guest.end()) return nullptr;
  return static_cast<T*>(it->second.native);
}

ComEntry* LookupEntry(gaddr guest) {
  if (!guest) return nullptr;
  std::lock_guard<std::recursive_mutex> l(g_mu);
  auto it = g_by_guest.find(guest);
  return it != g_by_guest.end() ? &it->second : nullptr;
}

void FreeEntryShadows(ComEntry& e) {
  for (auto& [sub, sh] : e.shadows) {
    if (sh.guest_buf) HeapFreeProcess(sh.guest_buf);
  }
  e.shadows.clear();
}

// ---- Common IUnknown --------------------------------------------------------

HLE64(kD3d11Dll, __com_qi, kCdecl) {
  const gaddr self = Arg(c, 0);
  const gaddr riid_va = Arg(c, 1);
  const gaddr ppv = Arg(c, 2);
  if (!ppv) return kEInvalidArg;
  Wr64(ppv, 0);
  if (!riid_va) return kEInvalidArg;

  std::lock_guard<std::recursive_mutex> l(g_mu);
  auto it = g_by_guest.find(self);
  if (it == g_by_guest.end()) return kENoInterface;
  ComEntry& e = it->second;
  WinGuid wg = ReadWinGuid(riid_va);

  constexpr GUID kIUnknown = {0x00000000u, 0x0000u, 0x0000u, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
  if (e.kind == ComKind::D3dBlob) {
    if (WinGuidEq(wg, kIUnknown) || WinGuidEq(wg, __uuidof(ID3D10Blob))) {
      ++e.blob_refs;
      Wr64(ppv, self);
      return kSOk;
    }
    return kENoInterface;
  }

  if (WinGuidEq(wg, kIUnknown)) {
    e.native->AddRef();
    Wr64(ppv, self);
    return kSOk;
  }

  struct IidTarget {
    GUID iid;
    ComKind kind;
  };
  static const IidTarget kTargets[] = {
      {__uuidof(IDXGIFactory), ComKind::DxgiFactory},
      {__uuidof(IDXGIFactory1), ComKind::DxgiFactory},
      {__uuidof(IDXGIAdapter), ComKind::DxgiAdapter},
      {__uuidof(IDXGIAdapter1), ComKind::DxgiAdapter},
      {__uuidof(IDXGIOutput), ComKind::DxgiOutput},
      {__uuidof(IDXGISwapChain), ComKind::DxgiSwapChain},
      {__uuidof(IDXGIDevice), ComKind::DxgiDevice},
      {__uuidof(ID3D11Device), ComKind::D3dDevice},
      {__uuidof(ID3D11DeviceContext), ComKind::D3dContext},
      {__uuidof(ID3D11Buffer), ComKind::D3dBuffer},
      {__uuidof(ID3D11Texture1D), ComKind::D3dTexture1D},
      {__uuidof(ID3D11Texture2D), ComKind::D3dTexture2D},
      {__uuidof(ID3D11Texture3D), ComKind::D3dTexture3D},
      {__uuidof(ID3D11ShaderResourceView), ComKind::D3dSrv},
      {__uuidof(ID3D11RenderTargetView), ComKind::D3dRtv},
      {__uuidof(ID3D11DepthStencilView), ComKind::D3dDsv},
  };
  for (const auto& t : kTargets) {
    if (WinGuidEq(wg, t.iid)) {
      IUnknown* qi_out = nullptr;
      HRESULT hr = e.native->QueryInterface(t.iid, reinterpret_cast<void**>(&qi_out));
      if (FAILED(hr) || !qi_out) return uint32_t(hr);
      Wr64(ppv, WrapCom(qi_out, t.kind));
      return kSOk;
    }
  }
  WarnF("[d3d11] QueryInterface unknown IID {%08X-%04X-%04X-...} on kind=%d\n",
        wg.data1, wg.data2, wg.data3, int(e.kind));
  return kENoInterface;
}

HLE64(kD3d11Dll, __com_addref, kCdecl) {
  std::lock_guard<std::recursive_mutex> l(g_mu);
  auto it = g_by_guest.find(Arg(c, 0));
  if (it == g_by_guest.end()) return 0;
  if (it->second.kind == ComKind::D3dBlob) return ++it->second.blob_refs;
  return it->second.native->AddRef();
}

HLE64(kD3d11Dll, __com_release, kCdecl) {
  const gaddr self = Arg(c, 0);
  std::lock_guard<std::recursive_mutex> l(g_mu);
  auto it = g_by_guest.find(self);
  if (it == g_by_guest.end()) return 0;
  if (it->second.kind == ComKind::D3dBlob) {
    uint32_t left = --it->second.blob_refs;
    if (left == 0) {
      if (it->second.blob_buf) HeapFreeProcess(it->second.blob_buf);
      g_by_guest.erase(it);
      Wr64(self, 0);
      Wr64(self + 8, 0);
      HeapFreeProcess(self);
    }
    return left;
  }
  IUnknown* native = it->second.native;
  ComKind kind = it->second.kind;
  ULONG left = native->Release();
  if (left == 0) {
    FreeEntryShadows(it->second);
    g_by_native.erase(NativeKey(native, kind));
    g_by_guest.erase(it);
    Wr64(self, 0);
    Wr64(self + 8, 0);
    HeapFreeProcess(self);
  }
  return uint32_t(left);
}

// ---- ID3D10Blob -------------------------------------------------------------

HLE64(kD3d11Dll, __blob_get_ptr, kCdecl) {
  std::lock_guard<std::recursive_mutex> l(g_mu);
  auto it = g_by_guest.find(Arg(c, 0));
  return it != g_by_guest.end() ? it->second.blob_buf : 0;
}

HLE64(kD3d11Dll, __blob_get_size, kCdecl) {
  std::lock_guard<std::recursive_mutex> l(g_mu);
  auto it = g_by_guest.find(Arg(c, 0));
  return it != g_by_guest.end() ? uint64_t(it->second.blob_size) : 0;
}

// ---- Helpers for DXGI / D3D11 struct marshaling -----------------------------

void ReadSwapChainDesc(gaddr va, DXGI_SWAP_CHAIN_DESC* out) {
  WinDxgiSwapChainDesc ws{};
  std::memcpy(&ws, GPtr(va), sizeof(ws));
  std::memset(out, 0, sizeof(*out));
  out->BufferDesc = ws.buffer_desc;
  out->SampleDesc = ws.sample_desc;
  out->BufferUsage = ws.buffer_usage;
  out->BufferCount = ws.buffer_count;
  SDL_Window* sdl = recomp::SdlWindowFor(uint32_t(ws.output_window));
  if (!sdl) {
    WarnF("[dxgi] SwapChain OutputWindow=%llX has no SDL_Window\n",
          (unsigned long long)ws.output_window);
  }
  out->OutputWindow = dxvk::wsi::toHwnd(sdl);
  out->Windowed = ws.windowed;
  out->SwapEffect = DXGI_SWAP_EFFECT(ws.swap_effect);
  out->Flags = ws.flags;
}

void WriteSwapChainDesc(gaddr va, const DXGI_SWAP_CHAIN_DESC& src, uint64_t guest_hwnd) {
  WinDxgiSwapChainDesc ws{};
  ws.buffer_desc = src.BufferDesc;
  ws.sample_desc = src.SampleDesc;
  ws.buffer_usage = src.BufferUsage;
  ws.buffer_count = src.BufferCount;
  ws.output_window = guest_hwnd;
  ws.windowed = src.Windowed;
  ws.swap_effect = uint32_t(src.SwapEffect);
  ws.flags = src.Flags;
  std::memcpy(GPtr(va), &ws, sizeof(ws));
}

// ---- IDXGIFactory -----------------------------------------------------------

HLE64(kDxgiDll, __dxgi_obj_get_parent, kCdecl) {
  auto* obj = Unwrap<IDXGIObject>(Arg(c, 0));
  gaddr riid_va = Arg(c, 1);
  gaddr ppv = Arg(c, 2);
  if (!obj || !riid_va || !ppv) return kEInvalidArg;
  Wr64(ppv, 0);
  WinGuid wg = ReadWinGuid(riid_va);
  if (WinGuidEq(wg, __uuidof(IDXGIFactory)) || WinGuidEq(wg, __uuidof(IDXGIFactory1))) {
    IDXGIFactory* p = nullptr;
    HRESULT hr = obj->GetParent(__uuidof(IDXGIFactory), reinterpret_cast<void**>(&p));
    if (SUCCEEDED(hr) && p) Wr64(ppv, WrapCom(p, ComKind::DxgiFactory));
    return uint32_t(hr);
  }
  if (WinGuidEq(wg, __uuidof(IDXGIAdapter)) || WinGuidEq(wg, __uuidof(IDXGIAdapter1))) {
    IDXGIAdapter* p = nullptr;
    HRESULT hr = obj->GetParent(__uuidof(IDXGIAdapter), reinterpret_cast<void**>(&p));
    if (SUCCEEDED(hr) && p) Wr64(ppv, WrapCom(p, ComKind::DxgiAdapter));
    return uint32_t(hr);
  }
  return kENoInterface;
}

HLE64(kDxgiDll, __dxgi_factory_enum_adapters, kCdecl) {
  auto* f = Unwrap<IDXGIFactory>(Arg(c, 0));
  uint32_t idx = uint32_t(Arg(c, 1));
  gaddr ppv = Arg(c, 2);
  if (!f || !ppv) return kEInvalidArg;
  Wr64(ppv, 0);
  IDXGIAdapter* adapter = nullptr;
  HRESULT hr = f->EnumAdapters(idx, &adapter);
  if (SUCCEEDED(hr) && adapter) Wr64(ppv, WrapCom(adapter, ComKind::DxgiAdapter));
  return uint32_t(hr);
}

HLE64(kDxgiDll, __dxgi_factory_make_window_assoc, kCdecl) {
  auto* f = Unwrap<IDXGIFactory>(Arg(c, 0));
  if (!f) return kEInvalidArg;
  SDL_Window* sdl = recomp::SdlWindowFor(uint32_t(Arg(c, 1)));
  return uint32_t(f->MakeWindowAssociation(dxvk::wsi::toHwnd(sdl), uint32_t(Arg(c, 2))));
}

HLE64(kDxgiDll, __dxgi_factory_get_window_assoc, kCdecl) {
  gaddr out = Arg(c, 1);
  if (out) Wr64(out, 0);
  return kSOk;
}

HLE64(kDxgiDll, __dxgi_factory_create_swapchain, kCdecl) {
  EnsureWsiEnv();
  auto* f = Unwrap<IDXGIFactory>(Arg(c, 0));
  auto* dev = Unwrap<IUnknown>(Arg(c, 1));
  gaddr desc_va = Arg(c, 2);
  gaddr ppv = Arg(c, 3);
  if (!f || !dev || !desc_va || !ppv) return kEInvalidArg;
  Wr64(ppv, 0);
  DXGI_SWAP_CHAIN_DESC desc{};
  ReadSwapChainDesc(desc_va, &desc);
  IDXGISwapChain* sc = nullptr;
  HRESULT hr = f->CreateSwapChain(dev, &desc, &sc);
  if (SUCCEEDED(hr) && sc) Wr64(ppv, WrapCom(sc, ComKind::DxgiSwapChain));
  return uint32_t(hr);
}

// ---- IDXGIAdapter -----------------------------------------------------------

HLE64(kDxgiDll, __dxgi_adapter_enum_outputs, kCdecl) {
  auto* a = Unwrap<IDXGIAdapter>(Arg(c, 0));
  uint32_t idx = uint32_t(Arg(c, 1));
  gaddr ppv = Arg(c, 2);
  if (!a || !ppv) return kEInvalidArg;
  Wr64(ppv, 0);
  IDXGIOutput* out = nullptr;
  HRESULT hr = a->EnumOutputs(idx, &out);
  if (SUCCEEDED(hr) && out) Wr64(ppv, WrapCom(out, ComKind::DxgiOutput));
  return uint32_t(hr);
}

HLE64(kDxgiDll, __dxgi_adapter_get_desc, kCdecl) {
  auto* a = Unwrap<IDXGIAdapter>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  if (!a || !desc_va) return kEInvalidArg;
  DXGI_ADAPTER_DESC nd{};
  HRESULT hr = a->GetDesc(&nd);
  if (FAILED(hr)) return uint32_t(hr);
  WinDxgiAdapterDesc wd{};
  WcharToUtf16(nd.Description, 128, wd.description);
  wd.vendor_id = nd.VendorId;
  wd.device_id = nd.DeviceId;
  wd.sub_sys_id = nd.SubSysId;
  wd.revision = nd.Revision;
  wd.dedicated_video_memory = uint64_t(nd.DedicatedVideoMemory);
  wd.dedicated_system_memory = uint64_t(nd.DedicatedSystemMemory);
  wd.shared_system_memory = uint64_t(nd.SharedSystemMemory);
  wd.adapter_luid.low_part = nd.AdapterLuid.LowPart;
  wd.adapter_luid.high_part = nd.AdapterLuid.HighPart;
  std::memcpy(GPtr(desc_va), &wd, sizeof(wd));
  return kSOk;
}

HLE64(kDxgiDll, __dxgi_adapter_check_iface, kCdecl) {
  auto* a = Unwrap<IDXGIAdapter>(Arg(c, 0));
  gaddr riid_va = Arg(c, 1);
  gaddr ver_va = Arg(c, 2);
  if (!a || !riid_va) return kEInvalidArg;
  WinGuid wg = ReadWinGuid(riid_va);
  GUID g{};
  std::memcpy(&g, &wg, 16);
  LARGE_INTEGER umd{};
  HRESULT hr = a->CheckInterfaceSupport(g, &umd);
  if (SUCCEEDED(hr) && ver_va) Wr64(ver_va, uint64_t(umd.QuadPart));
  return uint32_t(hr);
}

// ---- IDXGIOutput ------------------------------------------------------------

HLE64(kDxgiDll, __dxgi_output_get_desc, kCdecl) {
  auto* o = Unwrap<IDXGIOutput>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  if (!o || !desc_va) return kEInvalidArg;
  DXGI_OUTPUT_DESC nd{};
  HRESULT hr = o->GetDesc(&nd);
  if (FAILED(hr)) return uint32_t(hr);
  WinDxgiOutputDesc wd{};
  WcharToUtf16(nd.DeviceName, 32, wd.device_name);
  wd.desktop_left = nd.DesktopCoordinates.left;
  wd.desktop_top = nd.DesktopCoordinates.top;
  wd.desktop_right = nd.DesktopCoordinates.right;
  wd.desktop_bottom = nd.DesktopCoordinates.bottom;
  wd.attached_to_desktop = nd.AttachedToDesktop;
  wd.rotation = uint32_t(nd.Rotation);
  wd.monitor = 0x00050001u;
  std::memcpy(GPtr(desc_va), &wd, sizeof(wd));
  return kSOk;
}

HLE64(kDxgiDll, __dxgi_output_get_modes, kCdecl) {
  auto* o = Unwrap<IDXGIOutput>(Arg(c, 0));
  auto fmt = DXGI_FORMAT(uint32_t(Arg(c, 1)));
  uint32_t flags = uint32_t(Arg(c, 2));
  gaddr pnum = Arg(c, 3);
  gaddr pdesc = Arg(c, 4);
  if (!o || !pnum) return kEInvalidArg;
  UINT num = Rd32(pnum);
  HRESULT hr = o->GetDisplayModeList(
      fmt, flags, &num, pdesc ? reinterpret_cast<DXGI_MODE_DESC*>(GPtr(pdesc)) : nullptr);
  Wr32(pnum, num);
  return uint32_t(hr);
}

HLE64(kDxgiDll, __dxgi_output_find_closest, kCdecl) {
  auto* o = Unwrap<IDXGIOutput>(Arg(c, 0));
  gaddr pmatch = Arg(c, 1);
  gaddr pclosest = Arg(c, 2);
  auto* dev = Unwrap<IUnknown>(Arg(c, 3));
  if (!o || !pmatch || !pclosest) return kEInvalidArg;
  return uint32_t(o->FindClosestMatchingMode(
      reinterpret_cast<const DXGI_MODE_DESC*>(GPtr(pmatch)),
      reinterpret_cast<DXGI_MODE_DESC*>(GPtr(pclosest)), dev));
}

HLE64(kDxgiDll, __dxgi_output_wait_vblank, kCdecl) {
  auto* o = Unwrap<IDXGIOutput>(Arg(c, 0));
  return o ? uint32_t(o->WaitForVBlank()) : kEInvalidArg;
}

// ---- IDXGISwapChain ---------------------------------------------------------

HLE64(kDxgiDll, __dxgi_sc_get_device, kCdecl) {
  auto* sc = Unwrap<IDXGISwapChain>(Arg(c, 0));
  gaddr ppv = Arg(c, 2);
  if (!sc || !ppv) return kEInvalidArg;
  Wr64(ppv, 0);
  ID3D11Device* dev = nullptr;
  HRESULT hr = sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev));
  if (SUCCEEDED(hr) && dev) Wr64(ppv, WrapCom(dev, ComKind::D3dDevice));
  return uint32_t(hr);
}

HLE64(kDxgiDll, __dxgi_sc_present, kCdecl) {
  auto* sc = Unwrap<IDXGISwapChain>(Arg(c, 0));
  if (!sc) return kEInvalidArg;
  HRESULT hr = sc->Present(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)));
  uint64_t n = ++g_frame_count;
  if (n == 1 || (MaxFrames() && n <= MaxFrames())) {
    std::fprintf(stderr, "[dxgi] Present frame %llu (hr=0x%08X)\n",
                 (unsigned long long)n, uint32_t(hr));
  }
  if (MaxFrames() && n >= MaxFrames()) {
    std::fprintf(stderr, "[dxgi] Reached SPEL2_MAX_FRAMES=%llu; exiting cleanly\n",
                 (unsigned long long)MaxFrames());
    std::fflush(stderr);
    std::_Exit(0);
  }
  return uint32_t(hr);
}

HLE64(kDxgiDll, __dxgi_sc_get_buffer, kCdecl) {
  auto* sc = Unwrap<IDXGISwapChain>(Arg(c, 0));
  uint32_t idx = uint32_t(Arg(c, 1));
  gaddr riid_va = Arg(c, 2);
  gaddr ppv = Arg(c, 3);
  if (!sc || !riid_va || !ppv) return kEInvalidArg;
  Wr64(ppv, 0);
  WinGuid wg = ReadWinGuid(riid_va);
  if (WinGuidEq(wg, __uuidof(ID3D11Texture2D))) {
    ID3D11Texture2D* tex = nullptr;
    HRESULT hr = sc->GetBuffer(idx, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex));
    if (SUCCEEDED(hr) && tex) Wr64(ppv, WrapCom(tex, ComKind::D3dTexture2D));
    return uint32_t(hr);
  }
  WarnF("[dxgi] SwapChain::GetBuffer unknown IID\n");
  return kENoInterface;
}

HLE64(kDxgiDll, __dxgi_sc_set_fs, kCdecl) {
  auto* sc = Unwrap<IDXGISwapChain>(Arg(c, 0));
  if (!sc) return kEInvalidArg;
  return uint32_t(sc->SetFullscreenState(int32_t(Arg(c, 1)), Unwrap<IDXGIOutput>(Arg(c, 2))));
}

HLE64(kDxgiDll, __dxgi_sc_get_fs, kCdecl) {
  auto* sc = Unwrap<IDXGISwapChain>(Arg(c, 0));
  if (!sc) return kEInvalidArg;
  BOOL fs = FALSE;
  IDXGIOutput* target = nullptr;
  HRESULT hr = sc->GetFullscreenState(Arg(c, 1) ? &fs : nullptr, Arg(c, 2) ? &target : nullptr);
  if (Arg(c, 1)) Wr32(Arg(c, 1), uint32_t(fs));
  if (Arg(c, 2)) Wr64(Arg(c, 2), target ? WrapCom(target, ComKind::DxgiOutput) : 0);
  return uint32_t(hr);
}

HLE64(kDxgiDll, __dxgi_sc_get_desc, kCdecl) {
  auto* sc = Unwrap<IDXGISwapChain>(Arg(c, 0));
  gaddr va = Arg(c, 1);
  if (!sc || !va) return kEInvalidArg;
  DXGI_SWAP_CHAIN_DESC nd{};
  HRESULT hr = sc->GetDesc(&nd);
  if (SUCCEEDED(hr)) WriteSwapChainDesc(va, nd, 0);
  return uint32_t(hr);
}

HLE64(kDxgiDll, __dxgi_sc_resize_buffers, kCdecl) {
  auto* sc = Unwrap<IDXGISwapChain>(Arg(c, 0));
  if (!sc) return kEInvalidArg;
  return uint32_t(sc->ResizeBuffers(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)),
                                    uint32_t(Arg(c, 3)), DXGI_FORMAT(uint32_t(Arg(c, 4))),
                                    uint32_t(Arg(c, 5))));
}

HLE64(kDxgiDll, __dxgi_sc_resize_target, kCdecl) {
  auto* sc = Unwrap<IDXGISwapChain>(Arg(c, 0));
  gaddr va = Arg(c, 1);
  if (!sc || !va) return kEInvalidArg;
  return uint32_t(sc->ResizeTarget(reinterpret_cast<const DXGI_MODE_DESC*>(GPtr(va))));
}

HLE64(kDxgiDll, __dxgi_sc_get_output, kCdecl) {
  auto* sc = Unwrap<IDXGISwapChain>(Arg(c, 0));
  gaddr ppv = Arg(c, 1);
  if (!sc || !ppv) return kEInvalidArg;
  Wr64(ppv, 0);
  IDXGIOutput* out = nullptr;
  HRESULT hr = sc->GetContainingOutput(&out);
  if (SUCCEEDED(hr) && out) Wr64(ppv, WrapCom(out, ComKind::DxgiOutput));
  return uint32_t(hr);
}

// ---- ID3D11DeviceChild / Resource / View / State ----------------------------

HLE64(kD3d11Dll, __d3d_child_get_device, kCdecl) {
  auto* child = Unwrap<ID3D11DeviceChild>(Arg(c, 0));
  gaddr ppv = Arg(c, 1);
  if (!child || !ppv) return 0;
  ID3D11Device* dev = nullptr;
  child->GetDevice(&dev);
  Wr64(ppv, WrapCom(dev, ComKind::D3dDevice));
  return 0;
}

HLE64(kD3d11Dll, __d3d_res_get_type, kCdecl) {
  auto* res = Unwrap<ID3D11Resource>(Arg(c, 0));
  gaddr out = Arg(c, 1);
  if (!res || !out) return 0;
  D3D11_RESOURCE_DIMENSION dim{};
  res->GetType(&dim);
  Wr32(out, uint32_t(dim));
  return 0;
}

HLE64(kD3d11Dll, __d3d_res_set_evict, kCdecl) {
  auto* res = Unwrap<ID3D11Resource>(Arg(c, 0));
  if (res) res->SetEvictionPriority(uint32_t(Arg(c, 1)));
  return 0;
}

HLE64(kD3d11Dll, __d3d_res_get_evict, kCdecl) {
  auto* res = Unwrap<ID3D11Resource>(Arg(c, 0));
  return res ? res->GetEvictionPriority() : 0;
}

HLE64(kD3d11Dll, __d3d_buf_get_desc, kCdecl) {
  auto* b = Unwrap<ID3D11Buffer>(Arg(c, 0));
  gaddr va = Arg(c, 1);
  if (b && va) b->GetDesc(reinterpret_cast<D3D11_BUFFER_DESC*>(GPtr(va)));
  return 0;
}

HLE64(kD3d11Dll, __d3d_tex1d_get_desc, kCdecl) {
  auto* t = Unwrap<ID3D11Texture1D>(Arg(c, 0));
  gaddr va = Arg(c, 1);
  if (t && va) t->GetDesc(reinterpret_cast<D3D11_TEXTURE1D_DESC*>(GPtr(va)));
  return 0;
}

HLE64(kD3d11Dll, __d3d_tex2d_get_desc, kCdecl) {
  auto* t = Unwrap<ID3D11Texture2D>(Arg(c, 0));
  gaddr va = Arg(c, 1);
  if (t && va) t->GetDesc(reinterpret_cast<D3D11_TEXTURE2D_DESC*>(GPtr(va)));
  return 0;
}

HLE64(kD3d11Dll, __d3d_tex3d_get_desc, kCdecl) {
  auto* t = Unwrap<ID3D11Texture3D>(Arg(c, 0));
  gaddr va = Arg(c, 1);
  if (t && va) t->GetDesc(reinterpret_cast<D3D11_TEXTURE3D_DESC*>(GPtr(va)));
  return 0;
}

HLE64(kD3d11Dll, __d3d_view_get_resource, kCdecl) {
  auto* v = Unwrap<ID3D11View>(Arg(c, 0));
  gaddr ppv = Arg(c, 1);
  if (!v || !ppv) return 0;
  ID3D11Resource* res = nullptr;
  v->GetResource(&res);
  if (!res) {
    Wr64(ppv, 0);
    return 0;
  }
  D3D11_RESOURCE_DIMENSION dim{};
  res->GetType(&dim);
  ComKind k = ComKind::D3dBuffer;
  if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE1D) k = ComKind::D3dTexture1D;
  else if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) k = ComKind::D3dTexture2D;
  else if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE3D) k = ComKind::D3dTexture3D;
  Wr64(ppv, WrapCom(res, k));
  return 0;
}

HLE64(kD3d11Dll, __d3d_srv_get_desc, kCdecl) {
  auto* v = Unwrap<ID3D11ShaderResourceView>(Arg(c, 0));
  if (v && Arg(c, 1)) v->GetDesc(reinterpret_cast<D3D11_SHADER_RESOURCE_VIEW_DESC*>(GPtr(Arg(c, 1))));
  return 0;
}
HLE64(kD3d11Dll, __d3d_rtv_get_desc, kCdecl) {
  auto* v = Unwrap<ID3D11RenderTargetView>(Arg(c, 0));
  if (v && Arg(c, 1)) v->GetDesc(reinterpret_cast<D3D11_RENDER_TARGET_VIEW_DESC*>(GPtr(Arg(c, 1))));
  return 0;
}
HLE64(kD3d11Dll, __d3d_dsv_get_desc, kCdecl) {
  auto* v = Unwrap<ID3D11DepthStencilView>(Arg(c, 0));
  if (v && Arg(c, 1)) v->GetDesc(reinterpret_cast<D3D11_DEPTH_STENCIL_VIEW_DESC*>(GPtr(Arg(c, 1))));
  return 0;
}
HLE64(kD3d11Dll, __d3d_blend_get_desc, kCdecl) {
  auto* s = Unwrap<ID3D11BlendState>(Arg(c, 0));
  if (s && Arg(c, 1)) s->GetDesc(reinterpret_cast<D3D11_BLEND_DESC*>(GPtr(Arg(c, 1))));
  return 0;
}
HLE64(kD3d11Dll, __d3d_rast_get_desc, kCdecl) {
  auto* s = Unwrap<ID3D11RasterizerState>(Arg(c, 0));
  if (s && Arg(c, 1)) s->GetDesc(reinterpret_cast<D3D11_RASTERIZER_DESC*>(GPtr(Arg(c, 1))));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ds_get_desc, kCdecl) {
  auto* s = Unwrap<ID3D11DepthStencilState>(Arg(c, 0));
  if (s && Arg(c, 1)) s->GetDesc(reinterpret_cast<D3D11_DEPTH_STENCIL_DESC*>(GPtr(Arg(c, 1))));
  return 0;
}
HLE64(kD3d11Dll, __d3d_samp_get_desc, kCdecl) {
  auto* s = Unwrap<ID3D11SamplerState>(Arg(c, 0));
  if (s && Arg(c, 1)) s->GetDesc(reinterpret_cast<D3D11_SAMPLER_DESC*>(GPtr(Arg(c, 1))));
  return 0;
}
HLE64(kD3d11Dll, __d3d_query_get_size, kCdecl) {
  auto* q = Unwrap<ID3D11Query>(Arg(c, 0));
  return q ? q->GetDataSize() : 0;
}
HLE64(kD3d11Dll, __d3d_query_get_desc, kCdecl) {
  auto* q = Unwrap<ID3D11Query>(Arg(c, 0));
  if (q && Arg(c, 1)) q->GetDesc(reinterpret_cast<D3D11_QUERY_DESC*>(GPtr(Arg(c, 1))));
  return 0;
}

// ---- ID3D11Device -----------------------------------------------------------

inline D3D11_SUBRESOURCE_DATA ConvertSubresData(gaddr va) {
  WinD3d11SubresourceData ws{};
  std::memcpy(&ws, GPtr(va), sizeof(ws));
  D3D11_SUBRESOURCE_DATA out{};
  out.pSysMem = ws.sys_mem ? GPtr(ws.sys_mem) : nullptr;
  out.SysMemPitch = ws.sys_mem_pitch;
  out.SysMemSlicePitch = ws.sys_mem_slice_pitch;
  return out;
}

HLE64(kD3d11Dll, __d3d_dev_create_buffer, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  gaddr data_va = Arg(c, 2);
  gaddr ppv = Arg(c, 3);
  if (!dev || !desc_va) return kEInvalidArg;
  D3D11_SUBRESOURCE_DATA init{};
  const D3D11_SUBRESOURCE_DATA* pinit = nullptr;
  if (data_va) {
    init = ConvertSubresData(data_va);
    pinit = &init;
  }
  ID3D11Buffer* buf = nullptr;
  HRESULT hr = dev->CreateBuffer(reinterpret_cast<const D3D11_BUFFER_DESC*>(GPtr(desc_va)),
                                 pinit, ppv ? &buf : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && buf) ? WrapCom(buf, ComKind::D3dBuffer) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_tex1d, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  gaddr data_va = Arg(c, 2);
  gaddr ppv = Arg(c, 3);
  if (!dev || !desc_va) return kEInvalidArg;
  auto* desc = reinterpret_cast<const D3D11_TEXTURE1D_DESC*>(GPtr(desc_va));
  std::vector<D3D11_SUBRESOURCE_DATA> init;
  if (data_va) {
    uint32_t mips = desc->MipLevels ? desc->MipLevels : 1;
    uint32_t count = mips * (desc->ArraySize ? desc->ArraySize : 1);
    init.resize(count);
    for (uint32_t i = 0; i < count; ++i)
      init[i] = ConvertSubresData(data_va + uint64_t(i) * sizeof(WinD3d11SubresourceData));
  }
  ID3D11Texture1D* tex = nullptr;
  HRESULT hr = dev->CreateTexture1D(desc, data_va ? init.data() : nullptr, ppv ? &tex : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && tex) ? WrapCom(tex, ComKind::D3dTexture1D) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_tex2d, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  gaddr data_va = Arg(c, 2);
  gaddr ppv = Arg(c, 3);
  if (!dev || !desc_va) return kEInvalidArg;
  auto* desc = reinterpret_cast<const D3D11_TEXTURE2D_DESC*>(GPtr(desc_va));
  std::vector<D3D11_SUBRESOURCE_DATA> init;
  if (data_va) {
    uint32_t mips = desc->MipLevels;
    if (mips == 0) {
      uint32_t w = std::max(1u, desc->Width), h = std::max(1u, desc->Height);
      mips = 1;
      while (w > 1 || h > 1) { w = std::max(1u, w >> 1); h = std::max(1u, h >> 1); ++mips; }
    }
    uint32_t count = mips * (desc->ArraySize ? desc->ArraySize : 1);
    init.resize(count);
    for (uint32_t i = 0; i < count; ++i)
      init[i] = ConvertSubresData(data_va + uint64_t(i) * sizeof(WinD3d11SubresourceData));
  }
  ID3D11Texture2D* tex = nullptr;
  HRESULT hr = dev->CreateTexture2D(desc, data_va ? init.data() : nullptr, ppv ? &tex : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && tex) ? WrapCom(tex, ComKind::D3dTexture2D) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_tex3d, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  gaddr data_va = Arg(c, 2);
  gaddr ppv = Arg(c, 3);
  if (!dev || !desc_va) return kEInvalidArg;
  auto* desc = reinterpret_cast<const D3D11_TEXTURE3D_DESC*>(GPtr(desc_va));
  std::vector<D3D11_SUBRESOURCE_DATA> init;
  if (data_va) {
    uint32_t mips = desc->MipLevels ? desc->MipLevels : 1;
    init.resize(mips);
    for (uint32_t i = 0; i < mips; ++i)
      init[i] = ConvertSubresData(data_va + uint64_t(i) * sizeof(WinD3d11SubresourceData));
  }
  ID3D11Texture3D* tex = nullptr;
  HRESULT hr = dev->CreateTexture3D(desc, data_va ? init.data() : nullptr, ppv ? &tex : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && tex) ? WrapCom(tex, ComKind::D3dTexture3D) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_srv, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  auto* res = Unwrap<ID3D11Resource>(Arg(c, 1));
  gaddr desc_va = Arg(c, 2);
  gaddr ppv = Arg(c, 3);
  if (!dev || !res) return kEInvalidArg;
  ID3D11ShaderResourceView* v = nullptr;
  HRESULT hr = dev->CreateShaderResourceView(
      res, desc_va ? reinterpret_cast<const D3D11_SHADER_RESOURCE_VIEW_DESC*>(GPtr(desc_va)) : nullptr,
      ppv ? &v : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && v) ? WrapCom(v, ComKind::D3dSrv) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_rtv, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  auto* res = Unwrap<ID3D11Resource>(Arg(c, 1));
  gaddr desc_va = Arg(c, 2);
  gaddr ppv = Arg(c, 3);
  if (!dev || !res) return kEInvalidArg;
  ID3D11RenderTargetView* v = nullptr;
  HRESULT hr = dev->CreateRenderTargetView(
      res, desc_va ? reinterpret_cast<const D3D11_RENDER_TARGET_VIEW_DESC*>(GPtr(desc_va)) : nullptr,
      ppv ? &v : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && v) ? WrapCom(v, ComKind::D3dRtv) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_dsv, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  auto* res = Unwrap<ID3D11Resource>(Arg(c, 1));
  gaddr desc_va = Arg(c, 2);
  gaddr ppv = Arg(c, 3);
  if (!dev || !res) return kEInvalidArg;
  ID3D11DepthStencilView* v = nullptr;
  HRESULT hr = dev->CreateDepthStencilView(
      res, desc_va ? reinterpret_cast<const D3D11_DEPTH_STENCIL_VIEW_DESC*>(GPtr(desc_va)) : nullptr,
      ppv ? &v : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && v) ? WrapCom(v, ComKind::D3dDsv) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_input_layout, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr elems_va = Arg(c, 1);
  uint32_t num = uint32_t(Arg(c, 2));
  gaddr bc_va = Arg(c, 3);
  size_t bc_len = size_t(Arg(c, 4));
  gaddr ppv = Arg(c, 5);
  if (!dev || !elems_va || !bc_va) return kEInvalidArg;
  std::vector<D3D11_INPUT_ELEMENT_DESC> elems(num);
  for (uint32_t i = 0; i < num; ++i) {
    WinD3d11InputElementDesc we{};
    std::memcpy(&we, GPtr(elems_va + uint64_t(i) * sizeof(we)), sizeof(we));
    elems[i].SemanticName = we.semantic_name ? reinterpret_cast<const char*>(GPtr(we.semantic_name)) : nullptr;
    elems[i].SemanticIndex = we.semantic_index;
    elems[i].Format = DXGI_FORMAT(we.format);
    elems[i].InputSlot = we.input_slot;
    elems[i].AlignedByteOffset = we.aligned_byte_offset;
    elems[i].InputSlotClass = D3D11_INPUT_CLASSIFICATION(we.input_slot_class);
    elems[i].InstanceDataStepRate = we.instance_data_step_rate;
  }
  ID3D11InputLayout* il = nullptr;
  HRESULT hr = dev->CreateInputLayout(elems.data(), num, GPtr(bc_va), bc_len, ppv ? &il : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && il) ? WrapCom(il, ComKind::D3dInputLayout) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_vs, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr bc_va = Arg(c, 1);
  size_t bc_len = size_t(Arg(c, 2));
  gaddr ppv = Arg(c, 4);
  if (!dev || !bc_va) return kEInvalidArg;
  ID3D11VertexShader* s = nullptr;
  HRESULT hr = dev->CreateVertexShader(GPtr(bc_va), bc_len, nullptr, ppv ? &s : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && s) ? WrapCom(s, ComKind::D3dVertexShader) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_gs, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr bc_va = Arg(c, 1);
  size_t bc_len = size_t(Arg(c, 2));
  gaddr ppv = Arg(c, 4);
  if (!dev || !bc_va) return kEInvalidArg;
  ID3D11GeometryShader* s = nullptr;
  HRESULT hr = dev->CreateGeometryShader(GPtr(bc_va), bc_len, nullptr, ppv ? &s : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && s) ? WrapCom(s, ComKind::D3dGeometryShader) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_ps, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr bc_va = Arg(c, 1);
  size_t bc_len = size_t(Arg(c, 2));
  gaddr ppv = Arg(c, 4);
  if (!dev || !bc_va) return kEInvalidArg;
  ID3D11PixelShader* s = nullptr;
  HRESULT hr = dev->CreatePixelShader(GPtr(bc_va), bc_len, nullptr, ppv ? &s : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && s) ? WrapCom(s, ComKind::D3dPixelShader) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_blend, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  gaddr ppv = Arg(c, 2);
  if (!dev || !desc_va) return kEInvalidArg;
  ID3D11BlendState* s = nullptr;
  HRESULT hr = dev->CreateBlendState(reinterpret_cast<const D3D11_BLEND_DESC*>(GPtr(desc_va)),
                                     ppv ? &s : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && s) ? WrapCom(s, ComKind::D3dBlendState) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_ds, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  gaddr ppv = Arg(c, 2);
  if (!dev || !desc_va) return kEInvalidArg;
  ID3D11DepthStencilState* s = nullptr;
  HRESULT hr = dev->CreateDepthStencilState(
      reinterpret_cast<const D3D11_DEPTH_STENCIL_DESC*>(GPtr(desc_va)), ppv ? &s : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && s) ? WrapCom(s, ComKind::D3dDepthStencilState) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_rast, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  gaddr ppv = Arg(c, 2);
  if (!dev || !desc_va) return kEInvalidArg;
  ID3D11RasterizerState* s = nullptr;
  HRESULT hr = dev->CreateRasterizerState(
      reinterpret_cast<const D3D11_RASTERIZER_DESC*>(GPtr(desc_va)), ppv ? &s : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && s) ? WrapCom(s, ComKind::D3dRasterizerState) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_sampler, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  gaddr ppv = Arg(c, 2);
  if (!dev || !desc_va) return kEInvalidArg;
  ID3D11SamplerState* s = nullptr;
  HRESULT hr = dev->CreateSamplerState(
      reinterpret_cast<const D3D11_SAMPLER_DESC*>(GPtr(desc_va)), ppv ? &s : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && s) ? WrapCom(s, ComKind::D3dSamplerState) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_query, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  gaddr ppv = Arg(c, 2);
  if (!dev || !desc_va) return kEInvalidArg;
  ID3D11Query* q = nullptr;
  HRESULT hr = dev->CreateQuery(reinterpret_cast<const D3D11_QUERY_DESC*>(GPtr(desc_va)),
                                ppv ? &q : nullptr);
  if (ppv) Wr64(ppv, (SUCCEEDED(hr) && q) ? WrapCom(q, ComKind::D3dQuery) : 0);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_check_fmt_support, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr out = Arg(c, 2);
  if (!dev || !out) return kEInvalidArg;
  UINT sup = 0;
  HRESULT hr = dev->CheckFormatSupport(DXGI_FORMAT(uint32_t(Arg(c, 1))), &sup);
  Wr32(out, sup);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_check_msaa, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr out = Arg(c, 3);
  if (!dev || !out) return kEInvalidArg;
  UINT q = 0;
  HRESULT hr = dev->CheckMultisampleQualityLevels(DXGI_FORMAT(uint32_t(Arg(c, 1))),
                                                  uint32_t(Arg(c, 2)), &q);
  Wr32(out, q);
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_check_feature, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr data_va = Arg(c, 2);
  if (!dev || !data_va) return kEInvalidArg;
  return uint32_t(dev->CheckFeatureSupport(D3D11_FEATURE(uint32_t(Arg(c, 1))),
                                           GPtr(data_va), uint32_t(Arg(c, 3))));
}

HLE64(kD3d11Dll, __d3d_dev_get_feature_level, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  return dev ? uint32_t(dev->GetFeatureLevel()) : 0;
}

HLE64(kD3d11Dll, __d3d_dev_get_flags, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  return dev ? dev->GetCreationFlags() : 0;
}

HLE64(kD3d11Dll, __d3d_dev_get_removed_reason, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  return dev ? uint32_t(dev->GetDeviceRemovedReason()) : kSOk;
}

HLE64(kD3d11Dll, __d3d_dev_get_imm_ctx, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr ppv = Arg(c, 1);
  if (!dev || !ppv) return 0;
  ID3D11DeviceContext* ctx = nullptr;
  dev->GetImmediateContext(&ctx);
  Wr64(ppv, WrapCom(ctx, ComKind::D3dContext));
  return 0;
}

// ---- ID3D11DeviceContext ----------------------------------------------------

template <typename T>
void UnwrapArray(gaddr guest_arr, uint32_t count, std::vector<T*>& out) {
  out.assign(count, nullptr);
  if (!guest_arr) return;
  for (uint32_t i = 0; i < count; ++i) {
    gaddr p = Rd64(guest_arr + uint64_t(i) * 8);
    if (p) out[i] = Unwrap<T>(p);
  }
}

size_t ShadowSizeFor(ID3D11Resource* res, uint32_t subresource,
                     const D3D11_MAPPED_SUBRESOURCE& m) {
  D3D11_RESOURCE_DIMENSION dim{};
  res->GetType(&dim);
  if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) {
    D3D11_BUFFER_DESC d{};
    static_cast<ID3D11Buffer*>(res)->GetDesc(&d);
    return d.ByteWidth;
  }
  if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE1D) {
    return m.RowPitch ? m.RowPitch : 64;
  }
  if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
    D3D11_TEXTURE2D_DESC d{};
    static_cast<ID3D11Texture2D*>(res)->GetDesc(&d);
    uint32_t mip = d.MipLevels ? (subresource % d.MipLevels) : 0;
    uint32_t h = std::max(1u, d.Height >> mip);
    return size_t(m.RowPitch) * h;
  }
  if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE3D) {
    D3D11_TEXTURE3D_DESC d{};
    static_cast<ID3D11Texture3D*>(res)->GetDesc(&d);
    uint32_t mip = d.MipLevels ? (subresource % d.MipLevels) : 0;
    uint32_t depth = std::max(1u, d.Depth >> mip);
    return size_t(m.DepthPitch) * depth;
  }
  return 0;
}

HLE64(kD3d11Dll, __d3d_ctx_vs_set_cb, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  std::vector<ID3D11Buffer*> arr;
  UnwrapArray(Arg(c, 3), uint32_t(Arg(c, 2)), arr);
  ctx->VSSetConstantBuffers(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)),
                            Arg(c, 3) ? arr.data() : nullptr);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ps_set_srv, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  std::vector<ID3D11ShaderResourceView*> arr;
  UnwrapArray(Arg(c, 3), uint32_t(Arg(c, 2)), arr);
  ctx->PSSetShaderResources(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)),
                            Arg(c, 3) ? arr.data() : nullptr);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ps_set_shader, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->PSSetShader(Unwrap<ID3D11PixelShader>(Arg(c, 1)), nullptr, 0);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ps_set_samp, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  std::vector<ID3D11SamplerState*> arr;
  UnwrapArray(Arg(c, 3), uint32_t(Arg(c, 2)), arr);
  ctx->PSSetSamplers(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)),
                     Arg(c, 3) ? arr.data() : nullptr);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_vs_set_shader, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->VSSetShader(Unwrap<ID3D11VertexShader>(Arg(c, 1)), nullptr, 0);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_draw_indexed, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->DrawIndexed(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)), int32_t(Arg(c, 3)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_draw, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->Draw(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)));
  return 0;
}

HLE64(kD3d11Dll, __d3d_ctx_map, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  gaddr res_guest = Arg(c, 1);
  uint32_t sub = uint32_t(Arg(c, 2));
  auto map_type = D3D11_MAP(uint32_t(Arg(c, 3)));
  uint32_t map_flags = uint32_t(Arg(c, 4));
  gaddr out_va = Arg(c, 5);
  if (!ctx || !res_guest || !out_va) return kEInvalidArg;
  ComEntry* e = LookupEntry(res_guest);
  if (!e || !e->native) return kEInvalidArg;
  auto* res = static_cast<ID3D11Resource*>(e->native);

  D3D11_MAPPED_SUBRESOURCE m{};
  HRESULT hr = ctx->Map(res, sub, map_type, map_flags, &m);
  if (FAILED(hr)) return uint32_t(hr);

  size_t sz = ShadowSizeFor(res, sub, m);
  std::lock_guard<std::recursive_mutex> l(g_mu);
  MappedShadow& sh = e->shadows[sub];
  if (!sh.guest_buf || sh.size < sz) {
    if (sh.guest_buf) HeapFreeProcess(sh.guest_buf);
    sh.guest_buf = HeapAllocProcess(sz ? sz : 16, false);
    sh.size = sz ? sz : 16;
  }
  sh.map_type = map_type;
  sh.host_ptr = m.pData;
  sh.row_pitch = m.RowPitch;
  sh.depth_pitch = m.DepthPitch;
  sh.active = true;

  if (m.pData && sz &&
      (map_type == D3D11_MAP_READ || map_type == D3D11_MAP_READ_WRITE)) {
    std::memcpy(GPtr(sh.guest_buf), m.pData, sz);
  }
  WinD3d11MappedSubresource wm{sh.guest_buf, m.RowPitch, m.DepthPitch};
  std::memcpy(GPtr(out_va), &wm, sizeof(wm));
  return kSOk;
}

HLE64(kD3d11Dll, __d3d_ctx_unmap, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  gaddr res_guest = Arg(c, 1);
  uint32_t sub = uint32_t(Arg(c, 2));
  if (!ctx || !res_guest) return 0;
  std::lock_guard<std::recursive_mutex> l(g_mu);
  auto it = g_by_guest.find(res_guest);
  if (it == g_by_guest.end()) return 0;
  auto* res = static_cast<ID3D11Resource*>(it->second.native);
  auto sit = it->second.shadows.find(sub);
  if (sit != it->second.shadows.end() && sit->second.active) {
    MappedShadow& sh = sit->second;
    if (sh.host_ptr && sh.size && sh.map_type != D3D11_MAP_READ) {
      std::memcpy(sh.host_ptr, GPtr(sh.guest_buf), sh.size);
    }
    sh.active = false;
    sh.host_ptr = nullptr;
  }
  ctx->Unmap(res, sub);
  return 0;
}

HLE64(kD3d11Dll, __d3d_ctx_ps_set_cb, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  std::vector<ID3D11Buffer*> arr;
  UnwrapArray(Arg(c, 3), uint32_t(Arg(c, 2)), arr);
  ctx->PSSetConstantBuffers(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)),
                            Arg(c, 3) ? arr.data() : nullptr);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ia_set_il, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->IASetInputLayout(Unwrap<ID3D11InputLayout>(Arg(c, 1)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ia_set_vb, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  uint32_t num = uint32_t(Arg(c, 2));
  std::vector<ID3D11Buffer*> arr;
  UnwrapArray(Arg(c, 3), num, arr);
  ctx->IASetVertexBuffers(uint32_t(Arg(c, 1)), num, Arg(c, 3) ? arr.data() : nullptr,
                          Arg(c, 4) ? reinterpret_cast<const UINT*>(GPtr(Arg(c, 4))) : nullptr,
                          Arg(c, 5) ? reinterpret_cast<const UINT*>(GPtr(Arg(c, 5))) : nullptr);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ia_set_ib, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->IASetIndexBuffer(Unwrap<ID3D11Buffer>(Arg(c, 1)),
                                 DXGI_FORMAT(uint32_t(Arg(c, 2))), uint32_t(Arg(c, 3)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_draw_indexed_inst, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->DrawIndexedInstanced(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)),
                                     uint32_t(Arg(c, 3)), int32_t(Arg(c, 4)),
                                     uint32_t(Arg(c, 5)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_draw_inst, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->DrawInstanced(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)),
                              uint32_t(Arg(c, 3)), uint32_t(Arg(c, 4)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_gs_set_cb, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  std::vector<ID3D11Buffer*> arr;
  UnwrapArray(Arg(c, 3), uint32_t(Arg(c, 2)), arr);
  ctx->GSSetConstantBuffers(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)),
                            Arg(c, 3) ? arr.data() : nullptr);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_gs_set_shader, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->GSSetShader(Unwrap<ID3D11GeometryShader>(Arg(c, 1)), nullptr, 0);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ia_set_topo, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY(uint32_t(Arg(c, 1))));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_vs_set_srv, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  std::vector<ID3D11ShaderResourceView*> arr;
  UnwrapArray(Arg(c, 3), uint32_t(Arg(c, 2)), arr);
  ctx->VSSetShaderResources(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)),
                            Arg(c, 3) ? arr.data() : nullptr);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_vs_set_samp, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  std::vector<ID3D11SamplerState*> arr;
  UnwrapArray(Arg(c, 3), uint32_t(Arg(c, 2)), arr);
  ctx->VSSetSamplers(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)),
                     Arg(c, 3) ? arr.data() : nullptr);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_begin, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->Begin(Unwrap<ID3D11Asynchronous>(Arg(c, 1)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_end, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->End(Unwrap<ID3D11Asynchronous>(Arg(c, 1)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_get_data, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return kEInvalidArg;
  return uint32_t(ctx->GetData(Unwrap<ID3D11Asynchronous>(Arg(c, 1)),
                               Arg(c, 2) ? GPtr(Arg(c, 2)) : nullptr,
                               uint32_t(Arg(c, 3)), uint32_t(Arg(c, 4))));
}
HLE64(kD3d11Dll, __d3d_ctx_om_set_rt, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  std::vector<ID3D11RenderTargetView*> rtvs;
  UnwrapArray(Arg(c, 2), uint32_t(Arg(c, 1)), rtvs);
  ctx->OMSetRenderTargets(uint32_t(Arg(c, 1)), Arg(c, 2) ? rtvs.data() : nullptr,
                          Unwrap<ID3D11DepthStencilView>(Arg(c, 3)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_om_set_blend, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  ctx->OMSetBlendState(Unwrap<ID3D11BlendState>(Arg(c, 1)),
                       Arg(c, 2) ? reinterpret_cast<const FLOAT*>(GPtr(Arg(c, 2))) : nullptr,
                       uint32_t(Arg(c, 3)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_om_set_ds, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->OMSetDepthStencilState(Unwrap<ID3D11DepthStencilState>(Arg(c, 1)),
                                       uint32_t(Arg(c, 2)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_draw_auto, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->DrawAuto();
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_rs_set_state, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->RSSetState(Unwrap<ID3D11RasterizerState>(Arg(c, 1)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_rs_set_vp, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->RSSetViewports(uint32_t(Arg(c, 1)),
                               Arg(c, 2) ? reinterpret_cast<const D3D11_VIEWPORT*>(GPtr(Arg(c, 2))) : nullptr);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_rs_set_scissor, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->RSSetScissorRects(uint32_t(Arg(c, 1)),
                                  Arg(c, 2) ? reinterpret_cast<const D3D11_RECT*>(GPtr(Arg(c, 2))) : nullptr);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_copy_subres, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->CopySubresourceRegion(
      Unwrap<ID3D11Resource>(Arg(c, 1)), uint32_t(Arg(c, 2)), uint32_t(Arg(c, 3)),
      uint32_t(Arg(c, 4)), uint32_t(Arg(c, 5)), Unwrap<ID3D11Resource>(Arg(c, 6)),
      uint32_t(Arg(c, 7)),
      Arg(c, 8) ? reinterpret_cast<const D3D11_BOX*>(GPtr(Arg(c, 8))) : nullptr);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_copy_res, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->CopyResource(Unwrap<ID3D11Resource>(Arg(c, 1)),
                             Unwrap<ID3D11Resource>(Arg(c, 2)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_update_subres, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx && Arg(c, 4))
    ctx->UpdateSubresource(
        Unwrap<ID3D11Resource>(Arg(c, 1)), uint32_t(Arg(c, 2)),
        Arg(c, 3) ? reinterpret_cast<const D3D11_BOX*>(GPtr(Arg(c, 3))) : nullptr,
        GPtr(Arg(c, 4)), uint32_t(Arg(c, 5)), uint32_t(Arg(c, 6)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_clear_rtv, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx && Arg(c, 2))
    ctx->ClearRenderTargetView(Unwrap<ID3D11RenderTargetView>(Arg(c, 1)),
                               reinterpret_cast<const FLOAT*>(GPtr(Arg(c, 2))));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_clear_dsv, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx)
    ctx->ClearDepthStencilView(Unwrap<ID3D11DepthStencilView>(Arg(c, 1)),
                               uint32_t(Arg(c, 2)), ArgF(c, 3), uint8_t(Arg(c, 4)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_gen_mips, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->GenerateMips(Unwrap<ID3D11ShaderResourceView>(Arg(c, 1)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_resolve, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx)
    ctx->ResolveSubresource(Unwrap<ID3D11Resource>(Arg(c, 1)), uint32_t(Arg(c, 2)),
                            Unwrap<ID3D11Resource>(Arg(c, 3)), uint32_t(Arg(c, 4)),
                            DXGI_FORMAT(uint32_t(Arg(c, 5))));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_clear_state, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->ClearState();
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_flush, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->Flush();
  return 0;
}

// ---- Vtable Factory ---------------------------------------------------------

gaddr MakeVtbl(const char* dll, const char* name, uint32_t count) {
  gaddr t = HeapAllocProcess(uint64_t(count) * 8, true);
  for (uint32_t i = 0; i < count; ++i) {
    Wr64(t + uint64_t(i) * 8, ThunkFor(dll, std::string(name) + "::slot" + std::to_string(i)));
  }
  Wr64(t + 0 * 8, ThunkFor(kD3d11Dll, "__com_qi"));
  Wr64(t + 1 * 8, ThunkFor(kD3d11Dll, "__com_addref"));
  Wr64(t + 2 * 8, ThunkFor(kD3d11Dll, "__com_release"));
  return t;
}

gaddr VtblFor(ComKind kind) {
  static gaddr vtbls[32] = {};
  const size_t idx = size_t(kind);
  if (vtbls[idx]) return vtbls[idx];

  gaddr t = 0;
  switch (kind) {
    case ComKind::DxgiFactory:
      t = MakeVtbl(kDxgiDll, "IDXGIFactory", 12);
      Wr64(t + 6 * 8, ThunkFor(kDxgiDll, "__dxgi_obj_get_parent"));
      Wr64(t + 7 * 8, ThunkFor(kDxgiDll, "__dxgi_factory_enum_adapters"));
      Wr64(t + 8 * 8, ThunkFor(kDxgiDll, "__dxgi_factory_make_window_assoc"));
      Wr64(t + 9 * 8, ThunkFor(kDxgiDll, "__dxgi_factory_get_window_assoc"));
      Wr64(t + 10 * 8, ThunkFor(kDxgiDll, "__dxgi_factory_create_swapchain"));
      break;
    case ComKind::DxgiAdapter:
      t = MakeVtbl(kDxgiDll, "IDXGIAdapter", 10);
      Wr64(t + 6 * 8, ThunkFor(kDxgiDll, "__dxgi_obj_get_parent"));
      Wr64(t + 7 * 8, ThunkFor(kDxgiDll, "__dxgi_adapter_enum_outputs"));
      Wr64(t + 8 * 8, ThunkFor(kDxgiDll, "__dxgi_adapter_get_desc"));
      Wr64(t + 9 * 8, ThunkFor(kDxgiDll, "__dxgi_adapter_check_iface"));
      break;
    case ComKind::DxgiOutput:
      t = MakeVtbl(kDxgiDll, "IDXGIOutput", 19);
      Wr64(t + 6 * 8, ThunkFor(kDxgiDll, "__dxgi_obj_get_parent"));
      Wr64(t + 7 * 8, ThunkFor(kDxgiDll, "__dxgi_output_get_desc"));
      Wr64(t + 8 * 8, ThunkFor(kDxgiDll, "__dxgi_output_get_modes"));
      Wr64(t + 9 * 8, ThunkFor(kDxgiDll, "__dxgi_output_find_closest"));
      Wr64(t + 10 * 8, ThunkFor(kDxgiDll, "__dxgi_output_wait_vblank"));
      break;
    case ComKind::DxgiSwapChain:
      t = MakeVtbl(kDxgiDll, "IDXGISwapChain", 18);
      Wr64(t + 6 * 8, ThunkFor(kDxgiDll, "__dxgi_obj_get_parent"));
      Wr64(t + 7 * 8, ThunkFor(kDxgiDll, "__dxgi_sc_get_device"));
      Wr64(t + 8 * 8, ThunkFor(kDxgiDll, "__dxgi_sc_present"));
      Wr64(t + 9 * 8, ThunkFor(kDxgiDll, "__dxgi_sc_get_buffer"));
      Wr64(t + 10 * 8, ThunkFor(kDxgiDll, "__dxgi_sc_set_fs"));
      Wr64(t + 11 * 8, ThunkFor(kDxgiDll, "__dxgi_sc_get_fs"));
      Wr64(t + 12 * 8, ThunkFor(kDxgiDll, "__dxgi_sc_get_desc"));
      Wr64(t + 13 * 8, ThunkFor(kDxgiDll, "__dxgi_sc_resize_buffers"));
      Wr64(t + 14 * 8, ThunkFor(kDxgiDll, "__dxgi_sc_resize_target"));
      Wr64(t + 15 * 8, ThunkFor(kDxgiDll, "__dxgi_sc_get_output"));
      break;
    case ComKind::DxgiDevice:
      t = MakeVtbl(kDxgiDll, "IDXGIDevice", 12);
      Wr64(t + 6 * 8, ThunkFor(kDxgiDll, "__dxgi_obj_get_parent"));
      break;
    case ComKind::D3dDevice:
      t = MakeVtbl(kD3d11Dll, "ID3D11Device", 43);
      Wr64(t + 3 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_buffer"));
      Wr64(t + 4 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_tex1d"));
      Wr64(t + 5 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_tex2d"));
      Wr64(t + 6 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_tex3d"));
      Wr64(t + 7 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_srv"));
      Wr64(t + 9 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_rtv"));
      Wr64(t + 10 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_dsv"));
      Wr64(t + 11 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_input_layout"));
      Wr64(t + 12 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_vs"));
      Wr64(t + 13 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_gs"));
      Wr64(t + 15 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_ps"));
      Wr64(t + 20 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_blend"));
      Wr64(t + 21 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_ds"));
      Wr64(t + 22 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_rast"));
      Wr64(t + 23 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_sampler"));
      Wr64(t + 24 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_create_query"));
      Wr64(t + 29 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_check_fmt_support"));
      Wr64(t + 30 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_check_msaa"));
      Wr64(t + 33 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_check_feature"));
      Wr64(t + 37 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_get_feature_level"));
      Wr64(t + 38 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_get_flags"));
      Wr64(t + 39 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_get_removed_reason"));
      Wr64(t + 40 * 8, ThunkFor(kD3d11Dll, "__d3d_dev_get_imm_ctx"));
      break;
    case ComKind::D3dContext:
      t = MakeVtbl(kD3d11Dll, "ID3D11DeviceContext", 115);
      Wr64(t + 3 * 8, ThunkFor(kD3d11Dll, "__d3d_child_get_device"));
      Wr64(t + 7 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_vs_set_cb"));
      Wr64(t + 8 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_ps_set_srv"));
      Wr64(t + 9 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_ps_set_shader"));
      Wr64(t + 10 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_ps_set_samp"));
      Wr64(t + 11 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_vs_set_shader"));
      Wr64(t + 12 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_draw_indexed"));
      Wr64(t + 13 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_draw"));
      Wr64(t + 14 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_map"));
      Wr64(t + 15 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_unmap"));
      Wr64(t + 16 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_ps_set_cb"));
      Wr64(t + 17 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_ia_set_il"));
      Wr64(t + 18 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_ia_set_vb"));
      Wr64(t + 19 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_ia_set_ib"));
      Wr64(t + 20 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_draw_indexed_inst"));
      Wr64(t + 21 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_draw_inst"));
      Wr64(t + 22 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_gs_set_cb"));
      Wr64(t + 23 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_gs_set_shader"));
      Wr64(t + 24 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_ia_set_topo"));
      Wr64(t + 25 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_vs_set_srv"));
      Wr64(t + 26 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_vs_set_samp"));
      Wr64(t + 27 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_begin"));
      Wr64(t + 28 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_end"));
      Wr64(t + 29 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_get_data"));
      Wr64(t + 33 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_om_set_rt"));
      Wr64(t + 35 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_om_set_blend"));
      Wr64(t + 36 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_om_set_ds"));
      Wr64(t + 38 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_draw_auto"));
      Wr64(t + 43 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_rs_set_state"));
      Wr64(t + 44 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_rs_set_vp"));
      Wr64(t + 45 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_rs_set_scissor"));
      Wr64(t + 46 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_copy_subres"));
      Wr64(t + 47 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_copy_res"));
      Wr64(t + 48 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_update_subres"));
      Wr64(t + 50 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_clear_rtv"));
      Wr64(t + 53 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_clear_dsv"));
      Wr64(t + 54 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_gen_mips"));
      Wr64(t + 57 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_resolve"));
      Wr64(t + 110 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_clear_state"));
      Wr64(t + 111 * 8, ThunkFor(kD3d11Dll, "__d3d_ctx_flush"));
      break;
    case ComKind::D3dBuffer:
    case ComKind::D3dTexture1D:
    case ComKind::D3dTexture2D:
    case ComKind::D3dTexture3D: {
      t = MakeVtbl(kD3d11Dll, "ID3D11Resource", 11);
      Wr64(t + 3 * 8, ThunkFor(kD3d11Dll, "__d3d_child_get_device"));
      Wr64(t + 7 * 8, ThunkFor(kD3d11Dll, "__d3d_res_get_type"));
      Wr64(t + 8 * 8, ThunkFor(kD3d11Dll, "__d3d_res_set_evict"));
      Wr64(t + 9 * 8, ThunkFor(kD3d11Dll, "__d3d_res_get_evict"));
      const char* gd = kind == ComKind::D3dBuffer      ? "__d3d_buf_get_desc"
                       : kind == ComKind::D3dTexture1D ? "__d3d_tex1d_get_desc"
                       : kind == ComKind::D3dTexture2D ? "__d3d_tex2d_get_desc"
                                                       : "__d3d_tex3d_get_desc";
      Wr64(t + 10 * 8, ThunkFor(kD3d11Dll, gd));
      break;
    }
    case ComKind::D3dSrv:
    case ComKind::D3dRtv:
    case ComKind::D3dDsv: {
      t = MakeVtbl(kD3d11Dll, "ID3D11View", 9);
      Wr64(t + 3 * 8, ThunkFor(kD3d11Dll, "__d3d_child_get_device"));
      Wr64(t + 7 * 8, ThunkFor(kD3d11Dll, "__d3d_view_get_resource"));
      const char* gd = kind == ComKind::D3dSrv   ? "__d3d_srv_get_desc"
                       : kind == ComKind::D3dRtv ? "__d3d_rtv_get_desc"
                                                 : "__d3d_dsv_get_desc";
      Wr64(t + 8 * 8, ThunkFor(kD3d11Dll, gd));
      break;
    }
    case ComKind::D3dInputLayout:
    case ComKind::D3dVertexShader:
    case ComKind::D3dPixelShader:
    case ComKind::D3dGeometryShader:
      t = MakeVtbl(kD3d11Dll, "ID3D11DeviceChild", 7);
      Wr64(t + 3 * 8, ThunkFor(kD3d11Dll, "__d3d_child_get_device"));
      break;
    case ComKind::D3dBlendState:
    case ComKind::D3dRasterizerState:
    case ComKind::D3dDepthStencilState:
    case ComKind::D3dSamplerState: {
      t = MakeVtbl(kD3d11Dll, "ID3D11State", 8);
      Wr64(t + 3 * 8, ThunkFor(kD3d11Dll, "__d3d_child_get_device"));
      const char* gd = kind == ComKind::D3dBlendState        ? "__d3d_blend_get_desc"
                       : kind == ComKind::D3dRasterizerState ? "__d3d_rast_get_desc"
                       : kind == ComKind::D3dDepthStencilState ? "__d3d_ds_get_desc"
                                                               : "__d3d_samp_get_desc";
      Wr64(t + 7 * 8, ThunkFor(kD3d11Dll, gd));
      break;
    }
    case ComKind::D3dQuery:
      t = MakeVtbl(kD3d11Dll, "ID3D11Query", 9);
      Wr64(t + 3 * 8, ThunkFor(kD3d11Dll, "__d3d_child_get_device"));
      Wr64(t + 7 * 8, ThunkFor(kD3d11Dll, "__d3d_query_get_size"));
      Wr64(t + 8 * 8, ThunkFor(kD3d11Dll, "__d3d_query_get_desc"));
      break;
    case ComKind::D3dBlob:
      t = MakeVtbl(kD3d11Dll, "ID3D10Blob", 5);
      Wr64(t + 3 * 8, ThunkFor(kD3d11Dll, "__blob_get_ptr"));
      Wr64(t + 4 * 8, ThunkFor(kD3d11Dll, "__blob_get_size"));
      break;
    default:
      t = MakeVtbl(kD3d11Dll, "IUnknown", 3);
      break;
  }
  vtbls[idx] = t;
  return t;
}

// ---- DLL Exports ------------------------------------------------------------

HLE64(kDxgiDll, CreateDXGIFactory, 2) {
  EnsureWsiEnv();
  const gaddr riid_va = Arg(c, 0);
  const gaddr ppv = Arg(c, 1);
  if (!riid_va || !ppv) return kEInvalidArg;
  Wr64(ppv, 0);
  IDXGIFactory* factory = nullptr;
  HRESULT hr = ::CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void**>(&factory));
  if (SUCCEEDED(hr) && factory) Wr64(ppv, WrapCom(factory, ComKind::DxgiFactory));
  std::fprintf(stderr, "[dxgi] CreateDXGIFactory -> hr=0x%08X\n", uint32_t(hr));
  return uint32_t(hr);
}

HLE64(kD3d11Dll, D3D11CreateDevice, 10) {
  EnsureWsiEnv();
  IDXGIAdapter* adapter = Unwrap<IDXGIAdapter>(Arg(c, 0));
  auto drv_type = D3D_DRIVER_TYPE(uint32_t(Arg(c, 1)));
  UINT flags = uint32_t(Arg(c, 3));
  gaddr fl_va = Arg(c, 4);
  UINT fl_count = uint32_t(Arg(c, 5));
  UINT sdk_ver = uint32_t(Arg(c, 6));
  gaddr pp_dev = Arg(c, 7);
  gaddr p_fl = Arg(c, 8);
  gaddr pp_ctx = Arg(c, 9);

  ID3D11Device* dev = nullptr;
  ID3D11DeviceContext* ctx = nullptr;
  D3D_FEATURE_LEVEL out_fl{};
  HRESULT hr = ::D3D11CreateDevice(
      adapter, drv_type, nullptr, flags,
      fl_va ? reinterpret_cast<const D3D_FEATURE_LEVEL*>(GPtr(fl_va)) : nullptr,
      fl_count, sdk_ver, pp_dev ? &dev : nullptr, p_fl ? &out_fl : nullptr,
      pp_ctx ? &ctx : nullptr);
  if (pp_dev) Wr64(pp_dev, (SUCCEEDED(hr) && dev) ? WrapCom(dev, ComKind::D3dDevice) : 0);
  if (p_fl && SUCCEEDED(hr)) Wr32(p_fl, uint32_t(out_fl));
  if (pp_ctx) Wr64(pp_ctx, (SUCCEEDED(hr) && ctx) ? WrapCom(ctx, ComKind::D3dContext) : 0);
  std::fprintf(stderr, "[d3d11] D3D11CreateDevice -> hr=0x%08X fl=0x%X\n",
               uint32_t(hr), uint32_t(out_fl));
  return uint32_t(hr);
}

HLE64(kD3d11Dll, D3D11CreateDeviceAndSwapChain, 12) {
  EnsureWsiEnv();
  IDXGIAdapter* adapter = Unwrap<IDXGIAdapter>(Arg(c, 0));
  auto drv_type = D3D_DRIVER_TYPE(uint32_t(Arg(c, 1)));
  UINT flags = uint32_t(Arg(c, 3));
  gaddr fl_va = Arg(c, 4);
  UINT fl_count = uint32_t(Arg(c, 5));
  UINT sdk_ver = uint32_t(Arg(c, 6));
  gaddr sc_desc_va = Arg(c, 7);
  gaddr pp_sc = Arg(c, 8);
  gaddr pp_dev = Arg(c, 9);
  gaddr p_fl = Arg(c, 10);
  gaddr pp_ctx = Arg(c, 11);

  DXGI_SWAP_CHAIN_DESC sc_desc{};
  if (sc_desc_va) ReadSwapChainDesc(sc_desc_va, &sc_desc);

  IDXGISwapChain* sc = nullptr;
  ID3D11Device* dev = nullptr;
  ID3D11DeviceContext* ctx = nullptr;
  D3D_FEATURE_LEVEL out_fl{};
  HRESULT hr = ::D3D11CreateDeviceAndSwapChain(
      adapter, drv_type, nullptr, flags,
      fl_va ? reinterpret_cast<const D3D_FEATURE_LEVEL*>(GPtr(fl_va)) : nullptr,
      fl_count, sdk_ver, sc_desc_va ? &sc_desc : nullptr, pp_sc ? &sc : nullptr,
      pp_dev ? &dev : nullptr, p_fl ? &out_fl : nullptr, pp_ctx ? &ctx : nullptr);
  if (pp_sc) Wr64(pp_sc, (SUCCEEDED(hr) && sc) ? WrapCom(sc, ComKind::DxgiSwapChain) : 0);
  if (pp_dev) Wr64(pp_dev, (SUCCEEDED(hr) && dev) ? WrapCom(dev, ComKind::D3dDevice) : 0);
  if (p_fl && SUCCEEDED(hr)) Wr32(p_fl, uint32_t(out_fl));
  if (pp_ctx) Wr64(pp_ctx, (SUCCEEDED(hr) && ctx) ? WrapCom(ctx, ComKind::D3dContext) : 0);
  std::fprintf(stderr, "[d3d11] D3D11CreateDeviceAndSwapChain -> hr=0x%08X fl=0x%X\n",
               uint32_t(hr), uint32_t(out_fl));
  return uint32_t(hr);
}

// HRESULT D3DCompile(pSrcData, SrcDataSize, pSourceName, pDefines, pInclude,
//                    pEntrypoint, pTarget, Flags1, Flags2, ppCode, ppErrorMsgs)
HLE64(kCompilerDll, D3DCompile, 11) {
  const gaddr src_va = Arg(c, 0);
  const size_t src_size = size_t(Arg(c, 1));
  const gaddr src_name_va = Arg(c, 2);
  const gaddr defines_va = Arg(c, 3);
  const gaddr entry_va = Arg(c, 5);
  const gaddr target_va = Arg(c, 6);
  const gaddr pp_code = Arg(c, 9);
  const gaddr pp_err = Arg(c, 10);

  if (pp_code) Wr64(pp_code, 0);
  if (pp_err) Wr64(pp_err, 0);
  if (!src_va || !target_va || !pp_code) return kEInvalidArg;

  std::string entry = entry_va ? GStr(entry_va) : "main";
  std::string target = GStr(target_va);
  std::string src_name = src_name_va ? GStr(src_name_va) : "shader.hlsl";

  std::vector<vkd3d_shader_macro> macros;
  if (defines_va) {
    for (size_t i = 0; i < 256; ++i) {
      WinD3dShaderMacro wm{};
      std::memcpy(&wm, GPtr(defines_va + i * sizeof(wm)), sizeof(wm));
      if (!wm.name) break;
      macros.push_back({reinterpret_cast<const char*>(GPtr(wm.name)),
                        wm.definition ? reinterpret_cast<const char*>(GPtr(wm.definition)) : ""});
    }
  }

  vkd3d_shader_preprocess_info preproc{};
  preproc.type = VKD3D_SHADER_STRUCTURE_TYPE_PREPROCESS_INFO;
  preproc.next = nullptr;
  preproc.macros = macros.empty() ? nullptr : macros.data();
  preproc.macro_count = unsigned(macros.size());

  vkd3d_shader_hlsl_source_info hlsl{};
  hlsl.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO;
  hlsl.next = macros.empty() ? nullptr : &preproc;
  hlsl.profile = target.c_str();
  hlsl.entry_point = entry.c_str();

  vkd3d_shader_compile_info info{};
  info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
  info.next = &hlsl;
  info.source.code = GPtr(src_va);
  info.source.size = src_size;
  info.source_type = VKD3D_SHADER_SOURCE_HLSL;
  info.target_type = VKD3D_SHADER_TARGET_DXBC_TPF;
  info.log_level = VKD3D_SHADER_LOG_WARNING;
  info.source_name = src_name.c_str();

  vkd3d_shader_code out_code{};
  char* messages = nullptr;
  int ret = vkd3d_shader_compile(&info, &out_code, &messages);
  if (ret != VKD3D_OK) {
    std::fprintf(stderr, "[d3dcompiler] D3DCompile(%s, %s, %s) FAILED (%d):\n%s\n",
                 src_name.c_str(), entry.c_str(), target.c_str(), ret,
                 messages ? messages : "(no diagnostics)");
    if (pp_err && messages) Wr64(pp_err, WrapBlob(messages, std::strlen(messages) + 1));
    if (messages) vkd3d_shader_free_messages(messages);
    return kEFail;
  }
  if (messages) {
    if (pp_err) Wr64(pp_err, WrapBlob(messages, std::strlen(messages) + 1));
    vkd3d_shader_free_messages(messages);
  }
  Wr64(pp_code, WrapBlob(out_code.code, out_code.size));
  std::fprintf(stderr, "[d3dcompiler] D3DCompile(%s, %s, %s) -> %zu bytes DXBC\n",
               src_name.c_str(), entry.c_str(), target.c_str(), out_code.size);
  vkd3d_shader_free_shader_code(&out_code);
  return kSOk;
}

}  // namespace
}  // namespace recomp::hle

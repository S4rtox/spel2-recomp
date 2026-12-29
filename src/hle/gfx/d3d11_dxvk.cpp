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
#include <d3d11_1.h>
#include <d3dcommon.h>
#include <dxgi.h>
#include <wsi/native_sdl3.h>
#ifdef __ANDROID__
#include <SDL3/SDL_vulkan.h>
#include <dlfcn.h>
#endif
#ifndef SPEL2_DISABLE_RUNTIME_D3DCOMPILER
#include <vkd3d_shader.h>
#endif

#include "shaders/dxbc_cache.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "runtime/display.h"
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
  size_t mapped_bytes = 0;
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
  uint32_t obj_id = 0;
  // Cached resource metadata so Map skips virtual GetType()/GetDesc().
  uint64_t cached_byte_width = 0;
  uint32_t cached_height = 0;
  uint32_t cached_depth = 0;
  uint32_t cached_mips = 1;
  // For D3dBlob: guest-owned buffer holding DXBC or error text.
  gaddr blob_buf = 0;
  size_t blob_size = 0;
  uint32_t blob_refs = 1;
  // Inline fast slot for subresource 0; map only used for sub != 0.
  MappedShadow shadow0;
  std::unordered_map<uint32_t, MappedShadow> shadows;
  // Metadata for provably-safe auto DiscardView (LOAD_OP_DONT_CARE).
  uint32_t rtv_w = 0;
  uint32_t rtv_h = 0;
  bool rtv_just_cleared = false;
  bool blend_full_overwrite = false;
  bool ds_disabled = false;
  bool rs_no_scissor = false;
  bool vs_ndc_passthrough = false;
  bool ps_has_discard = false;
  int32_t il_pos_offset = -1;
  uint32_t il_pos_slot = 0;
  std::vector<uint8_t> static_buf_copy;
};

struct GuestComHeader {
  gaddr vtbl;            // +0x00
  uint64_t magic;        // +0x08 (kComMagic)
  uintptr_t native_ptr;  // +0x10 (direct host IUnknown*, 0 for D3dBlob)
  uintptr_t entry_ptr;   // +0x18 (stable ComEntry* owned by g_by_guest)
  uint32_t obj_id;       // +0x20
  uint32_t kind;         // +0x24
  uint64_t _pad;         // +0x28
};
static_assert(sizeof(GuestComHeader) == 48);
static_assert(offsetof(GuestComHeader, magic) == 0x08);
static_assert(offsetof(GuestComHeader, native_ptr) == 0x10);
static_assert(offsetof(GuestComHeader, entry_ptr) == 0x18);
static_assert(offsetof(GuestComHeader, obj_id) == 0x20);
static_assert(offsetof(GuestComHeader, kind) == 0x24);

std::recursive_mutex g_mu;
std::unordered_map<gaddr, std::unique_ptr<ComEntry>> g_by_guest;
// Cache (native_ptr, kind) -> guest wrapper so repeated GetDevice/GetResource
// calls return stable wrapper pointers.
std::unordered_map<uint64_t, gaddr> g_by_native;

inline uint64_t NativeKey(IUnknown* p, ComKind k) {
  return uint64_t(reinterpret_cast<uintptr_t>(p)) ^ (uint64_t(k) * 0x9E3779B97F4A7C15ull);
}

// ---- Lightweight per-frame profiler (SPEL2_PROFILE=1) -----------------------

inline bool ProfileEnabled() {
  static const bool enabled = [] {
    const char* e = std::getenv("SPEL2_PROFILE");
    return e && *e && std::strcmp(e, "0") != 0;
  }();
  return enabled;
}

std::atomic<bool> g_perf_overlay_active{false};

inline bool PerfTimingEnabled() {
  return ProfileEnabled() || g_perf_overlay_active.load(std::memory_order_relaxed);
}

inline bool VerboseShaders() {
  static const bool enabled = [] {
    const char* e = std::getenv("SPEL2_VERBOSE_SHADERS");
    return e && *e && std::strcmp(e, "0") != 0;
  }();
  return enabled;
}

std::atomic<uint32_t> g_gpu_vendor_id{0};
std::atomic<int> g_vsync_override{-1};
std::once_flag g_vsync_init_once;

int ParseVsyncEnv() {
  const char* e = std::getenv("SPEL2_VSYNC");
  if (!e || !*e) return -1;
  if (std::strcmp(e, "0") == 0 || std::strcmp(e, "off") == 0 ||
      std::strcmp(e, "OFF") == 0) {
    return 0;
  }
  if (std::strcmp(e, "1") == 0 || std::strcmp(e, "on") == 0 ||
      std::strcmp(e, "ON") == 0) {
    return 1;
  }
  return -1;
}

inline int VsyncOverride() {
  std::call_once(g_vsync_init_once, [] {
    int env_mode = ParseVsyncEnv();
    if (g_vsync_override.load(std::memory_order_relaxed) == -1 && env_mode >= 0) {
      g_vsync_override.store(env_mode, std::memory_order_relaxed);
    }
  });
  return g_vsync_override.load(std::memory_order_relaxed);
}

extern "C" void spel2_set_vsync_mode(int mode) {
  int clamped = (mode < 0) ? -1 : (mode > 0 ? 1 : 0);
  int prev = g_vsync_override.exchange(clamped, std::memory_order_relaxed);
  if (prev != clamped) {
    std::fprintf(stderr, "[dxgi] VSync override -> %s\n",
                 clamped < 0 ? "auto (game default)"
                             : (clamped == 0 ? "off (SyncInterval=0)"
                                             : "on (SyncInterval=1)"));
  }
}

inline bool AutoDiscardEnabled() {
  static const int override_val = [] {
    const char* e = std::getenv("SPEL2_AUTO_DISCARD");
    if (!e || !*e) return -1;
    return std::strcmp(e, "0") == 0 ? 0 : 1;
  }();
  if (override_val >= 0) return override_val == 1;
#ifdef __ANDROID__
  // Default on for Arm Mali (0x13B5); off on Adreno to avoid UBWC/layout flicker.
  return g_gpu_vendor_id.load(std::memory_order_relaxed) == 0x13B5u;
#else
  return false;
#endif
}

void RecordGpuVendor(ID3D11Device* dev) {
  if (!dev) return;
  IDXGIDevice* dxgi_dev = nullptr;
  if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice),
                                    reinterpret_cast<void**>(&dxgi_dev))) && dxgi_dev) {
    IDXGIAdapter* adapter = nullptr;
    if (SUCCEEDED(dxgi_dev->GetAdapter(&adapter)) && adapter) {
      DXGI_ADAPTER_DESC ad{};
      if (SUCCEEDED(adapter->GetDesc(&ad))) {
        g_gpu_vendor_id.store(ad.VendorId, std::memory_order_relaxed);
      }
      adapter->Release();
    }
    dxgi_dev->Release();
  }
}

inline bool NoRuntimeD3dCompiler() {
#ifdef SPEL2_DISABLE_RUNTIME_D3DCOMPILER
  return true;
#else
  static const bool disabled = [] {
    const char* e = std::getenv("SPEL2_NO_RUNTIME_D3DCOMPILER");
    return e && *e && std::strcmp(e, "0") != 0;
  }();
  return disabled;
#endif
}

std::atomic<uint64_t> g_shader_cache_hits{0};
std::atomic<uint64_t> g_shader_cache_misses{0};

const spel2::DxbcCache& GetDxbcCache() {
  static const spel2::DxbcCache cache = [] {
    spel2::DxbcCache c;
    std::vector<std::string> candidates;
    if (const char* e = std::getenv("SPEL2_DXBC_CACHE"); e && *e) {
      candidates.emplace_back(e);
    }
    candidates.emplace_back("build/shaders/dxbc_cache.bin");
    candidates.emplace_back("dxbc_cache.bin");
    for (const auto& path : candidates) {
      if (c.LoadFromFile(path)) {
        std::fprintf(stderr, "[d3dcompiler] loaded DXBC shader cache: %s (%zu entries)\n",
                     path.c_str(), c.EntryCount());
        break;
      }
    }
    return c;
  }();
  return cache;
}

inline uint64_t NowNs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

std::atomic<uint64_t> g_prof_bridge_ns{0};
std::atomic<uint64_t> g_prof_map_ns{0};
std::atomic<uint64_t> g_prof_map_bytes{0};
std::atomic<uint64_t> g_prof_map_calls{0};
std::atomic<uint64_t> g_prof_draw_calls{0};
std::atomic<uint64_t> g_prof_rt_switches{0};
std::atomic<uint64_t> g_prof_clears{0};
std::atomic<uint64_t> g_prof_discards{0};
std::atomic<uint64_t> g_prof_flushes{0};
std::atomic<uint64_t> g_prof_queries{0};
std::atomic<uint32_t> g_rt_created_count{0};
std::atomic<uint32_t> g_rt_max_w{0};
std::atomic<uint32_t> g_rt_max_h{0};
std::atomic<uint32_t> g_sc_w{0};
std::atomic<uint32_t> g_sc_h{0};

struct PerfOverlaySnapshot {
  bool valid = false;
  double fps = 0.0;
  double frame_ms = 0.0;
  double sim_ms = 0.0;
  double bridge_ms = 0.0;
  double map_ms = 0.0;
  double map_kb = 0.0;
  double map_calls = 0.0;
  double present_ms = 0.0;
  double draws = 0.0;
  double rt = 0.0;
  double clr = 0.0;
  double disc = 0.0;
  double submits = 0.0;
  uint32_t sc_w = 0;
  uint32_t sc_h = 0;
};

std::mutex g_perf_snap_mu;
PerfOverlaySnapshot g_perf_snap;

#ifdef __ANDROID__
std::atomic<bool> g_android_fullscreen{false};
std::atomic<bool> g_android_surface_active{true};
std::atomic<uint64_t> g_android_surface_gen{0};
uint64_t g_last_surface_gen = 0;
uint64_t g_prof_prev_submits = 0;

uint64_t DxvkQueueSubmitCount() {
  using Fn = uint64_t (*)();
  static const Fn fn = []() -> Fn {
    void* h = dlopen("libdxvk_d3d11.so", RTLD_NOLOAD | RTLD_LAZY);
    void* sym = h ? dlsym(h, "dxvk_android_get_queue_submit_count") : nullptr;
    if (!sym) sym = dlsym(RTLD_DEFAULT, "dxvk_android_get_queue_submit_count");
    return reinterpret_cast<Fn>(sym);
  }();
  return fn ? fn() : 0ull;
}

void DxvkNotifySurfaceRecreated() {
  using Fn = void (*)();
  static const Fn fn = []() -> Fn {
    void* h = dlopen("libdxvk_d3d11.so", RTLD_NOLOAD | RTLD_LAZY);
    void* sym = h ? dlsym(h, "dxvk_android_notify_surface_recreated") : nullptr;
    if (!sym) sym = dlsym(RTLD_DEFAULT, "dxvk_android_notify_surface_recreated");
    return reinterpret_cast<Fn>(sym);
  }();
  if (fn) fn();
}

extern "C" void spel2_android_set_surface_active(bool active) {
  if (!active) {
    g_android_surface_active.store(false, std::memory_order_release);
  } else {
    const bool was_active = g_android_surface_active.exchange(true, std::memory_order_acq_rel);
    if (!was_active) {
      g_android_surface_gen.fetch_add(1, std::memory_order_acq_rel);
    }
  }
}
#endif

extern "C" void spel2_get_perf_overlay_text(int mode, char* out, size_t cap) {
  if (!out || cap == 0) return;
  out[0] = '\0';
  g_perf_overlay_active.store(mode > 0, std::memory_order_relaxed);
  if (mode <= 0) return;

  PerfOverlaySnapshot snap;
  {
    std::lock_guard<std::mutex> l(g_perf_snap_mu);
    snap = g_perf_snap;
  }
  if (!snap.valid) return;

  if (mode == 1) {
    std::snprintf(out, cap, "%.1f FPS  %.1f ms", snap.fps, snap.frame_ms);
  } else {
#ifdef __ANDROID__
    std::snprintf(out, cap,
                  "%.1f FPS (%.2f ms)  %ux%u\n"
                  "sim %.2f | d3d %.2f | pres %.2f\n"
                  "map %.2fms (%.0fKB/%.0f) draws %.0f\n"
                  "rt %.0f clr %.0f disc %.0f sub %.1f",
                  snap.fps, snap.frame_ms, snap.sc_w, snap.sc_h,
                  snap.sim_ms, snap.bridge_ms, snap.present_ms,
                  snap.map_ms, snap.map_kb, snap.map_calls, snap.draws,
                  snap.rt, snap.clr, snap.disc, snap.submits);
#else
    std::snprintf(out, cap,
                  "%.1f FPS (%.2f ms)  %ux%u\n"
                  "sim %.2f | d3d %.2f | pres %.2f\n"
                  "map %.2fms (%.0fKB/%.0f) draws %.0f\n"
                  "rt %.0f clr %.0f disc %.0f",
                  snap.fps, snap.frame_ms, snap.sc_w, snap.sc_h,
                  snap.sim_ms, snap.bridge_ms, snap.present_ms,
                  snap.map_ms, snap.map_kb, snap.map_calls, snap.draws,
                  snap.rt, snap.clr, snap.disc);
#endif
  }
}
uint64_t g_prof_win_start_ns = 0;
uint64_t g_prof_win_present_ns = 0;
uint64_t g_prof_win_frames = 0;

struct ProfileScope {
  std::atomic<uint64_t>* acc = nullptr;
  uint64_t t0 = 0;
  explicit ProfileScope(std::atomic<uint64_t>& target) {
    if (PerfTimingEnabled()) {
      acc = &target;
      t0 = NowNs();
    }
  }
  ~ProfileScope() {
    if (acc) acc->fetch_add(NowNs() - t0, std::memory_order_relaxed);
  }
};

struct MapProfileScope {
  bool active = false;
  uint64_t t0 = 0;
  MapProfileScope() {
    if (PerfTimingEnabled()) {
      active = true;
      t0 = NowNs();
    }
  }
  ~MapProfileScope() {
    if (active) {
      uint64_t dt = NowNs() - t0;
      g_prof_bridge_ns.fetch_add(dt, std::memory_order_relaxed);
      g_prof_map_ns.fetch_add(dt, std::memory_order_relaxed);
    }
  }
};

std::atomic<uint64_t> g_frame_count{0};
uint64_t MaxFrames() {
  static const uint64_t n = [] {
    const char* e = std::getenv("SPEL2_MAX_FRAMES");
    return (e && *e) ? std::strtoull(e, nullptr, 10) : 0ull;
  }();
  return n;
}

// ---- Clean-room D3D11 frame-manifest logger & BMP backbuffer dumper ---------

const char* ManifestPath() {
  static const char* p = [] {
    const char* e = std::getenv("SPEL2_D3D11_MANIFEST");
    return (e && *e) ? e : nullptr;
  }();
  return p;
}

const char* DumpBmpPath() {
  static const char* p = [] {
    const char* e = std::getenv("SPEL2_DUMP_FRAME_BMP");
    return (e && *e) ? e : nullptr;
  }();
  return p;
}

uint64_t ManifestTargetFrame() {
  static const uint64_t f = []() -> uint64_t {
    if (const char* e = std::getenv("SPEL2_D3D11_MANIFEST_FRAME"); e && *e) {
      return std::max<uint64_t>(1, std::strtoull(e, nullptr, 10));
    }
    if (const char* e = std::getenv("SPEL2_MAX_FRAMES"); e && *e) {
      return std::max<uint64_t>(1, std::strtoull(e, nullptr, 10));
    }
    return 30ull;
  }();
  return f;
}

inline bool ManifestActive() { return ManifestPath() != nullptr; }
inline bool RecordingFrame() {
  return ManifestActive() && (g_frame_count.load(std::memory_order_relaxed) + 1 == ManifestTargetFrame());
}

uint64_t Fnv1a64(const void* data, size_t len) {
  const auto* b = static_cast<const uint8_t*>(data);
  uint64_t h = 14695981039346656037ull;
  for (size_t i = 0; i < len; ++i) {
    h ^= b[i];
    h *= 1099511628211ull;
  }
  return h;
}

std::string JsonEsc(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 2);
  for (unsigned char ch : s) {
    if (ch == '"' || ch == '\\') {
      out.push_back('\\');
      out.push_back(char(ch));
    } else if (ch >= 0x20) {
      out.push_back(char(ch));
    }
  }
  return out;
}

struct ShaderMeta {
  std::string entry;
  std::string target;
  size_t dxbc_size = 0;
  uint64_t dxbc_hash = 0;
};

uint32_t g_next_obj_id = 1;
std::set<std::string> g_methods_used;
std::unordered_map<gaddr, ShaderMeta> g_blob_shader_meta;
std::vector<std::string> g_manifest_shaders;
std::vector<std::string> g_manifest_layouts;
std::vector<std::string> g_manifest_blends;
std::vector<std::string> g_manifest_rasts;
std::vector<std::string> g_manifest_dss;
std::vector<std::string> g_manifest_samplers;
std::vector<std::string> g_manifest_tex2d;
std::vector<std::string> g_manifest_buffers;
std::vector<std::string> g_manifest_rtvs;
std::vector<std::string> g_manifest_srvs;
std::vector<std::string> g_manifest_dsvs;
std::vector<std::string> g_frame_events;
std::string g_manifest_swapchain = "{}";
bool g_manifest_written = false;
bool g_bmp_dumped = false;

void RecordMethod(const char* name) {
  if (!ManifestActive()) return;
  std::lock_guard<std::recursive_mutex> l(g_mu);
  g_methods_used.emplace(name);
}

void RecordFrameEvent(const std::string& json_obj) {
  if (!RecordingFrame()) return;
  std::lock_guard<std::recursive_mutex> l(g_mu);
  if (!g_manifest_written) g_frame_events.push_back(json_obj);
}

inline bool ReadComHeader(gaddr guest, GuestComHeader& hdr) {
  if (!guest) return false;
  std::memcpy(&hdr, GPtr(guest), sizeof(hdr));
  return hdr.magic == kComMagic;
}

uint32_t ObjId(gaddr guest) {
  GuestComHeader hdr{};
  return ReadComHeader(guest, hdr) ? hdr.obj_id : 0;
}

std::string ObjIdArrayJson(gaddr guest_arr, uint32_t count) {
  std::ostringstream os;
  os << "[";
  for (uint32_t i = 0; i < count; ++i) {
    if (i) os << ",";
    gaddr p = guest_arr ? Rd64(guest_arr + uint64_t(i) * 8) : 0;
    os << ObjId(p);
  }
  os << "]";
  return os.str();
}

void WriteManifest(uint64_t frame_num) {
  const char* path = ManifestPath();
  if (!path) return;
  std::lock_guard<std::recursive_mutex> l(g_mu);
  if (g_manifest_written) return;
  g_manifest_written = true;

  std::ofstream out(path, std::ios::binary);
  if (!out) {
    WarnF("[d3d11_manifest] failed to open %s for writing\n", path);
    return;
  }
  auto write_arr = [&](const char* key, const std::vector<std::string>& items, bool comma) {
    out << "  \"" << key << "\": [";
    if (!items.empty()) {
      out << "\n";
      for (size_t i = 0; i < items.size(); ++i) {
        out << "    " << items[i] << (i + 1 < items.size() ? "," : "") << "\n";
      }
      out << "  ";
    }
    out << "]" << (comma ? "," : "") << "\n";
  };

  out << "{\n";
  out << "  \"frame\": " << frame_num << ",\n";
  out << "  \"swapchain\": " << g_manifest_swapchain << ",\n";
  std::vector<std::string> methods;
  methods.reserve(g_methods_used.size());
  for (const auto& m : g_methods_used) methods.push_back("\"" + JsonEsc(m) + "\"");
  write_arr("methods_used", methods, true);
  write_arr("shaders", g_manifest_shaders, true);
  write_arr("input_layouts", g_manifest_layouts, true);
  write_arr("blend_states", g_manifest_blends, true);
  write_arr("rasterizer_states", g_manifest_rasts, true);
  write_arr("depth_stencil_states", g_manifest_dss, true);
  write_arr("sampler_states", g_manifest_samplers, true);
  write_arr("textures_2d", g_manifest_tex2d, true);
  write_arr("buffers", g_manifest_buffers, true);
  write_arr("rtvs", g_manifest_rtvs, true);
  write_arr("srvs", g_manifest_srvs, true);
  write_arr("dsvs", g_manifest_dsvs, true);
  write_arr("frame_events", g_frame_events, false);
  out << "}\n";
  out.close();

  std::fprintf(stderr,
               "[d3d11_manifest] wrote %s (%zu frame events, %zu shaders, %zu methods)\n",
               path, g_frame_events.size(), g_manifest_shaders.size(), g_methods_used.size());
}

void DumpBackbufferBmp(IDXGISwapChain* sc, uint64_t frame_num) {
  const char* path = DumpBmpPath();
  if (!path || g_bmp_dumped) return;
  g_bmp_dumped = true;

  ID3D11Texture2D* bb = nullptr;
  HRESULT hr = sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb));
  if (FAILED(hr) || !bb) {
    WarnF("[dxgi] BMP dump: GetBuffer failed (0x%08X)\n", uint32_t(hr));
    return;
  }
  D3D11_TEXTURE2D_DESC desc{};
  bb->GetDesc(&desc);

  ID3D11Device* dev = nullptr;
  bb->GetDevice(&dev);
  if (!dev) {
    bb->Release();
    return;
  }
  D3D11_TEXTURE2D_DESC sdesc = desc;
  sdesc.Usage = D3D11_USAGE_STAGING;
  sdesc.BindFlags = 0;
  sdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  sdesc.MiscFlags = 0;
  sdesc.MipLevels = 1;
  sdesc.ArraySize = 1;
  sdesc.SampleDesc = {1, 0};

  ID3D11Texture2D* staging = nullptr;
  hr = dev->CreateTexture2D(&sdesc, nullptr, &staging);
  if (FAILED(hr) || !staging) {
    WarnF("[dxgi] BMP dump: CreateTexture2D(staging) failed (0x%08X)\n", uint32_t(hr));
    dev->Release();
    bb->Release();
    return;
  }

  ID3D11DeviceContext* ctx = nullptr;
  dev->GetImmediateContext(&ctx);
  ctx->CopyResource(staging, bb);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
  if (SUCCEEDED(hr) && mapped.pData) {
    const uint32_t w = desc.Width;
    const uint32_t h = desc.Height;
    const bool is_rgba = (desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                          desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    const uint32_t pixel_bytes = w * h * 4;
    const uint32_t file_size = 54 + pixel_bytes;

    uint8_t header[54] = {};
    header[0] = 'B';
    header[1] = 'M';
    std::memcpy(header + 2, &file_size, 4);
    uint32_t offset = 54;
    std::memcpy(header + 10, &offset, 4);
    uint32_t bi_size = 40;
    std::memcpy(header + 14, &bi_size, 4);
    int32_t bi_w = int32_t(w);
    int32_t bi_h = -int32_t(h);  // top-down
    std::memcpy(header + 18, &bi_w, 4);
    std::memcpy(header + 22, &bi_h, 4);
    uint16_t planes = 1, bpp = 32;
    std::memcpy(header + 26, &planes, 2);
    std::memcpy(header + 28, &bpp, 2);
    std::memcpy(header + 34, &pixel_bytes, 4);

    std::vector<uint8_t> bgra(pixel_bytes);
    uint64_t non_black = 0;
    for (uint32_t y = 0; y < h; ++y) {
      const uint8_t* src = static_cast<const uint8_t*>(mapped.pData) + size_t(y) * mapped.RowPitch;
      uint8_t* dst = bgra.data() + size_t(y) * w * 4;
      for (uint32_t x = 0; x < w; ++x) {
        uint8_t r, g, b, a;
        if (is_rgba) {
          r = src[x * 4 + 0];
          g = src[x * 4 + 1];
          b = src[x * 4 + 2];
          a = src[x * 4 + 3];
        } else {
          b = src[x * 4 + 0];
          g = src[x * 4 + 1];
          r = src[x * 4 + 2];
          a = src[x * 4 + 3];
        }
        dst[x * 4 + 0] = b;
        dst[x * 4 + 1] = g;
        dst[x * 4 + 2] = r;
        dst[x * 4 + 3] = 255;
        if (r || g || b) ++non_black;
        (void)a;
      }
    }
    std::ofstream out(path, std::ios::binary);
    if (out) {
      out.write(reinterpret_cast<const char*>(header), sizeof(header));
      out.write(reinterpret_cast<const char*>(bgra.data()), pixel_bytes);
      out.close();
      double pct = (w && h) ? (100.0 * double(non_black) / double(uint64_t(w) * h)) : 0.0;
      std::fprintf(stderr,
                   "[dxgi] dumped frame %llu BMP (%ux%u, fmt=%u, %.2f%% non-black) to %s\n",
                   (unsigned long long)frame_num, w, h, uint32_t(desc.Format), pct, path);
    } else {
      WarnF("[dxgi] BMP dump: failed to open %s\n", path);
    }
    ctx->Unmap(staging, 0);
  } else {
    WarnF("[dxgi] BMP dump: Map failed (0x%08X)\n", uint32_t(hr));
  }
  ctx->Release();
  staging->Release();
  dev->Release();
  bb->Release();
}

void EnsureWsiEnv() {
  if (!std::getenv("DXVK_WSI_DRIVER")) {
    setenv("DXVK_WSI_DRIVER", "SDL3", 1);
  }
#ifdef __ANDROID__
  setenv("DXVK_LOG_PATH", "none", 0);
#endif
  if (recomp::OnMainThread()) {
    recomp::EnsureSdlVideo();
  }
#ifdef __ANDROID__
  static bool vk_loaded = false;
  if (!vk_loaded) {
    vk_loaded = true;
    SDL_Vulkan_LoadLibrary(nullptr);
    if (!SDL_Vulkan_GetVkGetInstanceProcAddr()) {
      WarnF("[dxgi] SDL_Vulkan_GetVkGetInstanceProcAddr returned null: %s\n", SDL_GetError());
    }
  }
#endif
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
  gaddr obj = HeapAllocProcess(sizeof(GuestComHeader), true);
  auto e = std::make_unique<ComEntry>();
  e->native = native;
  e->kind = kind;
  e->guest = obj;
  e->obj_id = g_next_obj_id++;
  GuestComHeader hdr{};
  hdr.vtbl = VtblFor(kind);
  hdr.magic = kComMagic;
  hdr.native_ptr = reinterpret_cast<uintptr_t>(native);
  hdr.entry_ptr = reinterpret_cast<uintptr_t>(e.get());
  hdr.obj_id = e->obj_id;
  hdr.kind = uint32_t(kind);
  std::memcpy(GPtr(obj), &hdr, sizeof(hdr));
  g_by_guest.emplace(obj, std::move(e));
  g_by_native[key] = obj;
  return obj;
}

gaddr WrapBlob(const void* data, size_t size) {
  gaddr buf = HeapAllocProcess(size ? size : 1, false);
  if (data && size) std::memcpy(GPtr(buf), data, size);
  gaddr obj = HeapAllocProcess(sizeof(GuestComHeader), true);
  auto e = std::make_unique<ComEntry>();
  e->kind = ComKind::D3dBlob;
  e->guest = obj;
  e->blob_buf = buf;
  e->blob_size = size;
  e->blob_refs = 1;
  GuestComHeader hdr{};
  hdr.vtbl = VtblFor(ComKind::D3dBlob);
  hdr.magic = kComMagic;
  hdr.native_ptr = 0;
  hdr.entry_ptr = reinterpret_cast<uintptr_t>(e.get());
  hdr.obj_id = 0;
  hdr.kind = uint32_t(ComKind::D3dBlob);
  std::memcpy(GPtr(obj), &hdr, sizeof(hdr));
  std::lock_guard<std::recursive_mutex> l(g_mu);
  g_by_guest.emplace(obj, std::move(e));
  return obj;
}

template <typename T>
inline T* Unwrap(gaddr guest) {
  GuestComHeader hdr{};
  if (!ReadComHeader(guest, hdr)) return nullptr;
  return reinterpret_cast<T*>(hdr.native_ptr);
}

inline ComEntry* EntryFast(gaddr guest) {
  GuestComHeader hdr{};
  if (!ReadComHeader(guest, hdr)) return nullptr;
  return reinterpret_cast<ComEntry*>(hdr.entry_ptr);
}

void FreeEntryShadows(ComEntry& e) {
  if (e.shadow0.guest_buf) {
    HeapFreeProcess(e.shadow0.guest_buf);
    e.shadow0.guest_buf = 0;
    e.shadow0.size = 0;
    e.shadow0.mapped_bytes = 0;
    e.shadow0.active = false;
  }
  for (auto& [sub, sh] : e.shadows) {
    if (sh.guest_buf) HeapFreeProcess(sh.guest_buf);
  }
  e.shadows.clear();
}

inline void ClearGuestComHeader(gaddr self) {
  GuestComHeader zero{};
  std::memcpy(GPtr(self), &zero, sizeof(zero));
}

// ---- Auto DiscardView (LOAD_OP_DONT_CARE) state & verification --------------

struct DrawState {
  uint32_t cur_num_rtvs = 0;
  ComEntry* cur_rtv0_entry = nullptr;
  ID3D11RenderTargetView* cur_rtv0 = nullptr;
  uint32_t cur_rtv0_w = 0;
  uint32_t cur_rtv0_h = 0;
  ID3D11DepthStencilView* cur_dsv = nullptr;
  bool rtv0_untouched = false;
  bool blend_full_overwrite = true;   // D3D11 default blend: disabled, RGBA write
  bool ds_disabled = false;           // D3D11 default DS: depth enabled
  bool rs_no_scissor = true;          // D3D11 default RS: scissor disabled
  uint32_t num_vps = 0;
  D3D11_VIEWPORT vp0{};
  uint32_t num_scissors = 0;
  D3D11_RECT scissor0{};
  bool vs_ndc_passthrough = false;
  bool ps_no_discard = false;
  int32_t il_pos_offset = -1;
  uint32_t il_pos_slot = 0;
  D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  ComEntry* vb_entry[4] = {};
  uint32_t vb_stride[4] = {};
  uint32_t vb_offset[4] = {};
  ComEntry* ib_entry = nullptr;
  DXGI_FORMAT ib_fmt = DXGI_FORMAT_UNKNOWN;
  uint32_t ib_offset = 0;
};

DrawState g_draw_state;

uint32_t FormatByteSize(DXGI_FORMAT fmt) {
  switch (fmt) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
      return 16;
    case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R32G32B32_UINT:
    case DXGI_FORMAT_R32G32B32_SINT:
      return 12;
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_UINT:
    case DXGI_FORMAT_R32G32_SINT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SINT:
      return 8;
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_SNORM:
    case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R16G16_SINT:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_SNORM:
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SINT:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
      return 4;
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R8G8_UNORM:
      return 2;
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT:
      return 1;
    default:
      return 0;
  }
}

bool AsciiEqNoCase(const char* a, const char* b) {
  if (!a || !b) return false;
  while (*a && *b) {
    char ca = (*a >= 'A' && *a <= 'Z') ? char(*a + 32) : *a;
    char cb = (*b >= 'A' && *b <= 'Z') ? char(*b + 32) : *b;
    if (ca != cb) return false;
    ++a;
    ++b;
  }
  return *a == '\0' && *b == '\0';
}

bool FindDxbcShex(const void* data, size_t size, const uint32_t*& out_words, uint32_t& out_len) {
  if (!data || size < 32) return false;
  const auto* b = static_cast<const uint8_t*>(data);
  if (std::memcmp(b, "DXBC", 4) != 0) return false;
  uint32_t chunk_count = 0;
  std::memcpy(&chunk_count, b + 28, 4);
  if (chunk_count == 0 || 32ull + size_t(chunk_count) * 4ull > size) return false;
  for (uint32_t c = 0; c < chunk_count; ++c) {
    uint32_t off = 0;
    std::memcpy(&off, b + 32 + size_t(c) * 4, 4);
    if (size_t(off) + 8 > size) return false;
    uint32_t len = 0;
    std::memcpy(&len, b + off + 4, 4);
    if (size_t(off) + 8 + size_t(len) > size) return false;
    if (std::memcmp(b + off, "SHDR", 4) == 0 || std::memcmp(b + off, "SHEX", 4) == 0) {
      if (len < 8 || (uintptr_t(b + off + 8) & 3u) != 0) return false;
      const auto* w = reinterpret_cast<const uint32_t*>(b + off + 8);
      if (w[1] < 2 || size_t(w[1]) * 4 > len) return false;
      out_words = w;
      out_len = w[1];
      return true;
    }
  }
  return false;
}

bool DxbcPsHasDiscard(const void* data, size_t size) {
  const uint32_t* w = nullptr;
  uint32_t tok_len = 0;
  if (!FindDxbcShex(data, size, w, tok_len)) return true;  // fail-safe
  for (uint32_t pos = 2; pos < tok_len;) {
    const uint32_t tok = w[pos];
    const uint32_t op = tok & 0x7FFu;
    uint32_t oplen = 0;
    if (op == 53u) {
      if (pos + 1 >= tok_len) return true;
      oplen = w[pos + 1];
      if (oplen < 2 || pos + oplen > tok_len) return true;
    } else {
      oplen = (tok >> 24) & 0x7Fu;
      if (oplen == 0 || pos + oplen > tok_len) return true;
      if (op == 13u) return true;  // D3D10_SB_OPCODE_DISCARD
    }
    pos += oplen;
  }
  return false;
}

bool DxbcVsIsNdcPassthrough(const void* data, size_t size) {
  const uint32_t* w = nullptr;
  uint32_t tok_len = 0;
  if (!FindDxbcShex(data, size, w, tok_len)) return false;
  uint32_t o0_writes = 0;
  bool o0_is_mov_v0 = false;
  for (uint32_t pos = 2; pos < tok_len;) {
    const uint32_t tok = w[pos];
    const uint32_t op = tok & 0x7FFu;
    uint32_t oplen = 0;
    if (op == 53u) {
      if (pos + 1 >= tok_len) return false;
      oplen = w[pos + 1];
      if (oplen < 2 || pos + oplen > tok_len) return false;
      pos += oplen;
      continue;
    }
    oplen = (tok >> 24) & 0x7Fu;
    if (oplen == 0 || pos + oplen > tok_len) return false;

    if (op == 89u || op == 31u || op == 48u || op == 76u) {
      // CB, IF, LOOP, or SWITCH present -> not a pure passthrough VS.
      return false;
    }
    if (op >= 88u && op <= 107u) {
      pos += oplen;
      continue;
    }
    // Check if dst writes to Output register o0.
    uint32_t k = pos + 1;
    uint32_t et = tok;
    while (et & 0x80000000u) {
      if (k >= pos + oplen) return false;
      et = w[k++];
    }
    if (k < pos + oplen) {
      const uint32_t ot = w[k++];
      uint32_t et2 = ot;
      while (et2 & 0x80000000u) {
        if (k >= pos + oplen) return false;
        et2 = w[k++];
      }
      const uint32_t otype = (ot >> 12) & 0xFFu;
      if (otype == 2u) {  // Output
        const uint32_t dim = (ot >> 20) & 0x3u;
        const uint32_t rep0 = (ot >> 22) & 0x7u;
        if (dim != 1u || rep0 != 0u || k >= pos + oplen) return false;
        if (w[k] == 0u) {
          ++o0_writes;
          // Literally: mov o0.xyzw, v0.xyzw (no modifiers, no ext tokens).
          constexpr uint32_t kDstO0Xyzw = (2u << 12) | 2u | (0xFu << 4) | (1u << 20);
          constexpr uint32_t kSrcV0Xyzw = (1u << 12) | 2u | (1u << 2) | (0xE4u << 4) | (1u << 20);
          if (op == 54u && oplen == 5u && (tok & 0x807FE000u) == 0u &&
              w[pos + 1] == kDstO0Xyzw && w[pos + 2] == 0u &&
              w[pos + 3] == kSrcV0Xyzw && w[pos + 4] == 0u) {
            o0_is_mov_v0 = true;
          } else {
            return false;
          }
        }
      }
    }
    pos += oplen;
  }
  return o0_writes == 1u && o0_is_mov_v0;
}

bool PointInTriNdc(float px, float py, const float* x, const float* y) {
  auto edge = [](float ax, float ay, float bx, float by, float cx, float cy) {
    return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
  };
  const float e0 = edge(x[0], y[0], x[1], y[1], px, py);
  const float e1 = edge(x[1], y[1], x[2], y[2], px, py);
  const float e2 = edge(x[2], y[2], x[0], y[0], px, py);
  const bool all_pos = (e0 >= -1e-3f && e1 >= -1e-3f && e2 >= -1e-3f);
  const bool all_neg = (e0 <= 1e-3f && e1 <= 1e-3f && e2 <= 1e-3f);
  return all_pos || all_neg;
}

bool CoversFullNdc(D3D11_PRIMITIVE_TOPOLOGY topo, uint32_t count,
                   const float* vx, const float* vy) {
  constexpr float kEps = 1e-3f;
  for (uint32_t i = 0; i < count; ++i) {
    if (!std::isfinite(vx[i]) || !std::isfinite(vy[i])) return false;
  }
  auto corner_idx = [&](float x, float y) -> int {
    if (std::fabs(x + 1.0f) <= kEps && std::fabs(y + 1.0f) <= kEps) return 0;
    if (std::fabs(x - 1.0f) <= kEps && std::fabs(y + 1.0f) <= kEps) return 1;
    if (std::fabs(x + 1.0f) <= kEps && std::fabs(y - 1.0f) <= kEps) return 2;
    if (std::fabs(x - 1.0f) <= kEps && std::fabs(y - 1.0f) <= kEps) return 3;
    return -1;
  };
  if (count == 3 &&
      (topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
       topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP)) {
    return PointInTriNdc(-1.0f, -1.0f, vx, vy) &&
           PointInTriNdc(1.0f, -1.0f, vx, vy) &&
           PointInTriNdc(-1.0f, 1.0f, vx, vy) &&
           PointInTriNdc(1.0f, 1.0f, vx, vy);
  }
  if (count == 4 && topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) {
    uint32_t mask = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      int ci = corner_idx(vx[i], vy[i]);
      if (ci < 0) return false;
      mask |= (1u << ci);
    }
    // Opposite corners in a quad strip must be diagonally opposite.
    return mask == 0xFu && std::fabs(vx[0] - vx[3]) > 1.9f && std::fabs(vy[0] - vy[3]) > 1.9f;
  }
  if (count == 6 && topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
    uint32_t m0 = 0, m1 = 0;
    for (uint32_t i = 0; i < 3; ++i) {
      int ci = corner_idx(vx[i], vy[i]);
      if (ci < 0) return false;
      m0 |= (1u << ci);
    }
    for (uint32_t i = 3; i < 6; ++i) {
      int ci = corner_idx(vx[i], vy[i]);
      if (ci < 0) return false;
      m1 |= (1u << ci);
    }
    return __builtin_popcount(m0) == 3 && __builtin_popcount(m1) == 3 &&
           (m0 | m1) == 0xFu && m0 != m1;
  }
  return false;
}

void MaybeDiscardRtvBeforeDraw(ID3D11DeviceContext* ctx, bool indexed,
                               uint32_t count, uint32_t start, int32_t base_vtx) {
  if (!g_draw_state.rtv0_untouched) return;
  g_draw_state.rtv0_untouched = false;
  if (!AutoDiscardEnabled()) return;

  const DrawState& ds = g_draw_state;
  if (ds.cur_num_rtvs != 1 || !ds.cur_rtv0 || ds.cur_rtv0_w == 0 || ds.cur_rtv0_h == 0) return;
  if (!ds.blend_full_overwrite) return;
  if (ds.cur_dsv != nullptr && !ds.ds_disabled) return;
  if (!ds.rs_no_scissor) {
    if (ds.num_scissors < 1 ||
        ds.scissor0.left > 0 || ds.scissor0.top > 0 ||
        ds.scissor0.right < int32_t(ds.cur_rtv0_w) ||
        ds.scissor0.bottom < int32_t(ds.cur_rtv0_h)) {
      return;
    }
  }
  if (ds.num_vps < 1 ||
      ds.vp0.TopLeftX > 0.0f || ds.vp0.TopLeftY > 0.0f ||
      ds.vp0.TopLeftX + ds.vp0.Width < float(ds.cur_rtv0_w) ||
      ds.vp0.TopLeftY + ds.vp0.Height < float(ds.cur_rtv0_h)) {
    return;
  }
  if (!ds.vs_ndc_passthrough || !ds.ps_no_discard) return;
  if (ds.il_pos_offset < 0 || ds.il_pos_slot >= 4) return;
  if (!((ds.topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && (count == 3 || count == 6)) ||
        (ds.topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP && (count == 3 || count == 4)))) {
    return;
  }

  ComEntry* vb = ds.vb_entry[ds.il_pos_slot];
  if (!vb) return;
  const uint8_t* vb_ptr = nullptr;
  size_t vb_size = 0;
  if (vb->shadow0.guest_buf && vb->shadow0.mapped_bytes > 0) {
    vb_ptr = static_cast<const uint8_t*>(GPtr(vb->shadow0.guest_buf));
    vb_size = vb->shadow0.mapped_bytes;
  } else if (!vb->static_buf_copy.empty()) {
    vb_ptr = vb->static_buf_copy.data();
    vb_size = vb->static_buf_copy.size();
  } else {
    return;
  }
  const uint32_t vb_stride = ds.vb_stride[ds.il_pos_slot];
  const uint32_t vb_off = ds.vb_offset[ds.il_pos_slot];
  if (vb_stride < 8) return;

  const uint8_t* ib_ptr = nullptr;
  size_t ib_size = 0;
  uint32_t idx_stride = 0;
  if (indexed) {
    if (!ds.ib_entry) return;
    if (ds.ib_entry->shadow0.guest_buf && ds.ib_entry->shadow0.mapped_bytes > 0) {
      ib_ptr = static_cast<const uint8_t*>(GPtr(ds.ib_entry->shadow0.guest_buf));
      ib_size = ds.ib_entry->shadow0.mapped_bytes;
    } else if (!ds.ib_entry->static_buf_copy.empty()) {
      ib_ptr = ds.ib_entry->static_buf_copy.data();
      ib_size = ds.ib_entry->static_buf_copy.size();
    } else {
      return;
    }
    if (ds.ib_fmt == DXGI_FORMAT_R16_UINT) idx_stride = 2;
    else if (ds.ib_fmt == DXGI_FORMAT_R32_UINT) idx_stride = 4;
    else return;
  }

  float vx[6] = {};
  float vy[6] = {};
  for (uint32_t i = 0; i < count; ++i) {
    int64_t vidx = 0;
    if (indexed) {
      const size_t ioff = size_t(ds.ib_offset) + size_t(start + i) * idx_stride;
      if (ioff + idx_stride > ib_size) return;
      uint32_t raw_idx = 0;
      if (idx_stride == 2) {
        uint16_t idx16 = 0;
        std::memcpy(&idx16, ib_ptr + ioff, 2);
        raw_idx = idx16;
      } else {
        std::memcpy(&raw_idx, ib_ptr + ioff, 4);
      }
      vidx = int64_t(raw_idx) + int64_t(base_vtx);
    } else {
      vidx = int64_t(start) + int64_t(i);
    }
    if (vidx < 0) return;
    const size_t voff = size_t(vb_off) + size_t(vidx) * size_t(vb_stride) + size_t(ds.il_pos_offset);
    if (voff + 8 > vb_size) return;
    std::memcpy(&vx[i], vb_ptr + voff, 4);
    std::memcpy(&vy[i], vb_ptr + voff + 4, 4);
  }

  if (!CoversFullNdc(ds.topo, count, vx, vy)) return;

  ID3D11DeviceContext1* ctx1 = nullptr;
  if (SUCCEEDED(ctx->QueryInterface(__uuidof(ID3D11DeviceContext1),
                                    reinterpret_cast<void**>(&ctx1))) && ctx1) {
    ctx1->DiscardView(ds.cur_rtv0);
    ctx1->Release();
    if (PerfTimingEnabled()) g_prof_discards.fetch_add(1, std::memory_order_relaxed);
  }
}

void ClearDrawStateEntry(ComEntry* e) {
  if (!e) return;
  if (e->native == g_draw_state.cur_rtv0 || e == g_draw_state.cur_rtv0_entry) {
    g_draw_state.cur_rtv0_entry = nullptr;
    g_draw_state.cur_rtv0 = nullptr;
    g_draw_state.cur_rtv0_w = 0;
    g_draw_state.cur_rtv0_h = 0;
    g_draw_state.rtv0_untouched = false;
  }
  if (e->native == g_draw_state.cur_dsv) {
    g_draw_state.cur_dsv = nullptr;
  }
  for (uint32_t i = 0; i < 4; ++i) {
    if (g_draw_state.vb_entry[i] == e) g_draw_state.vb_entry[i] = nullptr;
  }
  if (g_draw_state.ib_entry == e) g_draw_state.ib_entry = nullptr;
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
  ComEntry& e = *it->second;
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
  ComEntry* e = EntryFast(Arg(c, 0));
  if (!e) return 0;
  if (e->kind == ComKind::D3dBlob) {
    std::lock_guard<std::recursive_mutex> l(g_mu);
    return ++e->blob_refs;
  }
  return e->native->AddRef();
}

HLE64(kD3d11Dll, __com_release, kCdecl) {
  const gaddr self = Arg(c, 0);
  std::lock_guard<std::recursive_mutex> l(g_mu);
  auto it = g_by_guest.find(self);
  if (it == g_by_guest.end()) return 0;
  ComEntry& e = *it->second;
  if (e.kind == ComKind::D3dBlob) {
    uint32_t left = --e.blob_refs;
    if (left == 0) {
      if (e.blob_buf) HeapFreeProcess(e.blob_buf);
      g_by_guest.erase(it);
      ClearGuestComHeader(self);
      HeapFreeProcess(self);
    }
    return left;
  }
  IUnknown* native = e.native;
  ComKind kind = e.kind;
  ULONG left = native->Release();
  if (left == 0) {
    ClearDrawStateEntry(&e);
    FreeEntryShadows(e);
    g_by_native.erase(NativeKey(native, kind));
    g_by_guest.erase(it);
    ClearGuestComHeader(self);
    HeapFreeProcess(self);
  }
  return uint32_t(left);
}

// ---- ID3D10Blob -------------------------------------------------------------

HLE64(kD3d11Dll, __blob_get_ptr, kCdecl) {
  ComEntry* e = EntryFast(Arg(c, 0));
  return e ? e->blob_buf : 0;
}

HLE64(kD3d11Dll, __blob_get_size, kCdecl) {
  ComEntry* e = EntryFast(Arg(c, 0));
  return e ? uint64_t(e->blob_size) : 0;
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
#ifdef __ANDROID__
  g_android_fullscreen.store(ws.windowed == 0, std::memory_order_relaxed);
  out->Windowed = TRUE;
  out->SwapEffect = DXGI_SWAP_EFFECT(ws.swap_effect);
  out->Flags = ws.flags & ~uint32_t(DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH);
#else
  out->Windowed = ws.windowed;
  out->SwapEffect = DXGI_SWAP_EFFECT(ws.swap_effect);
  out->Flags = ws.flags;
#endif
}

void WriteSwapChainDesc(gaddr va, const DXGI_SWAP_CHAIN_DESC& src, uint64_t guest_hwnd) {
  WinDxgiSwapChainDesc ws{};
  ws.buffer_desc = src.BufferDesc;
  ws.sample_desc = src.SampleDesc;
  ws.buffer_usage = src.BufferUsage;
  ws.buffer_count = src.BufferCount;
  ws.output_window = guest_hwnd;
#ifdef __ANDROID__
  ws.windowed = g_android_fullscreen.load(std::memory_order_relaxed) ? 0 : 1;
#else
  ws.windowed = src.Windowed;
#endif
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
  if (SUCCEEDED(hr) && sc) {
    Wr64(ppv, WrapCom(sc, ComKind::DxgiSwapChain));
    g_sc_w.store(desc.BufferDesc.Width, std::memory_order_relaxed);
    g_sc_h.store(desc.BufferDesc.Height, std::memory_order_relaxed);
    std::fprintf(stderr, "[dxgi] SwapChain %ux%u (fmt=%u)\n",
                 desc.BufferDesc.Width, desc.BufferDesc.Height, uint32_t(desc.BufferDesc.Format));
    RecordMethod("IDXGIFactory::CreateSwapChain");
    if (ManifestActive()) {
      std::ostringstream os;
      os << "{\"width\":" << desc.BufferDesc.Width << ",\"height\":" << desc.BufferDesc.Height
         << ",\"format\":" << uint32_t(desc.BufferDesc.Format)
         << ",\"buffer_count\":" << desc.BufferCount << "}";
      std::lock_guard<std::recursive_mutex> l(g_mu);
      g_manifest_swapchain = os.str();
    }
  }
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

#ifdef __ANDROID__
std::vector<DXGI_MODE_DESC> AndroidDisplayModes(DXGI_FORMAT fmt) {
  int phys_w = 0, phys_h = 0;
  uint32_t refresh_hz = 60u;
  if (const SDL_DisplayMode* dm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay())) {
    const float d = dm->pixel_density > 0 ? dm->pixel_density : 1.0f;
    phys_w = int(std::lround(float(dm->w) * d));
    phys_h = int(std::lround(float(dm->h) * d));
    if (phys_h > phys_w) std::swap(phys_w, phys_h);
    if (dm->refresh_rate >= 30.0f) {
      refresh_hz = uint32_t(std::lround(dm->refresh_rate));
    }
  }
  int desk_w = 0, desk_h = 0;
  recomp::DesktopSize(&desk_w, &desk_h);
  if (desk_w <= 0 || desk_h <= 0) {
    desk_w = 1280;
    desk_h = 720;
  }

  std::vector<std::pair<uint32_t, uint32_t>> sizes;
  auto add = [&](int w, int h) {
    if (w <= 0 || h <= 0) return;
    if (phys_w > 0 && phys_h > 0 && (w > phys_w || h > phys_h)) return;
    uint32_t ew = uint32_t(w) & ~1u;
    uint32_t eh = uint32_t(h) & ~1u;
    if (!ew || !eh) return;
    for (const auto& s : sizes) {
      if (s.first == ew && s.second == eh) return;
    }
    sizes.emplace_back(ew, eh);
  };

  add(1280, 720);
  if (phys_w > 0 && phys_h > 0) {
    add(int(std::lround(double(phys_w) * 540.0 / double(phys_h))), 540);
    add(desk_w, desk_h);
    add(1920, 1080);
    add(int(std::lround(double(phys_w) * 1080.0 / double(phys_h))), 1080);
    add(phys_w, phys_h);
  } else {
    add(desk_w, desk_h);
    add(1920, 1080);
  }

  std::sort(sizes.begin(), sizes.end(), [](const auto& a, const auto& b) {
    const uint64_t pa = uint64_t(a.first) * uint64_t(a.second);
    const uint64_t pb = uint64_t(b.first) * uint64_t(b.second);
    return pa != pb ? pa < pb : a.first < b.first;
  });

  std::vector<DXGI_MODE_DESC> out;
  out.reserve(sizes.size());
  for (const auto& [w, h] : sizes) {
    DXGI_MODE_DESC md{};
    md.Width = w;
    md.Height = h;
    md.RefreshRate = {refresh_hz, 1u};
    md.Format = fmt;
    md.ScanlineOrdering = DXGI_MODE_SCANLINE_ORDER_PROGRESSIVE;
    md.Scaling = DXGI_MODE_SCALING_UNSPECIFIED;
    out.push_back(md);
  }
  return out;
}
#endif

HLE64(kDxgiDll, __dxgi_output_get_desc, kCdecl) {
  auto* o = Unwrap<IDXGIOutput>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  if (!o || !desc_va) return kEInvalidArg;
  DXGI_OUTPUT_DESC nd{};
  HRESULT hr = o->GetDesc(&nd);
  if (FAILED(hr)) return uint32_t(hr);
  WinDxgiOutputDesc wd{};
  WcharToUtf16(nd.DeviceName, 32, wd.device_name);
#ifdef __ANDROID__
  int dw = 0, dh = 0;
  recomp::DesktopSize(&dw, &dh);
  if (dw > 0 && dh > 0) {
    wd.desktop_left = 0;
    wd.desktop_top = 0;
    wd.desktop_right = dw;
    wd.desktop_bottom = dh;
  } else {
    wd.desktop_left = nd.DesktopCoordinates.left;
    wd.desktop_top = nd.DesktopCoordinates.top;
    wd.desktop_right = nd.DesktopCoordinates.right;
    wd.desktop_bottom = nd.DesktopCoordinates.bottom;
  }
#else
  wd.desktop_left = nd.DesktopCoordinates.left;
  wd.desktop_top = nd.DesktopCoordinates.top;
  wd.desktop_right = nd.DesktopCoordinates.right;
  wd.desktop_bottom = nd.DesktopCoordinates.bottom;
#endif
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
#ifdef __ANDROID__
  (void)flags;
  auto modes = AndroidDisplayModes(fmt);
  if (!pdesc) {
    Wr32(pnum, uint32_t(modes.size()));
    return kSOk;
  }
  const UINT cap = Rd32(pnum);
  const UINT copy_n = std::min<UINT>(cap, uint32_t(modes.size()));
  for (UINT i = 0; i < copy_n; ++i) {
    std::memcpy(GPtr(pdesc + uint64_t(i) * sizeof(DXGI_MODE_DESC)), &modes[i],
                sizeof(DXGI_MODE_DESC));
  }
  Wr32(pnum, copy_n);
  return copy_n < modes.size() ? 0x087A0001u /* DXGI_ERROR_MORE_DATA */ : kSOk;
#else
  UINT num = Rd32(pnum);
  HRESULT hr = o->GetDisplayModeList(
      fmt, flags, &num, pdesc ? reinterpret_cast<DXGI_MODE_DESC*>(GPtr(pdesc)) : nullptr);
  Wr32(pnum, num);
  return uint32_t(hr);
#endif
}

HLE64(kDxgiDll, __dxgi_output_find_closest, kCdecl) {
  auto* o = Unwrap<IDXGIOutput>(Arg(c, 0));
  gaddr pmatch = Arg(c, 1);
  gaddr pclosest = Arg(c, 2);
  auto* dev = Unwrap<IUnknown>(Arg(c, 3));
  if (!o || !pmatch || !pclosest) return kEInvalidArg;
#ifdef __ANDROID__
  (void)dev;
  DXGI_MODE_DESC want{};
  std::memcpy(&want, GPtr(pmatch), sizeof(want));
  auto modes = AndroidDisplayModes(want.Format != DXGI_FORMAT_UNKNOWN
                                       ? want.Format
                                       : DXGI_FORMAT_R8G8B8A8_UNORM);
  const DXGI_MODE_DESC* best = &modes.front();
  int64_t best_dist = INT64_MAX;
  for (const auto& m : modes) {
    const int64_t dist = std::llabs(int64_t(m.Width) - int64_t(want.Width)) +
                         std::llabs(int64_t(m.Height) - int64_t(want.Height));
    if (dist < best_dist) {
      best_dist = dist;
      best = &m;
    }
  }
  std::memcpy(GPtr(pclosest), best, sizeof(*best));
  return kSOk;
#else
  return uint32_t(o->FindClosestMatchingMode(
      reinterpret_cast<const DXGI_MODE_DESC*>(GPtr(pmatch)),
      reinterpret_cast<DXGI_MODE_DESC*>(GPtr(pclosest)), dev));
#endif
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
#ifdef __ANDROID__
  if (!g_android_surface_active.load(std::memory_order_acquire)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
    g_prof_win_start_ns = 0;
    g_prof_win_present_ns = 0;
    g_prof_win_frames = 0;
    return kSOk;
  }
  const uint64_t cur_gen = g_android_surface_gen.load(std::memory_order_acquire);
  if (cur_gen != g_last_surface_gen) {
    DxvkNotifySurfaceRecreated();
    g_last_surface_gen = cur_gen;
    g_prof_win_start_ns = 0;
    g_prof_win_present_ns = 0;
    g_prof_win_frames = 0;
  }
#endif
  const uint64_t upcoming = g_frame_count.load(std::memory_order_relaxed) + 1;
  RecordMethod("IDXGISwapChain::Present");
  if (DumpBmpPath() && upcoming == ManifestTargetFrame()) {
    DumpBackbufferBmp(sc, upcoming);
  }
  const bool hud_on = g_perf_overlay_active.load(std::memory_order_relaxed);
  const bool prof_on = ProfileEnabled() || hud_on;
  uint64_t present_t0 = prof_on ? NowNs() : 0;
  uint32_t sync_interval = uint32_t(Arg(c, 1));
  const int vsync_ov = VsyncOverride();
  if (vsync_ov >= 0) sync_interval = uint32_t(vsync_ov);
  HRESULT hr = sc->Present(sync_interval, uint32_t(Arg(c, 2)));
  if (prof_on) {
    uint64_t present_t1 = NowNs();
    if (g_prof_win_start_ns == 0) {
      g_prof_win_start_ns = present_t0;
#ifdef __ANDROID__
      g_prof_prev_submits = DxvkQueueSubmitCount();
#endif
    }
    g_prof_win_present_ns += (present_t1 - present_t0);
    const uint64_t win_ns = hud_on ? 500000000ull : 1000000000ull;
    if (++g_prof_win_frames >= 60 ||
        (present_t1 - g_prof_win_start_ns) >= win_ns) {
      double inv = 1.0 / double(g_prof_win_frames);
      double total_ms = double(present_t1 - g_prof_win_start_ns) * 1e-6;
      double frame_ms = total_ms * inv;
      double fps = frame_ms > 0.0 ? (1000.0 / frame_ms) : 0.0;
      double bridge_ms = double(g_prof_bridge_ns.exchange(0, std::memory_order_relaxed)) * 1e-6 * inv;
      double map_ms = double(g_prof_map_ns.exchange(0, std::memory_order_relaxed)) * 1e-6 * inv;
      double present_ms = double(g_prof_win_present_ns) * 1e-6 * inv;
      double sim_ms = frame_ms - bridge_ms - present_ms;
      double map_kb = double(g_prof_map_bytes.exchange(0, std::memory_order_relaxed)) / 1024.0 * inv;
      double map_calls = double(g_prof_map_calls.exchange(0, std::memory_order_relaxed)) * inv;
      double draw_calls = double(g_prof_draw_calls.exchange(0, std::memory_order_relaxed)) * inv;
      double rt_switches = double(g_prof_rt_switches.exchange(0, std::memory_order_relaxed)) * inv;
      double clears = double(g_prof_clears.exchange(0, std::memory_order_relaxed)) * inv;
      double discards = double(g_prof_discards.exchange(0, std::memory_order_relaxed)) * inv;
      double flushes = double(g_prof_flushes.exchange(0, std::memory_order_relaxed)) * inv;
      double queries = double(g_prof_queries.exchange(0, std::memory_order_relaxed)) * inv;
      double submits = 0.0;
#ifdef __ANDROID__
      const uint64_t cur_submits = DxvkQueueSubmitCount();
      submits = double(cur_submits - g_prof_prev_submits) * inv;
      g_prof_prev_submits = cur_submits;
#endif
      {
        std::lock_guard<std::mutex> l(g_perf_snap_mu);
        g_perf_snap.valid = true;
        g_perf_snap.fps = fps;
        g_perf_snap.frame_ms = frame_ms;
        g_perf_snap.sim_ms = sim_ms;
        g_perf_snap.bridge_ms = bridge_ms;
        g_perf_snap.map_ms = map_ms;
        g_perf_snap.map_kb = map_kb;
        g_perf_snap.map_calls = map_calls;
        g_perf_snap.present_ms = present_ms;
        g_perf_snap.draws = draw_calls;
        g_perf_snap.rt = rt_switches;
        g_perf_snap.clr = clears;
        g_perf_snap.disc = discards;
        g_perf_snap.submits = submits;
        g_perf_snap.sc_w = g_sc_w.load(std::memory_order_relaxed);
        g_perf_snap.sc_h = g_sc_h.load(std::memory_order_relaxed);
      }
      if (ProfileEnabled()) {
#ifdef __ANDROID__
        if (flushes > 0.0 || queries > 0.0) {
          std::fprintf(stderr,
                       "[profile] fps=%.1f frame=%.2fms (sim=%.2fms d3d_bridge=%.2fms [map=%.2fms %.0fKB/%.1f] present=%.2fms draws=%.1f rt=%.1f clr=%.1f disc=%.1f submits=%.1f flush=%.1f q=%.1f)\n",
                       fps, frame_ms, sim_ms, bridge_ms, map_ms, map_kb, map_calls,
                       present_ms, draw_calls, rt_switches, clears, discards, submits, flushes, queries);
        } else {
          std::fprintf(stderr,
                       "[profile] fps=%.1f frame=%.2fms (sim=%.2fms d3d_bridge=%.2fms [map=%.2fms %.0fKB/%.1f] present=%.2fms draws=%.1f rt=%.1f clr=%.1f disc=%.1f submits=%.1f)\n",
                       fps, frame_ms, sim_ms, bridge_ms, map_ms, map_kb, map_calls,
                       present_ms, draw_calls, rt_switches, clears, discards, submits);
        }
#else
        if (flushes > 0.0 || queries > 0.0) {
          std::fprintf(stderr,
                       "[profile] fps=%.1f frame=%.2fms (sim=%.2fms d3d_bridge=%.2fms [map=%.2fms %.0fKB/%.1f] present=%.2fms draws=%.1f rt=%.1f clr=%.1f disc=%.1f flush=%.1f q=%.1f)\n",
                       fps, frame_ms, sim_ms, bridge_ms, map_ms, map_kb, map_calls,
                       present_ms, draw_calls, rt_switches, clears, discards, flushes, queries);
        } else {
          std::fprintf(stderr,
                       "[profile] fps=%.1f frame=%.2fms (sim=%.2fms d3d_bridge=%.2fms [map=%.2fms %.0fKB/%.1f] present=%.2fms draws=%.1f rt=%.1f clr=%.1f disc=%.1f)\n",
                       fps, frame_ms, sim_ms, bridge_ms, map_ms, map_kb, map_calls,
                       present_ms, draw_calls, rt_switches, clears, discards);
        }
#endif
      }
      g_prof_win_start_ns = present_t1;
      g_prof_win_present_ns = 0;
      g_prof_win_frames = 0;
    }
  }
  uint64_t n = ++g_frame_count;
  if (n == 1) {
    const uint32_t rt_count = g_rt_created_count.load(std::memory_order_relaxed);
    if (rt_count > 0) {
      std::fprintf(stderr, "[d3d11] render targets: %u created, max %ux%u\n",
                   rt_count,
                   g_rt_max_w.load(std::memory_order_relaxed),
                   g_rt_max_h.load(std::memory_order_relaxed));
    }
    const uint64_t hits = g_shader_cache_hits.load(std::memory_order_relaxed);
    const uint64_t misses = g_shader_cache_misses.load(std::memory_order_relaxed);
    if (hits > 0 || misses > 0) {
      std::fprintf(stderr, "[d3dcompiler] shader cache summary: %llu hits, %llu misses\n",
                   (unsigned long long)hits, (unsigned long long)misses);
    }
  }
  if (ManifestActive() && n == ManifestTargetFrame()) {
    WriteManifest(n);
  }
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
#ifdef __ANDROID__
  if (uint32_t(hr) == 0x087A0001u /* DXGI_STATUS_OCCLUDED */) {
    return kSOk;
  }
#endif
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
#ifdef __ANDROID__
  g_android_fullscreen.store(int32_t(Arg(c, 1)) != 0, std::memory_order_relaxed);
  return kSOk;
#else
  auto* sc = Unwrap<IDXGISwapChain>(Arg(c, 0));
  if (!sc) return kEInvalidArg;
  return uint32_t(sc->SetFullscreenState(int32_t(Arg(c, 1)), Unwrap<IDXGIOutput>(Arg(c, 2))));
#endif
}

HLE64(kDxgiDll, __dxgi_sc_get_fs, kCdecl) {
  auto* sc = Unwrap<IDXGISwapChain>(Arg(c, 0));
  if (!sc) return kEInvalidArg;
#ifdef __ANDROID__
  const bool fs = g_android_fullscreen.load(std::memory_order_relaxed);
  if (Arg(c, 1)) Wr32(Arg(c, 1), fs ? 1u : 0u);
  if (Arg(c, 2)) {
    if (fs) {
      IDXGIOutput* target = nullptr;
      if (SUCCEEDED(sc->GetContainingOutput(&target)) && target) {
        Wr64(Arg(c, 2), WrapCom(target, ComKind::DxgiOutput));
      } else {
        Wr64(Arg(c, 2), 0);
      }
    } else {
      Wr64(Arg(c, 2), 0);
    }
  }
  return kSOk;
#else
  BOOL fs = FALSE;
  IDXGIOutput* target = nullptr;
  HRESULT hr = sc->GetFullscreenState(Arg(c, 1) ? &fs : nullptr, Arg(c, 2) ? &target : nullptr);
  if (Arg(c, 1)) Wr32(Arg(c, 1), uint32_t(fs));
  if (Arg(c, 2)) Wr64(Arg(c, 2), target ? WrapCom(target, ComKind::DxgiOutput) : 0);
  return uint32_t(hr);
#endif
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
  const uint32_t w = uint32_t(Arg(c, 2));
  const uint32_t h = uint32_t(Arg(c, 3));
  const uint32_t fmt = uint32_t(Arg(c, 4));
  if (w == 0 || h == 0) {
    std::fprintf(stderr, "[dxgi] SwapChain ResizeBuffers(%ux%u, fmt=%u) ignored/kept\n", w, h, fmt);
    return kSOk;
  }
  g_sc_w.store(w, std::memory_order_relaxed);
  g_sc_h.store(h, std::memory_order_relaxed);
  std::fprintf(stderr, "[dxgi] SwapChain %ux%u (fmt=%u) [ResizeBuffers]\n", w, h, fmt);
  return uint32_t(sc->ResizeBuffers(uint32_t(Arg(c, 1)), w, h, DXGI_FORMAT(fmt),
                                    uint32_t(Arg(c, 5))));
}

HLE64(kDxgiDll, __dxgi_sc_resize_target, kCdecl) {
#ifdef __ANDROID__
  return kSOk;
#else
  auto* sc = Unwrap<IDXGISwapChain>(Arg(c, 0));
  gaddr va = Arg(c, 1);
  if (!sc || !va) return kEInvalidArg;
  return uint32_t(sc->ResizeTarget(reinterpret_cast<const DXGI_MODE_DESC*>(GPtr(va))));
#endif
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
  auto* desc = reinterpret_cast<const D3D11_BUFFER_DESC*>(GPtr(desc_va));
  HRESULT hr = dev->CreateBuffer(desc, pinit, ppv ? &buf : nullptr);
  if (ppv) {
    gaddr w = (SUCCEEDED(hr) && buf) ? WrapCom(buf, ComKind::D3dBuffer) : 0;
    if (w) {
      if (ComEntry* e = EntryFast(w)) {
        e->cached_byte_width = desc->ByteWidth;
        if ((desc->BindFlags & (D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER)) &&
            pinit && pinit->pSysMem && desc->ByteWidth <= 65536u) {
          e->static_buf_copy.resize(desc->ByteWidth);
          std::memcpy(e->static_buf_copy.data(), pinit->pSysMem, desc->ByteWidth);
        }
      }
    }
    Wr64(ppv, w);
    if (w && ManifestActive()) {
      RecordMethod("ID3D11Device::CreateBuffer");
      std::ostringstream os;
      os << "{\"id\":" << ObjId(w) << ",\"byte_width\":" << desc->ByteWidth
         << ",\"usage\":" << uint32_t(desc->Usage)
         << ",\"bind_flags\":" << desc->BindFlags
         << ",\"cpu_access\":" << desc->CPUAccessFlags << "}";
      std::lock_guard<std::recursive_mutex> l(g_mu);
      g_manifest_buffers.push_back(os.str());
    }
  }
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
  if (SUCCEEDED(hr) && (desc->BindFlags & D3D11_BIND_RENDER_TARGET)) {
    g_rt_created_count.fetch_add(1, std::memory_order_relaxed);
    uint32_t cur_w = g_rt_max_w.load(std::memory_order_relaxed);
    while (desc->Width > cur_w &&
           !g_rt_max_w.compare_exchange_weak(cur_w, desc->Width, std::memory_order_relaxed)) {}
    uint32_t cur_h = g_rt_max_h.load(std::memory_order_relaxed);
    while (desc->Height > cur_h &&
           !g_rt_max_h.compare_exchange_weak(cur_h, desc->Height, std::memory_order_relaxed)) {}
  }
  if (ppv) {
    gaddr w = (SUCCEEDED(hr) && tex) ? WrapCom(tex, ComKind::D3dTexture2D) : 0;
    if (w) {
      if (ComEntry* e = EntryFast(w)) {
        e->cached_height = desc->Height;
        e->cached_mips = desc->MipLevels ? desc->MipLevels : 1;
      }
    }
    Wr64(ppv, w);
    if (w && ManifestActive()) {
      RecordMethod("ID3D11Device::CreateTexture2D");
      std::ostringstream os;
      os << "{\"id\":" << ObjId(w) << ",\"width\":" << desc->Width
         << ",\"height\":" << desc->Height << ",\"mips\":" << desc->MipLevels
         << ",\"array\":" << desc->ArraySize << ",\"format\":" << uint32_t(desc->Format)
         << ",\"usage\":" << uint32_t(desc->Usage) << ",\"bind_flags\":" << desc->BindFlags
         << ",\"cpu_access\":" << desc->CPUAccessFlags << "}";
      std::lock_guard<std::recursive_mutex> l(g_mu);
      g_manifest_tex2d.push_back(os.str());
    }
  }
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
  if (ppv) {
    gaddr w = (SUCCEEDED(hr) && tex) ? WrapCom(tex, ComKind::D3dTexture3D) : 0;
    if (w) {
      if (ComEntry* e = EntryFast(w)) {
        e->cached_depth = desc->Depth;
        e->cached_mips = desc->MipLevels ? desc->MipLevels : 1;
      }
    }
    Wr64(ppv, w);
  }
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_srv, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  auto* res = Unwrap<ID3D11Resource>(Arg(c, 1));
  gaddr desc_va = Arg(c, 2);
  gaddr ppv = Arg(c, 3);
  if (!dev || !res) return kEInvalidArg;
  ID3D11ShaderResourceView* v = nullptr;
  auto* desc = desc_va ? reinterpret_cast<const D3D11_SHADER_RESOURCE_VIEW_DESC*>(GPtr(desc_va)) : nullptr;
  HRESULT hr = dev->CreateShaderResourceView(res, desc, ppv ? &v : nullptr);
  if (ppv) {
    gaddr w = (SUCCEEDED(hr) && v) ? WrapCom(v, ComKind::D3dSrv) : 0;
    Wr64(ppv, w);
    if (w && ManifestActive()) {
      RecordMethod("ID3D11Device::CreateShaderResourceView");
      std::ostringstream os;
      os << "{\"id\":" << ObjId(w) << ",\"res\":" << ObjId(Arg(c, 1))
         << ",\"format\":" << uint32_t(desc ? desc->Format : DXGI_FORMAT_UNKNOWN) << "}";
      std::lock_guard<std::recursive_mutex> l(g_mu);
      g_manifest_srvs.push_back(os.str());
    }
  }
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_rtv, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  auto* res = Unwrap<ID3D11Resource>(Arg(c, 1));
  gaddr desc_va = Arg(c, 2);
  gaddr ppv = Arg(c, 3);
  if (!dev || !res) return kEInvalidArg;
  ID3D11RenderTargetView* v = nullptr;
  auto* desc = desc_va ? reinterpret_cast<const D3D11_RENDER_TARGET_VIEW_DESC*>(GPtr(desc_va)) : nullptr;
  HRESULT hr = dev->CreateRenderTargetView(res, desc, ppv ? &v : nullptr);
  if (ppv) {
    gaddr w = (SUCCEEDED(hr) && v) ? WrapCom(v, ComKind::D3dRtv) : 0;
    if (w) {
      if (ComEntry* e = EntryFast(w)) {
        ID3D11Texture2D* tex = nullptr;
        if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D),
                                          reinterpret_cast<void**>(&tex))) && tex) {
          D3D11_TEXTURE2D_DESC td{};
          tex->GetDesc(&td);
          tex->Release();
          uint32_t mip = (desc && desc->ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D)
                             ? desc->Texture2D.MipSlice
                             : 0u;
          e->rtv_w = std::max(1u, td.Width >> mip);
          e->rtv_h = std::max(1u, td.Height >> mip);
        }
      }
    }
    Wr64(ppv, w);
    if (w && ManifestActive()) {
      RecordMethod("ID3D11Device::CreateRenderTargetView");
      std::ostringstream os;
      os << "{\"id\":" << ObjId(w) << ",\"res\":" << ObjId(Arg(c, 1))
         << ",\"format\":" << uint32_t(desc ? desc->Format : DXGI_FORMAT_UNKNOWN) << "}";
      std::lock_guard<std::recursive_mutex> l(g_mu);
      g_manifest_rtvs.push_back(os.str());
    }
  }
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_dsv, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  auto* res = Unwrap<ID3D11Resource>(Arg(c, 1));
  gaddr desc_va = Arg(c, 2);
  gaddr ppv = Arg(c, 3);
  if (!dev || !res) return kEInvalidArg;
  ID3D11DepthStencilView* v = nullptr;
  auto* desc = desc_va ? reinterpret_cast<const D3D11_DEPTH_STENCIL_VIEW_DESC*>(GPtr(desc_va)) : nullptr;
  HRESULT hr = dev->CreateDepthStencilView(res, desc, ppv ? &v : nullptr);
  if (ppv) {
    gaddr w = (SUCCEEDED(hr) && v) ? WrapCom(v, ComKind::D3dDsv) : 0;
    Wr64(ppv, w);
    if (w && ManifestActive()) {
      RecordMethod("ID3D11Device::CreateDepthStencilView");
      std::ostringstream os;
      os << "{\"id\":" << ObjId(w) << ",\"res\":" << ObjId(Arg(c, 1))
         << ",\"format\":" << uint32_t(desc ? desc->Format : DXGI_FORMAT_UNKNOWN) << "}";
      std::lock_guard<std::recursive_mutex> l(g_mu);
      g_manifest_dsvs.push_back(os.str());
    }
  }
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
  if (ppv) {
    gaddr w = (SUCCEEDED(hr) && il) ? WrapCom(il, ComKind::D3dInputLayout) : 0;
    if (w) {
      if (ComEntry* e = EntryFast(w)) {
        uint32_t slot_off[16] = {};
        for (uint32_t i = 0; i < num; ++i) {
          const auto& el = elems[i];
          const uint32_t slot = el.InputSlot;
          uint32_t off = el.AlignedByteOffset;
          if (off == D3D11_APPEND_ALIGNED_ELEMENT) {
            off = (slot < 16) ? slot_off[slot] : 0u;
          }
          const uint32_t sz = FormatByteSize(el.Format);
          if (slot < 16 && sz > 0) {
            slot_off[slot] = off + sz;
          }
          if (e->il_pos_offset < 0 &&
              el.SemanticIndex == 0 &&
              el.InputSlotClass == D3D11_INPUT_PER_VERTEX_DATA &&
              (AsciiEqNoCase(el.SemanticName, "POSITION") ||
               AsciiEqNoCase(el.SemanticName, "SV_POSITION")) &&
              (el.Format == DXGI_FORMAT_R32G32_FLOAT ||
               el.Format == DXGI_FORMAT_R32G32B32_FLOAT ||
               el.Format == DXGI_FORMAT_R32G32B32A32_FLOAT)) {
            e->il_pos_offset = int32_t(off);
            e->il_pos_slot = slot;
          }
        }
      }
    }
    Wr64(ppv, w);
    if (w && ManifestActive()) {
      RecordMethod("ID3D11Device::CreateInputLayout");
      std::ostringstream os;
      os << "{\"id\":" << ObjId(w) << ",\"elements\":[";
      for (uint32_t i = 0; i < num; ++i) {
        if (i) os << ",";
        os << "{\"semantic\":\"" << JsonEsc(elems[i].SemanticName ? elems[i].SemanticName : "")
           << "\",\"index\":" << elems[i].SemanticIndex
           << ",\"format\":" << uint32_t(elems[i].Format)
           << ",\"slot\":" << elems[i].InputSlot
           << ",\"offset\":" << elems[i].AlignedByteOffset
           << ",\"class\":" << uint32_t(elems[i].InputSlotClass)
           << ",\"step\":" << elems[i].InstanceDataStepRate << "}";
      }
      os << "]}";
      std::lock_guard<std::recursive_mutex> l(g_mu);
      g_manifest_layouts.push_back(os.str());
    }
  }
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
  if (ppv) {
    gaddr w = (SUCCEEDED(hr) && s) ? WrapCom(s, ComKind::D3dVertexShader) : 0;
    if (w) {
      if (ComEntry* e = EntryFast(w)) {
        e->vs_ndc_passthrough = DxbcVsIsNdcPassthrough(GPtr(bc_va), bc_len);
      }
    }
    Wr64(ppv, w);
    if (w && ManifestActive()) {
      RecordMethod("ID3D11Device::CreateVertexShader");
      std::lock_guard<std::recursive_mutex> l(g_mu);
      auto it = g_blob_shader_meta.find(bc_va);
      uint64_t h = (it != g_blob_shader_meta.end()) ? it->second.dxbc_hash : Fnv1a64(GPtr(bc_va), bc_len);
      std::ostringstream os;
      os << "{\"id\":" << ObjId(w) << ",\"stage\":\"vs\",\"entry\":\""
         << JsonEsc(it != g_blob_shader_meta.end() ? it->second.entry : "")
         << "\",\"target\":\""
         << JsonEsc(it != g_blob_shader_meta.end() ? it->second.target : "")
         << "\",\"dxbc_size\":" << bc_len << ",\"dxbc_hash\":\"0x" << std::hex << h << "\"}";
      g_manifest_shaders.push_back(os.str());
    }
  }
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
  if (ppv) {
    gaddr w = (SUCCEEDED(hr) && s) ? WrapCom(s, ComKind::D3dPixelShader) : 0;
    if (w) {
      if (ComEntry* e = EntryFast(w)) {
        e->ps_has_discard = DxbcPsHasDiscard(GPtr(bc_va), bc_len);
      }
    }
    Wr64(ppv, w);
    if (w && ManifestActive()) {
      RecordMethod("ID3D11Device::CreatePixelShader");
      std::lock_guard<std::recursive_mutex> l(g_mu);
      auto it = g_blob_shader_meta.find(bc_va);
      uint64_t h = (it != g_blob_shader_meta.end()) ? it->second.dxbc_hash : Fnv1a64(GPtr(bc_va), bc_len);
      std::ostringstream os;
      os << "{\"id\":" << ObjId(w) << ",\"stage\":\"ps\",\"entry\":\""
         << JsonEsc(it != g_blob_shader_meta.end() ? it->second.entry : "")
         << "\",\"target\":\""
         << JsonEsc(it != g_blob_shader_meta.end() ? it->second.target : "")
         << "\",\"dxbc_size\":" << bc_len << ",\"dxbc_hash\":\"0x" << std::hex << h << "\"}";
      g_manifest_shaders.push_back(os.str());
    }
  }
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_blend, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  gaddr ppv = Arg(c, 2);
  if (!dev || !desc_va) return kEInvalidArg;
  ID3D11BlendState* s = nullptr;
  auto* desc = reinterpret_cast<const D3D11_BLEND_DESC*>(GPtr(desc_va));
  HRESULT hr = dev->CreateBlendState(desc, ppv ? &s : nullptr);
  if (ppv) {
    gaddr w = (SUCCEEDED(hr) && s) ? WrapCom(s, ComKind::D3dBlendState) : 0;
    if (w) {
      if (ComEntry* e = EntryFast(w)) {
        const auto& rt = desc->RenderTarget[0];
        const bool rgb_over = (rt.BlendOp == D3D11_BLEND_OP_ADD &&
                               rt.SrcBlend == D3D11_BLEND_ONE &&
                               rt.DestBlend == D3D11_BLEND_ZERO);
        const bool a_over = (rt.BlendOpAlpha == D3D11_BLEND_OP_ADD &&
                             rt.SrcBlendAlpha == D3D11_BLEND_ONE &&
                             rt.DestBlendAlpha == D3D11_BLEND_ZERO);
        e->blend_full_overwrite =
            !desc->AlphaToCoverageEnable &&
            (rt.RenderTargetWriteMask & 0xFu) == 0xFu &&
            (!rt.BlendEnable || (rgb_over && a_over));
      }
    }
    Wr64(ppv, w);
    if (w && ManifestActive()) {
      RecordMethod("ID3D11Device::CreateBlendState");
      const auto& rt = desc->RenderTarget[0];
      std::ostringstream os;
      os << "{\"id\":" << ObjId(w)
         << ",\"alpha_to_cov\":" << (desc->AlphaToCoverageEnable ? "true" : "false")
         << ",\"indep\":" << (desc->IndependentBlendEnable ? "true" : "false")
         << ",\"enable\":" << (rt.BlendEnable ? "true" : "false")
         << ",\"src\":" << uint32_t(rt.SrcBlend) << ",\"dst\":" << uint32_t(rt.DestBlend)
         << ",\"op\":" << uint32_t(rt.BlendOp)
         << ",\"src_a\":" << uint32_t(rt.SrcBlendAlpha) << ",\"dst_a\":" << uint32_t(rt.DestBlendAlpha)
         << ",\"op_a\":" << uint32_t(rt.BlendOpAlpha)
         << ",\"write_mask\":" << uint32_t(rt.RenderTargetWriteMask) << "}";
      std::lock_guard<std::recursive_mutex> l(g_mu);
      g_manifest_blends.push_back(os.str());
    }
  }
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_ds, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  gaddr ppv = Arg(c, 2);
  if (!dev || !desc_va) return kEInvalidArg;
  ID3D11DepthStencilState* s = nullptr;
  auto* desc = reinterpret_cast<const D3D11_DEPTH_STENCIL_DESC*>(GPtr(desc_va));
  HRESULT hr = dev->CreateDepthStencilState(desc, ppv ? &s : nullptr);
  if (ppv) {
    gaddr w = (SUCCEEDED(hr) && s) ? WrapCom(s, ComKind::D3dDepthStencilState) : 0;
    if (w) {
      if (ComEntry* e = EntryFast(w)) {
        e->ds_disabled = !desc->DepthEnable && !desc->StencilEnable;
      }
    }
    Wr64(ppv, w);
    if (w && ManifestActive()) {
      RecordMethod("ID3D11Device::CreateDepthStencilState");
      std::ostringstream os;
      os << "{\"id\":" << ObjId(w)
         << ",\"depth_enable\":" << (desc->DepthEnable ? "true" : "false")
         << ",\"depth_write\":" << uint32_t(desc->DepthWriteMask)
         << ",\"depth_func\":" << uint32_t(desc->DepthFunc)
         << ",\"stencil_enable\":" << (desc->StencilEnable ? "true" : "false") << "}";
      std::lock_guard<std::recursive_mutex> l(g_mu);
      g_manifest_dss.push_back(os.str());
    }
  }
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_rast, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  gaddr ppv = Arg(c, 2);
  if (!dev || !desc_va) return kEInvalidArg;
  ID3D11RasterizerState* s = nullptr;
  auto* desc = reinterpret_cast<const D3D11_RASTERIZER_DESC*>(GPtr(desc_va));
  HRESULT hr = dev->CreateRasterizerState(desc, ppv ? &s : nullptr);
  if (ppv) {
    gaddr w = (SUCCEEDED(hr) && s) ? WrapCom(s, ComKind::D3dRasterizerState) : 0;
    if (w) {
      if (ComEntry* e = EntryFast(w)) {
        e->rs_no_scissor = !desc->ScissorEnable;
      }
    }
    Wr64(ppv, w);
    if (w && ManifestActive()) {
      RecordMethod("ID3D11Device::CreateRasterizerState");
      std::ostringstream os;
      os << "{\"id\":" << ObjId(w) << ",\"fill\":" << uint32_t(desc->FillMode)
         << ",\"cull\":" << uint32_t(desc->CullMode)
         << ",\"scissor\":" << (desc->ScissorEnable ? "true" : "false") << "}";
      std::lock_guard<std::recursive_mutex> l(g_mu);
      g_manifest_rasts.push_back(os.str());
    }
  }
  return uint32_t(hr);
}

HLE64(kD3d11Dll, __d3d_dev_create_sampler, kCdecl) {
  auto* dev = Unwrap<ID3D11Device>(Arg(c, 0));
  gaddr desc_va = Arg(c, 1);
  gaddr ppv = Arg(c, 2);
  if (!dev || !desc_va) return kEInvalidArg;
  ID3D11SamplerState* s = nullptr;
  auto* desc = reinterpret_cast<const D3D11_SAMPLER_DESC*>(GPtr(desc_va));
  HRESULT hr = dev->CreateSamplerState(desc, ppv ? &s : nullptr);
  if (ppv) {
    gaddr w = (SUCCEEDED(hr) && s) ? WrapCom(s, ComKind::D3dSamplerState) : 0;
    Wr64(ppv, w);
    if (w && ManifestActive()) {
      RecordMethod("ID3D11Device::CreateSamplerState");
      std::ostringstream os;
      os << "{\"id\":" << ObjId(w) << ",\"filter\":" << uint32_t(desc->Filter)
         << ",\"addr_u\":" << uint32_t(desc->AddressU)
         << ",\"addr_v\":" << uint32_t(desc->AddressV)
         << ",\"addr_w\":" << uint32_t(desc->AddressW) << "}";
      std::lock_guard<std::recursive_mutex> l(g_mu);
      g_manifest_samplers.push_back(os.str());
    }
  }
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

template <typename T, size_t N = 16>
struct SmallUnwrap {
  T* inline_buf[N];
  std::vector<T*> heap_buf;
  T** data = nullptr;

  SmallUnwrap(gaddr guest_arr, uint32_t count) {
    if (!guest_arr || count == 0) return;
    if (count <= N) {
      data = inline_buf;
    } else {
      heap_buf.resize(count);
      data = heap_buf.data();
    }
    const uint8_t* p = GPtr(guest_arr);
    for (uint32_t i = 0; i < count; ++i) {
      gaddr elem = 0;
      std::memcpy(&elem, p + uint64_t(i) * 8, 8);
      data[i] = elem ? Unwrap<T>(elem) : nullptr;
    }
  }
};

size_t ShadowSizeFor(const ComEntry& e, ID3D11Resource* res, uint32_t subresource,
                     const D3D11_MAPPED_SUBRESOURCE& m) {
  if (e.kind == ComKind::D3dBuffer && e.cached_byte_width) {
    return size_t(e.cached_byte_width);
  }
  if (e.kind == ComKind::D3dTexture2D && e.cached_height) {
    uint32_t mip = e.cached_mips ? (subresource % e.cached_mips) : 0;
    uint32_t h = std::max(1u, e.cached_height >> mip);
    return size_t(m.RowPitch) * h;
  }
  if (e.kind == ComKind::D3dTexture3D && e.cached_depth) {
    uint32_t mip = e.cached_mips ? (subresource % e.cached_mips) : 0;
    uint32_t depth = std::max(1u, e.cached_depth >> mip);
    return size_t(m.DepthPitch) * depth;
  }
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
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  RecordMethod("ID3D11DeviceContext::VSSetConstantBuffers");
  if (RecordingFrame()) {
    std::ostringstream os;
    os << "{\"op\":\"VSSetConstantBuffers\",\"slot\":" << uint32_t(Arg(c, 1))
       << ",\"bufs\":" << ObjIdArrayJson(Arg(c, 3), uint32_t(Arg(c, 2))) << "}";
    RecordFrameEvent(os.str());
  }
  SmallUnwrap<ID3D11Buffer> arr(Arg(c, 3), uint32_t(Arg(c, 2)));
  ctx->VSSetConstantBuffers(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)), arr.data);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ps_set_srv, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  RecordMethod("ID3D11DeviceContext::PSSetShaderResources");
  if (RecordingFrame()) {
    std::ostringstream os;
    os << "{\"op\":\"PSSetShaderResources\",\"slot\":" << uint32_t(Arg(c, 1))
       << ",\"srvs\":" << ObjIdArrayJson(Arg(c, 3), uint32_t(Arg(c, 2))) << "}";
    RecordFrameEvent(os.str());
  }
  SmallUnwrap<ID3D11ShaderResourceView> arr(Arg(c, 3), uint32_t(Arg(c, 2)));
  ctx->PSSetShaderResources(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)), arr.data);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ps_set_shader, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    RecordMethod("ID3D11DeviceContext::PSSetShader");
    if (RecordingFrame())
      RecordFrameEvent("{\"op\":\"PSSetShader\",\"id\":" + std::to_string(ObjId(Arg(c, 1))) + "}");
    ComEntry* e = EntryFast(Arg(c, 1));
    g_draw_state.ps_no_discard = (e && !e->ps_has_discard);
    ctx->PSSetShader(e ? static_cast<ID3D11PixelShader*>(e->native) : nullptr, nullptr, 0);
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ps_set_samp, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  RecordMethod("ID3D11DeviceContext::PSSetSamplers");
  if (RecordingFrame()) {
    std::ostringstream os;
    os << "{\"op\":\"PSSetSamplers\",\"slot\":" << uint32_t(Arg(c, 1))
       << ",\"samplers\":" << ObjIdArrayJson(Arg(c, 3), uint32_t(Arg(c, 2))) << "}";
    RecordFrameEvent(os.str());
  }
  SmallUnwrap<ID3D11SamplerState> arr(Arg(c, 3), uint32_t(Arg(c, 2)));
  ctx->PSSetSamplers(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)), arr.data);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_vs_set_shader, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    RecordMethod("ID3D11DeviceContext::VSSetShader");
    if (RecordingFrame())
      RecordFrameEvent("{\"op\":\"VSSetShader\",\"id\":" + std::to_string(ObjId(Arg(c, 1))) + "}");
    ComEntry* e = EntryFast(Arg(c, 1));
    g_draw_state.vs_ndc_passthrough = (e && e->vs_ndc_passthrough);
    ctx->VSSetShader(e ? static_cast<ID3D11VertexShader*>(e->native) : nullptr, nullptr, 0);
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_draw_indexed, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    const uint32_t count = uint32_t(Arg(c, 1));
    const uint32_t start = uint32_t(Arg(c, 2));
    const int32_t base = int32_t(Arg(c, 3));
    if (PerfTimingEnabled()) g_prof_draw_calls.fetch_add(1, std::memory_order_relaxed);
    RecordMethod("ID3D11DeviceContext::DrawIndexed");
    if (RecordingFrame()) {
      std::ostringstream os;
      os << "{\"op\":\"DrawIndexed\",\"count\":" << count
         << ",\"start\":" << start
         << ",\"base\":" << base << "}";
      RecordFrameEvent(os.str());
    }
    MaybeDiscardRtvBeforeDraw(ctx, true, count, start, base);
    ctx->DrawIndexed(count, start, base);
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_draw, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    const uint32_t count = uint32_t(Arg(c, 1));
    const uint32_t start = uint32_t(Arg(c, 2));
    if (PerfTimingEnabled()) g_prof_draw_calls.fetch_add(1, std::memory_order_relaxed);
    RecordMethod("ID3D11DeviceContext::Draw");
    if (RecordingFrame()) {
      std::ostringstream os;
      os << "{\"op\":\"Draw\",\"count\":" << count
         << ",\"start\":" << start << "}";
      RecordFrameEvent(os.str());
    }
    MaybeDiscardRtvBeforeDraw(ctx, false, count, start, 0);
    ctx->Draw(count, start);
  }
  return 0;
}

HLE64(kD3d11Dll, __d3d_ctx_map, kCdecl) {
  MapProfileScope prof;
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  gaddr res_guest = Arg(c, 1);
  uint32_t sub = uint32_t(Arg(c, 2));
  auto map_type = D3D11_MAP(uint32_t(Arg(c, 3)));
  uint32_t map_flags = uint32_t(Arg(c, 4));
  gaddr out_va = Arg(c, 5);
  if (!ctx || !res_guest || !out_va) return kEInvalidArg;
  ComEntry* e = EntryFast(res_guest);
  if (!e || !e->native) return kEInvalidArg;
  auto* res = static_cast<ID3D11Resource*>(e->native);

  D3D11_MAPPED_SUBRESOURCE m{};
  HRESULT hr = ctx->Map(res, sub, map_type, map_flags, &m);
  if (FAILED(hr)) return uint32_t(hr);
  RecordMethod("ID3D11DeviceContext::Map");
  if (RecordingFrame()) {
    std::ostringstream os;
    os << "{\"op\":\"Map\",\"res\":" << e->obj_id << ",\"sub\":" << sub
       << ",\"type\":" << uint32_t(map_type) << "}";
    RecordFrameEvent(os.str());
  }

  size_t sz = ShadowSizeFor(*e, res, sub, m);
  if (PerfTimingEnabled()) {
    g_prof_map_calls.fetch_add(1, std::memory_order_relaxed);
    g_prof_map_bytes.fetch_add(uint64_t(sz), std::memory_order_relaxed);
  }
  auto fill_shadow = [&](MappedShadow& sh) {
    if (!sh.guest_buf || sh.size < sz) {
      if (sh.guest_buf) HeapFreeProcess(sh.guest_buf);
      sh.guest_buf = HeapAllocProcess(sz ? sz : 16, false);
      sh.size = sz ? sz : 16;
    }
    sh.mapped_bytes = sz;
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
  };
  if (sub == 0) {
    fill_shadow(e->shadow0);
  } else {
    std::lock_guard<std::recursive_mutex> l(g_mu);
    fill_shadow(e->shadows[sub]);
  }
  return kSOk;
}

HLE64(kD3d11Dll, __d3d_ctx_unmap, kCdecl) {
  MapProfileScope prof;
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  gaddr res_guest = Arg(c, 1);
  uint32_t sub = uint32_t(Arg(c, 2));
  if (!ctx || !res_guest) return 0;
  ComEntry* e = EntryFast(res_guest);
  if (!e || !e->native) return 0;
  auto* res = static_cast<ID3D11Resource*>(e->native);
  auto flush_shadow = [](MappedShadow& sh) {
    if (sh.active) {
      if (sh.host_ptr && sh.mapped_bytes && sh.map_type != D3D11_MAP_READ) {
        std::memcpy(sh.host_ptr, GPtr(sh.guest_buf), sh.mapped_bytes);
      }
      sh.active = false;
      sh.host_ptr = nullptr;
    }
  };
  if (sub == 0) {
    flush_shadow(e->shadow0);
  } else {
    std::lock_guard<std::recursive_mutex> l(g_mu);
    auto sit = e->shadows.find(sub);
    if (sit != e->shadows.end()) flush_shadow(sit->second);
  }
  ctx->Unmap(res, sub);
  RecordMethod("ID3D11DeviceContext::Unmap");
  return 0;
}

HLE64(kD3d11Dll, __d3d_ctx_ps_set_cb, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  RecordMethod("ID3D11DeviceContext::PSSetConstantBuffers");
  if (RecordingFrame()) {
    std::ostringstream os;
    os << "{\"op\":\"PSSetConstantBuffers\",\"slot\":" << uint32_t(Arg(c, 1))
       << ",\"bufs\":" << ObjIdArrayJson(Arg(c, 3), uint32_t(Arg(c, 2))) << "}";
    RecordFrameEvent(os.str());
  }
  SmallUnwrap<ID3D11Buffer> arr(Arg(c, 3), uint32_t(Arg(c, 2)));
  ctx->PSSetConstantBuffers(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)), arr.data);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ia_set_il, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    RecordMethod("ID3D11DeviceContext::IASetInputLayout");
    if (RecordingFrame())
      RecordFrameEvent("{\"op\":\"IASetInputLayout\",\"id\":" + std::to_string(ObjId(Arg(c, 1))) + "}");
    ComEntry* e = EntryFast(Arg(c, 1));
    g_draw_state.il_pos_offset = e ? e->il_pos_offset : -1;
    g_draw_state.il_pos_slot = e ? e->il_pos_slot : 0u;
    ctx->IASetInputLayout(e ? static_cast<ID3D11InputLayout*>(e->native) : nullptr);
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ia_set_vb, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  uint32_t start_slot = uint32_t(Arg(c, 1));
  uint32_t num = uint32_t(Arg(c, 2));
  gaddr bufs_va = Arg(c, 3);
  const auto* strides = Arg(c, 4) ? reinterpret_cast<const UINT*>(GPtr(Arg(c, 4))) : nullptr;
  const auto* offsets = Arg(c, 5) ? reinterpret_cast<const UINT*>(GPtr(Arg(c, 5))) : nullptr;
  RecordMethod("ID3D11DeviceContext::IASetVertexBuffers");
  if (RecordingFrame()) {
    std::ostringstream os;
    os << "{\"op\":\"IASetVertexBuffers\",\"slot\":" << start_slot
       << ",\"bufs\":" << ObjIdArrayJson(bufs_va, num) << "}";
    RecordFrameEvent(os.str());
  }
  for (uint32_t i = 0; i < num; ++i) {
    uint32_t slot = start_slot + i;
    if (slot < 4) {
      g_draw_state.vb_entry[slot] = bufs_va ? EntryFast(Rd64(bufs_va + uint64_t(i) * 8)) : nullptr;
      g_draw_state.vb_stride[slot] = strides ? strides[i] : 0u;
      g_draw_state.vb_offset[slot] = offsets ? offsets[i] : 0u;
    }
  }
  SmallUnwrap<ID3D11Buffer> arr(bufs_va, num);
  ctx->IASetVertexBuffers(start_slot, num, arr.data, strides, offsets);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ia_set_ib, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    RecordMethod("ID3D11DeviceContext::IASetIndexBuffer");
    if (RecordingFrame()) {
      std::ostringstream os;
      os << "{\"op\":\"IASetIndexBuffer\",\"buf\":" << ObjId(Arg(c, 1))
         << ",\"format\":" << uint32_t(Arg(c, 2))
         << ",\"offset\":" << uint32_t(Arg(c, 3)) << "}";
      RecordFrameEvent(os.str());
    }
    ComEntry* e = EntryFast(Arg(c, 1));
    g_draw_state.ib_entry = e;
    g_draw_state.ib_fmt = DXGI_FORMAT(uint32_t(Arg(c, 2)));
    g_draw_state.ib_offset = uint32_t(Arg(c, 3));
    ctx->IASetIndexBuffer(e ? static_cast<ID3D11Buffer*>(e->native) : nullptr,
                          g_draw_state.ib_fmt, g_draw_state.ib_offset);
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_draw_indexed_inst, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    g_draw_state.rtv0_untouched = false;
    if (PerfTimingEnabled()) g_prof_draw_calls.fetch_add(1, std::memory_order_relaxed);
    RecordMethod("ID3D11DeviceContext::DrawIndexedInstanced");
    if (RecordingFrame()) {
      std::ostringstream os;
      os << "{\"op\":\"DrawIndexedInstanced\",\"idx_count\":" << uint32_t(Arg(c, 1))
         << ",\"inst_count\":" << uint32_t(Arg(c, 2)) << "}";
      RecordFrameEvent(os.str());
    }
    ctx->DrawIndexedInstanced(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)),
                              uint32_t(Arg(c, 3)), int32_t(Arg(c, 4)),
                              uint32_t(Arg(c, 5)));
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_draw_inst, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    g_draw_state.rtv0_untouched = false;
    if (PerfTimingEnabled()) g_prof_draw_calls.fetch_add(1, std::memory_order_relaxed);
    RecordMethod("ID3D11DeviceContext::DrawInstanced");
    if (RecordingFrame()) {
      std::ostringstream os;
      os << "{\"op\":\"DrawInstanced\",\"vtx_count\":" << uint32_t(Arg(c, 1))
         << ",\"inst_count\":" << uint32_t(Arg(c, 2)) << "}";
      RecordFrameEvent(os.str());
    }
    ctx->DrawInstanced(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)),
                       uint32_t(Arg(c, 3)), uint32_t(Arg(c, 4)));
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_gs_set_cb, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  SmallUnwrap<ID3D11Buffer> arr(Arg(c, 3), uint32_t(Arg(c, 2)));
  ctx->GSSetConstantBuffers(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)), arr.data);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_gs_set_shader, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->GSSetShader(Unwrap<ID3D11GeometryShader>(Arg(c, 1)), nullptr, 0);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_ia_set_topo, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    RecordMethod("ID3D11DeviceContext::IASetPrimitiveTopology");
    if (RecordingFrame())
      RecordFrameEvent("{\"op\":\"IASetPrimitiveTopology\",\"topo\":" + std::to_string(uint32_t(Arg(c, 1))) + "}");
    g_draw_state.topo = D3D11_PRIMITIVE_TOPOLOGY(uint32_t(Arg(c, 1)));
    ctx->IASetPrimitiveTopology(g_draw_state.topo);
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_vs_set_srv, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  SmallUnwrap<ID3D11ShaderResourceView> arr(Arg(c, 3), uint32_t(Arg(c, 2)));
  ctx->VSSetShaderResources(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)), arr.data);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_vs_set_samp, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  SmallUnwrap<ID3D11SamplerState> arr(Arg(c, 3), uint32_t(Arg(c, 2)));
  ctx->VSSetSamplers(uint32_t(Arg(c, 1)), uint32_t(Arg(c, 2)), arr.data);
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
  if (PerfTimingEnabled()) g_prof_queries.fetch_add(1, std::memory_order_relaxed);
  return uint32_t(ctx->GetData(Unwrap<ID3D11Asynchronous>(Arg(c, 1)),
                               Arg(c, 2) ? GPtr(Arg(c, 2)) : nullptr,
                               uint32_t(Arg(c, 3)), uint32_t(Arg(c, 4))));
}
HLE64(kD3d11Dll, __d3d_ctx_om_set_rt, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  if (PerfTimingEnabled()) g_prof_rt_switches.fetch_add(1, std::memory_order_relaxed);
  uint32_t num = uint32_t(Arg(c, 1));
  gaddr rtvs_va = Arg(c, 2);
  RecordMethod("ID3D11DeviceContext::OMSetRenderTargets");
  if (RecordingFrame()) {
    std::ostringstream os;
    os << "{\"op\":\"OMSetRenderTargets\",\"rtvs\":" << ObjIdArrayJson(rtvs_va, num)
       << ",\"dsv\":" << ObjId(Arg(c, 3)) << "}";
    RecordFrameEvent(os.str());
  }
  SmallUnwrap<ID3D11RenderTargetView> rtvs(rtvs_va, num);
  auto* dsv = Unwrap<ID3D11DepthStencilView>(Arg(c, 3));
  g_draw_state.cur_num_rtvs = num;
  g_draw_state.cur_dsv = dsv;
  if (num == 1 && rtvs_va && rtvs.data[0]) {
    ComEntry* r0 = EntryFast(Rd64(rtvs_va));
    g_draw_state.cur_rtv0_entry = r0;
    g_draw_state.cur_rtv0 = rtvs.data[0];
    g_draw_state.cur_rtv0_w = r0 ? r0->rtv_w : 0u;
    g_draw_state.cur_rtv0_h = r0 ? r0->rtv_h : 0u;
    if (r0 && r0->rtv_just_cleared) {
      r0->rtv_just_cleared = false;
      g_draw_state.rtv0_untouched = false;
    } else {
      g_draw_state.rtv0_untouched = (r0 != nullptr && r0->rtv_w > 0 && r0->rtv_h > 0);
    }
  } else {
    g_draw_state.cur_rtv0_entry = nullptr;
    g_draw_state.cur_rtv0 = nullptr;
    g_draw_state.cur_rtv0_w = 0;
    g_draw_state.cur_rtv0_h = 0;
    g_draw_state.rtv0_untouched = false;
  }
  ctx->OMSetRenderTargets(num, rtvs.data, dsv);
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_om_set_blend, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (!ctx) return 0;
  RecordMethod("ID3D11DeviceContext::OMSetBlendState");
  if (RecordingFrame())
    RecordFrameEvent("{\"op\":\"OMSetBlendState\",\"id\":" + std::to_string(ObjId(Arg(c, 1))) + "}");
  if (Arg(c, 1) == 0) {
    g_draw_state.blend_full_overwrite = true;
    ctx->OMSetBlendState(nullptr,
                         Arg(c, 2) ? reinterpret_cast<const FLOAT*>(GPtr(Arg(c, 2))) : nullptr,
                         uint32_t(Arg(c, 3)));
  } else {
    ComEntry* e = EntryFast(Arg(c, 1));
    g_draw_state.blend_full_overwrite = e ? e->blend_full_overwrite : false;
    ctx->OMSetBlendState(e ? static_cast<ID3D11BlendState*>(e->native) : nullptr,
                         Arg(c, 2) ? reinterpret_cast<const FLOAT*>(GPtr(Arg(c, 2))) : nullptr,
                         uint32_t(Arg(c, 3)));
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_om_set_ds, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    RecordMethod("ID3D11DeviceContext::OMSetDepthStencilState");
    if (RecordingFrame()) {
      std::ostringstream os;
      os << "{\"op\":\"OMSetDepthStencilState\",\"id\":" << ObjId(Arg(c, 1))
         << ",\"stencil_ref\":" << uint32_t(Arg(c, 2)) << "}";
      RecordFrameEvent(os.str());
    }
    ComEntry* e = EntryFast(Arg(c, 1));
    g_draw_state.ds_disabled = (e && e->ds_disabled);
    ctx->OMSetDepthStencilState(e ? static_cast<ID3D11DepthStencilState*>(e->native) : nullptr,
                                uint32_t(Arg(c, 2)));
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_draw_auto, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    g_draw_state.rtv0_untouched = false;
    if (PerfTimingEnabled()) g_prof_draw_calls.fetch_add(1, std::memory_order_relaxed);
    RecordMethod("ID3D11DeviceContext::DrawAuto");
    ctx->DrawAuto();
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_rs_set_state, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    RecordMethod("ID3D11DeviceContext::RSSetState");
    if (RecordingFrame())
      RecordFrameEvent("{\"op\":\"RSSetState\",\"id\":" + std::to_string(ObjId(Arg(c, 1))) + "}");
    if (Arg(c, 1) == 0) {
      g_draw_state.rs_no_scissor = true;
      ctx->RSSetState(nullptr);
    } else {
      ComEntry* e = EntryFast(Arg(c, 1));
      g_draw_state.rs_no_scissor = e ? e->rs_no_scissor : false;
      ctx->RSSetState(e ? static_cast<ID3D11RasterizerState*>(e->native) : nullptr);
    }
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_rs_set_vp, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    RecordMethod("ID3D11DeviceContext::RSSetViewports");
    uint32_t count = uint32_t(Arg(c, 1));
    auto* vps = Arg(c, 2) ? reinterpret_cast<const D3D11_VIEWPORT*>(GPtr(Arg(c, 2))) : nullptr;
    g_draw_state.num_vps = (vps ? count : 0u);
    if (count > 0 && vps) g_draw_state.vp0 = vps[0];
    if (RecordingFrame() && count && vps) {
      std::ostringstream os;
      os << "{\"op\":\"RSSetViewports\",\"x\":" << vps[0].TopLeftX
         << ",\"y\":" << vps[0].TopLeftY
         << ",\"w\":" << vps[0].Width << ",\"h\":" << vps[0].Height << "}";
      RecordFrameEvent(os.str());
    }
    ctx->RSSetViewports(count, vps);
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_rs_set_scissor, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    RecordMethod("ID3D11DeviceContext::RSSetScissorRects");
    uint32_t count = uint32_t(Arg(c, 1));
    auto* rects = Arg(c, 2) ? reinterpret_cast<const D3D11_RECT*>(GPtr(Arg(c, 2))) : nullptr;
    g_draw_state.num_scissors = (rects ? count : 0u);
    if (count > 0 && rects) g_draw_state.scissor0 = rects[0];
    if (RecordingFrame() && count && rects) {
      std::ostringstream os;
      os << "{\"op\":\"RSSetScissorRects\",\"l\":" << rects[0].left
         << ",\"t\":" << rects[0].top
         << ",\"r\":" << rects[0].right << ",\"b\":" << rects[0].bottom << "}";
      RecordFrameEvent(os.str());
    }
    ctx->RSSetScissorRects(count, rects);
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_copy_subres, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    RecordMethod("ID3D11DeviceContext::CopySubresourceRegion");
    if (RecordingFrame()) {
      std::ostringstream os;
      os << "{\"op\":\"CopySubresourceRegion\",\"dst\":" << ObjId(Arg(c, 1))
         << ",\"src\":" << ObjId(Arg(c, 6)) << "}";
      RecordFrameEvent(os.str());
    }
    ctx->CopySubresourceRegion(
        Unwrap<ID3D11Resource>(Arg(c, 1)), uint32_t(Arg(c, 2)), uint32_t(Arg(c, 3)),
        uint32_t(Arg(c, 4)), uint32_t(Arg(c, 5)), Unwrap<ID3D11Resource>(Arg(c, 6)),
        uint32_t(Arg(c, 7)),
        Arg(c, 8) ? reinterpret_cast<const D3D11_BOX*>(GPtr(Arg(c, 8))) : nullptr);
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_copy_res, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    RecordMethod("ID3D11DeviceContext::CopyResource");
    if (RecordingFrame()) {
      std::ostringstream os;
      os << "{\"op\":\"CopyResource\",\"dst\":" << ObjId(Arg(c, 1))
         << ",\"src\":" << ObjId(Arg(c, 2)) << "}";
      RecordFrameEvent(os.str());
    }
    ctx->CopyResource(Unwrap<ID3D11Resource>(Arg(c, 1)),
                      Unwrap<ID3D11Resource>(Arg(c, 2)));
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_update_subres, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx && Arg(c, 4)) {
    RecordMethod("ID3D11DeviceContext::UpdateSubresource");
    if (RecordingFrame()) {
      std::ostringstream os;
      os << "{\"op\":\"UpdateSubresource\",\"dst\":" << ObjId(Arg(c, 1))
         << ",\"sub\":" << uint32_t(Arg(c, 2)) << "}";
      RecordFrameEvent(os.str());
    }
    auto* box = Arg(c, 3) ? reinterpret_cast<const D3D11_BOX*>(GPtr(Arg(c, 3))) : nullptr;
    ComEntry* dst_e = EntryFast(Arg(c, 1));
    if (dst_e && dst_e->kind == ComKind::D3dBuffer) {
      if (!box && dst_e->cached_byte_width > 0 && dst_e->cached_byte_width <= 65536u && Arg(c, 4)) {
        dst_e->static_buf_copy.resize(size_t(dst_e->cached_byte_width));
        std::memcpy(dst_e->static_buf_copy.data(), GPtr(Arg(c, 4)), size_t(dst_e->cached_byte_width));
      } else {
        dst_e->static_buf_copy.clear();
      }
    }
    ctx->UpdateSubresource(
        dst_e ? static_cast<ID3D11Resource*>(dst_e->native) : nullptr, uint32_t(Arg(c, 2)),
        box, GPtr(Arg(c, 4)), uint32_t(Arg(c, 5)), uint32_t(Arg(c, 6)));
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_clear_rtv, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx && Arg(c, 2)) {
    if (PerfTimingEnabled()) g_prof_clears.fetch_add(1, std::memory_order_relaxed);
    RecordMethod("ID3D11DeviceContext::ClearRenderTargetView");
    auto* rgba = reinterpret_cast<const FLOAT*>(GPtr(Arg(c, 2)));
    if (RecordingFrame()) {
      std::ostringstream os;
      os << "{\"op\":\"ClearRenderTargetView\",\"rtv\":" << ObjId(Arg(c, 1))
         << ",\"rgba\":[" << rgba[0] << "," << rgba[1] << "," << rgba[2] << "," << rgba[3] << "]}";
      RecordFrameEvent(os.str());
    }
    ComEntry* rtv_e = EntryFast(Arg(c, 1));
    auto* rtv = rtv_e ? static_cast<ID3D11RenderTargetView*>(rtv_e->native) : nullptr;
    if (rtv_e) rtv_e->rtv_just_cleared = true;
    if (rtv == g_draw_state.cur_rtv0) g_draw_state.rtv0_untouched = false;
    ctx->ClearRenderTargetView(rtv, rgba);
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_clear_dsv, kCdecl) {
  ProfileScope prof(g_prof_bridge_ns);
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    RecordMethod("ID3D11DeviceContext::ClearDepthStencilView");
    if (RecordingFrame()) {
      std::ostringstream os;
      os << "{\"op\":\"ClearDepthStencilView\",\"dsv\":" << ObjId(Arg(c, 1))
         << ",\"flags\":" << uint32_t(Arg(c, 2))
         << ",\"depth\":" << ArgF(c, 3) << "}";
      RecordFrameEvent(os.str());
    }
    ctx->ClearDepthStencilView(Unwrap<ID3D11DepthStencilView>(Arg(c, 1)),
                               uint32_t(Arg(c, 2)), ArgF(c, 3), uint8_t(Arg(c, 4)));
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_gen_mips, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) ctx->GenerateMips(Unwrap<ID3D11ShaderResourceView>(Arg(c, 1)));
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_resolve, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    RecordMethod("ID3D11DeviceContext::ResolveSubresource");
    if (RecordingFrame()) {
      std::ostringstream os;
      os << "{\"op\":\"ResolveSubresource\",\"dst\":" << ObjId(Arg(c, 1))
         << ",\"src\":" << ObjId(Arg(c, 3)) << ",\"fmt\":" << uint32_t(Arg(c, 5)) << "}";
      RecordFrameEvent(os.str());
    }
    ctx->ResolveSubresource(Unwrap<ID3D11Resource>(Arg(c, 1)), uint32_t(Arg(c, 2)),
                            Unwrap<ID3D11Resource>(Arg(c, 3)), uint32_t(Arg(c, 4)),
                            DXGI_FORMAT(uint32_t(Arg(c, 5))));
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_clear_state, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    g_draw_state = DrawState{};
    ctx->ClearState();
  }
  return 0;
}
HLE64(kD3d11Dll, __d3d_ctx_flush, kCdecl) {
  auto* ctx = Unwrap<ID3D11DeviceContext>(Arg(c, 0));
  if (ctx) {
    if (PerfTimingEnabled()) g_prof_flushes.fetch_add(1, std::memory_order_relaxed);
    ctx->Flush();
  }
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
  if (SUCCEEDED(hr) && dev) RecordGpuVendor(dev);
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
  if (SUCCEEDED(hr) && dev) RecordGpuVendor(dev);
  if (pp_sc) Wr64(pp_sc, (SUCCEEDED(hr) && sc) ? WrapCom(sc, ComKind::DxgiSwapChain) : 0);
  if (pp_dev) Wr64(pp_dev, (SUCCEEDED(hr) && dev) ? WrapCom(dev, ComKind::D3dDevice) : 0);
  if (p_fl && SUCCEEDED(hr)) Wr32(p_fl, uint32_t(out_fl));
  if (pp_ctx) Wr64(pp_ctx, (SUCCEEDED(hr) && ctx) ? WrapCom(ctx, ComKind::D3dContext) : 0);
  if (SUCCEEDED(hr) && sc && sc_desc_va) {
    g_sc_w.store(sc_desc.BufferDesc.Width, std::memory_order_relaxed);
    g_sc_h.store(sc_desc.BufferDesc.Height, std::memory_order_relaxed);
    std::fprintf(stderr, "[dxgi] SwapChain %ux%u (fmt=%u)\n",
                 sc_desc.BufferDesc.Width, sc_desc.BufferDesc.Height,
                 uint32_t(sc_desc.BufferDesc.Format));
  }
  if (SUCCEEDED(hr) && sc && sc_desc_va && ManifestActive()) {
    RecordMethod("d3d11!D3D11CreateDeviceAndSwapChain");
    std::ostringstream os;
    os << "{\"width\":" << sc_desc.BufferDesc.Width << ",\"height\":" << sc_desc.BufferDesc.Height
       << ",\"format\":" << uint32_t(sc_desc.BufferDesc.Format)
       << ",\"buffer_count\":" << sc_desc.BufferCount << "}";
    std::lock_guard<std::recursive_mutex> l(g_mu);
    g_manifest_swapchain = os.str();
  }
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

  std::vector<std::pair<std::string, std::string>> macro_pairs;
  if (defines_va) {
    for (size_t i = 0; i < 256; ++i) {
      WinD3dShaderMacro wm{};
      std::memcpy(&wm, GPtr(defines_va + i * sizeof(wm)), sizeof(wm));
      if (!wm.name) break;
      macro_pairs.emplace_back(
          reinterpret_cast<const char*>(GPtr(wm.name)),
          wm.definition ? reinterpret_cast<const char*>(GPtr(wm.definition)) : "");
    }
  }

  const void* src_ptr = GPtr(src_va);
  const uint64_t src_hash = spel2::HashHlslSource(src_ptr, src_size);
  const uint64_t cache_key = spel2::ComputeShaderCacheKey(src_hash, entry, target, macro_pairs);
  if (const auto* cached = GetDxbcCache().Find(cache_key)) {
    g_shader_cache_hits.fetch_add(1, std::memory_order_relaxed);
    gaddr blob = WrapBlob(cached->data(), cached->size());
    if (ManifestActive()) {
      RecordMethod("d3dcompiler_47!D3DCompile");
      std::lock_guard<std::recursive_mutex> l(g_mu);
      auto it = g_by_guest.find(blob);
      if (it != g_by_guest.end() && it->second->blob_buf) {
        g_blob_shader_meta[it->second->blob_buf] = {
            entry, target, cached->size(), Fnv1a64(cached->data(), cached->size())};
      }
    }
    Wr64(pp_code, blob);
    if (VerboseShaders()) {
      std::fprintf(stderr, "[d3dcompiler] D3DCompile(%s, %s, %s) -> %zu bytes DXBC [CACHE HIT]\n",
                   src_name.c_str(), entry.c_str(), target.c_str(), cached->size());
    }
    return kSOk;
  }

  g_shader_cache_misses.fetch_add(1, std::memory_order_relaxed);
  if (NoRuntimeD3dCompiler()) {
    std::fprintf(stderr,
                 "[d3dcompiler] CACHE MISS (%s, %s, %s, src_size=%zu, src_hash=0x%016llx) with runtime D3DCompile disabled\n",
                 src_name.c_str(), entry.c_str(), target.c_str(), src_size,
                 static_cast<unsigned long long>(src_hash));
    return kEFail;
  }

#ifndef SPEL2_DISABLE_RUNTIME_D3DCOMPILER
  std::vector<vkd3d_shader_macro> macros;
  macros.reserve(macro_pairs.size());
  for (const auto& [name, def] : macro_pairs) {
    macros.push_back({name.c_str(), def.c_str()});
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
  info.source.code = src_ptr;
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
  gaddr blob = WrapBlob(out_code.code, out_code.size);
  if (ManifestActive()) {
    RecordMethod("d3dcompiler_47!D3DCompile");
    std::lock_guard<std::recursive_mutex> l(g_mu);
    auto it = g_by_guest.find(blob);
    if (it != g_by_guest.end() && it->second->blob_buf) {
      g_blob_shader_meta[it->second->blob_buf] = {
          entry, target, out_code.size, Fnv1a64(out_code.code, out_code.size)};
    }
  }
  Wr64(pp_code, blob);
  if (VerboseShaders()) {
    std::fprintf(stderr, "[d3dcompiler] D3DCompile(%s, %s, %s) -> %zu bytes DXBC\n",
                 src_name.c_str(), entry.c_str(), target.c_str(), out_code.size);
  }
  vkd3d_shader_free_shader_code(&out_code);
  return kSOk;
#else
  return kEFail;
#endif
}

}  // namespace
}  // namespace recomp::hle

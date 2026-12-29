// Clean-room dynamic FMOD Studio / Core bridge for Spelunky 2 (M4).
//
// Dynamically loads user-supplied libfmod.so / libfmodstudio.so at runtime
// via dlopen (never bundling proprietary FMOD binaries). When the SDK is
// not mounted under /input/fmod, falls back cleanly to a silent null backend
// so headless bringup and CI smoke tests succeed without proprietary files.
//
// Covers all 18 fmodstudio.dll and 3 fmod.dll C++ mangled imports from
// metadata/symbols/imports.tsv.

#include <dlfcn.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "runtime/log.h"
#include "win32/hle.h"
#include "win32/kernel32_state.h"
#include "win32/process.h"

namespace recomp::hle {
namespace {

constexpr const char* kStudioDll = "fmodstudio.dll";
constexpr const char* kCoreDll = "fmod.dll";

constexpr uint32_t kFmodOk = 0;
constexpr uint32_t kFmodErrNotReady = 36;
constexpr uint32_t kFmodStudioPlaybackStopped = 2;

struct WinFmodParameterId {
  uint32_t data1;
  uint32_t data2;
};
static_assert(sizeof(WinFmodParameterId) == 8);
static_assert(offsetof(WinFmodParameterId, data2) == 4);

struct WinFmodGuid {
  uint32_t data1;
  uint16_t data2;
  uint16_t data3;
  uint8_t data4[8];
};
static_assert(sizeof(WinFmodGuid) == 16);

// FMOD 2.00/2.01 FMOD_STUDIO_PARAMETER_DESCRIPTION layout on Win64.
struct WinFmodParameterDesc {
  gaddr name;
  WinFmodParameterId id;
  float minimum;
  float maximum;
  float defaultvalue;
  int32_t type;
  uint32_t flags;
  WinFmodGuid guid;
};
static_assert(sizeof(WinFmodParameterDesc) == 56);
static_assert(offsetof(WinFmodParameterDesc, id) == 8);
static_assert(offsetof(WinFmodParameterDesc, minimum) == 16);
static_assert(offsetof(WinFmodParameterDesc, maximum) == 20);
static_assert(offsetof(WinFmodParameterDesc, defaultvalue) == 24);
static_assert(offsetof(WinFmodParameterDesc, type) == 28);
static_assert(offsetof(WinFmodParameterDesc, flags) == 32);

struct NativeFmodParameterDesc {
  const char* name;
  WinFmodParameterId id;
  float minimum;
  float maximum;
  float defaultvalue;
  int32_t type;
  uint32_t flags;
  WinFmodGuid guid;
};
static_assert(offsetof(NativeFmodParameterDesc, id) == 8);
static_assert(offsetof(NativeFmodParameterDesc, flags) == 32);

using FnStudioSystemCreate = int (*)(void**, uint32_t);
using FnStudioSystemInitialize = int (*)(void*, int, uint32_t, uint32_t, void*);
using FnStudioSystemGetCoreSystem = int (*)(void*, void**);
using FnStudioSystemLoadBankFile = int (*)(void*, const char*, uint32_t, void**);
using FnStudioSystemLoadBankMemory = int (*)(void*, const char*, int, int, uint32_t, void**);
using FnStudioSystemGetEvent = int (*)(void*, const char*, void**);
using FnStudioSystemGetBus = int (*)(void*, const char*, void**);
using FnStudioSystemUpdate = int (*)(void*);
using FnEventDescCreateInstance = int (*)(void*, void**);
using FnEventDescGetParamDescByName = int (*)(void*, const char*, NativeFmodParameterDesc*);
using FnEventInstStart = int (*)(void*);
using FnEventInstStop = int (*)(void*, int);
using FnEventInstKeyOff = int (*)(void*);
using FnEventInstRelease = int (*)(void*);
using FnEventInstGetPlaybackState = int (*)(void*, int*);
using FnEventInstSetParamById = int (*)(void*, WinFmodParameterId, float, int);
using FnBusSetMute = int (*)(void*, int);
using FnBusSetVolume = int (*)(void*, float);
using FnCoreGetAdvSettings = int (*)(void*, void*);
using FnCoreSetAdvSettings = int (*)(void*, void*);
using FnCoreSetSoftwareFormat = int (*)(void*, int, int, int);
using FnCoreSetOutput = int (*)(void*, int);
using FnCoreMixerSuspend = int (*)(void*);
using FnCoreMixerResume = int (*)(void*);

struct FmodApi {
  bool init_attempted = false;
  bool loaded = false;
  void* lib_core = nullptr;
  void* lib_studio = nullptr;

  FnStudioSystemCreate studio_create = nullptr;
  FnStudioSystemInitialize studio_init = nullptr;
  FnStudioSystemGetCoreSystem studio_get_core = nullptr;
  FnStudioSystemLoadBankFile studio_load_bank_file = nullptr;
  FnStudioSystemLoadBankMemory studio_load_bank_mem = nullptr;
  FnStudioSystemGetEvent studio_get_event = nullptr;
  FnStudioSystemGetBus studio_get_bus = nullptr;
  FnStudioSystemUpdate studio_update = nullptr;
  FnEventDescCreateInstance evdesc_create_inst = nullptr;
  FnEventDescGetParamDescByName evdesc_get_param = nullptr;
  FnEventInstStart evinst_start = nullptr;
  FnEventInstStop evinst_stop = nullptr;
  FnEventInstKeyOff evinst_key_off = nullptr;
  FnEventInstRelease evinst_release = nullptr;
  FnEventInstGetPlaybackState evinst_get_state = nullptr;
  FnEventInstSetParamById evinst_set_param_id = nullptr;
  FnBusSetMute bus_set_mute = nullptr;
  FnBusSetVolume bus_set_volume = nullptr;
  FnCoreGetAdvSettings core_get_adv = nullptr;
  FnCoreSetAdvSettings core_set_adv = nullptr;
  FnCoreSetSoftwareFormat core_set_sw_fmt = nullptr;
  FnCoreSetOutput core_set_output = nullptr;
  FnCoreMixerSuspend core_mixer_suspend = nullptr;
  FnCoreMixerResume core_mixer_resume = nullptr;
};

std::mutex g_mu;
FmodApi g_api;
void* g_core_system = nullptr;
bool g_audio_suspended = false;
std::unordered_map<gaddr, void*> g_guest_to_native;
std::unordered_map<void*, gaddr> g_native_to_guest;
std::unordered_map<gaddr, std::string> g_bus_paths;
std::unordered_map<gaddr, float> g_bus_last_vol;
std::unordered_map<gaddr, bool> g_bus_last_mute;
bool g_force_audio = false;

template <typename T>
bool LoadSym(void* lib, const char* name, T* out) {
  void* sym = dlsym(lib, name);
  if (!sym) {
    WarnF("[fmod] missing symbol %s\n", name);
    return false;
  }
  *out = reinterpret_cast<T>(sym);
  return true;
}

bool LoadFmodSymbols(void* lc, void* ls) {
  g_api.lib_core = lc;
  g_api.lib_studio = ls;
  bool ok = true;
  ok &= LoadSym(ls, "FMOD_Studio_System_Create", &g_api.studio_create);
  ok &= LoadSym(ls, "FMOD_Studio_System_Initialize", &g_api.studio_init);
  ok &= LoadSym(ls, "FMOD_Studio_System_GetCoreSystem", &g_api.studio_get_core);
  ok &= LoadSym(ls, "FMOD_Studio_System_LoadBankFile", &g_api.studio_load_bank_file);
  ok &= LoadSym(ls, "FMOD_Studio_System_LoadBankMemory", &g_api.studio_load_bank_mem);
  ok &= LoadSym(ls, "FMOD_Studio_System_GetEvent", &g_api.studio_get_event);
  ok &= LoadSym(ls, "FMOD_Studio_System_GetBus", &g_api.studio_get_bus);
  ok &= LoadSym(ls, "FMOD_Studio_System_Update", &g_api.studio_update);
  ok &= LoadSym(ls, "FMOD_Studio_EventDescription_CreateInstance", &g_api.evdesc_create_inst);
  ok &= LoadSym(ls, "FMOD_Studio_EventDescription_GetParameterDescriptionByName",
                &g_api.evdesc_get_param);
  ok &= LoadSym(ls, "FMOD_Studio_EventInstance_Start", &g_api.evinst_start);
  ok &= LoadSym(ls, "FMOD_Studio_EventInstance_Stop", &g_api.evinst_stop);
  ok &= LoadSym(ls, "FMOD_Studio_EventInstance_KeyOff", &g_api.evinst_key_off);
  ok &= LoadSym(ls, "FMOD_Studio_EventInstance_Release", &g_api.evinst_release);
  ok &= LoadSym(ls, "FMOD_Studio_EventInstance_GetPlaybackState", &g_api.evinst_get_state);
  ok &= LoadSym(ls, "FMOD_Studio_EventInstance_SetParameterByID", &g_api.evinst_set_param_id);
  ok &= LoadSym(ls, "FMOD_Studio_Bus_SetMute", &g_api.bus_set_mute);
  ok &= LoadSym(ls, "FMOD_Studio_Bus_SetVolume", &g_api.bus_set_volume);
  ok &= LoadSym(lc, "FMOD_System_GetAdvancedSettings", &g_api.core_get_adv);
  ok &= LoadSym(lc, "FMOD_System_SetAdvancedSettings", &g_api.core_set_adv);
  ok &= LoadSym(lc, "FMOD_System_SetSoftwareFormat", &g_api.core_set_sw_fmt);
  ok &= LoadSym(lc, "FMOD_System_SetOutput", &g_api.core_set_output);
  // Optional mixer lifecycle hooks (non-fatal if absent in older SDKs).
  g_api.core_mixer_suspend = reinterpret_cast<FnCoreMixerSuspend>(
      dlsym(lc, "FMOD_System_MixerSuspend"));
  g_api.core_mixer_resume = reinterpret_cast<FnCoreMixerResume>(
      dlsym(lc, "FMOD_System_MixerResume"));
  if (!ok) {
    dlclose(ls);
    dlclose(lc);
    g_api.lib_core = g_api.lib_studio = nullptr;
    return false;
  }
  return true;
}

#ifdef __ANDROID__
bool TryLoadByName(const char* core_name, const char* studio_name) {
  void* lc = dlopen(core_name, RTLD_NOW | RTLD_GLOBAL);
  if (!lc) {
    WarnF("[fmod] dlopen(%s) failed: %s\n", core_name, dlerror());
    return false;
  }
  void* ls = dlopen(studio_name, RTLD_NOW | RTLD_GLOBAL);
  if (!ls) {
    WarnF("[fmod] dlopen(%s) failed: %s\n", studio_name, dlerror());
    dlclose(lc);
    return false;
  }
  if (!LoadFmodSymbols(lc, ls)) return false;
  std::fprintf(stderr, "[fmod] loaded dynamic FMOD Studio (Android linker)\n");
  return true;
}
#endif

bool TryLoadPair(const std::filesystem::path& core_path,
                 const std::filesystem::path& studio_path) {
  if (!std::filesystem::is_regular_file(core_path) ||
      !std::filesystem::is_regular_file(studio_path)) {
    return false;
  }
  void* lc = dlopen(core_path.c_str(), RTLD_NOW | RTLD_GLOBAL);
  if (!lc) {
    WarnF("[fmod] dlopen(%s) failed: %s\n", core_path.c_str(), dlerror());
    return false;
  }
  void* ls = dlopen(studio_path.c_str(), RTLD_NOW | RTLD_GLOBAL);
  if (!ls) {
    WarnF("[fmod] dlopen(%s) failed: %s\n", studio_path.c_str(), dlerror());
    dlclose(lc);
    return false;
  }
  if (!LoadFmodSymbols(lc, ls)) return false;
  std::fprintf(stderr, "[fmod] loaded dynamic FMOD Studio from %s\n",
               studio_path.parent_path().c_str());
  return true;
}

void EnsureLoadedLocked() {
  if (g_api.init_attempted) return;
  g_api.init_attempted = true;
  if (const char* fa = std::getenv("SPEL2_FORCE_AUDIO")) {
    g_force_audio = std::strcmp(fa, "0") != 0;
  }

#ifdef __ANDROID__
  if (TryLoadByName("libfmod.so", "libfmodstudio.so")) {
    g_api.loaded = true;
    return;
  }
#endif

  std::vector<std::pair<std::filesystem::path, std::filesystem::path>> candidates;
  if (const char* dir = std::getenv("FMOD_LIB_DIR"); dir && *dir) {
    std::filesystem::path p(dir);
    candidates.push_back({p / "libfmod.so", p / "libfmodstudio.so"});
    candidates.push_back({p / "core/lib/x86_64/libfmod.so",
                          p / "studio/lib/x86_64/libfmodstudio.so"});
    candidates.push_back({p / "api/core/lib/x86_64/libfmod.so",
                          p / "api/studio/lib/x86_64/libfmodstudio.so"});
  }
  candidates.push_back({"/input/fmod/api/core/lib/x86_64/libfmod.so",
                        "/input/fmod/api/studio/lib/x86_64/libfmodstudio.so"});
  candidates.push_back({"/input/fmod/lib/x86_64/libfmod.so",
                        "/input/fmod/lib/x86_64/libfmodstudio.so"});
  candidates.push_back({"/input/fmod/libfmod.so",
                        "/input/fmod/libfmodstudio.so"});
  candidates.push_back({"build/fmod_linux/api/core/lib/x86_64/libfmod.so",
                        "build/fmod_linux/api/studio/lib/x86_64/libfmodstudio.so"});
  candidates.push_back({"/workspace/build/fmod_linux/api/core/lib/x86_64/libfmod.so",
                        "/workspace/build/fmod_linux/api/studio/lib/x86_64/libfmodstudio.so"});

  for (const auto& [core_p, studio_p] : candidates) {
    if (TryLoadPair(core_p, studio_p)) {
      g_api.loaded = true;
      return;
    }
  }
  std::fprintf(stderr, "[fmod] libfmodstudio.so not found; using silent null FMOD backend\n");
}

gaddr WrapHandleLocked(void* native) {
  if (!native) return 0;
  auto it = g_native_to_guest.find(native);
  if (it != g_native_to_guest.end()) return it->second;
  gaddr token = HeapAllocProcess(16, true);
  Wr64(token, 0x444F4D46ull);  // 'FMOD'
  g_guest_to_native[token] = native;
  g_native_to_guest[native] = token;
  return token;
}

gaddr AllocStubHandleLocked() {
  gaddr token = HeapAllocProcess(16, true);
  Wr64(token, 0x4C4C554E444F4D46ull);  // 'FMODNULL'
  g_guest_to_native[token] = nullptr;
  return token;
}

void* UnwrapHandleLocked(gaddr token) {
  auto it = g_guest_to_native.find(token);
  return it != g_guest_to_native.end() ? it->second : nullptr;
}

gaddr AllocGuestStr(const char* s) {
  if (!s) return 0;
  const size_t n = std::strlen(s) + 1;
  gaddr p = HeapAllocProcess(n, false);
  std::memcpy(GPtr(p), s, n);
  return p;
}

// ---- fmodstudio.dll ---------------------------------------------------------

// FMOD::Studio::System::create(System** system, unsigned int headerVersion)
HLE_NAMED_X(kStudioDll,
            "?create@System@Studio@FMOD@@SA?AW4FMOD_RESULT@@PEAPEAV123@I@Z",
            fmod_studio_system_create, kCdecl, true) {
  const gaddr out = Arg(c, 0);
  const uint32_t ver = uint32_t(Arg(c, 1));
  if (!out) return kFmodErrNotReady;
  std::lock_guard<std::mutex> l(g_mu);
  EnsureLoadedLocked();
  if (!g_api.loaded) {
    Wr64(out, AllocStubHandleLocked());
    return kFmodOk;
  }
  void* sys = nullptr;
  int r = g_api.studio_create(&sys, ver);
  if (r == 25 /* FMOD_ERR_HEADER_MISMATCH */) {
    for (uint32_t patch = 0; patch <= 255; ++patch) {
      uint32_t try_ver = (ver & 0xFFFFFF00u) | patch;
      if (try_ver == ver) continue;
      if (g_api.studio_create(&sys, try_ver) == 0) {
        std::fprintf(stderr,
                     "[fmod] matched loaded SDK headerVersion 0x%08X (guest requested 0x%08X)\n",
                     try_ver, ver);
        r = 0;
        break;
      }
    }
  }
  Wr64(out, r == 0 ? WrapHandleLocked(sys) : 0);
  return uint32_t(r);
}

// FMOD::Studio::System::initialize(int maxchannels, uint32 studioflags, uint32 flags, void* extra)
HLE_NAMED_X(kStudioDll,
            "?initialize@System@Studio@FMOD@@QEAA?AW4FMOD_RESULT@@HIIPEAX@Z",
            fmod_studio_system_initialize, kCdecl, true) {
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) return kFmodOk;
  void* sys = UnwrapHandleLocked(Arg(c, 0));
  if (!sys) return kFmodErrNotReady;
  void* extra = Arg(c, 4) ? GPtr(Arg(c, 4)) : nullptr;
  const char* drv = std::getenv("SDL_AUDIODRIVER");
  if (drv && std::strcmp(drv, "dummy") == 0) {
    void* core = nullptr;
    if (g_api.studio_get_core(sys, &core) == 0 && core) {
      g_api.core_set_output(core, 1 /* FMOD_OUTPUTTYPE_NOSOUND */);
      std::fprintf(stderr, "[fmod] SDL_AUDIODRIVER=dummy; using FMOD_OUTPUTTYPE_NOSOUND\n");
    }
  }
  int r = g_api.studio_init(sys, int(Arg(c, 1)), uint32_t(Arg(c, 2)),
                            uint32_t(Arg(c, 3)), extra);
  if (r == 50 /* FMOD_ERR_OUTPUT_FORMAT */ || r == 51 /* FMOD_ERR_OUTPUT_INIT */) {
    WarnF("[fmod] Studio::System::initialize returned %d; falling back to FMOD_OUTPUTTYPE_NOSOUND\n", r);
    void* core = nullptr;
    if (g_api.studio_get_core(sys, &core) == 0 && core) {
      g_api.core_set_output(core, 1 /* FMOD_OUTPUTTYPE_NOSOUND */);
      r = g_api.studio_init(sys, int(Arg(c, 1)), uint32_t(Arg(c, 2)),
                            uint32_t(Arg(c, 3)), extra);
    }
  }
  if (r == 0) {
    void* core = nullptr;
    if (g_api.studio_get_core(sys, &core) == 0 && core) {
      g_core_system = core;
      if (g_audio_suspended && g_api.core_mixer_suspend) {
        g_api.core_mixer_suspend(g_core_system);
      }
    }
  }
  return uint32_t(r);
}

extern "C" void spel2_fmod_set_suspended(bool suspended) {
  std::lock_guard<std::mutex> l(g_mu);
  if (g_audio_suspended == suspended) return;
  g_audio_suspended = suspended;
  if (!g_api.loaded || !g_core_system) return;
  if (suspended) {
    if (g_api.core_mixer_suspend) g_api.core_mixer_suspend(g_core_system);
  } else {
    if (g_api.core_mixer_resume) g_api.core_mixer_resume(g_core_system);
  }
}

// FMOD::Studio::System::getCoreSystem(FMOD::System** system) const
HLE_NAMED_X(kStudioDll,
            "?getCoreSystem@System@Studio@FMOD@@QEBA?AW4FMOD_RESULT@@PEAPEAV13@@Z",
            fmod_studio_system_get_core, kCdecl, true) {
  const gaddr out = Arg(c, 1);
  if (!out) return kFmodErrNotReady;
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) {
    Wr64(out, AllocStubHandleLocked());
    return kFmodOk;
  }
  void* sys = UnwrapHandleLocked(Arg(c, 0));
  if (!sys) return kFmodErrNotReady;
  void* core = nullptr;
  int r = g_api.studio_get_core(sys, &core);
  if (r == 0 && core) {
    g_core_system = core;
    if (g_audio_suspended && g_api.core_mixer_suspend) {
      g_api.core_mixer_suspend(g_core_system);
    }
  }
  Wr64(out, r == 0 ? WrapHandleLocked(core) : 0);
  return uint32_t(r);
}

// FMOD::Studio::System::loadBankFile(const char* filename, uint32 flags, Bank** bank) const
HLE_NAMED_X(kStudioDll,
            "?loadBankFile@System@Studio@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDIPEAPEAVBank@23@@Z",
            fmod_studio_system_load_bank_file, kCdecl, true) {
  const gaddr out = Arg(c, 3);
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) {
    if (out) Wr64(out, AllocStubHandleLocked());
    return kFmodOk;
  }
  void* sys = UnwrapHandleLocked(Arg(c, 0));
  if (!sys) return kFmodErrNotReady;
  std::string path = HostPath(GStr(Arg(c, 1)));
  void* bank = nullptr;
  int r = g_api.studio_load_bank_file(sys, path.c_str(), uint32_t(Arg(c, 2)), &bank);
  if (out) Wr64(out, r == 0 ? WrapHandleLocked(bank) : 0);
  return uint32_t(r);
}

// FMOD::Studio::System::loadBankMemory(const char* buffer, int length, mode, flags, Bank** bank)
HLE_NAMED_X(kStudioDll,
            "?loadBankMemory@System@Studio@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDHW4FMOD_STUDIO_LOAD_MEMORY_MODE@@IPEAPEAVBank@23@@Z",
            fmod_studio_system_load_bank_memory, kCdecl, true) {
  const gaddr buf = Arg(c, 1);
  const int len = int(Arg(c, 2));
  const int mode = int(Arg(c, 3));
  const uint32_t flags = uint32_t(Arg(c, 4));
  const gaddr out = Arg(c, 5);
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) {
    if (out) Wr64(out, AllocStubHandleLocked());
    return kFmodOk;
  }
  void* sys = UnwrapHandleLocked(Arg(c, 0));
  if (!sys) return kFmodErrNotReady;
  void* bank = nullptr;
  int r = g_api.studio_load_bank_mem(sys, buf ? reinterpret_cast<const char*>(GPtr(buf)) : nullptr,
                                     len, mode, flags, &bank);
  if (out) Wr64(out, r == 0 ? WrapHandleLocked(bank) : 0);
  return uint32_t(r);
}

// FMOD::Studio::System::getEvent(const char* path, EventDescription** event) const
HLE_NAMED_X(kStudioDll,
            "?getEvent@System@Studio@FMOD@@QEBA?AW4FMOD_RESULT@@PEBDPEAPEAVEventDescription@23@@Z",
            fmod_studio_system_get_event, kCdecl, true) {
  const gaddr out = Arg(c, 2);
  if (!out) return kFmodErrNotReady;
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) {
    Wr64(out, AllocStubHandleLocked());
    return kFmodOk;
  }
  void* sys = UnwrapHandleLocked(Arg(c, 0));
  if (!sys) return kFmodErrNotReady;
  void* ev = nullptr;
  int r = g_api.studio_get_event(sys, GStr(Arg(c, 1)).c_str(), &ev);
  Wr64(out, r == 0 ? WrapHandleLocked(ev) : 0);
  return uint32_t(r);
}

// FMOD::Studio::System::getBus(const char* path, Bus** bus) const
HLE_NAMED_X(kStudioDll,
            "?getBus@System@Studio@FMOD@@QEBA?AW4FMOD_RESULT@@PEBDPEAPEAVBus@23@@Z",
            fmod_studio_system_get_bus, kCdecl, true) {
  const gaddr out = Arg(c, 2);
  if (!out) return kFmodErrNotReady;
  const std::string path = Arg(c, 1) ? GStr(Arg(c, 1)) : "";
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) {
    gaddr tok = AllocStubHandleLocked();
    g_bus_paths[tok] = path;
    Wr64(out, tok);
    return kFmodOk;
  }
  void* sys = UnwrapHandleLocked(Arg(c, 0));
  if (!sys) return kFmodErrNotReady;
  void* bus = nullptr;
  int r = g_api.studio_get_bus(sys, path.c_str(), &bus);
  gaddr tok = (r == 0) ? WrapHandleLocked(bus) : 0;
  if (tok) g_bus_paths[tok] = path;
  Wr64(out, tok);
  return uint32_t(r);
}

// FMOD::Studio::System::update()
HLE_NAMED_X(kStudioDll,
            "?update@System@Studio@FMOD@@QEAA?AW4FMOD_RESULT@@XZ",
            fmod_studio_system_update, kCdecl, true) {
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) return kFmodOk;
  void* sys = UnwrapHandleLocked(Arg(c, 0));
  return sys ? uint32_t(g_api.studio_update(sys)) : kFmodErrNotReady;
}

// FMOD::Studio::EventDescription::createInstance(EventInstance** instance) const
HLE_NAMED_X(kStudioDll,
            "?createInstance@EventDescription@Studio@FMOD@@QEBA?AW4FMOD_RESULT@@PEAPEAVEventInstance@23@@Z",
            fmod_studio_evdesc_create_instance, kCdecl, true) {
  const gaddr out = Arg(c, 1);
  if (!out) return kFmodErrNotReady;
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) {
    Wr64(out, AllocStubHandleLocked());
    return kFmodOk;
  }
  void* ev = UnwrapHandleLocked(Arg(c, 0));
  if (!ev) return kFmodErrNotReady;
  void* inst = nullptr;
  int r = g_api.evdesc_create_inst(ev, &inst);
  Wr64(out, r == 0 ? WrapHandleLocked(inst) : 0);
  return uint32_t(r);
}

// FMOD::Studio::EventDescription::getParameterDescriptionByName(const char* name, FMOD_STUDIO_PARAMETER_DESCRIPTION* desc) const
HLE_NAMED_X(kStudioDll,
            "?getParameterDescriptionByName@EventDescription@Studio@FMOD@@QEBA?AW4FMOD_RESULT@@PEBDPEAUFMOD_STUDIO_PARAMETER_DESCRIPTION@@@Z",
            fmod_studio_evdesc_get_param_desc_by_name, kCdecl, true) {
  const gaddr out = Arg(c, 2);
  if (!out) return kFmodErrNotReady;
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) {
    std::memset(GPtr(out), 0, sizeof(WinFmodParameterDesc));
    return kFmodOk;
  }
  void* ev = UnwrapHandleLocked(Arg(c, 0));
  if (!ev) return kFmodErrNotReady;
  NativeFmodParameterDesc nd{};
  int r = g_api.evdesc_get_param(ev, GStr(Arg(c, 1)).c_str(), &nd);
  if (r == 0) {
    WinFmodParameterDesc wd{};
    wd.name = AllocGuestStr(nd.name);
    wd.id = nd.id;
    wd.minimum = nd.minimum;
    wd.maximum = nd.maximum;
    wd.defaultvalue = nd.defaultvalue;
    wd.type = nd.type;
    wd.flags = nd.flags;
    wd.guid = nd.guid;
    std::memcpy(GPtr(out), &wd, sizeof(wd));
  }
  return uint32_t(r);
}

// FMOD::Studio::EventInstance::start()
HLE_NAMED_X(kStudioDll,
            "?start@EventInstance@Studio@FMOD@@QEAA?AW4FMOD_RESULT@@XZ",
            fmod_studio_evinst_start, kCdecl, true) {
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) return kFmodOk;
  void* inst = UnwrapHandleLocked(Arg(c, 0));
  return inst ? uint32_t(g_api.evinst_start(inst)) : kFmodErrNotReady;
}

// FMOD::Studio::EventInstance::stop(FMOD_STUDIO_STOP_MODE mode)
HLE_NAMED_X(kStudioDll,
            "?stop@EventInstance@Studio@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_STUDIO_STOP_MODE@@@Z",
            fmod_studio_evinst_stop, kCdecl, true) {
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) return kFmodOk;
  void* inst = UnwrapHandleLocked(Arg(c, 0));
  return inst ? uint32_t(g_api.evinst_stop(inst, int(Arg(c, 1)))) : kFmodErrNotReady;
}

// FMOD::Studio::EventInstance::keyOff()
HLE_NAMED_X(kStudioDll,
            "?keyOff@EventInstance@Studio@FMOD@@QEAA?AW4FMOD_RESULT@@XZ",
            fmod_studio_evinst_key_off, kCdecl, true) {
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) return kFmodOk;
  void* inst = UnwrapHandleLocked(Arg(c, 0));
  return inst ? uint32_t(g_api.evinst_key_off(inst)) : kFmodErrNotReady;
}

// FMOD::Studio::EventInstance::release()
HLE_NAMED_X(kStudioDll,
            "?release@EventInstance@Studio@FMOD@@QEAA?AW4FMOD_RESULT@@XZ",
            fmod_studio_evinst_release, kCdecl, true) {
  const gaddr tok = Arg(c, 0);
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) return kFmodOk;
  void* inst = UnwrapHandleLocked(tok);
  if (!inst) return kFmodErrNotReady;
  int r = g_api.evinst_release(inst);
  g_guest_to_native.erase(tok);
  g_native_to_guest.erase(inst);
  HeapFreeProcess(tok);
  return uint32_t(r);
}

// FMOD::Studio::EventInstance::getPlaybackState(FMOD_STUDIO_PLAYBACK_STATE* state) const
HLE_NAMED_X(kStudioDll,
            "?getPlaybackState@EventInstance@Studio@FMOD@@QEBA?AW4FMOD_RESULT@@PEAW4FMOD_STUDIO_PLAYBACK_STATE@@@Z",
            fmod_studio_evinst_get_playback_state, kCdecl, true) {
  const gaddr out = Arg(c, 1);
  if (!out) return kFmodErrNotReady;
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) {
    Wr32(out, kFmodStudioPlaybackStopped);
    return kFmodOk;
  }
  void* inst = UnwrapHandleLocked(Arg(c, 0));
  if (!inst) return kFmodErrNotReady;
  int state = 0;
  int r = g_api.evinst_get_state(inst, &state);
  Wr32(out, uint32_t(state));
  return uint32_t(r);
}

// FMOD::Studio::EventInstance::setParameterByID(FMOD_STUDIO_PARAMETER_ID id, float value, bool ignoreseekspeed)
HLE_NAMED_X(kStudioDll,
            "?setParameterByID@EventInstance@Studio@FMOD@@QEAA?AW4FMOD_RESULT@@UFMOD_STUDIO_PARAMETER_ID@@M_N@Z",
            fmod_studio_evinst_set_param_by_id, kCdecl, true) {
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) return kFmodOk;
  void* inst = UnwrapHandleLocked(Arg(c, 0));
  if (!inst) return kFmodErrNotReady;
  const uint64_t raw_id = Arg(c, 1);
  WinFmodParameterId id{uint32_t(raw_id), uint32_t(raw_id >> 32)};
  const float val = ArgF(c, 2);
  const int ignore = Arg(c, 3) ? 1 : 0;
  return uint32_t(g_api.evinst_set_param_id(inst, id, val, ignore));
}

// FMOD::Studio::Bus::setMute(bool mute)
HLE_NAMED_X(kStudioDll,
            "?setMute@Bus@Studio@FMOD@@QEAA?AW4FMOD_RESULT@@_N@Z",
            fmod_studio_bus_set_mute, kCdecl, true) {
  const gaddr tok = Arg(c, 0);
  bool mute = (Arg(c, 1) & 0xFF) != 0;
  std::lock_guard<std::mutex> l(g_mu);
  auto it = g_bus_paths.find(tok);
  const char* name = (it != g_bus_paths.end()) ? it->second.c_str() : "?";
  if (g_force_audio && mute) {
    std::fprintf(stderr, "[fmod] SPEL2_FORCE_AUDIO: overriding mute on bus '%s'\n", name);
    mute = false;
  }
  auto mit = g_bus_last_mute.find(tok);
  if (mit == g_bus_last_mute.end() || mit->second != mute) {
    g_bus_last_mute[tok] = mute;
    std::fprintf(stderr, "[fmod] bus '%s' setMute(%s)\n", name, mute ? "true" : "false");
  }
  if (!g_api.loaded) return kFmodOk;
  void* bus = UnwrapHandleLocked(tok);
  return bus ? uint32_t(g_api.bus_set_mute(bus, mute ? 1 : 0)) : kFmodErrNotReady;
}

// FMOD::Studio::Bus::setVolume(float volume)
HLE_NAMED_X(kStudioDll,
            "?setVolume@Bus@Studio@FMOD@@QEAA?AW4FMOD_RESULT@@M@Z",
            fmod_studio_bus_set_volume, kCdecl, true) {
  const gaddr tok = Arg(c, 0);
  float vol = ArgF(c, 1);
  std::lock_guard<std::mutex> l(g_mu);
  auto it = g_bus_paths.find(tok);
  const char* name = (it != g_bus_paths.end()) ? it->second.c_str() : "?";
  if (g_force_audio && vol <= 0.0f) {
    std::fprintf(stderr, "[fmod] SPEL2_FORCE_AUDIO: overriding 0.0 volume on bus '%s' -> 1.0\n",
                 name);
    vol = 1.0f;
  }
  auto vit = g_bus_last_vol.find(tok);
  if (vit == g_bus_last_vol.end() || vit->second != vol) {
    g_bus_last_vol[tok] = vol;
    std::fprintf(stderr, "[fmod] bus '%s' setVolume(%.3f)\n", name, vol);
  }
  if (!g_api.loaded) return kFmodOk;
  void* bus = UnwrapHandleLocked(tok);
  return bus ? uint32_t(g_api.bus_set_volume(bus, vol)) : kFmodErrNotReady;
}

// ---- fmod.dll ---------------------------------------------------------------

// FMOD::System::getAdvancedSettings(FMOD_ADVANCEDSETTINGS* settings)
HLE_NAMED_X(kCoreDll,
            "?getAdvancedSettings@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEAUFMOD_ADVANCEDSETTINGS@@@Z",
            fmod_core_get_adv_settings, kCdecl, true) {
  const gaddr settings = Arg(c, 1);
  if (!settings) return kFmodErrNotReady;
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) return kFmodOk;
  void* sys = UnwrapHandleLocked(Arg(c, 0));
  if (!sys) return kFmodErrNotReady;
  const uint32_t cb = Rd32(settings);
  if (cb == 0 || cb > 4096) return kFmodErrNotReady;
  std::vector<uint8_t> buf(cb, 0);
  std::memcpy(buf.data(), GPtr(settings), cb);
  int r = g_api.core_get_adv(sys, buf.data());
  if (r == 0) std::memcpy(GPtr(settings), buf.data(), cb);
  return uint32_t(r);
}

// FMOD::System::setAdvancedSettings(FMOD_ADVANCEDSETTINGS* settings)
HLE_NAMED_X(kCoreDll,
            "?setAdvancedSettings@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEAUFMOD_ADVANCEDSETTINGS@@@Z",
            fmod_core_set_adv_settings, kCdecl, true) {
  const gaddr settings = Arg(c, 1);
  if (!settings) return kFmodErrNotReady;
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) return kFmodOk;
  void* sys = UnwrapHandleLocked(Arg(c, 0));
  if (!sys) return kFmodErrNotReady;
  const uint32_t cb = Rd32(settings);
  if (cb == 0 || cb > 4096) return kFmodErrNotReady;
  std::vector<uint8_t> buf(cb, 0);
  std::memcpy(buf.data(), GPtr(settings), cb);
  return uint32_t(g_api.core_set_adv(sys, buf.data()));
}

// FMOD::System::setSoftwareFormat(int samplerate, FMOD_SPEAKERMODE mode, int numrawspeakers)
HLE_NAMED_X(kCoreDll,
            "?setSoftwareFormat@System@FMOD@@QEAA?AW4FMOD_RESULT@@HW4FMOD_SPEAKERMODE@@H@Z",
            fmod_core_set_software_format, kCdecl, true) {
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_api.loaded) return kFmodOk;
  void* sys = UnwrapHandleLocked(Arg(c, 0));
  if (!sys) return kFmodErrNotReady;
  return uint32_t(g_api.core_set_sw_fmt(sys, int(Arg(c, 1)), int(Arg(c, 2)), int(Arg(c, 3))));
}

}  // namespace
}  // namespace recomp::hle

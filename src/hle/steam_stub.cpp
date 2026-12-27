// Clean-room offline stub for steam_api64.dll.
// Reports an offline SteamID and local save path without contacting Steam.
// Unimplemented interface methods trap via ThunkFor("[UNIMPL] ...").

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>

#include "win32/hle.h"
#include "win32/kernel32_state.h"
#include "x86/runtime.h"

namespace recomp::hle {
namespace {

constexpr const char* kDll = "steam_api64.dll";
constexpr uint64_t kOfflineSteamId = 0x0110000100000001ull;
constexpr uint32_t kStubVtableSlots = 64;

struct SteamContextInitData {
  uint64_t p_fn;
  uint64_t counter;
  uint64_t ctx;
};
static_assert(sizeof(SteamContextInitData) == 0x18);
static_assert(offsetof(SteamContextInitData, p_fn) == 0x00);
static_assert(offsetof(SteamContextInitData, counter) == 0x08);
static_assert(offsetof(SteamContextInitData, ctx) == 0x10);

uint64_t g_context_counter = 1;
std::mutex g_iface_mu;
std::map<std::string, gaddr> g_ifaces;

// Common safe stub handlers for Steam interfaces discovered during boot.
HLE64(kDll, __steam_ret0, kCdecl) { return 0; }
HLE64(kDll, __steam_ret1, kCdecl) { return 1; }
HLE64(kDll, __steam_get_hsteam_user, kCdecl) { return 1; }
HLE64(kDll, __steam_get_steamid, kCdecl) {
  // ISteamUser::GetSteamID returns CSteamID (8-byte non-trivial class -> sret in RDX).
  const gaddr out = Arg(c, 1);
  if (out) {
    Wr64(out, kOfflineSteamId);
    return out;
  }
  return kOfflineSteamId;
}
HLE64(kDll, __steam_get_persona_name, kCdecl) {
  static gaddr name = [] {
    gaddr p = HeapAllocProcess(16, true);
    PutStr(p, "Player");
    return p;
  }();
  return name;
}
HLE64(kDll, __steam_get_current_game_lang, kCdecl) {
  static gaddr lang = [] {
    gaddr p = HeapAllocProcess(16, true);
    PutStr(p, "english");
    return p;
  }();
  return lang;
}
HLE64(kDll, __steam_get_empty_buf, kCdecl) {
  const gaddr buf = Arg(c, 1);
  const int32_t cap = int32_t(Arg(c, 2));
  if (buf && cap > 0) Wr8(buf, 0);
  return 0;
}
HLE64(kDll, __steam_get_app_build_id, kCdecl) { return 1; }
HLE64(kDll, __steam_get_user_data_folder, kCdecl) {
  const gaddr buf = Arg(c, 1);
  const int32_t cap = int32_t(Arg(c, 2));
  if (!buf || cap <= 0) return 0;
  std::string dir = GuestGameDir() + "\\Saves";
  if (int32_t(dir.size()) + 1 > cap) return 0;
  PutStr(buf, dir);
  return 1;
}

gaddr MakeSteamInterface(const std::string& version) {
  std::lock_guard<std::mutex> l(g_iface_mu);
  auto it = g_ifaces.find(version);
  if (it != g_ifaces.end()) return it->second;

  std::fprintf(stderr, "[steam_stub] creating stub interface %s\n", version.c_str());

  gaddr vtbl = HeapAllocProcess(kStubVtableSlots * 8, true);
  for (uint32_t i = 0; i < kStubVtableSlots; ++i) {
    const std::string slot_name = version + "::slot" + std::to_string(i);
    Wr64(vtbl + uint64_t(i) * 8, ThunkFor(kDll, slot_name));
  }

  if (version.rfind("SteamUser0", 0) == 0 && version.find("Stats") == std::string::npos) {
    // ISteamUser: 0=GetHSteamUser, 1=BLoggedOn, 2=GetSteamID, 6=GetUserDataFolder
    Wr64(vtbl + 0 * 8, ThunkFor(kDll, "__steam_get_hsteam_user"));
    Wr64(vtbl + 1 * 8, ThunkFor(kDll, "__steam_ret0"));
    Wr64(vtbl + 2 * 8, ThunkFor(kDll, "__steam_get_steamid"));
    Wr64(vtbl + 6 * 8, ThunkFor(kDll, "__steam_get_user_data_folder"));
  } else if (version.rfind("SteamFriends0", 0) == 0) {
    // ISteamFriends: 0=GetPersonaName
    Wr64(vtbl + 0 * 8, ThunkFor(kDll, "__steam_get_persona_name"));
  } else if (version.rfind("STEAMAPPS_INTERFACE_VERSION", 0) == 0) {
    // ISteamApps: 0=BIsSubscribed, 9=GetCurrentGameLanguage, 20=GetAppBuildId,
    // 26=GetLaunchCommandLine / GetCurrentBetaName (char*, int)
    Wr64(vtbl + 0 * 8, ThunkFor(kDll, "__steam_ret1"));
    Wr64(vtbl + 9 * 8, ThunkFor(kDll, "__steam_get_current_game_lang"));
    Wr64(vtbl + 20 * 8, ThunkFor(kDll, "__steam_get_app_build_id"));
    Wr64(vtbl + 26 * 8, ThunkFor(kDll, "__steam_get_empty_buf"));
  } else if (version.rfind("STEAMUSERSTATS_INTERFACE_VERSION", 0) == 0) {
    // ISteamUserStats: 0=RequestCurrentStats (offline: return false)
    Wr64(vtbl + 0 * 8, ThunkFor(kDll, "__steam_ret0"));
  }

  gaddr obj = HeapAllocProcess(8, true);
  Wr64(obj, vtbl);
  g_ifaces[version] = obj;
  return obj;
}

HLE64(kDll, SteamAPI_RestartAppIfNecessary, kCdecl) {
  std::fprintf(stderr, "[steam_stub] SteamAPI_RestartAppIfNecessary(%u) -> false\n",
               uint32_t(Arg(c, 0)));
  return 0;
}

HLE64(kDll, SteamAPI_Init, kCdecl) {
  std::fprintf(stderr, "[steam_stub] SteamAPI_Init() -> true (offline)\n");
  return 1;
}

HLE64(kDll, SteamAPI_Shutdown, kCdecl) { return 0; }
HLE64(kDll, SteamAPI_RunCallbacks, kCdecl) { return 0; }
HLE64(kDll, SteamAPI_RegisterCallback, kCdecl) { return 0; }
HLE64(kDll, SteamAPI_UnregisterCallback, kCdecl) { return 0; }
HLE64(kDll, SteamAPI_GetHSteamUser, kCdecl) { return 1; }

HLE64(kDll, SteamInternal_ContextInit, kCdecl) {
  const gaddr p = Arg(c, 0);
  if (!p) return 0;
  if (Rd64(p + offsetof(SteamContextInitData, counter)) != g_context_counter) {
    const gaddr init_fn = Rd64(p + offsetof(SteamContextInitData, p_fn));
    if (init_fn) CallGuest(c, init_fn, {p + offsetof(SteamContextInitData, ctx)});
    Wr64(p + offsetof(SteamContextInitData, counter), g_context_counter);
  }
  return p + offsetof(SteamContextInitData, ctx);
}

HLE64(kDll, SteamInternal_FindOrCreateUserInterface, kCdecl) {
  const gaddr ver_ptr = Arg(c, 1);
  if (!ver_ptr) return 0;
  return MakeSteamInterface(GStr(ver_ptr));
}

}  // namespace
}  // namespace recomp::hle

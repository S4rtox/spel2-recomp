// Clean-room offline no-op stub for discord_game_sdk.dll.

#include <cstdint>

#include "win32/hle.h"
#include "x86/runtime.h"

namespace recomp::hle {
namespace {

// EDiscordResult::DiscordResult_NotRunning = 26
constexpr uint32_t kDiscordResultNotRunning = 26;

// EDiscordResult DiscordCreate(DiscordVersion version,
//                              DiscordCreateParams* params,
//                              IDiscordCore** result)
HLE64("discord_game_sdk.dll", DiscordCreate, 3) {
  const gaddr out = Arg(c, 2);
  if (out) Wr64(out, 0);
  return kDiscordResultNotRunning;
}

}  // namespace
}  // namespace recomp::hle

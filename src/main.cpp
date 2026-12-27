// Clean-room stub runtime entry point for lifted Spelunky 2 (Spel2.exe).

#include "hle/memory_39bit.h"
#include "win32/process.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

namespace {

void PrintUsage(const char* argv0) {
  std::fprintf(stderr,
               "Usage: %s [--game-dir <dir>] [--exe <path>] [--args <str>]\n"
               "  --game-dir <dir>   Host directory containing Spel2.exe (default: /input/spelunky2)\n"
               "  --exe <path>       Path to Spel2.exe (default: <game-dir>/Spel2.exe)\n"
               "  --args <str>       Guest command-line arguments\n",
               argv0);
}

}  // namespace

int main(int argc, char** argv) {
  std::string game_dir = "/input/spelunky2";
  std::string exe_path;
  std::string game_args;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      PrintUsage(argv[0]);
      return 0;
    } else if (arg == "--game-dir" && i + 1 < argc) {
      game_dir = argv[++i];
    } else if (arg == "--exe" && i + 1 < argc) {
      exe_path = argv[++i];
    } else if (arg == "--args" && i + 1 < argc) {
      game_args = argv[++i];
    } else {
      std::fprintf(stderr, "Unknown argument: %s\n", arg.c_str());
      PrintUsage(argv[0]);
      return 2;
    }
  }

  if (exe_path.empty()) {
    exe_path = (std::filesystem::path(game_dir) / "Spel2.exe").string();
  }

  if (!std::filesystem::is_regular_file(exe_path)) {
    std::fprintf(stderr, "ERROR: Spel2.exe not found at %s\n", exe_path.c_str());
    return 1;
  }

  recomp::win32::GameConfig cfg;
  cfg.id = "spel2";
  cfg.guest_dir = "C:\\Spelunky 2";
  cfg.exe_name = "Spel2.exe";
  cfg.fullscreen = recomp::win32::GameConfig::Fullscreen::Window;
  cfg.virtual_alloc_hint = &spel2::ClampVirtualAllocHint;

  return recomp::RunProcess(cfg, exe_path, game_dir, game_args);
}

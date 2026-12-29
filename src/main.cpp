// Clean-room stub runtime entry point for lifted Spelunky 2 (Spel2.exe).

#include "hle/memory_39bit.h"
#include "win32/process.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#ifdef __ANDROID__
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <android/log.h>
#include <unistd.h>

#include <thread>
#endif

namespace {

#ifdef __ANDROID__
void StartAndroidLogRedirect() {
  static bool started = false;
  if (started) return;
  started = true;

  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::setvbuf(stderr, nullptr, _IONBF, 0);

  int pfd[2] = {-1, -1};
  if (pipe(pfd) != 0) return;
  dup2(pfd[1], STDOUT_FILENO);
  dup2(pfd[1], STDERR_FILENO);
  close(pfd[1]);

  std::thread([fd = pfd[0]] {
    char buf[1024];
    std::string line;
    for (;;) {
      const ssize_t n = read(fd, buf, sizeof(buf));
      if (n <= 0) break;
      for (ssize_t i = 0; i < n; ++i) {
        if (buf[i] == '\n') {
          __android_log_write(ANDROID_LOG_INFO, "spel2", line.c_str());
          line.clear();
        } else {
          line.push_back(buf[i]);
        }
      }
    }
    if (!line.empty()) {
      __android_log_write(ANDROID_LOG_INFO, "spel2", line.c_str());
    }
    close(fd);
  }).detach();
}
#endif

void PrintUsage(const char* argv0) {
  std::fprintf(stderr,
               "Usage: %s [--game-dir <dir>] [--exe <path>] [--data-dir <dir>]\n"
               "          [--dxbc-cache <path>] [--desktop <WxH>] [--args <str>]\n"
               "  --game-dir <dir>     Host directory containing Spel2.exe (default: /input/spelunky2)\n"
               "  --exe <path>         Path to Spel2.exe (default: <game-dir>/Spel2.exe)\n"
               "  --data-dir <dir>     Writable save/config directory (sets XDG_DATA_HOME)\n"
               "  --dxbc-cache <path>  Path to precompiled DXBC shader cache (sets SPEL2_DXBC_CACHE)\n"
               "  --desktop <WxH>      Override reported desktop resolution (sets SPEL2_DESKTOP)\n"
               "  --vsync <auto|on|off> Override DXGI Present SyncInterval (sets SPEL2_VSYNC)\n"
               "  --deadzone <0..50>   Radial controller stick deadzone %% (sets SPEL2_DEADZONE)\n"
               "  --debug              Enable debug logging/profile output on Android\n"
               "  --args <str>         Guest command-line arguments\n",
               argv0);
}

}  // namespace

#ifdef __ANDROID__
extern "C" __attribute__((visibility("default"))) int SDL_main(int argc, char** argv)
#else
int main(int argc, char** argv)
#endif
{
#ifdef __ANDROID__
  SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#endif

  std::string game_dir = "/input/spelunky2";
  std::string exe_path;
  std::string data_dir;
  std::string dxbc_cache;
  std::string desktop_size;
  std::string vsync_mode;
  std::string deadzone_pct;
  std::string game_args;
  bool debug_mode = false;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      PrintUsage(argv[0]);
      return 0;
    } else if (arg == "--game-dir" && i + 1 < argc) {
      game_dir = argv[++i];
    } else if (arg == "--exe" && i + 1 < argc) {
      exe_path = argv[++i];
    } else if (arg == "--data-dir" && i + 1 < argc) {
      data_dir = argv[++i];
    } else if (arg == "--dxbc-cache" && i + 1 < argc) {
      dxbc_cache = argv[++i];
    } else if (arg == "--desktop" && i + 1 < argc) {
      desktop_size = argv[++i];
    } else if (arg == "--vsync" && i + 1 < argc) {
      vsync_mode = argv[++i];
    } else if (arg == "--deadzone" && i + 1 < argc) {
      deadzone_pct = argv[++i];
    } else if (arg == "--debug") {
      debug_mode = true;
    } else if (arg == "--args" && i + 1 < argc) {
      game_args = argv[++i];
    } else {
      std::fprintf(stderr, "Unknown argument: %s\n", arg.c_str());
      PrintUsage(argv[0]);
      return 2;
    }
  }

#ifdef __ANDROID__
  // Disable SwARc's background hang-dump SIGUSR2 watchdog on Android so pausing
  // in Recents never interrupts or dumps blocked threads.
  setenv("SPEL2_WATCHDOG_SECS", "0", 0);
  if (debug_mode) {
    StartAndroidLogRedirect();
    setenv("SPEL2_DEBUG", "1", 1);
    setenv("SPEL2_PROFILE", "1", 0);
    setenv("DXVK_LOG_LEVEL", "info", 0);
  } else {
    setenv("SPEL2_DEBUG", "0", 0);
    setenv("SPEL2_PROFILE", "0", 0);
    setenv("DXVK_LOG_LEVEL", "none", 0);
    SDL_SetLogPriorities(SDL_LOG_PRIORITY_CRITICAL);
  }
#endif

  if (!data_dir.empty()) {
    setenv("XDG_DATA_HOME", data_dir.c_str(), 1);
    std::filesystem::path state_dir = std::filesystem::path(data_dir) / "spel2";
    std::error_code ec;
    std::filesystem::create_directories(state_dir, ec);
    setenv("DXVK_STATE_CACHE_PATH", state_dir.c_str(), 0);
#ifdef __ANDROID__
    std::filesystem::path install_dir = state_dir / "install";
    std::filesystem::path local_cfg_path = install_dir / "local.cfg";
    if (!std::filesystem::exists(local_cfg_path, ec)) {
      std::filesystem::create_directories(install_dir, ec);
      std::ofstream cfg_out(local_cfg_path, std::ios::trunc);
      if (cfg_out) {
        cfg_out << "<Spelunky_2>\n"
                   "    <config version=\"4\">\n"
                   "        <window_scale>100</window_scale>\n"
                   "        <resolution_scale>100</resolution_scale>\n"
                   "        <resolutionx>0</resolutionx>\n"
                   "        <resolutiony>0</resolutiony>\n"
                   "        <frequency_numerator>0</frequency_numerator>\n"
                   "        <frequency_denominator>0</frequency_denominator>\n"
                   "        <window_mode>0</window_mode>\n"
                   "        <vsync>1</vsync>\n"
                   "        <monitor>255</monitor>\n"
                   "        <vfx>0</vfx>\n"
                   "        <brightness>8</brightness>\n"
                   "        <sound_enabled>1</sound_enabled>\n"
                   "        <sound_volume>5</sound_volume>\n"
                   "        <music_enabled>1</music_enabled>\n"
                   "        <music_volume>5</music_volume>\n"
                   "        <master_enabled>1</master_enabled>\n"
                   "        <master_volume>50</master_volume>\n"
                   "        <overscan>0</overscan>\n"
                   "        <current_profile>0</current_profile>\n"
                   "        <prev_language>0</prev_language>\n"
                   "    </config>\n"
                   "</Spelunky_2>\n";
      }
    }
    if (!std::getenv("DXVK_CONFIG_FILE")) {
      std::filesystem::path conf_path = state_dir / "dxvk.conf";
      std::ofstream conf(conf_path, std::ios::trunc);
      if (conf) {
        conf << "dxvk.numCompilerThreads = 2\n"
                "dxvk.useRawSsbo = True\n"
                "dxgi.numBackBuffers = 3\n"
                "dxgi.maxFrameLatency = 2\n"
                "dxgi.tearFree = True\n"
                "d3d11.relaxedBarriers = True\n"
                "d3d11.ignoreGraphicsBarriers = True\n"
                "d3d11.floatControls = False\n"
                "d3d11.invariantPosition = False\n";
        conf.close();
        setenv("DXVK_CONFIG_FILE", conf_path.c_str(), 0);
        std::fprintf(stderr, "[android] DXVK_CONFIG_FILE=%s\n", conf_path.c_str());
      }
    }
#endif
  }
  if (!dxbc_cache.empty()) {
    setenv("SPEL2_DXBC_CACHE", dxbc_cache.c_str(), 1);
  }
  if (!desktop_size.empty()) {
    setenv("SPEL2_DESKTOP", desktop_size.c_str(), 1);
  }
  if (!vsync_mode.empty()) {
    setenv("SPEL2_VSYNC", vsync_mode.c_str(), 1);
  }
  if (!deadzone_pct.empty()) {
    setenv("SPEL2_DEADZONE", deadzone_pct.c_str(), 1);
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
#ifdef __ANDROID__
  cfg.fullscreen = recomp::win32::GameConfig::Fullscreen::Desktop;
#else
  cfg.fullscreen = recomp::win32::GameConfig::Fullscreen::Window;
#endif
  cfg.virtual_alloc_hint = &spel2::ClampVirtualAllocHint;

  return recomp::RunProcess(cfg, exe_path, game_dir, game_args);
}

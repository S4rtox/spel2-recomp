// Host build-time tool: reads raw shaders.hlsl from stdin (never writes HLSL to disk),
// discovers all mainv_* (vs_4_0) and mainp_* (ps_4_0) entry points, compiles them via
// libvkd3d-shader to DXBC_TPF, and writes a SP2DXBC1 binary cache file.

#include "shaders/dxbc_cache.h"

#include <vkd3d_shader.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iterator>
#include <regex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

void PrintUsage(const char* argv0) {
  std::fprintf(stderr, "Usage: %s --out <path> [--quiet] [--verbose]\n", argv0);
}

}  // namespace

int main(int argc, char** argv) {
  std::string out_path;
  bool quiet = false;
  bool verbose = false;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--out" && i + 1 < argc) {
      out_path = argv[++i];
    } else if (arg == "--quiet") {
      quiet = true;
    } else if (arg == "--verbose") {
      verbose = true;
    } else if (arg == "--help" || arg == "-h") {
      PrintUsage(argv[0]);
      return 0;
    } else {
      std::fprintf(stderr, "[precompile_dxbc] unknown argument: %s\n", arg.c_str());
      PrintUsage(argv[0]);
      return 2;
    }
  }

  if (out_path.empty()) {
    std::fprintf(stderr, "[precompile_dxbc] ERROR: --out is required\n");
    PrintUsage(argv[0]);
    return 2;
  }

  if (!verbose && !std::getenv("VKD3D_SHADER_DEBUG")) {
    setenv("VKD3D_SHADER_DEBUG", "none", 1);
  }

  std::string hlsl((std::istreambuf_iterator<char>(std::cin)),
                   std::istreambuf_iterator<char>());
  if (hlsl.empty()) {
    std::fprintf(stderr, "[precompile_dxbc] ERROR: empty HLSL input on stdin\n");
    return 1;
  }

  const uint64_t source_hash = spel2::HashHlslSource(hlsl.data(), hlsl.size());

  // Match all mainv_* and mainp_* entry point functions in HLSL source.
  const std::regex entry_re(R"(\b(main[vp]_[A-Za-z0-9_]+)\s*\()");
  std::set<std::pair<std::string, std::string>> discovered;
  for (std::sregex_iterator it(hlsl.begin(), hlsl.end(), entry_re), end; it != end; ++it) {
    const std::string entry = (*it)[1].str();
    const std::string target = (entry.rfind("mainv_", 0) == 0) ? "vs_4_0" : "ps_4_0";
    discovered.emplace(target, entry);
  }

  if (discovered.empty()) {
    std::fprintf(stderr, "[precompile_dxbc] ERROR: no mainv_*/mainp_* entry points found\n");
    return 1;
  }

  std::vector<std::pair<uint64_t, std::vector<uint8_t>>> entries;
  entries.reserve(discovered.size());
  size_t total_bytes = 0;

  for (const auto& [target, entry] : discovered) {
    vkd3d_shader_hlsl_source_info hlsl_info{};
    hlsl_info.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO;
    hlsl_info.next = nullptr;
    hlsl_info.profile = target.c_str();
    hlsl_info.entry_point = entry.c_str();

    vkd3d_shader_compile_info info{};
    info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    info.next = &hlsl_info;
    info.source.code = hlsl.data();
    info.source.size = hlsl.size();
    info.source_type = VKD3D_SHADER_SOURCE_HLSL;
    info.target_type = VKD3D_SHADER_TARGET_DXBC_TPF;
    info.log_level = VKD3D_SHADER_LOG_WARNING;
    info.source_name = "shader.hlsl";

    vkd3d_shader_code out_code{};
    char* messages = nullptr;
    const int ret = vkd3d_shader_compile(&info, &out_code, &messages);
    if (ret != VKD3D_OK) {
      std::fprintf(stderr, "[precompile_dxbc] FAILED (%s, %s): %d\n%s\n",
                   entry.c_str(), target.c_str(), ret,
                   messages ? messages : "(no diagnostics)");
      if (messages) vkd3d_shader_free_messages(messages);
      return 1;
    }
    if (verbose && messages && *messages) {
      std::fprintf(stderr, "[precompile_dxbc] %s (%s): %s\n",
                   entry.c_str(), target.c_str(), messages);
    }
    if (messages) vkd3d_shader_free_messages(messages);

    const uint64_t key = spel2::ComputeShaderCacheKey(source_hash, entry, target, {});
    std::vector<uint8_t> blob(out_code.size);
    if (out_code.size > 0) {
      std::memcpy(blob.data(), out_code.code, out_code.size);
    }
    total_bytes += blob.size();
    if (verbose) {
      std::fprintf(stderr, "[precompile_dxbc] %s %s -> %zu bytes (key=0x%016llx)\n",
                   target.c_str(), entry.c_str(), blob.size(),
                   static_cast<unsigned long long>(key));
    }
    entries.emplace_back(key, std::move(blob));
    vkd3d_shader_free_shader_code(&out_code);
  }

  if (!spel2::WriteDxbcCacheFile(out_path, source_hash, entries)) {
    std::fprintf(stderr, "[precompile_dxbc] ERROR: failed to write %s\n", out_path.c_str());
    return 1;
  }

  if (!quiet) {
    std::fprintf(stderr,
                 "[precompile_dxbc] compiled %zu/%zu shaders (%zu bytes, source_hash=0x%016llx) -> %s\n",
                 entries.size(), discovered.size(), total_bytes,
                 static_cast<unsigned long long>(source_hash), out_path.c_str());
  }
  return 0;
}

// Host build-time tool: reads raw shaders.hlsl from stdin (never writes HLSL to disk),
// discovers all mainv_* (vs_4_0) and mainp_* (ps_4_0) entry points, compiles them via
// libvkd3d-shader to DXBC_TPF, and writes a SP2DXBC1 binary cache file.

#include "shaders/dxbc_cache.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <vkd3d_shader.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iterator>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

void PrintUsage(const char* argv0) {
  std::fprintf(stderr,
               "Usage: %s --out <path> [--d3dcompiler <dll>] [--quiet] [--verbose]\n",
               argv0);
}

uint32_t ReadU32(const uint8_t* p) {
  uint32_t v = 0;
  std::memcpy(&v, p, sizeof(v));
  return v;
}

void WriteU32(uint8_t* p, uint32_t v) {
  std::memcpy(p, &v, sizeof(v));
}

void Md5Transform(uint32_t state[4], const uint8_t block[64]) {
  static constexpr uint32_t kShifts[64] = {
      7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
      5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
      4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
      6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
  };
  static constexpr uint32_t kTable[64] = {
      0xD76AA478u, 0xE8C7B756u, 0x242070DBu, 0xC1BDCEEEu,
      0xF57C0FAFu, 0x4787C62Au, 0xA8304613u, 0xFD469501u,
      0x698098D8u, 0x8B44F7AFu, 0xFFFF5BB1u, 0x895CD7BEu,
      0x6B901122u, 0xFD987193u, 0xA679438Eu, 0x49B40821u,
      0xF61E2562u, 0xC040B340u, 0x265E5A51u, 0xE9B6C7AAu,
      0xD62F105Du, 0x02441453u, 0xD8A1E681u, 0xE7D3FBC8u,
      0x21E1CDE6u, 0xC33707D6u, 0xF4D50D87u, 0x455A14EDu,
      0xA9E3E905u, 0xFCEFA3F8u, 0x676F02D9u, 0x8D2A4C8Au,
      0xFFFA3942u, 0x8771F681u, 0x6D9D6122u, 0xFDE5380Cu,
      0xA4BEEA44u, 0x4BDECFA9u, 0xF6BB4B60u, 0xBEBFBC70u,
      0x289B7EC6u, 0xEAA127FAu, 0xD4EF3085u, 0x04881D05u,
      0xD9D4D039u, 0xE6DB99E5u, 0x1FA27CF8u, 0xC4AC5665u,
      0xF4292244u, 0x432AFF97u, 0xAB9423A7u, 0xFC93A039u,
      0x655B59C3u, 0x8F0CCC92u, 0xFFEFF47Du, 0x85845DD1u,
      0x6FA87E4Fu, 0xFE2CE6E0u, 0xA3014314u, 0x4E0811A1u,
      0xF7537E82u, 0xBD3AF235u, 0x2AD7D2BBu, 0xEB86D391u,
  };
  uint32_t m[16];
  std::memcpy(m, block, sizeof(m));
  uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
  for (uint32_t i = 0; i < 64u; ++i) {
    uint32_t f = 0, g = 0;
    if (i < 16u) {
      f = (b & c) | ((~b) & d);
      g = i;
    } else if (i < 32u) {
      f = (d & b) | ((~d) & c);
      g = (5u * i + 1u) & 15u;
    } else if (i < 48u) {
      f = b ^ c ^ d;
      g = (3u * i + 5u) & 15u;
    } else {
      f = c ^ (b | (~d));
      g = (7u * i) & 15u;
    }
    f += a + kTable[i] + m[g];
    a = d;
    d = c;
    c = b;
    const uint32_t s = kShifts[i];
    b += (f << s) | (f >> (32u - s));
  }
  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
}

// Recompute the modified MD5 checksum at bytes [4..19] required by DXBC
// container validators (including DXVK 3.x).
void UpdateDxbcChecksum(std::vector<uint8_t>& blob) {
  if (blob.size() < 20) return;
  const uint8_t* data = blob.data() + 20;
  const size_t n = blob.size() - 20;
  const uint32_t bits = uint32_t(n * 8u);
  const uint32_t tail = uint32_t((n * 2u) | 1u);

  uint32_t state[4] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u};
  size_t off = 0;
  while (off + 64u <= n) {
    Md5Transform(state, data + off);
    off += 64u;
  }
  const size_t rem = n - off;
  uint8_t blk[64];
  if (rem >= 56u) {
    std::memset(blk, 0, sizeof(blk));
    std::memcpy(blk, data + off, rem);
    blk[rem] = 0x80u;
    Md5Transform(state, blk);
    std::memset(blk, 0, sizeof(blk));
    WriteU32(blk, bits);
    WriteU32(blk + 60, tail);
    Md5Transform(state, blk);
  } else {
    std::memset(blk, 0, sizeof(blk));
    WriteU32(blk, bits);
    if (rem > 0) std::memcpy(blk + 4, data + off, rem);
    blk[4 + rem] = 0x80u;
    WriteU32(blk + 60, tail);
    Md5Transform(state, blk);
  }
  std::memcpy(blob.data() + 4, state, sizeof(state));
}

// libvkd3d-shader lowers constant lookup tables into DCL_INDEXABLE_TEMP x0[N] +
// N top-level MOV x0[i], l(imm32) instructions. DXVK lowers indexable temps to
// StorageClassPrivate arrays with per-store bounds-check branches, causing Mali
// GPUs to spill to DRAM thread-local storage. Promoting write-once constant
// arrays to SM4 DCL_IMMEDIATE_CONSTANT_BUFFER lets DXVK emit a read-only UBO.
bool PromoteConstIndexableTempsToIcb(std::vector<uint8_t>& blob) {
  if (blob.size() < 32 || std::memcmp(blob.data(), "DXBC", 4) != 0) {
    return false;
  }
  const uint32_t chunk_count = ReadU32(blob.data() + 28);
  if (chunk_count == 0 || 32ull + size_t(chunk_count) * 4ull > blob.size()) {
    return false;
  }

  int shex_chunk_idx = -1;
  uint32_t shex_off = 0;
  uint32_t shex_bytes = 0;
  std::vector<uint32_t> chunk_offs(chunk_count);
  std::vector<uint32_t> chunk_lens(chunk_count);
  for (uint32_t c = 0; c < chunk_count; ++c) {
    const uint32_t off = ReadU32(blob.data() + 32 + size_t(c) * 4);
    if (size_t(off) + 8 > blob.size()) return false;
    const uint32_t len = ReadU32(blob.data() + off + 4);
    if (size_t(off) + 8 + size_t(len) > blob.size()) return false;
    chunk_offs[c] = off;
    chunk_lens[c] = len;
    if (std::memcmp(blob.data() + off, "SHDR", 4) == 0 ||
        std::memcmp(blob.data() + off, "SHEX", 4) == 0) {
      shex_chunk_idx = int(c);
      shex_off = off;
      shex_bytes = len;
    }
  }
  if (shex_chunk_idx < 0 || shex_bytes < 8) return false;

  const uint32_t word_cap = shex_bytes / 4;
  std::vector<uint32_t> words(word_cap);
  std::memcpy(words.data(), blob.data() + shex_off + 8, size_t(word_cap) * 4);
  const uint32_t ver_tok = words[0];
  const uint32_t tok_len = words[1];
  if (tok_len < 2 || tok_len > word_cap) return false;

  struct InstInfo {
    uint32_t pos;
    uint32_t oplen;
    uint32_t op;
  };
  std::vector<InstInfo> insts;
  bool found_dcl = false;
  size_t dcl_inst_idx = 0;
  uint32_t reg_id = 0;
  uint32_t elem_count = 0;
  uint32_t comp_count = 0;

  for (uint32_t pos = 2; pos < tok_len;) {
    const uint32_t tok = words[pos];
    const uint32_t op = tok & 0x7FFu;
    uint32_t oplen = 0;
    if (op == 53u) {
      if (pos + 1 >= tok_len) return false;
      oplen = words[pos + 1];
      if (oplen < 2 || pos + oplen > tok_len) return false;
      if ((tok >> 11) == 3u) {
        // Already has an immediate constant buffer.
        return false;
      }
    } else {
      oplen = (tok >> 24) & 0x7Fu;
      if (oplen == 0 || pos + oplen > tok_len) return false;
    }

    if (op == 105u && oplen == 4u) {
      if (found_dcl) return false;
      found_dcl = true;
      dcl_inst_idx = insts.size();
      reg_id = words[pos + 1];
      elem_count = words[pos + 2];
      comp_count = words[pos + 3];
      if (elem_count == 0 || elem_count > 4096 || comp_count == 0 || comp_count > 4) {
        return false;
      }
    }

    insts.push_back({pos, oplen, op});
    pos += oplen;
  }

  if (!found_dcl) return false;

  std::vector<uint32_t> icb(size_t(elem_count) * 4u, 0u);
  std::vector<uint8_t> written(elem_count, 0u);
  std::set<size_t> init_mov_insts;
  struct ReadRewrite {
    size_t ot_rel;
    size_t reg_id_rel;
    uint32_t rep1;
  };
  std::map<size_t, std::vector<ReadRewrite>> rewrites;
  bool seen_read = false;
  int cf_depth = 0;

  for (size_t inst_idx = 0; inst_idx < insts.size(); ++inst_idx) {
    const InstInfo& ins = insts[inst_idx];
    const uint32_t pos = ins.pos;
    const uint32_t oplen = ins.oplen;
    const uint32_t op = ins.op;

    if (op == 31u || op == 48u || op == 76u) {
      ++cf_depth;
    } else if (op == 21u || op == 22u || op == 23u) {
      if (cf_depth > 0) --cf_depth;
    }

    // Detect top-level constant initialization: MOV xN[elem].mask, l(imm32)
    if (op == 54u && (words[pos] & 0x807FE000u) == 0u &&
        cf_depth == 0 && !seen_read && oplen >= 6u) {
      const uint32_t dst_tok = words[pos + 1];
      const bool is_idx_dst =
          (dst_tok & 0x80000000u) == 0u &&
          ((dst_tok >> 12) & 0xFFu) == 3u &&
          (dst_tok & 0x3u) == 2u &&
          ((dst_tok >> 2) & 0x3u) == 0u &&
          ((dst_tok >> 20) & 0x3u) == 2u &&
          ((dst_tok >> 22) & 0x7u) == 0u &&
          ((dst_tok >> 25) & 0x7u) == 0u;
      if (is_idx_dst && words[pos + 2] == reg_id) {
        const uint32_t elem = words[pos + 3];
        const uint32_t src_tok = words[pos + 4];
        if (elem >= elem_count ||
            (src_tok & 0x80000000u) != 0u ||
            ((src_tok >> 12) & 0xFFu) != 4u) {
          return false;
        }
        const uint32_t mask = (dst_tok >> 4) & 0xFu;
        const uint32_t src_cc = src_tok & 0x3u;
        if (src_cc == 1u && oplen == 6u) {
          const uint32_t val = words[pos + 5];
          for (uint32_t c = 0; c < 4u; ++c) {
            if (mask & (1u << c)) icb[size_t(elem) * 4u + c] = val;
          }
        } else if (src_cc == 2u && oplen == 9u) {
          for (uint32_t c = 0; c < 4u; ++c) {
            if (mask & (1u << c)) icb[size_t(elem) * 4u + c] = words[pos + 5u + c];
          }
        } else {
          return false;
        }
        init_mov_insts.insert(inst_idx);
        written[elem] |= uint8_t(mask);
        continue;
      }
    }

    if (op == 53u || (op >= 88u && op <= 107u)) {
      continue;
    }

    // Walk SM4 operands for all other executable instructions.
    const uint32_t end = pos + oplen;
    uint32_t k = pos + 1;
    uint32_t et = words[pos];
    while (et & 0x80000000u) {
      if (k >= end) return false;
      et = words[k++];
    }

    uint32_t op_idx = 0;
    while (k < end) {
      const uint32_t ot_pos = k;
      const uint32_t ot = words[k++];
      uint32_t et2 = ot;
      while (et2 & 0x80000000u) {
        if (k >= end) return false;
        et2 = words[k++];
      }
      const uint32_t after_ext_k = k;
      const uint32_t otype = (ot >> 12) & 0xFFu;
      const uint32_t cc = ot & 0x3u;
      const uint32_t dim = (ot >> 20) & 0x3u;

      if (otype == 4u) {
        k += (cc == 1u) ? 1u : ((cc == 2u) ? 4u : 0u);
      } else if (otype == 5u) {
        k += (cc == 1u) ? 2u : ((cc == 2u) ? 8u : 0u);
      }

      for (uint32_t d = 0; d < dim; ++d) {
        const uint32_t rep = (ot >> (22u + 3u * d)) & 0x7u;
        if (rep == 0u) {
          k += 1u;
        } else if (rep == 1u) {
          k += 2u;
        } else if (rep == 2u || rep == 3u) {
          if (rep == 3u) k += 1u;
          if (k >= end) return false;
          const uint32_t rt = words[k++];
          uint32_t ret2 = rt;
          while (ret2 & 0x80000000u) {
            if (k >= end) return false;
            ret2 = words[k++];
          }
          const uint32_t rdim = (rt >> 20) & 0x3u;
          for (uint32_t rd = 0; rd < rdim; ++rd) {
            const uint32_t rrep = (rt >> (22u + 3u * rd)) & 0x7u;
            if (rrep == 0u) {
              k += 1u;
            } else if (rrep == 1u) {
              k += 2u;
            } else {
              return false;
            }
          }
        } else {
          return false;
        }
      }
      if (k > end) return false;

      if (otype == 3u) {
        if (dim != 2u || ((ot >> 22) & 0x7u) != 0u || after_ext_k >= end) {
          return false;
        }
        if (words[after_ext_k] == reg_id) {
          if (op_idx == 0u) return false;  // Non-init write
          seen_read = true;
          rewrites[inst_idx].push_back({
              size_t(ot_pos - pos),
              size_t(after_ext_k - pos),
              (ot >> 25) & 0x7u,
          });
        }
      }
      ++op_idx;
    }
    if (k != end) return false;
  }

  if (!seen_read || init_mov_insts.empty()) return false;
  for (uint32_t i = 0; i < elem_count; ++i) {
    if (written[i] == 0u) return false;
  }

  // Emit rewritten SHDR/SHEX word stream.
  std::vector<uint32_t> out_words;
  out_words.reserve(tok_len + icb.size());
  out_words.push_back(ver_tok);
  out_words.push_back(0u);

  for (size_t inst_idx = 0; inst_idx < insts.size(); ++inst_idx) {
    const InstInfo& ins = insts[inst_idx];
    if (inst_idx == dcl_inst_idx) {
      out_words.push_back(53u | (3u << 11));  // CustomData: ImmConstBuf
      out_words.push_back(uint32_t(2u + icb.size()));
      out_words.insert(out_words.end(), icb.begin(), icb.end());
      continue;
    }
    if (init_mov_insts.count(inst_idx)) {
      continue;
    }
    auto rw_it = rewrites.find(inst_idx);
    if (rw_it == rewrites.end()) {
      out_words.insert(out_words.end(),
                       words.begin() + ins.pos,
                       words.begin() + ins.pos + ins.oplen);
      continue;
    }

    std::vector<uint32_t> iw(words.begin() + ins.pos,
                             words.begin() + ins.pos + ins.oplen);
    const auto& rws = rw_it->second;
    for (auto it = rws.rbegin(); it != rws.rend(); ++it) {
      uint32_t ot = iw[it->ot_rel];
      ot &= ~((0xFFu << 12) | (0x3u << 20) | (0x3Fu << 22));
      ot |= (9u << 12) | (1u << 20) | (it->rep1 << 22);
      iw[it->ot_rel] = ot;
      iw.erase(iw.begin() + ptrdiff_t(it->reg_id_rel));
    }
    const uint32_t new_len = uint32_t(iw.size());
    iw[0] = (iw[0] & ~(0x7Fu << 24)) | ((new_len & 0x7Fu) << 24);
    out_words.insert(out_words.end(), iw.begin(), iw.end());
  }

  out_words[1] = uint32_t(out_words.size());

  // Rebuild DXBC container with updated SHDR/SHEX chunk and offsets.
  const size_t header_bytes = 32u + size_t(chunk_count) * 4u;
  std::vector<uint8_t> out_blob;
  out_blob.reserve(blob.size() + out_words.size() * 4u);
  out_blob.insert(out_blob.end(), blob.begin(), blob.begin() + ptrdiff_t(header_bytes));

  for (uint32_t c = 0; c < chunk_count; ++c) {
    const uint32_t new_off = uint32_t(out_blob.size());
    WriteU32(out_blob.data() + 32 + size_t(c) * 4, new_off);
    if (int(c) == shex_chunk_idx) {
      const uint32_t new_chunk_bytes = uint32_t(out_words.size() * 4u);
      out_blob.insert(out_blob.end(),
                      blob.begin() + shex_off,
                      blob.begin() + shex_off + 4);
      const size_t len_pos = out_blob.size();
      out_blob.resize(len_pos + 4 + new_chunk_bytes);
      WriteU32(out_blob.data() + len_pos, new_chunk_bytes);
      std::memcpy(out_blob.data() + len_pos + 4, out_words.data(), new_chunk_bytes);
    } else {
      out_blob.insert(out_blob.end(),
                      blob.begin() + chunk_offs[c],
                      blob.begin() + chunk_offs[c] + 8 + chunk_lens[c]);
    }
  }

  WriteU32(out_blob.data() + 24, uint32_t(out_blob.size()));
  UpdateDxbcChecksum(out_blob);
  blob.swap(out_blob);
  return true;
}

}  // namespace

#ifdef _WIN32
struct MiniComBlob {
  void** vtbl;
};

using FnD3DCompile = HRESULT(__stdcall*)(LPCVOID pSrcData, SIZE_T SrcDataSize,
                                         LPCSTR pSourceName, const void* pDefines,
                                         void* pInclude, LPCSTR pEntrypoint,
                                         LPCSTR pTarget, UINT Flags1, UINT Flags2,
                                         void** ppCode, void** ppErrorMsgs);

static const void* BlobPtr(void* blob) {
  if (!blob) return nullptr;
  auto* vtbl = reinterpret_cast<MiniComBlob*>(blob)->vtbl;
  using Fn = void*(__stdcall*)(void*);
  return reinterpret_cast<Fn>(vtbl[3])(blob);
}

static size_t BlobSize(void* blob) {
  if (!blob) return 0;
  auto* vtbl = reinterpret_cast<MiniComBlob*>(blob)->vtbl;
  using Fn = SIZE_T(__stdcall*)(void*);
  return static_cast<size_t>(reinterpret_cast<Fn>(vtbl[4])(blob));
}

static void BlobRelease(void* blob) {
  if (!blob) return;
  auto* vtbl = reinterpret_cast<MiniComBlob*>(blob)->vtbl;
  using Fn = ULONG(__stdcall*)(void*);
  reinterpret_cast<Fn>(vtbl[2])(blob);
}
#endif

int main(int argc, char** argv) {
  std::string out_path;
  std::string d3dcompiler_path;
  bool quiet = false;
  bool verbose = false;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--out" && i + 1 < argc) {
      out_path = argv[++i];
    } else if (arg == "--d3dcompiler" && i + 1 < argc) {
      d3dcompiler_path = argv[++i];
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

#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  HMODULE d3d_mod = nullptr;
  if (!d3dcompiler_path.empty()) {
    d3d_mod = LoadLibraryA(d3dcompiler_path.c_str());
  }
  if (!d3d_mod) {
    d3d_mod = LoadLibraryA("d3dcompiler_47.dll");
  }
  if (!d3d_mod) {
    std::fprintf(stderr,
                 "[precompile_dxbc] ERROR: failed to load d3dcompiler_47.dll (err=%lu)\n",
                 static_cast<unsigned long>(GetLastError()));
    return 1;
  }
  auto d3d_compile = reinterpret_cast<FnD3DCompile>(GetProcAddress(d3d_mod, "D3DCompile"));
  if (!d3d_compile) {
    std::fprintf(stderr, "[precompile_dxbc] ERROR: D3DCompile export not found\n");
    return 1;
  }
#else
  if (!verbose && !std::getenv("VKD3D_SHADER_DEBUG")) {
    setenv("VKD3D_SHADER_DEBUG", "none", 1);
  }
#endif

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
  size_t promoted = 0;

  for (const auto& [target, entry] : discovered) {
    const uint64_t key = spel2::ComputeShaderCacheKey(source_hash, entry, target, {});
    std::vector<uint8_t> blob;

#ifdef _WIN32
    void* code_blob = nullptr;
    void* err_blob = nullptr;
    constexpr UINT kD3DCompileOptLevel3 = (1u << 15);
    const HRESULT hr = d3d_compile(hlsl.data(), hlsl.size(), "shader.hlsl",
                                   nullptr, nullptr, entry.c_str(), target.c_str(),
                                   kD3DCompileOptLevel3, 0, &code_blob, &err_blob);
    if (FAILED(hr) || !code_blob) {
      const char* msg = err_blob ? static_cast<const char*>(BlobPtr(err_blob)) : "(no diagnostics)";
      std::fprintf(stderr, "[precompile_dxbc] FAILED (%s, %s): 0x%08lx\n%s\n",
                   entry.c_str(), target.c_str(), static_cast<unsigned long>(hr), msg);
      BlobRelease(err_blob);
      BlobRelease(code_blob);
      return 1;
    }
    if (verbose && err_blob && BlobSize(err_blob) > 0) {
      std::fprintf(stderr, "[precompile_dxbc] %s (%s): %.*s\n",
                   entry.c_str(), target.c_str(),
                   static_cast<int>(BlobSize(err_blob)),
                   static_cast<const char*>(BlobPtr(err_blob)));
    }
    const size_t sz = BlobSize(code_blob);
    blob.resize(sz);
    if (sz > 0) {
      std::memcpy(blob.data(), BlobPtr(code_blob), sz);
    }
    BlobRelease(err_blob);
    BlobRelease(code_blob);
#else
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

    blob.resize(out_code.size);
    if (out_code.size > 0) {
      std::memcpy(blob.data(), out_code.code, out_code.size);
    }
    vkd3d_shader_free_shader_code(&out_code);
#endif

    if (PromoteConstIndexableTempsToIcb(blob)) {
      ++promoted;
      if (verbose) {
        std::fprintf(stderr, "[precompile_dxbc] promoted const indexable_temp -> ICB in %s %s\n",
                     target.c_str(), entry.c_str());
      }
    }
    total_bytes += blob.size();
    if (verbose) {
      std::fprintf(stderr, "[precompile_dxbc] %s %s -> %zu bytes (key=0x%016llx)\n",
                   target.c_str(), entry.c_str(), blob.size(),
                   static_cast<unsigned long long>(key));
    }
    entries.emplace_back(key, std::move(blob));
  }

  if (!spel2::WriteDxbcCacheFile(out_path, source_hash, entries)) {
    std::fprintf(stderr, "[precompile_dxbc] ERROR: failed to write %s\n", out_path.c_str());
    return 1;
  }

  if (!quiet) {
    if (promoted > 0) {
      std::fprintf(stderr, "[precompile_dxbc] promoted %zu const indexable_temp shaders to ICB\n",
                   promoted);
    }
    std::fprintf(stderr,
                 "[precompile_dxbc] compiled %zu/%zu shaders (%zu bytes, source_hash=0x%016llx) -> %s\n",
                 entries.size(), discovered.size(), total_bytes,
                 static_cast<unsigned long long>(source_hash), out_path.c_str());
  }
  return 0;
}

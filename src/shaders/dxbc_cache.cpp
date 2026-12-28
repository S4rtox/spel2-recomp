#include "shaders/dxbc_cache.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <unordered_set>

namespace spel2 {
namespace {

constexpr char kMagic[8] = {'S', 'P', '2', 'D', 'X', 'B', 'C', '1'};
constexpr uint32_t kVersion = 1;
constexpr uint64_t kFnvOffset = 14695981039346656037ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;

inline uint64_t FnvUpdate(uint64_t h, const void* data, size_t len) {
  const auto* p = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < len; ++i) {
    h ^= p[i];
    h *= kFnvPrime;
  }
  return h;
}

inline uint64_t FnvUpdateByte(uint64_t h, uint8_t b) {
  h ^= b;
  h *= kFnvPrime;
  return h;
}

}  // namespace

uint64_t HashHlslSource(const void* src, size_t len) {
  if (!src || len == 0) return kFnvOffset;
  const auto* p = static_cast<const uint8_t*>(src);
  while (len > 0 && p[len - 1] == 0) --len;
  return FnvUpdate(kFnvOffset, p, len);
}

uint64_t ComputeShaderCacheKey(
    uint64_t source_hash,
    std::string_view entry,
    std::string_view target,
    const std::vector<std::pair<std::string, std::string>>& macros) {
  uint64_t h = kFnvOffset;
  uint8_t sh_le[8];
  for (int i = 0; i < 8; ++i) {
    sh_le[i] = static_cast<uint8_t>((source_hash >> (i * 8)) & 0xFFu);
  }
  h = FnvUpdate(h, sh_le, sizeof(sh_le));
  h = FnvUpdate(h, target.data(), target.size());
  h = FnvUpdateByte(h, 0);
  h = FnvUpdate(h, entry.data(), entry.size());
  h = FnvUpdateByte(h, 0);

  if (!macros.empty()) {
    std::vector<std::pair<std::string, std::string>> sorted = macros;
    std::sort(sorted.begin(), sorted.end());
    for (const auto& [name, def] : sorted) {
      h = FnvUpdate(h, name.data(), name.size());
      h = FnvUpdateByte(h, '=');
      h = FnvUpdate(h, def.data(), def.size());
      h = FnvUpdateByte(h, 0);
    }
  }
  return h;
}

bool DxbcCache::LoadFromMemory(const void* data, size_t size) {
  entries_.clear();
  source_hash_ = 0;
  if (!data || size < sizeof(DxbcCacheHeader)) return false;

  const auto* bytes = static_cast<const uint8_t*>(data);
  DxbcCacheHeader hdr{};
  std::memcpy(&hdr, bytes, sizeof(hdr));
  if (std::memcmp(hdr.magic, kMagic, sizeof(kMagic)) != 0 || hdr.version != kVersion) {
    return false;
  }

  const size_t index_bytes = size_t(hdr.entry_count) * sizeof(DxbcCacheIndexEntry);
  if (hdr.entry_count > (size - sizeof(DxbcCacheHeader)) / sizeof(DxbcCacheIndexEntry)) {
    return false;
  }
  const size_t data_start = sizeof(DxbcCacheHeader) + index_bytes;

  std::unordered_map<uint64_t, std::vector<uint8_t>> loaded;
  loaded.reserve(hdr.entry_count);

  for (uint32_t i = 0; i < hdr.entry_count; ++i) {
    DxbcCacheIndexEntry idx{};
    std::memcpy(&idx, bytes + sizeof(DxbcCacheHeader) + size_t(i) * sizeof(idx), sizeof(idx));
    const uint64_t off = idx.data_offset;
    const uint64_t sz = idx.data_size;
    if (off < data_start || off > size || sz > size - off) {
      return false;
    }
    std::vector<uint8_t> blob(sz);
    if (sz > 0) {
      std::memcpy(blob.data(), bytes + off, sz);
    }
    auto [it, inserted] = loaded.emplace(idx.key_hash, std::move(blob));
    if (!inserted) return false;
  }

  source_hash_ = hdr.source_hash;
  entries_ = std::move(loaded);
  return true;
}

bool DxbcCache::LoadFromFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) return false;
  const std::streamoff end_pos = in.tellg();
  if (end_pos < static_cast<std::streamoff>(sizeof(DxbcCacheHeader))) return false;
  const size_t file_size = static_cast<size_t>(end_pos);
  in.seekg(0, std::ios::beg);
  std::vector<uint8_t> buf(file_size);
  if (!in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(file_size))) {
    return false;
  }
  return LoadFromMemory(buf.data(), buf.size());
}

const std::vector<uint8_t>* DxbcCache::Find(uint64_t key_hash) const {
  auto it = entries_.find(key_hash);
  if (it == entries_.end()) return nullptr;
  return &it->second;
}

bool WriteDxbcCacheFile(
    const std::string& path,
    uint64_t source_hash,
    const std::vector<std::pair<uint64_t, std::vector<uint8_t>>>& entries) {
  if (entries.size() > std::numeric_limits<uint32_t>::max()) return false;

  std::vector<std::pair<uint64_t, const std::vector<uint8_t>*>> sorted;
  sorted.reserve(entries.size());
  std::unordered_set<uint64_t> seen;
  seen.reserve(entries.size());
  for (const auto& [key, blob] : entries) {
    if (!seen.insert(key).second) return false;
    sorted.emplace_back(key, &blob);
  }
  std::sort(sorted.begin(), sorted.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

  const uint64_t header_size = sizeof(DxbcCacheHeader);
  const uint64_t index_size = uint64_t(sorted.size()) * sizeof(DxbcCacheIndexEntry);
  uint64_t cursor = header_size + index_size;

  std::vector<DxbcCacheIndexEntry> index;
  index.reserve(sorted.size());
  for (const auto& [key, blob] : sorted) {
    if (cursor > std::numeric_limits<uint32_t>::max() ||
        blob->size() > std::numeric_limits<uint32_t>::max() ||
        cursor + blob->size() > std::numeric_limits<uint32_t>::max()) {
      return false;
    }
    DxbcCacheIndexEntry idx{};
    idx.key_hash = key;
    idx.data_offset = static_cast<uint32_t>(cursor);
    idx.data_size = static_cast<uint32_t>(blob->size());
    index.push_back(idx);
    cursor += blob->size();
  }

  DxbcCacheHeader hdr{};
  std::memcpy(hdr.magic, kMagic, sizeof(kMagic));
  hdr.version = kVersion;
  hdr.entry_count = static_cast<uint32_t>(sorted.size());
  hdr.source_hash = source_hash;

  std::filesystem::path p(path);
  if (p.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
  }

  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;

  out.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
  if (!index.empty()) {
    out.write(reinterpret_cast<const char*>(index.data()),
              static_cast<std::streamsize>(index.size() * sizeof(DxbcCacheIndexEntry)));
  }
  for (const auto& [key, blob] : sorted) {
    (void)key;
    if (!blob->empty()) {
      out.write(reinterpret_cast<const char*>(blob->data()),
                static_cast<std::streamsize>(blob->size()));
    }
  }
  return out.good();
}

}  // namespace spel2

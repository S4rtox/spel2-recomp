#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace spel2 {

struct DxbcCacheHeader {
  char magic[8];           // "SP2DXBC1"
  uint32_t version;        // 1
  uint32_t entry_count;
  uint64_t source_hash;    // FNV-1a 64-bit of trimmed HLSL source
};
static_assert(sizeof(DxbcCacheHeader) == 24);
static_assert(offsetof(DxbcCacheHeader, version) == 8);
static_assert(offsetof(DxbcCacheHeader, entry_count) == 12);
static_assert(offsetof(DxbcCacheHeader, source_hash) == 16);

struct DxbcCacheIndexEntry {
  uint64_t key_hash;
  uint32_t data_offset;
  uint32_t data_size;
};
static_assert(sizeof(DxbcCacheIndexEntry) == 16);
static_assert(offsetof(DxbcCacheIndexEntry, key_hash) == 0);
static_assert(offsetof(DxbcCacheIndexEntry, data_offset) == 8);
static_assert(offsetof(DxbcCacheIndexEntry, data_size) == 12);

uint64_t HashHlslSource(const void* src, size_t len);

uint64_t ComputeShaderCacheKey(
    uint64_t source_hash,
    std::string_view entry,
    std::string_view target,
    const std::vector<std::pair<std::string, std::string>>& macros);

class DxbcCache {
 public:
  bool LoadFromFile(const std::string& path);
  bool LoadFromMemory(const void* data, size_t size);
  const std::vector<uint8_t>* Find(uint64_t key_hash) const;
  size_t EntryCount() const { return entries_.size(); }
  uint64_t SourceHash() const { return source_hash_; }

 private:
  uint64_t source_hash_ = 0;
  std::unordered_map<uint64_t, std::vector<uint8_t>> entries_;
};

bool WriteDxbcCacheFile(
    const std::string& path,
    uint64_t source_hash,
    const std::vector<std::pair<uint64_t, std::vector<uint8_t>>>& entries);

}  // namespace spel2

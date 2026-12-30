#include "texture.hpp"

#include "../gfx/lru_cache.hpp"
#include "../gfx/presentation.hpp"
#include "../gfx/recording.hpp"
#include "../gfx/tex_copy_conv.hpp"
#include "../gfx/tex_palette_conv.hpp"
#include "../gfx/texture_convert.hpp"
#include "../gfx/texture_replacement.hpp"
#include "shader_info.hpp"

#include <absl/container/flat_hash_map.h>
#include <absl/container/flat_hash_set.h>
#include <tracy/Tracy.hpp>
#include <xxhash.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>

namespace aurora::gx {
namespace {
constexpr Module Log{"aurora::gx::texture"};

struct DynamicPaletteKey {
  const void* sourceIdentity = nullptr;
  u32 width = 0;
  u32 height = 0;
  u32 format = 0;

  bool operator==(const DynamicPaletteKey& rhs) const = default;
  template <typename H>
  friend H AbslHashValue(H h, const DynamicPaletteKey& key) {
    return H::combine(std::move(h), key.sourceIdentity, key.width, key.height, key.format);
  }
};

struct DynamicPaletteEntry {
  gfx::TextureHandle handle;
  u32 sourceRevision = 0;
  u32 tlutDataVersion = 0;
  uint64_t lastUsedFrame = 0;
};

// Digest of guest source bytes plus the guest write generation sampled before hashing them.
struct SourceStamp {
  XXH128_hash_t digest{};
  uint64_t generation = AURORA_GUEST_WRITE_UNTRACKED;
  bool valid = false;
  bool generationOnly = false;
};

// What source_unchanged learned when it had to hash, so a miss can reuse the digest.
struct SourceProbe {
  XXH128_hash_t digest{};
  uint64_t generation = AURORA_GUEST_WRITE_UNTRACKED;
  bool hashed = false;
};

struct CachedTextureEntry {
  gfx::TextureHandle handle;
  // handle->contentVersion when stored; a streaming texture rewritten since then no longer holds this entry's bytes.
  u32 contentVersion = 0;
  u32 texDataVersion = 0;
  u32 tlutObjId = 0;
  u32 tlutDataVersion = 0;
  uint64_t replacementId = 0;
  uint64_t lastUsedFrame = 0;
  uint64_t validationRevision = 0;
  SourceStamp texture;
  SourceStamp tlut;
};

struct CachedTlutTextureEntry {
  gfx::TextureHandle handle;
  u32 tlutDataVersion = 0;
  uint64_t validationRevision = 0;
  SourceStamp source;
};

struct TlutObjectCache {
  CachedTlutTextureEntry tlutTexture;
  absl::flat_hash_map<DynamicPaletteKey, DynamicPaletteEntry> dynamicPaletteTextures;
  absl::flat_hash_set<u32> staticTextureUsers;
  uint64_t lastUsedFrame = 0;
};

struct TextureContentKey {
  XXH128_hash_t textureHash{};
  u32 width = 0;
  u32 height = 0;
  u32 format = 0;
  u32 mipCount = 0;
  XXH128_hash_t tlutHash{};
  u32 tlutFormat = 0;
  u16 tlutEntries = 0;

  bool operator==(const TextureContentKey& rhs) const noexcept {
    return textureHash.low64 == rhs.textureHash.low64 && textureHash.high64 == rhs.textureHash.high64 &&
           width == rhs.width && height == rhs.height && format == rhs.format && mipCount == rhs.mipCount &&
           tlutHash.low64 == rhs.tlutHash.low64 && tlutHash.high64 == rhs.tlutHash.high64 &&
           tlutFormat == rhs.tlutFormat && tlutEntries == rhs.tlutEntries;
  }

  template <typename H>
  friend H AbslHashValue(H h, const TextureContentKey& key) {
    return H::combine(std::move(h), key.textureHash.low64, key.textureHash.high64, key.width, key.height, key.format,
                      key.mipCount, key.tlutHash.low64, key.tlutHash.high64, key.tlutFormat, key.tlutEntries);
  }
};

struct StreamingSourceKey {
  const void* data = nullptr;
  u32 width = 0;
  u32 height = 0;
  u32 format = 0;
  u32 mipCount = 0;

  bool operator==(const StreamingSourceKey& rhs) const = default;
  template <typename H>
  friend H AbslHashValue(H h, const StreamingSourceKey& key) {
    return H::combine(std::move(h), key.data, key.width, key.height, key.format, key.mipCount);
  }
};

// Change history of one non-palette static source. Once its bytes keep changing it owns `handle`, which is never
// shared through the content cache, so it can be rewritten in place.
struct StreamingSource {
  XXH128_hash_t digest{};
  uint64_t lastChangeFrame = 0;
  uint32_t changeStreak = 0;
  uint64_t lastUsedFrame = 0;
  gfx::TextureHandle handle;
  std::optional<XXH128_hash_t> handleDigest;
  uint64_t handleGeneration = AURORA_GUEST_WRITE_UNTRACKED;
};

#if defined(_WIN32) && defined(WINAPI_FAMILY) && (WINAPI_FAMILY == WINAPI_FAMILY_APP)
constexpr size_t SourceKeyCacheMaxEntries = 2048;
constexpr gfx::LruCacheLimits CopyCacheLimits{
    .bytes = 16ull * 1024 * 1024,
    .idleFrames = 16,
    .sweepFrames = 16,
};
#else
constexpr size_t SourceKeyCacheMaxEntries = 16384;
constexpr gfx::LruCacheLimits CopyCacheLimits = gfx::RenderTextureCacheLimits;
#endif

struct SourceKeyCacheEntry {
  aurora::texture::TextureSourceKey sourceKey;
  uint32_t minTlutIndex = UINT32_MAX;
  uint32_t maxTlutIndex = 0;
};

struct SourceKeyCacheKey {
  XXH128_hash_t hash;

  bool operator==(const SourceKeyCacheKey& rhs) const noexcept {
    return hash.low64 == rhs.hash.low64 && hash.high64 == rhs.hash.high64;
  }

  template <typename H>
  friend H AbslHashValue(H h, const SourceKeyCacheKey& key) {
    return H::combine(std::move(h), key.hash.low64, key.hash.high64);
  }
};

absl::flat_hash_map<u32, CachedTextureEntry> s_textureObjectCaches;
absl::flat_hash_map<u32, TlutObjectCache> s_tlutObjectCaches;
absl::flat_hash_map<SourceKeyCacheKey, SourceKeyCacheEntry> s_sourceKeyCache;
absl::flat_hash_map<uint64_t, absl::flat_hash_set<u32>> s_replacementUsers;
absl::flat_hash_map<StreamingSourceKey, StreamingSource> s_streamingSources;
TextureStats s_stats;
gfx::LruCache<TextureContentKey, gfx::TextureHandle> s_contentCache{
    {.bytes = texture::ContentCacheBudgetBytes},
    [](const gfx::TextureHandle&) { ++s_stats.evictions; },
};
void retire_copy_texture(const GXState::CopyTextureRef& copy);
gfx::LruCache<GXState::CopyTextureKey, GXState::CopyTextureRef> s_copyCache{
    CopyCacheLimits,
    retire_copy_texture,
};
uint64_t s_frameCount = 0;
uint64_t s_bindGeneration = 1;
std::atomic<uint64_t> s_pendingInvalidations = 0;
std::atomic<uint64_t> s_pendingCacheClears = 0;
uint64_t s_validationRevision = 1;
bool s_validationRevisionUsed = false;

#if DEBUG
constexpr bool BuildSourceKeyForDebug = true;
#else
constexpr bool BuildSourceKeyForDebug = false;
#endif

constexpr uint32_t div_ceil(uint32_t value, uint32_t divisor) noexcept { return (value + divisor - 1) / divisor; }

void do_clear_static_texture_cache() noexcept {
  s_textureObjectCaches.clear();
  s_replacementUsers.clear();
  s_streamingSources.clear();
  for (auto& [_, cache] : s_tlutObjectCaches) {
    cache.staticTextureUsers.clear();
  }
}

void apply_pending_invalidations() noexcept {
  const uint64_t pendingCacheClears = s_pendingCacheClears.exchange(0, std::memory_order_acq_rel);
  const uint64_t pendingInvalidations = s_pendingInvalidations.exchange(0, std::memory_order_acq_rel);
  if (pendingCacheClears != 0) {
    do_clear_static_texture_cache();
  }
  s_bindGeneration += pendingCacheClears + pendingInvalidations;
  if (s_bindGeneration == 0) {
    s_bindGeneration = 1;
  }
}

DynamicPaletteKey make_dynamic_palette_key(const GXTexObj_& obj, const GXState::CopyTextureRef& source) {
  return {
      .sourceIdentity = source.handle.get(),
      .width = obj.width(),
      .height = obj.height(),
      .format = obj.format(),
  };
}

void clear_texture_dependency(u32 texObjId, u32 tlutObjId, uint64_t replacementId) {
  if (texObjId == 0) {
    return;
  }
  if (tlutObjId != 0) {
    if (auto it = s_tlutObjectCaches.find(tlutObjId); it != s_tlutObjectCaches.end()) {
      it->second.staticTextureUsers.erase(texObjId);
      if (!it->second.tlutTexture.handle && it->second.dynamicPaletteTextures.empty() &&
          it->second.staticTextureUsers.empty()) {
        s_tlutObjectCaches.erase(it);
      }
    }
  }
  if (replacementId != 0) {
    if (auto it = s_replacementUsers.find(replacementId); it != s_replacementUsers.end()) {
      it->second.erase(texObjId);
      if (it->second.empty()) {
        s_replacementUsers.erase(it);
      }
    }
  }
}

void clear_texture_dependency(u32 texObjId, const CachedTextureEntry& entry) {
  clear_texture_dependency(texObjId, entry.tlutObjId, entry.replacementId);
}

uint64_t source_generation(const void* data, size_t size) noexcept {
  return gfx::presentation::guest_write_generation(data, size);
}

SourceStamp make_stamp(const XXH128_hash_t& digest, uint64_t generation) noexcept {
  return {.digest = digest, .generation = generation, .valid = true};
}

// A stamp whose write generation is unchanged skips the digest; untracked sources are always re-hashed.
bool source_unchanged(const void* data, size_t size, SourceStamp& stamp, SourceProbe* probe = nullptr) noexcept {
  if (!stamp.valid) {
    return true;
  }
  const uint64_t generation = source_generation(data, size);
  if (generation != AURORA_GUEST_WRITE_UNTRACKED && generation == stamp.generation) {
    return true;
  }
  if (stamp.generationOnly) {
    return false;
  }
  const XXH128_hash_t digest = XXH3_128bits(data, size);
  s_stats.hashedBytes += size;
  if (probe != nullptr) {
    *probe = {.digest = digest, .generation = generation, .hashed = true};
  }
  if (!XXH128_isEqual(digest, stamp.digest)) {
    return false;
  }
  stamp.generation = generation;
  return true;
}

bool validate_texture_entry(CachedTextureEntry& entry, const GXTexObj_& obj, const GXTlutObj_* tlut,
                            SourceProbe* textureProbe = nullptr) noexcept {
  if (entry.validationRevision == s_validationRevision) {
    return true;
  }
  const size_t textureBytes = texture::texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count());
  if (!source_unchanged(obj.data, textureBytes, entry.texture, textureProbe)) {
    return false;
  }
  if (tlut != nullptr && !source_unchanged(tlut->data, texture::tlut_source_size(tlut->numEntries), entry.tlut)) {
    return false;
  }
  entry.validationRevision = s_validationRevision;
  s_validationRevisionUsed = true;
  return true;
}

void store_cached_texture(const GXTexObj_& obj, gfx::TextureHandle handle, u32 tlutObjId = 0, u32 tlutDataVersion = 0,
                          uint64_t replacementId = 0, SourceStamp textureStamp = {}, SourceStamp tlutStamp = {}) {
  if (obj.texObjId == 0) {
    return;
  }

  auto& entry = s_textureObjectCaches[obj.texObjId];
  if (entry.tlutObjId != tlutObjId || entry.replacementId != replacementId) {
    clear_texture_dependency(obj.texObjId, entry);
  }

  entry.handle = std::move(handle);
  entry.contentVersion = entry.handle ? entry.handle->contentVersion : 0;
  entry.texDataVersion = obj.texDataVersion;
  entry.tlutObjId = tlutObjId;
  entry.tlutDataVersion = tlutDataVersion;
  entry.replacementId = replacementId;
  entry.lastUsedFrame = s_frameCount;
  entry.validationRevision = s_validationRevision;
  entry.texture = textureStamp;
  entry.tlut = tlutStamp;
  s_validationRevisionUsed = true;

  if (tlutObjId != 0) {
    auto& cache = s_tlutObjectCaches[tlutObjId];
    cache.staticTextureUsers.insert(obj.texObjId);
    cache.lastUsedFrame = s_frameCount;
  }
  if (replacementId != 0) {
    s_replacementUsers[replacementId].insert(obj.texObjId);
  }
}

gfx::TextureHandle find_content_texture(const TextureContentKey& key) {
  if (const auto* handle = s_contentCache.find(key)) {
    ++s_stats.contentHits;
    return *handle;
  }
  return {};
}

uint64_t texture_handle_size(const gfx::TextureHandle& handle) noexcept {
  if (!handle) {
    return 0;
  }
  return gfx::calc_texture_size(handle->format, handle->size.width, handle->size.height, handle->mipCount);
}

void update_cache_stats() {
  s_stats.contentCacheBytes = s_contentCache.cached_bytes();
  s_stats.contentCacheEntries = s_contentCache.cached_count();
  s_stats.copyCacheBytes = s_copyCache.cached_bytes();
  s_stats.copyCacheEntries = s_copyCache.cached_count();
  s_stats.currentCopyBytes = s_copyCache.pinned_bytes();
}

void retire_copy_texture(const GXState::CopyTextureRef& copy) {
  for (auto& [_, cache] : s_tlutObjectCaches) {
    absl::erase_if(cache.dynamicPaletteTextures,
                   [&](const auto& entry) { return entry.first.sourceIdentity == copy.handle.get(); });
  }
  ++s_stats.copyCacheEvictions;
}

void cache_content_texture(TextureContentKey key, const gfx::TextureHandle& handle) {
  const uint64_t bytes = texture_handle_size(handle);
  if (bytes == 0 || bytes > s_contentCache.budget()) {
    return;
  }
  s_contentCache.insert(std::move(key), handle, bytes);
  update_cache_stats();
}

struct TextureKeys {
  TextureContentKey contentKey;
  std::optional<aurora::texture::TextureSourceKey> sourceKey;
};

// `textureProbe`: a digest of these exact texture bytes that validation already computed, if any.
TextureKeys hash_texture_source(const GXTexObj_& obj, const GXTlutObj_* tlut, bool buildSourceKey,
                                const SourceProbe& textureProbe = {}) {
  ZoneScoped;
  const size_t textureBytes = texture::texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count());
  CHECK(obj.has_data() && textureBytes != 0, "invalid texture source for content hash");

  TextureKeys keys;
  keys.contentKey = {
      .textureHash = textureProbe.hashed ? textureProbe.digest : XXH3_128bits(obj.data, textureBytes),
      .width = obj.width(),
      .height = obj.height(),
      .format = obj.format(),
      .mipCount = obj.mip_count(),
  };
  if (!textureProbe.hashed) {
    s_stats.hashedBytes += textureBytes;
  }

  uint32_t minTlutIndex = UINT32_MAX;
  uint32_t maxTlutIndex = 0;
  if (buildSourceKey) {
    if (const auto it = s_sourceKeyCache.find(SourceKeyCacheKey{keys.contentKey.textureHash});
        it != s_sourceKeyCache.end()) {
      keys.sourceKey = it->second.sourceKey;
      minTlutIndex = it->second.minTlutIndex;
      maxTlutIndex = it->second.maxTlutIndex;
      buildSourceKey = false;
    }
  }
  if (buildSourceKey) {
    const size_t baseBytes = texture::texture_source_size(obj.format(), obj.width(), obj.height(), 1);
    keys.sourceKey = aurora::texture::TextureSourceKey{
        .textureHash = XXH64(obj.data, baseBytes, 0),
        .width = obj.width(),
        .height = obj.height(),
        .format = obj.format(),
        .hasTlut = is_palette_format(obj.format()),
    };

    const auto* textureData = static_cast<const uint8_t*>(obj.data);
    switch (obj.format()) {
    case GX_TF_C4:
      for (size_t i = 0; i < baseBytes; ++i) {
        minTlutIndex = std::min(
            {minTlutIndex, static_cast<uint32_t>(textureData[i] & 0xf), static_cast<uint32_t>(textureData[i] >> 4)});
        maxTlutIndex = std::max(
            {maxTlutIndex, static_cast<uint32_t>(textureData[i] & 0xf), static_cast<uint32_t>(textureData[i] >> 4)});
      }
      break;
    case GX_TF_C8:
      for (size_t i = 0; i < baseBytes; ++i) {
        minTlutIndex = std::min(minTlutIndex, static_cast<uint32_t>(textureData[i]));
        maxTlutIndex = std::max(maxTlutIndex, static_cast<uint32_t>(textureData[i]));
      }
      break;
    case GX_TF_C14X2:
      for (size_t i = 0; i + sizeof(uint16_t) <= baseBytes; i += sizeof(uint16_t)) {
        uint16_t value = 0;
        std::memcpy(&value, textureData + i, sizeof(value));
        const uint32_t index = bswap(value) & 0x3fff;
        minTlutIndex = std::min(minTlutIndex, index);
        maxTlutIndex = std::max(maxTlutIndex, index);
      }
      break;
    default:
      break;
    }

    if (s_sourceKeyCache.size() >= SourceKeyCacheMaxEntries) {
      s_sourceKeyCache.clear();
    }
    s_sourceKeyCache.emplace(SourceKeyCacheKey{keys.contentKey.textureHash},
                             SourceKeyCacheEntry{*keys.sourceKey, minTlutIndex, maxTlutIndex});
  }

  if (tlut != nullptr) {
    const size_t tlutBytes = texture::tlut_source_size(tlut->numEntries);
    CHECK(tlut->data != nullptr && tlutBytes != 0, "invalid TLUT source for content hash");
    keys.contentKey.tlutHash = XXH3_128bits(tlut->data, tlutBytes);
    keys.contentKey.tlutFormat = static_cast<u32>(tlut->format);
    keys.contentKey.tlutEntries = tlut->numEntries;
    s_stats.hashedBytes += tlutBytes;

    if (keys.sourceKey.has_value() && minTlutIndex != UINT32_MAX) {
      const size_t tlutOffset = static_cast<size_t>(minTlutIndex) * sizeof(uint16_t);
      const size_t referencedBytes = static_cast<size_t>(maxTlutIndex + 1 - minTlutIndex) * sizeof(uint16_t);
      if (tlutOffset + referencedBytes <= tlutBytes) {
        const auto* tlutData = static_cast<const uint8_t*>(tlut->data);
        keys.sourceKey->tlutHash = XXH64(tlutData + tlutOffset, referencedBytes, 0);
      }
    }
  }
  return keys;
}

gfx::TextureHandle get_tlut_texture(const GXTlutObj_& tlut) {
  if (tlut.tlutObjId != 0) {
    auto& cache = s_tlutObjectCaches[tlut.tlutObjId];
    cache.lastUsedFrame = s_frameCount;
    auto& cached = cache.tlutTexture;
    if (cached.handle && cached.tlutDataVersion == tlut.tlutDataVersion) {
      if (cached.validationRevision == s_validationRevision) {
        return cached.handle;
      }
      if (source_unchanged(tlut.data, texture::tlut_source_size(tlut.numEntries), cached.source)) {
        cached.validationRevision = s_validationRevision;
        s_validationRevisionUsed = true;
        return cached.handle;
      }
    }
    cache.dynamicPaletteTextures.clear();
    for (const u32 texObjId : cache.staticTextureUsers) {
      if (const auto textureIt = s_textureObjectCaches.find(texObjId); textureIt != s_textureObjectCaches.end()) {
        const uint64_t replacementId = textureIt->second.replacementId;
        s_textureObjectCaches.erase(textureIt);
        clear_texture_dependency(texObjId, 0, replacementId);
      }
    }
    cache.staticTextureUsers.clear();
  }

  const size_t sourceBytes = texture::tlut_source_size(tlut.numEntries);
  const uint64_t generation = source_generation(tlut.data, sourceBytes);
  const XXH128_hash_t digest = XXH3_128bits(tlut.data, sourceBytes);
  const auto handle = gfx::new_static_texture_2d(tlut.numEntries, 1, 1, gfx::tlut_texture_format(tlut.format),
                                                 {static_cast<const u8*>(tlut.data), sourceBytes}, true, "Loaded TLUT");
  if (tlut.tlutObjId != 0) {
    auto& cache = s_tlutObjectCaches[tlut.tlutObjId];
    cache.tlutTexture.handle = handle;
    cache.tlutTexture.tlutDataVersion = tlut.tlutDataVersion;
    cache.tlutTexture.validationRevision = s_validationRevision;
    cache.tlutTexture.source = make_stamp(digest, generation);
    s_validationRevisionUsed = true;
    cache.lastUsedFrame = s_frameCount;
  }
  return handle;
}

gfx::TextureHandle resolve_dynamic_palette_texture(const GXTexObj_& obj, const GXState::CopyTextureRef& source,
                                                   const GXTlutObj_& tlut) {
  ZoneScoped;

  const auto tlutHandle = get_tlut_texture(tlut);
  auto& tlutCache = s_tlutObjectCaches[tlut.tlutObjId];
  tlutCache.lastUsedFrame = s_frameCount;
  auto& entry = tlutCache.dynamicPaletteTextures[make_dynamic_palette_key(obj, source)];
  entry.lastUsedFrame = s_frameCount;
  if (!entry.handle) {
    // Use source size instead of target (logical) size.
    entry.handle = gfx::new_conv_texture(source.handle->size.width, source.handle->size.height, GX_TF_RGBA8,
                                         "GX Dynamic Palette Texture");
  }
  if (entry.sourceRevision != source.revision || entry.tlutDataVersion != tlut.tlutDataVersion) {
    gfx::queue_palette_conv({
        .variant = obj.format() == GX_TF_C4 ? gfx::tex_palette_conv::Variant::FromFloat4
                                            : gfx::tex_palette_conv::Variant::FromFloat8,
        .src = source.handle,
        .dst = entry.handle,
        .tlut = tlutHandle,
    });
    entry.sourceRevision = source.revision;
    entry.tlutDataVersion = tlut.tlutDataVersion;
  }
  return entry.handle;
}

u32 resolved_format_for_handle(const gfx::TextureHandle& handle) {
  if (!handle) {
    return GX_TF_RGBA8;
  }
  if (handle->gxFormat != gfx::InvalidTextureFormat) {
    return handle->gxFormat;
  }
  return GX_TF_RGBA8_PC;
}

void touch_bound_texture(const GXTexObj_& obj) {
  if (auto it = s_textureObjectCaches.find(obj.texObjId); it != s_textureObjectCaches.end()) {
    it->second.lastUsedFrame = s_frameCount;
    if (it->second.tlutObjId != 0) {
      if (auto tlutIt = s_tlutObjectCaches.find(it->second.tlutObjId); tlutIt != s_tlutObjectCaches.end()) {
        tlutIt->second.lastUsedFrame = s_frameCount;
      }
    }
  }

  if (!is_palette_format(obj.format()) || obj.tlut >= g_gxState.loadedTluts.size()) {
    return;
  }
  const auto copyIt = g_gxState.copyTextures.find(obj.data);
  if (copyIt == g_gxState.copyTextures.end()) {
    return;
  }
  const auto& tlut = g_gxState.loadedTluts[obj.tlut];
  if (auto tlutIt = s_tlutObjectCaches.find(tlut.tlutObjId); tlutIt != s_tlutObjectCaches.end()) {
    tlutIt->second.lastUsedFrame = s_frameCount;
    if (auto dynamicIt = tlutIt->second.dynamicPaletteTextures.find(make_dynamic_palette_key(obj, copyIt->second));
        dynamicIt != tlutIt->second.dynamicPaletteTextures.end()) {
      dynamicIt->second.lastUsedFrame = s_frameCount;
    }
  }
}

void sweep_object_caches() {
  const auto expired = [](uint64_t lastUsedFrame) {
    return s_frameCount > lastUsedFrame && s_frameCount - lastUsedFrame > texture::ObjectCacheIdleFrames;
  };

  for (auto it = s_textureObjectCaches.begin(); it != s_textureObjectCaches.end();) {
    if (expired(it->second.lastUsedFrame)) {
      const u32 texObjId = it->first;
      const CachedTextureEntry entry = it->second;
      s_textureObjectCaches.erase(it++);
      clear_texture_dependency(texObjId, entry);
    } else {
      ++it;
    }
  }

  for (auto it = s_streamingSources.begin(); it != s_streamingSources.end();) {
    auto& source = it->second;
    if (source.handle && source.handle->lastSampledFrame != UINT64_MAX) {
      source.lastUsedFrame = std::max(source.lastUsedFrame, source.handle->lastSampledFrame);
    }
    const uint64_t idle = s_frameCount > source.lastUsedFrame ? s_frameCount - source.lastUsedFrame : 0;
    if (source.handle && idle > texture::StreamingIdleFrames) {
      source.handle.reset();
    }
    if (!source.handle && expired(source.lastUsedFrame)) {
      s_streamingSources.erase(it++);
    } else {
      ++it;
    }
  }

  for (auto cacheIt = s_tlutObjectCaches.begin(); cacheIt != s_tlutObjectCaches.end();) {
    auto& cache = cacheIt->second;
    for (auto it = cache.dynamicPaletteTextures.begin(); it != cache.dynamicPaletteTextures.end();) {
      if (expired(it->second.lastUsedFrame)) {
        cache.dynamicPaletteTextures.erase(it++);
      } else {
        ++it;
      }
    }
    if (expired(cache.lastUsedFrame) && cache.staticTextureUsers.empty() && cache.dynamicPaletteTextures.empty()) {
      s_tlutObjectCaches.erase(cacheIt++);
    } else {
      ++cacheIt;
    }
  }
}

bool use_replacement(std::optional<gfx::texture_replacement::ReplacementResult> replacement, gfx::TextureHandle& handle,
                     uint64_t& replacementId) noexcept {
  if (!replacement.has_value()) {
    return false;
  }
  handle = std::move(replacement->handle);
  replacementId = replacement->id;
  if (handle) {
    ++s_stats.replacementHits;
  }
  return true;
}

gfx::TextureHandle new_static_source_texture(const GXTexObj_& obj, const TextureKeys& keys) {
#if DEBUG
  const auto name = gfx::texture_replacement::build_texture_replacement_name(*keys.sourceKey);
  const auto nameStr = name.c_str();
#else
  const auto nameStr = "GX Static Texture";
#endif
  const size_t sourceBytes = texture::texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count());
  auto handle = gfx::new_static_texture_2d(obj.width(), obj.height(), obj.mip_count(), obj.format(),
                                           {static_cast<const uint8_t*>(obj.data), sourceBytes}, false, nameStr);
  ++s_stats.misses;
  s_stats.uploadBytes += texture_handle_size(handle);
  return handle;
}

StreamingSourceKey streaming_key(const GXTexObj_& obj) {
  return {
      .data = obj.data,
      .width = obj.width(),
      .height = obj.height(),
      .format = obj.format(),
      .mipCount = obj.mip_count(),
  };
}

void rewrite_stream(StreamingSource& source, const GXTexObj_& obj, uint64_t generation,
                    std::optional<XXH128_hash_t> digest) {
  const size_t sourceBytes = texture::texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count());
  gfx::write_texture(*source.handle, {static_cast<const uint8_t*>(obj.data), sourceBytes});
  ++source.handle->contentVersion;
  source.handleDigest = digest;
  source.handleGeneration = generation;
  ++s_stats.streamingUpdates;
  s_stats.uploadBytes += texture_handle_size(source.handle);
}

gfx::TextureHandle resolve_tracked_stream(const GXTexObj_& obj, uint64_t generation) {
  const auto it = s_streamingSources.find(streaming_key(obj));
  if (it == s_streamingSources.end() || !it->second.handle) {
    return {};
  }
  auto& source = it->second;
  if (source.handleGeneration == generation) {
    ++s_stats.streamingHits;
  } else if (source.handle->lastSampledFrame != s_frameCount) {
    rewrite_stream(source, obj, generation, std::nullopt);
  } else {
    return {};
  }
  source.lastUsedFrame = s_frameCount;
  return source.handle;
}

// Content for a non-palette, non-replaced static source that missed the object cache. Draws recorded earlier in
// this frame see an in-place rewrite (its upload is encoded ahead of their pass), so a streaming texture already
// sampled this frame is replaced by a fresh one instead; earlier frames' draws are unaffected.
gfx::TextureHandle resolve_streaming_source(const GXTexObj_& obj, const TextureKeys& keys, uint64_t generation) {
  const TextureContentKey& contentKey = keys.contentKey;
  const XXH128_hash_t& digest = contentKey.textureHash;
  auto [it, inserted] = s_streamingSources.try_emplace(streaming_key(obj));
  auto& source = it->second;
  source.lastUsedFrame = s_frameCount;
  if (inserted) {
    source.digest = digest;
  } else if (!XXH128_isEqual(source.digest, digest)) {
    const bool recent =
        source.changeStreak != 0 && s_frameCount - source.lastChangeFrame <= texture::StreamingChangeWindowFrames;
    source.changeStreak = recent ? source.changeStreak + 1 : 1;
    source.lastChangeFrame = s_frameCount;
    source.digest = digest;
  }

  if (source.handle && source.handleDigest && XXH128_isEqual(*source.handleDigest, digest)) {
    source.handleGeneration = generation;
    ++s_stats.streamingHits;
    return source.handle;
  }
  if (auto handle = find_content_texture(contentKey)) {
    return handle;
  }
  if (source.handle && source.handle->lastSampledFrame != s_frameCount) {
    rewrite_stream(source, obj, generation, digest);
    return source.handle;
  }
  if (source.handle || source.changeStreak >= 2) {
    source.handle = new_static_source_texture(obj, keys);
    source.handleDigest = digest;
    source.handleGeneration = generation;
    return source.handle;
  }
  auto handle = new_static_source_texture(obj, keys);
  cache_content_texture(contentKey, handle);
  return handle;
}
} // namespace

const TextureStats& texture_stats() noexcept { return s_stats; }

namespace texture {
GXState::CopyTextureRef resolve_copy_texture(const GXState::CopyTextureKey& key) noexcept {
  ZoneScoped;
  auto* copy = s_copyCache.pin(key);
  auto& current = g_gxState.copyTextures[key.dest];
  if (current && current.key != key) {
    s_copyCache.unpin(current.key);
  }
  if (copy) {
    ++s_stats.copyCacheHits;
  } else {
    auto handle = gfx::tex_copy_conv::needs_conversion(key.format)
                      ? gfx::new_conv_texture(key.width, key.height, key.format, "Copy Conv Texture")
                      : gfx::new_render_texture(key.width, key.height, GX_TF_RGBA8, "Resolved Texture");
    const uint64_t bytes = texture_handle_size(handle);
    copy = &s_copyCache.insert_pinned(key, {.handle = std::move(handle), .key = key}, bytes);
    ++s_stats.copyCacheMisses;
  }
  if (copy->revision == 0 || s_frameCount - copy->producedFrame > 3) {
    copy->consecutiveFrames = 0;
  } else if (s_frameCount != copy->producedFrame) {
    ++copy->consecutiveFrames;
  }
  copy->producedFrame = s_frameCount;
  ++copy->revision;
  current = *copy;
  update_cache_stats();
  invalidate_bindings();
  return current;
}

size_t texture_source_size(u32 format, u32 width, u32 height, u32 mipCount) noexcept {
  if (width == 0 || height == 0 || mipCount == 0) {
    return 0;
  }

  uint64_t total = 0;
  for (u32 mip = 0; mip < mipCount; ++mip) {
    const uint64_t mipWidth = std::max(width >> mip, 1u);
    const uint64_t mipHeight = std::max(height >> mip, 1u);
    switch (format) {
    case GX_TF_R8_PC:
      total += mipWidth * mipHeight;
      break;
    case GX_TF_RG8_PC:
      total += mipWidth * mipHeight * 2;
      break;
    case GX_TF_RGBA8_PC:
      total += mipWidth * mipHeight * 4;
      break;
    case GX_TF_BC1_PC:
      total += div_ceil(static_cast<u32>(mipWidth), 4) * div_ceil(static_cast<u32>(mipHeight), 4) * 8;
      break;
    case GX_TF_I4:
    case GX_TF_C4:
    case GX_TF_CMPR:
      total += div_ceil(static_cast<u32>(mipWidth), 8) * div_ceil(static_cast<u32>(mipHeight), 8) * 32;
      break;
    case GX_TF_I8:
    case GX_TF_IA4:
    case GX_TF_C8:
      total += div_ceil(static_cast<u32>(mipWidth), 8) * div_ceil(static_cast<u32>(mipHeight), 4) * 32;
      break;
    case GX_TF_IA8:
    case GX_TF_RGB565:
    case GX_TF_RGB5A3:
    case GX_TF_C14X2:
      total += div_ceil(static_cast<u32>(mipWidth), 4) * div_ceil(static_cast<u32>(mipHeight), 4) * 32;
      break;
    case GX_TF_RGBA8:
      total += div_ceil(static_cast<u32>(mipWidth), 4) * div_ceil(static_cast<u32>(mipHeight), 4) * 64;
      break;
    default:
      return 0;
    }
  }
  CHECK(total <= SIZE_MAX, "texture source size overflow");
  return static_cast<size_t>(total);
}

size_t tlut_source_size(u16 numEntries) noexcept { return static_cast<size_t>(numEntries) * sizeof(u16); }

void invalidate_bindings() noexcept { s_pendingInvalidations.fetch_add(1, std::memory_order_release); }

void invalidate_sources() noexcept {
  // Nothing was validated since the last bump, so every entry is already stale.
  if (!s_validationRevisionUsed) {
    return;
  }
  ++s_validationRevision;
  s_validationRevisionUsed = false;
  invalidate_bindings();
}

uint64_t current_bind_generation() noexcept {
  apply_pending_invalidations();
  return s_bindGeneration;
}

void invalidate_replacement(uint64_t replacementId) noexcept {
  const auto users = s_replacementUsers.find(replacementId);
  if (users == s_replacementUsers.end()) {
    return;
  }

  auto texObjIds = std::move(users->second);
  s_replacementUsers.erase(users);
  for (const u32 texObjId : texObjIds) {
    const auto it = s_textureObjectCaches.find(texObjId);
    if (it == s_textureObjectCaches.end()) {
      continue;
    }
    const CachedTextureEntry entry = it->second;
    s_textureObjectCaches.erase(it);
    clear_texture_dependency(texObjId, entry.tlutObjId, 0);
  }
}

gfx::TextureHandle resolve_static_texture(const GXTexObj_& obj) {
  ZoneScoped;

  SourceProbe probe;
  if (obj.texObjId != 0) {
    if (const auto it = s_textureObjectCaches.find(obj.texObjId); it != s_textureObjectCaches.end()) {
      auto& entry = it->second;
      if (entry.handle && entry.texDataVersion == obj.texDataVersion && entry.tlutObjId == 0 &&
          entry.handle->contentVersion == entry.contentVersion && validate_texture_entry(entry, obj, nullptr, &probe)) {
        entry.lastUsedFrame = s_frameCount;
        ++s_stats.objectHits;
        return entry.handle;
      }
    }
  }

  const size_t textureBytes = texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count());
  // A reused digest must be stamped with the generation sampled before it was hashed.
  const uint64_t textureGeneration = probe.hashed ? probe.generation : source_generation(obj.data, textureBytes);
  gfx::TextureHandle handle;
  uint64_t replacementId = 0;
  std::optional<TextureKeys> keys;
  bool trackedI8 = false;
  if (!use_replacement(gfx::texture_replacement::find_pointer_replacement(obj), handle, replacementId)) {
    const bool needsSourceKey = gfx::texture_replacement::should_build_source_key();
    trackedI8 = !needsSourceKey && obj.format() == GX_TF_I8 && obj.mip_count() == 1 &&
                textureGeneration != AURORA_GUEST_WRITE_UNTRACKED;
    if (trackedI8) {
      handle = resolve_tracked_stream(obj, textureGeneration);
    }
    if (!handle) {
      keys = hash_texture_source(obj, nullptr, needsSourceKey || BuildSourceKeyForDebug, probe);
      if (keys->sourceKey.has_value()) {
        use_replacement(gfx::texture_replacement::find_source_replacement(obj, *keys->sourceKey), handle, replacementId);
      }
    }
  }
  if (!handle) {
    if (!keys.has_value()) {
      keys = hash_texture_source(obj, nullptr, BuildSourceKeyForDebug, probe);
    }
    // A pending replacement keeps the shared vanilla texture; only unreplaced sources may stream.
    if (replacementId == 0) {
      handle = resolve_streaming_source(obj, *keys, textureGeneration);
    } else {
      handle = find_content_texture(keys->contentKey);
      if (!handle) {
        handle = new_static_source_texture(obj, *keys);
        cache_content_texture(keys->contentKey, handle);
      }
    }
  }
  if (!obj.no_cache()) {
    SourceStamp textureStamp =
        keys.has_value() ? make_stamp(keys->contentKey.textureHash, textureGeneration) : SourceStamp{};
    if (trackedI8 && !keys) {
      textureStamp = {.generation = textureGeneration, .valid = true, .generationOnly = true};
    } else if (trackedI8) {
      const auto it = s_streamingSources.find(streaming_key(obj));
      textureStamp.generationOnly = it != s_streamingSources.end() && it->second.handle == handle;
    }
    store_cached_texture(obj, handle, 0, 0, replacementId, textureStamp);
  }
  return handle;
}

gfx::TextureHandle resolve_static_palette_texture(const GXTexObj_& obj, const GXTlutObj_& tlut) {
  ZoneScoped;

  SourceProbe probe;
  if (obj.texObjId != 0) {
    if (const auto it = s_textureObjectCaches.find(obj.texObjId); it != s_textureObjectCaches.end()) {
      auto& entry = it->second;
      if (entry.handle && entry.texDataVersion == obj.texDataVersion && entry.tlutObjId == tlut.tlutObjId &&
          entry.tlutDataVersion == tlut.tlutDataVersion && validate_texture_entry(entry, obj, &tlut, &probe)) {
        entry.lastUsedFrame = s_frameCount;
        if (auto tlutIt = s_tlutObjectCaches.find(tlut.tlutObjId); tlutIt != s_tlutObjectCaches.end()) {
          tlutIt->second.lastUsedFrame = s_frameCount;
        }
        ++s_stats.objectHits;
        return entry.handle;
      }
    }
  }

  const uint64_t textureGeneration =
      probe.hashed ? probe.generation
                   : source_generation(obj.data,
                                       texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count()));
  const uint64_t tlutGeneration = source_generation(tlut.data, tlut_source_size(tlut.numEntries));
  gfx::TextureHandle handle;
  uint64_t replacementId = 0;
  std::optional<TextureKeys> keys;
  if (!use_replacement(gfx::texture_replacement::find_pointer_replacement(obj), handle, replacementId)) {
    keys = hash_texture_source(obj, &tlut, gfx::texture_replacement::should_build_source_key(), probe);
    if (keys->sourceKey.has_value()) {
      use_replacement(gfx::texture_replacement::find_source_replacement(obj, *keys->sourceKey), handle, replacementId);
    }
  }
  if (!handle) {
    if (!keys.has_value()) {
      keys = hash_texture_source(obj, &tlut, false, probe);
    }
    handle = find_content_texture(keys->contentKey);
    if (!handle) {
      const size_t textureBytes = texture_source_size(obj.format(), obj.width(), obj.height(), obj.mip_count());
      const size_t tlutBytes = tlut_source_size(tlut.numEntries);
      auto converted = gfx::convert_texture_palette(obj.format(), obj.width(), obj.height(), obj.mip_count(),
                                                    {static_cast<const u8*>(obj.data), textureBytes}, tlut.format,
                                                    tlut.numEntries, {static_cast<const u8*>(tlut.data), tlutBytes});
      if (converted.data.empty()) {
        return {};
      }
      handle = gfx::new_static_texture_2d(obj.width(), obj.height(), obj.mip_count(), GX_TF_RGBA8_PC,
                                          {converted.data.data(), converted.data.size()}, false,
                                          "GX Static Palette Texture");
      handle->hasArbitraryMips = converted.hasArbitraryMips;
      ++s_stats.misses;
      s_stats.uploadBytes += texture_handle_size(handle);
      cache_content_texture(std::move(keys->contentKey), handle);
    }
  }
  if (!obj.no_cache() && !tlut.no_cache()) {
    SourceStamp textureStamp;
    SourceStamp tlutStamp;
    if (keys.has_value()) {
      textureStamp = make_stamp(keys->contentKey.textureHash, textureGeneration);
      tlutStamp = make_stamp(keys->contentKey.tlutHash, tlutGeneration);
    }
    store_cached_texture(obj, handle, tlut.tlutObjId, tlut.tlutDataVersion, replacementId, textureStamp, tlutStamp);
  }
  return handle;
}

void end_frame() noexcept {
  const auto streamingStats = gfx::texture_replacement::process_streaming();
  s_stats.pendingLoads = streamingStats.pendingLoads;
  s_stats.publishes = streamingStats.publishes;
  s_stats.publishBytes = streamingStats.publishBytes;
  TracyPlot("aurora: textureUploadBytes", static_cast<int64_t>(s_stats.uploadBytes));
  TracyPlot("aurora: textureHashedBytes", static_cast<int64_t>(s_stats.hashedBytes));
  TracyPlot("aurora: textureObjectHits", static_cast<int64_t>(s_stats.objectHits));
  TracyPlot("aurora: textureContentHits", static_cast<int64_t>(s_stats.contentHits));
  TracyPlot("aurora: textureStreamingUpdates", static_cast<int64_t>(s_stats.streamingUpdates));
  TracyPlot("aurora: textureStreamingHits", static_cast<int64_t>(s_stats.streamingHits));
  TracyPlot("aurora: textureCacheBytes", static_cast<int64_t>(s_contentCache.cached_bytes()));
  TracyPlot("aurora: textureCacheEntries", static_cast<int64_t>(s_contentCache.cached_count()));
  TracyPlot("aurora: copyTextureCacheBytes", static_cast<int64_t>(s_stats.copyCacheBytes));
  TracyPlot("aurora: copyTextureCacheEntries", static_cast<int64_t>(s_stats.copyCacheEntries));
  TracyPlot("aurora: copyTextureCacheHits", static_cast<int64_t>(s_stats.copyCacheHits));
  TracyPlot("aurora: copyTextureCacheMisses", static_cast<int64_t>(s_stats.copyCacheMisses));
  TracyPlot("aurora: copyTextureCacheEvictions", static_cast<int64_t>(s_stats.copyCacheEvictions));
  TracyPlot("aurora: currentCopyTextureBytes", static_cast<int64_t>(s_copyCache.pinned_bytes()));
  TracyPlot("aurora: texturePendingReplacementLoads", static_cast<int64_t>(s_stats.pendingLoads));
  TracyPlot("aurora: textureReplacementPublishes", static_cast<int64_t>(s_stats.publishes));
  TracyPlot("aurora: textureReplacementPublishBytes", static_cast<int64_t>(s_stats.publishBytes));

  s_stats = {};
  s_stats.pendingLoads = streamingStats.pendingLoads;
  s_stats.publishes = streamingStats.publishes;
  s_stats.publishBytes = streamingStats.publishBytes;
  ++s_frameCount;
  apply_pending_invalidations();
  sweep_object_caches();
  s_copyCache.end_frame();
  s_contentCache.end_frame();
  update_cache_stats();
}

void shutdown() noexcept {
  clear_copy_texture_cache();
  s_copyCache.set_budget(CopyCacheLimits.bytes);
  s_textureObjectCaches.clear();
  s_tlutObjectCaches.clear();
  s_replacementUsers.clear();
  s_streamingSources.clear();
  s_contentCache.clear();
  s_sourceKeyCache.clear();
  s_contentCache.set_budget(ContentCacheBudgetBytes);
  s_frameCount = 0;
  s_bindGeneration = 1;
  s_pendingInvalidations.store(0, std::memory_order_release);
  s_pendingCacheClears.store(0, std::memory_order_release);
  s_stats = {};
}

void set_content_cache_budget_for_testing(uint64_t bytes) noexcept {
  s_contentCache.set_budget(bytes);
  update_cache_stats();
}

void set_copy_cache_budget_for_testing(uint64_t bytes) noexcept {
  s_copyCache.set_budget(bytes);
  update_cache_stats();
}
} // namespace texture

void evict_texture_object(u32 texObjId) noexcept {
  if (const auto it = s_textureObjectCaches.find(texObjId); it != s_textureObjectCaches.end()) {
    const CachedTextureEntry entry = it->second;
    s_textureObjectCaches.erase(it);
    clear_texture_dependency(texObjId, entry);
  }
  // If there is a loaded slot with this ID, mark it as no_cache to avoid inserting it when it's resolved.
  // This also handles the case where the texture was created, loaded, and immediately destroyed before we resolved it.
  for (auto& obj : g_gxState.loadedTextures) {
    if (obj.texObjId == texObjId) {
      obj.set_no_cache(true);
    }
  }
}

void evict_tlut_object(u32 tlutObjId) noexcept {
  if (const auto it = s_tlutObjectCaches.find(tlutObjId); it != s_tlutObjectCaches.end()) {
    for (const u32 texObjId : it->second.staticTextureUsers) {
      if (const auto textureIt = s_textureObjectCaches.find(texObjId); textureIt != s_textureObjectCaches.end()) {
        const uint64_t replacementId = textureIt->second.replacementId;
        s_textureObjectCaches.erase(textureIt);
        clear_texture_dependency(texObjId, 0, replacementId);
      }
    }
    s_tlutObjectCaches.erase(it);
  }
  for (auto& obj : g_gxState.loadedTluts) {
    if (obj.tlutObjId == tlutObjId) {
      obj.set_no_cache(true);
    }
  }
  texture::invalidate_bindings();
}

void clear_copy_texture_cache() noexcept {
  g_gxState.copyTextures.clear();
  s_copyCache.clear();
  update_cache_stats();
  texture::invalidate_bindings();
}

void clear_static_texture_cache() noexcept { s_pendingCacheClears.fetch_add(1, std::memory_order_release); }

void evict_copy_texture(const void* dest) noexcept {
  g_gxState.copyTextures.erase(dest);
  s_copyCache.erase_if([&](const auto& key) { return key.dest == dest; });
  update_cache_stats();
  texture::invalidate_bindings();
}

void resolve_sampled_textures(const ShaderInfo& info) noexcept {
  ZoneScoped;
  apply_pending_invalidations();

  for (u32 i = 0; i < MaxTextures; ++i) {
    if (!info.sampledTextures.test(i)) {
      continue;
    }

    GXTexObj_ obj = g_gxState.loadedTextures[i];
		if (obj.format() == GX_TF_Z8 || obj.format() == GX_TF_Z16 || obj.format() == GX_TF_Z24X8) {
			obj.mFormat &= 0xF;
		}
    auto& textureBind = g_gxState.textures[i];
    if (textureBind.generation == s_bindGeneration && obj.texObjId != 0 &&
        obj.texObjId == textureBind.texObj.texObjId && obj.texDataVersion == textureBind.texObj.texDataVersion) {
      touch_bound_texture(obj);
      // Every draw of a frame binds textures resolved here first (fifo::end_frame clears the draw cache), so this
      // marks everything a streaming rewrite later in the frame must not touch.
      if (textureBind.ref) {
        textureBind.ref->lastSampledFrame = s_frameCount;
      }
      continue;
    }

    gfx::TextureHandle handle;
    const auto copyIt = g_gxState.copyTextures.find(obj.data);
    const GXState::CopyTextureRef* copyRef = copyIt != g_gxState.copyTextures.end() ? &copyIt->second : nullptr;
    if (is_palette_format(obj.format())) {
      const auto tlutIdx = static_cast<size_t>(obj.tlut);
      if (tlutIdx < g_gxState.loadedTluts.size()) {
        const auto& tlut = g_gxState.loadedTluts[tlutIdx];
        if (tlut.data != nullptr) {
          if (copyRef != nullptr) {
            handle = resolve_dynamic_palette_texture(obj, *copyRef, tlut);
          } else if (obj.has_data()) {
            handle = texture::resolve_static_palette_texture(obj, tlut);
          }
        }
      }
    } else if (copyRef != nullptr) {
      handle = copyRef->handle;
    } else if (obj.has_data()) {
      handle = texture::resolve_static_texture(obj);
    }

    obj.mFormat = resolved_format_for_handle(handle);
    textureBind = gfx::TextureBind{obj, std::move(handle), s_bindGeneration};
    if (textureBind.ref) {
      textureBind.ref->lastSampledFrame = s_frameCount;
    }
  }
}
} // namespace aurora::gx

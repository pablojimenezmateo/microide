#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "render/RasterSources.h"
#include "util/Waker.h"

namespace microide::project {
class ProjectBackgroundExecutor;
}

namespace microide::render {

class SurfaceTextureCache {
 public:
  using RasterFormat = render::RasterFormat;
  enum class Source { NotKept, Kept };

  static constexpr int kMaxDimension = 8192;
  static constexpr std::size_t kMaxEncodedBytes = 64u * 1024 * 1024;
  static constexpr std::size_t kDefaultVramBudgetBytes = 256u * 1024 * 1024;
  static constexpr std::size_t kMaxPendingDecodedBytes = 256u * 1024 * 1024;
  static constexpr std::size_t kMaxInFlightEncodedBytes = 128u * 1024 * 1024;
  static constexpr std::size_t kMaxKeptSourceBytes = 64u * 1024 * 1024;

  explicit SurfaceTextureCache(project::ProjectBackgroundExecutor& executor,
                               std::size_t vram_budget_bytes = kDefaultVramBudgetBytes,
                               std::size_t pending_decoded_budget_bytes = kMaxPendingDecodedBytes,
                               std::size_t in_flight_encoded_budget_bytes = kMaxInFlightEncodedBytes,
                               std::size_t kept_source_budget_bytes = kMaxKeptSourceBytes);
  ~SurfaceTextureCache();

  SurfaceTextureCache(const SurfaceTextureCache&) = delete;
  SurfaceTextureCache& operator=(const SurfaceTextureCache&) = delete;

  void Request(std::uint64_t hash, RasterFormat format, std::vector<std::byte> bytes,
               int declared_w, int declared_h, Source source = Source::NotKept);

  void Upload(SDL_Renderer* renderer);

  struct Entry {
    SDL_Texture* texture = nullptr;
    int width = 0;
    int height = 0;
    std::uint64_t shown_in_frame = 0;

    std::size_t bytes() const { return static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4; }
  };

  const Entry* Lookup(std::uint64_t hash);
  bool Requested(std::uint64_t hash) const {
    return entries_.contains(hash) || in_flight_or_failed_.contains(hash);
  }

  void DropTextures();
  void Clear();

  struct RasterSize {
    std::uint64_t hash = 0;
    int width = 0;
    int height = 0;
  };

  void SetWakeChannel(util::WakeChannel channel);
  util::WakeChannel wake_channel() const { return wake_channel_; }

  std::vector<RasterSize> TakeDecodedSizes();
  std::optional<RasterSize> DecodedSize(std::uint64_t hash) const;

  std::uint64_t residency_generation() const { return residency_generation_; }

  std::size_t cached_count() const { return entries_.size(); }
  std::size_t failed_hash_count() const { return failed_hash_order_.size(); }

  using TextureFactoryForTesting = std::function<SDL_Texture*(SDL_Renderer*, int, int)>;
  void SetTextureFactoryForTesting(TextureFactoryForTesting factory) {
    texture_factory_for_testing_ = std::move(factory);
  }

  struct Decoded {
    std::uint64_t hash = 0;
    int width = 0;
    int height = 0;
    bool ok = false;
    bool dropped_over_budget = false;
    std::vector<std::uint8_t> rgba;
  };

  std::size_t pending_decoded_bytes() const;

  std::size_t in_flight_encoded_bytes() const;

  std::size_t kept_source_bytes() const { return sources_.bytes(); }

 private:
  struct DecodeSink {
    std::mutex mutex;
    std::vector<Decoded> ready;
    std::size_t pending_bytes = 0;
    std::size_t budget_bytes = kMaxPendingDecodedBytes;
    std::size_t in_flight_encoded_bytes = 0;
    std::size_t encoded_budget_bytes = kMaxInFlightEncodedBytes;
    std::vector<RasterSize> decoded_sizes;
    util::WakeChannel wake_channel = 0;
  };

  SDL_Texture* CreateFilledTexture(SDL_Renderer* renderer, const Decoded& decoded) const;
  void Decode(std::uint64_t hash, const RasterSource& source, std::uint64_t evicts_shown_before);
  bool CanMakeRoom(std::size_t bytes, std::uint64_t shown_before) const;
  void EvictToBudget();
  void RetainBoundedFailureMarker(std::uint64_t hash);

  project::ProjectBackgroundExecutor& executor_;
  std::shared_ptr<DecodeSink> sink_;
  std::size_t vram_budget_bytes_;
  std::size_t vram_bytes_ = 0;
  std::uint64_t residency_generation_ = 0;

  std::unordered_map<std::uint64_t, RasterSize> awaiting_upload_sizes_;
  util::WakeChannel wake_channel_ = 0;

  std::unordered_map<std::uint64_t, Entry> entries_;
  std::list<std::uint64_t> lru_;
  std::unordered_map<std::uint64_t, std::list<std::uint64_t>::iterator> lru_pos_;

  static constexpr std::uint64_t kEvictsAny = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t frame_ = 0;
  RasterSources sources_;
  std::unordered_map<std::uint64_t, std::uint64_t> in_flight_or_failed_;
  static constexpr std::size_t kMaxFailedHashes = 1024;
  std::deque<std::uint64_t> failed_hash_order_;
  std::unordered_map<std::uint64_t, int> texture_create_failures_;
  TextureFactoryForTesting texture_factory_for_testing_;
};

}

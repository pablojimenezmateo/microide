#pragma once

#if MICROIDE_HAS_SDL3_TTF

#include "render/SdlSurface.h"
#include "util/TransparentStringHash.h"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace microide::render {

class GlyphClusterAtlas {
 public:
  static std::unique_ptr<GlyphClusterAtlas> Build(TTF_Font* font, SDL_PixelFormat surface_format,
                                                  int slot_width_px, int font_height_px);

  GlyphClusterAtlas(const GlyphClusterAtlas&) = delete;
  GlyphClusterAtlas& operator=(const GlyphClusterAtlas&) = delete;
  ~GlyphClusterAtlas() = default;

  bool BlitInto(SDL_Surface* dst, int dst_x, int span_px, std::string_view cluster,
                SDL_Color color);

  std::size_t ResidentClusters() const { return slots_.size(); }
  std::size_t SlotCapacity() const { return kMaxSlots; }
  std::uint64_t Rasterizations() const { return rasterizations_; }

 private:
  static constexpr std::size_t kMaxSlots = 4096;
  static constexpr std::size_t kSlotsPerChunk = 256;

  struct Slot {
    int x = 0;
    int w = 0;
    int h = 0;
    bool cacheable = false;
    bool used_since_the_hand_passed = false;
  };
  using SlotMap = std::unordered_map<std::string, Slot, util::TransparentStringHash, std::equal_to<>>;

  GlyphClusterAtlas() = default;

  bool EnsureCapacityFor(std::size_t slot_index);
  Slot* EnsureFilled(std::string_view cluster);
  SlotMap::value_type* ClaimSlotFor(std::string_view cluster);
  SlotMap::value_type* ReassignLeastRecentlyUsedSlot(std::string_view cluster);
  void Rasterize(std::string_view cluster, Slot& slot);
  static bool IsPureCoverage(const SDL_Surface* glyph);

  TTF_Font* font_ = nullptr;
  SurfacePtr atlas_;
  SDL_PixelFormat format_ = SDL_PIXELFORMAT_RGBA32;
  int font_height_px_ = 0;
  int slot_width_px_ = 0;
  std::size_t allocated_slots_ = 0;
  SlotMap slots_;
  std::vector<SlotMap::value_type*> slots_in_atlas_order_;
  std::size_t eviction_hand_ = 0;
  std::uint64_t rasterizations_ = 0;
};

}

#endif

#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "app/SceneTexturePresenter.h"
#include "render/PixelDiff.h"
#include "render/SdlSurface.h"

namespace microide::app {

struct VerifiedFrameInfo {
  std::span<const SDL_Rect> clips;
  std::span<const SDL_FRect> damage;
  std::span<const SDL_FRect> changed_draws;
  std::span<const SDL_FRect> occluders;
  const char* reason = nullptr;
  std::uint64_t frame_index = 0;
  float scale = 1.0f;
  bool keeps_overdamage_runs = false;
};

std::string FormatStaleFrameReport(const render::PixelDiffResult& diff,
                                   const VerifiedFrameInfo& frame);
std::string FormatOverdamageReport(const SDL_FRect& rect, std::size_t frames, const VerifiedFrameInfo& frame);

class RedrawVerifier {
 public:
  RedrawVerifier() = default;
  ~RedrawVerifier() { Destroy(); }

  RedrawVerifier(const RedrawVerifier&) = delete;
  RedrawVerifier& operator=(const RedrawVerifier&) = delete;

  static bool EnabledFromEnvironment();

  void Configure(bool enabled);
  void SetDumpDirectory(std::string directory) { dump_directory_ = std::move(directory); }
  static constexpr std::size_t kMaxDumpedFrames = 8;
  static constexpr std::size_t kOverdamageFrames = 60;
  bool enabled() const { return enabled_; }

  template <typename RenderFull>
  std::optional<render::PixelDiffResult> Verify(SDL_Renderer* renderer,
                                                SDL_Texture* scene,
                                                const RenderPresentation& presentation,
                                                const VerifiedFrameInfo& frame,
                                                RenderFull&& render_full) {
    if (!enabled_ || renderer == nullptr || scene == nullptr) {
      return std::nullopt;
    }
    render::SurfacePtr retained(SDL_RenderReadPixels(renderer, nullptr));
    if (retained == nullptr || !BindReference(renderer, presentation)) {
      SDL_SetRenderTarget(renderer, scene);
      ForgetScene();
      return std::nullopt;
    }
    std::forward<RenderFull>(render_full)();
    const std::optional<render::PixelDiffResult> result =
        CompareWithReference(renderer, scene, retained.get(), frame);
    if (!frame.keeps_overdamage_runs) {
      ObserveScene(std::move(retained), frame);
    }
    return result;
  }

  void ObserveScene(render::SurfacePtr scene, const VerifiedFrameInfo& frame);
  void ForgetScene();

  void Destroy() {
    reference_.Destroy();
    ForgetScene();
  }

  std::size_t stale_frame_count() const { return stale_frame_count_; }
  std::size_t verified_frame_count() const { return verified_frame_count_; }
  std::size_t undamaged_frame_count() const { return undamaged_frame_count_; }
  std::size_t overdamage_count() const { return overdamage_count_; }
  const std::string& last_report() const { return last_report_; }
  const std::string& last_overdamage_report() const { return last_overdamage_report_; }

 private:
  bool BindReference(SDL_Renderer* renderer, const RenderPresentation& presentation);
  std::optional<render::PixelDiffResult> CompareWithReference(SDL_Renderer* renderer,
                                                              SDL_Texture* scene,
                                                              SDL_Surface* retained,
                                                              const VerifiedFrameInfo& frame);

  bool enabled_ = false;
  SceneTexturePresenter reference_;
  std::size_t stale_frame_count_ = 0;
  std::size_t verified_frame_count_ = 0;
  std::size_t undamaged_frame_count_ = 0;
  std::string last_report_;
  std::string dump_directory_;
  struct UnchangedDamage {
    SDL_FRect rect{};
    std::size_t frames = 0;
  };
  render::SurfacePtr previous_scene_;
  std::vector<UnchangedDamage> unchanged_damage_;
  std::size_t overdamage_count_ = 0;
  std::string last_overdamage_report_;
};

}

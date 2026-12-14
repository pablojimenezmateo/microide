#pragma once

#include <cstdint>
#include <SDL3/SDL.h>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace microide::render {
struct Theme;
}

namespace microide::editor {

struct WelcomeLink {
  std::string label;
  std::string chord;
  std::uint32_t action = 0;
};

struct WelcomeRecent {
  std::string name;
  std::string path_display;
  std::filesystem::path path;
  std::string remote_folder;
};

enum class WelcomeStageState { Done, Active, Attention, Failed };
struct WelcomeRemoteStage {
  std::string text;
  WelcomeStageState state = WelcomeStageState::Active;
  friend bool operator==(const WelcomeRemoteStage&, const WelcomeRemoteStage&) = default;
};
struct WelcomeRemoteStatus {
  std::string heading;
  std::vector<WelcomeRemoteStage> stages;
  std::string detail;
  std::string host;
  bool retry = false;
  bool link_down = false;
  bool install_failed = false;
  std::string link_error;
  bool empty() const { return stages.empty(); }
  friend bool operator==(const WelcomeRemoteStatus&, const WelcomeRemoteStatus&) = default;
};

inline WelcomeStageState WorstRemoteStage(const WelcomeRemoteStatus& status) {
  const auto rank = [](WelcomeStageState state) {
    switch (state) {
      case WelcomeStageState::Done: return 0;
      case WelcomeStageState::Active: return 1;
      case WelcomeStageState::Attention: return 2;
      case WelcomeStageState::Failed: return 3;
    }
    return 3;
  };
  WelcomeStageState worst = status.stages.empty() ? WelcomeStageState::Active : WelcomeStageState::Done;
  for (const WelcomeRemoteStage& stage : status.stages) {
    if (rank(stage.state) > rank(worst)) {
      worst = stage.state;
    }
  }
  return worst;
}

SDL_Color WelcomeStageColor(const render::Theme& theme, WelcomeStageState state);

enum class WelcomeKind { NoProject, ProjectHome };

inline constexpr std::size_t kWelcomeRecentFileLimit = 8;

struct WelcomeViewModel {
  std::uint64_t generation = 0;
  WelcomeKind kind = WelcomeKind::NoProject;
  std::string title;
  std::string detail;
  std::size_t detail_path_length = 0;
  std::string start_heading;
  std::string recent_heading;
  std::vector<WelcomeLink> start_links;
  std::vector<WelcomeRecent> recents;
};

struct WelcomeHitRegion {
  enum class Kind { StartLink, Recent };
  SDL_FRect rect{};
  Kind kind = Kind::StartLink;
  std::size_t index = 0;
};

struct WelcomeLayout {
  float x = 0.0f;
  float width = 0.0f;
  std::optional<float> title_y;
  std::optional<float> detail_y;
  std::optional<float> start_heading_y;
  std::optional<float> recent_heading_y;
  std::vector<WelcomeHitRegion> hit_regions;
};

WelcomeLayout ComputeWelcomeLayout(const SDL_FRect& rect, const WelcomeViewModel& model,
                                   float line_height);

}

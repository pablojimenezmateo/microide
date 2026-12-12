#include "workspace/AboutInfo.h"

#include <SDL3/SDL.h>

#include <cmath>

#include "workspace/WorkspaceUiText.h"

#ifndef MICROIDE_VERSION
#define MICROIDE_VERSION "dev"
#endif
#ifndef MICROIDE_BUILD_DATE
#define MICROIDE_BUILD_DATE "unknown"
#endif

namespace microide::workspace {

namespace {

std::string ScaleText(float scale) { return std::to_string(std::lround(scale * 100.0f)) + "%"; }

std::string StartupModeText(const WorkspaceStartupOptions& startup_options) {
  if (startup_options.safe_mode) {
    return "Safe mode: plugins disabled, plugin syntax disabled, session restore skipped";
  }
  if (startup_options.disable_plugins) {
    return "Plugins disabled: user-scope plugins and plugin syntax are not loaded";
  }
  return {};
}

}

AboutFacts CurrentAboutFacts(float ui_scale, const WorkspaceStartupOptions& startup_options) {
  const int sdl = SDL_GetVersion();
  const char* driver = SDL_GetCurrentVideoDriver();
  return AboutFacts{
      .version = MICROIDE_VERSION,
      .build_date = MICROIDE_BUILD_DATE,
      .sdl_version = std::to_string(SDL_VERSIONNUM_MAJOR(sdl)) + "." + std::to_string(SDL_VERSIONNUM_MINOR(sdl)) +
                     "." + std::to_string(SDL_VERSIONNUM_MICRO(sdl)),
      .video_driver = driver != nullptr ? driver : "none",
      .ui_scale = ui_scale,
      .startup_mode = StartupModeText(startup_options),
  };
}

std::string AboutSummary(const AboutFacts& facts) {
  std::string summary;
  AppendHintSegment(summary, "Version " + facts.version);
  AppendHintSegment(summary, "Built " + facts.build_date);
  AppendHintSegment(summary, "SDL " + facts.sdl_version);
  AppendHintSegment(summary, "Video " + facts.video_driver);
  AppendHintSegment(summary, "Scale " + ScaleText(facts.ui_scale));
  if (!facts.startup_mode.empty()) {
    AppendHintSegment(summary, facts.startup_mode);
  }
  return summary;
}

std::string VersionInfoText(const AboutFacts& facts) {
  std::string text = "microide " + facts.version + "\n";
  text += "Build date: " + facts.build_date + "\n";
  text += "SDL: " + facts.sdl_version + "\n";
  text += "Video driver: " + facts.video_driver + "\n";
  text += "UI scale: " + ScaleText(facts.ui_scale) + "\n";
  if (!facts.startup_mode.empty()) {
    text += "Startup mode: " + facts.startup_mode + "\n";
  }
  return text;
}

}

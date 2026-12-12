#pragma once

#include <string>

#include "workspace/WorkspaceStartupOptions.h"

namespace microide::workspace {

struct AboutFacts {
  std::string version;
  std::string build_date;
  std::string sdl_version;
  std::string video_driver;
  float ui_scale = 1.0f;
  std::string startup_mode;
};

AboutFacts CurrentAboutFacts(float ui_scale, const WorkspaceStartupOptions& startup_options);
std::string AboutSummary(const AboutFacts& facts);
std::string VersionInfoText(const AboutFacts& facts);

}

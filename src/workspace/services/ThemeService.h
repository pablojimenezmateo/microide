#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "render/Theme.h"
#include "render/BuiltinThemeText.h"
#include "render/ThemeCatalog.h"
#include "workspace/services/NotificationService.h"

namespace microide::workspace {

class ThemeService {
 public:
  struct Operations {
    std::function<void(NotificationService::Request)> notify;
    std::function<void(std::string_view channel_id)> clear_output;
    std::function<void(std::string_view channel_id, std::string_view label, std::string line)> append_output;
  };

  static constexpr std::string_view kContrastChannelId = "themes.contrast";
  static constexpr std::string_view kContrastChannelLabel = "Theme contrast";
  static constexpr std::size_t kMaxContrastToasts = 3;

  ThemeService(render::Theme& theme, Operations operations);

  void Load(const std::filesystem::path& user_directory);
  void Reload();

  enum class Selection { Selected, Refused, Unknown };
  Selection Select(std::string_view requested);
  void SelectAtStartup(std::string_view requested);
  void Preview(std::string_view id);
  void EndPreview();
  void Apply(const std::filesystem::path& project_root);

  std::string_view ActiveId() const { return painted_.id; }
  std::string_view ToggleTarget() const;
  std::string_view CanonicalId(std::string_view requested) const;
  const std::vector<std::string>& Ids() const { return ids_; }
  const std::vector<std::string>& DisplayNames() const { return display_names_; }
  std::uint64_t Generation() const { return generation_; }

 private:
  enum class Moment { Startup, Reload };
  void PaintChosen(Moment moment);
  void Paint(const render::ThemeEntry& entry);
  void TellRefusal(const render::ThemeRefusal& refusal) const;
  void WriteContrastChannel() const;
  void WarnAboutContrast(const render::ThemeEntry& entry) const;
  void WarnAboutContrastAfterReload() const;
  void Tell(std::string message) const;
  void RebuildChoices();
  const render::ThemeEntry& Held() const { return before_preview_ ? *before_preview_ : painted_; }

  render::Theme& theme_;
  Operations operations_;
  std::filesystem::path user_directory_;
  render::ThemeCatalog catalog_ = render::ThemeCatalog::Build({});
  std::string chosen_id_{render::kDefaultThemeId};
  render::ThemeEntry painted_ = catalog_.Resolve(chosen_id_);
  std::optional<render::ThemeEntry> before_preview_;
  std::string last_dark_id_{render::kDefaultThemeId};
  std::string last_light_id_ = "light";
  std::vector<std::string> ids_;
  std::vector<std::string> display_names_;
  std::uint64_t generation_ = 0;
};

}

#include "workspace/services/ThemeService.h"

#include <utility>

#include "workspace/WorkspaceProjectPresentation.h"

namespace microide::workspace {

ThemeService::ThemeService(render::Theme& theme, Operations operations)
    : theme_(theme), operations_(std::move(operations)) {
  RebuildChoices();
}

void ThemeService::Load(const std::filesystem::path& user_directory) {
  user_directory_ = user_directory;
  catalog_ = render::ThemeCatalog::Build(user_directory_);
  if (const render::ThemeEntry* entry = catalog_.Find(chosen_id_)) {
    Paint(*entry);
    return;
  }
  RebuildChoices();
}

void ThemeService::Reload() {
  catalog_ = render::ThemeCatalog::Build(user_directory_);
  for (const render::ThemeRefusal& refusal : catalog_.Refusals()) {
    TellRefusal(refusal);
  }
  PaintChosen(Moment::Reload);
}

ThemeService::Selection ThemeService::Select(std::string_view requested) {
  if (const render::ThemeRefusal* refusal = catalog_.FindRefusal(requested)) {
    TellRefusal(*refusal);
    if (catalog_.Find(requested) == nullptr) {
      return Selection::Refused;
    }
  }
  const render::ThemeEntry* entry = catalog_.Find(requested);
  if (entry == nullptr) {
    entry = catalog_.Find(render::LegacyThemeId(requested));
  }
  if (entry == nullptr) {
    return Selection::Unknown;
  }
  chosen_id_ = entry->id;
  Paint(*entry);
  return Selection::Selected;
}

void ThemeService::SelectAtStartup(std::string_view requested) {
  const std::string_view legacy = render::LegacyThemeId(requested);
  chosen_id_ = catalog_.Find(requested) == nullptr && catalog_.FindRefusal(requested) == nullptr && !legacy.empty()
                   ? std::string(legacy)
                   : std::string(requested);
  if (const render::ThemeRefusal* refusal = catalog_.FindRefusal(chosen_id_)) {
    TellRefusal(*refusal);
  }
  PaintChosen(Moment::Startup);
}

void ThemeService::PaintChosen(Moment moment) {
  if (const render::ThemeEntry* entry = catalog_.Find(chosen_id_)) {
    Paint(*entry);
    return;
  }
  if (const render::ThemeRefusal* refusal = catalog_.FindRefusal(chosen_id_)) {
    if (moment == Moment::Reload && painted_.id == chosen_id_) {
      RebuildChoices();
      return;
    }
    Paint(catalog_.FallbackFor(refusal->polarity));
    return;
  }
  const render::ThemeEntry& fallback = catalog_.FallbackFor(render::ThemePolarity::Dark);
  Tell("Theme '" + chosen_id_ + "' was not found in the themes folder; using " + fallback.definition.display_name +
       ".");
  Paint(fallback);
}

void ThemeService::Apply(const std::filesystem::path& project_root) {
  theme_ = painted_.definition.theme;
  if (!project_root.empty()) {
    ApplyProjectAccent(theme_, theme_.project_colors[ProjectColorIndex(project_root)]);
  }
}

std::string_view ThemeService::ToggleTarget() const {
  return render::IsLightPolarity(painted_.definition.polarity) ? catalog_.Resolve(last_dark_id_).id
                                                             : catalog_.Resolve(last_light_id_).id;
}

std::string_view ThemeService::CanonicalId(std::string_view requested) const {
  return catalog_.Resolve(requested).id;
}

void ThemeService::Paint(const render::ThemeEntry& entry) {
  painted_ = entry;
  (render::IsLightPolarity(entry.definition.polarity) ? last_light_id_ : last_dark_id_) = entry.id;
  RebuildChoices();
}

void ThemeService::TellRefusal(const render::ThemeRefusal& refusal) const {
  Tell(render::DescribeThemeRefusal(refusal));
}

void ThemeService::Tell(std::string message) const {
  if (operations_.tell) {
    operations_.tell(std::move(message));
  }
}

void ThemeService::RebuildChoices() {
  ++generation_;
  ids_.clear();
  display_names_.clear();
  for (const render::ThemeEntry& entry : catalog_.Entries()) {
    ids_.push_back(entry.id);
    display_names_.push_back(entry.definition.display_name);
  }
  if (catalog_.Find(painted_.id) == nullptr) {
    ids_.push_back(painted_.id);
    display_names_.push_back(painted_.definition.display_name);
  }
}

}

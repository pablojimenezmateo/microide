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
  RebuildChoices();
}

void ThemeService::Reload() {
  catalog_ = render::ThemeCatalog::Build(user_directory_);
  RebuildChoices();
  for (const render::ThemeRefusal& refusal : catalog_.Refusals()) {
    TellRefusal(refusal);
  }
  Activate(catalog_.Resolve(active_id_));
}

ThemeService::Selection ThemeService::Select(std::string_view requested) {
  const render::ThemeRefusal* refusal = catalog_.FindRefusal(requested);
  if (refusal != nullptr) {
    TellRefusal(*refusal);
  }
  if (const render::ThemeEntry* entry = catalog_.Find(requested)) {
    Activate(*entry);
    return Selection::Selected;
  }
  if (refusal != nullptr) {
    return Selection::Refused;
  }
  if (const std::string_view legacy = render::LegacyThemeId(requested); !legacy.empty()) {
    if (const render::ThemeEntry* entry = catalog_.Find(legacy)) {
      Activate(*entry);
      return Selection::Selected;
    }
  }
  return Selection::Unknown;
}

void ThemeService::SelectAtStartup(std::string_view requested) {
  if (const render::ThemeRefusal* refusal = catalog_.FindRefusal(requested)) {
    TellRefusal(*refusal);
  }
  Activate(catalog_.Resolve(requested));
}

void ThemeService::Apply(const std::filesystem::path& project_root) {
  const render::ThemeEntry& entry = catalog_.Resolve(active_id_);
  theme_ = entry.definition.theme;
  if (!project_root.empty()) {
    ApplyProjectAccent(theme_, theme_.project_colors[ProjectColorIndex(project_root)]);
  }
}

std::string_view ThemeService::ToggleTarget() const {
  const render::ThemeEntry& active = catalog_.Resolve(active_id_);
  return render::IsLightPolarity(active.definition.polarity) ? catalog_.Resolve(last_dark_id_).id
                                                             : catalog_.Resolve(last_light_id_).id;
}

std::string_view ThemeService::CanonicalId(std::string_view requested) const {
  return catalog_.Resolve(requested).id;
}

void ThemeService::Activate(const render::ThemeEntry& entry) {
  active_id_ = entry.id;
  (render::IsLightPolarity(entry.definition.polarity) ? last_light_id_ : last_dark_id_) = entry.id;
}

void ThemeService::TellRefusal(const render::ThemeRefusal& refusal) const {
  if (operations_.tell_refusal) {
    operations_.tell_refusal(render::DescribeThemeRefusal(refusal));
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
}

}

#include "workspace/services/ThemeService.h"

#include <cstddef>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "render/ProjectAccent.h"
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
  before_preview_.reset();
  catalog_ = render::ThemeCatalog::Build(user_directory_);
  for (const render::ThemeRefusal& refusal : catalog_.Refusals()) {
    TellRefusal(refusal);
  }
  WarnAboutContrastAfterReload();
  PaintChosen(Moment::Reload);
}

ThemeService::Selection ThemeService::Select(std::string_view requested) {
  EndPreview();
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
  if (!entry->contrast_warnings.empty()) {
    WriteContrastChannel();
    WarnAboutContrast(*entry);
  }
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

void ThemeService::Preview(std::string_view id) {
  const render::ThemeEntry* entry = catalog_.Find(id);
  if (entry == nullptr && id == Held().id) {
    entry = &Held();
  }
  if (entry == nullptr) {
    return;
  }
  render::ThemeEntry previewed = *entry;
  if (!before_preview_) {
    before_preview_ = std::move(painted_);
  }
  painted_ = std::move(previewed);
}

void ThemeService::EndPreview() {
  if (before_preview_) {
    painted_ = std::move(*before_preview_);
    before_preview_.reset();
  }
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
    render::ApplyProjectAccent(theme_, theme_.project_colors[ProjectColorIndex(project_root)]);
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

void ThemeService::WriteContrastChannel() const {
  if (operations_.clear_output) {
    operations_.clear_output(kContrastChannelId);
  }
  if (!operations_.append_output) {
    return;
  }
  for (const render::ThemeEntry& entry : catalog_.Entries()) {
    for (std::string& line : render::ContrastWarningLines(entry)) {
      operations_.append_output(kContrastChannelId, kContrastChannelLabel, std::move(line));
    }
  }
}

void ThemeService::WarnAboutContrast(const render::ThemeEntry& entry) const {
  if (operations_.notify) {
    operations_.notify(NotificationService::Request{.tone = NotificationService::Tone::Warning,
                                                    .key = "theme.contrast." + entry.id,
                                                    .message = render::DescribeContrastWarnings(entry),
                                                    .actions = {DetailsAction(kContrastChannelId)}});
  }
}

void ThemeService::WarnAboutContrastAfterReload() const {
  WriteContrastChannel();
  std::vector<const render::ThemeEntry*> warned;
  for (const render::ThemeEntry& entry : catalog_.Entries()) {
    if (!entry.contrast_warnings.empty()) {
      warned.push_back(&entry);
    }
  }
  if (warned.size() <= kMaxContrastToasts) {
    for (const render::ThemeEntry* entry : warned) {
      WarnAboutContrast(*entry);
    }
    return;
  }
  if (operations_.notify) {
    operations_.notify(NotificationService::Request{
        .tone = NotificationService::Tone::Warning,
        .key = "theme.contrast",
        .message = std::to_string(warned.size()) + " themes have contrast warnings",
        .actions = {DetailsAction(kContrastChannelId)}});
  }
}

void ThemeService::Tell(std::string message) const {
  if (operations_.notify) {
    operations_.notify(
        NotificationService::Request{.tone = NotificationService::Tone::Warning, .message = std::move(message)});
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
  const render::ThemeEntry& held = Held();
  if (catalog_.Find(held.id) != nullptr) {
    return;
  }
  const std::span<const render::ThemeEntry> entries = catalog_.Entries();
  std::size_t at = 0;
  while (at < entries.size() &&
         (entries[at].file.empty() || render::ComesBeforeInThemeList(entries[at], held))) {
    ++at;
  }
  ids_.insert(ids_.begin() + static_cast<std::ptrdiff_t>(at), held.id);
  display_names_.insert(display_names_.begin() + static_cast<std::ptrdiff_t>(at), held.definition.display_name);
}

}

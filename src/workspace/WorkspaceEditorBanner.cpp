#include "compare/CompareModel.h"
#include "workspace/shell/WorkspaceShell.h"
#include "util/StringUtil.h"
#include "workspace/CompareInput.h"
#include "workspace/services/CompareMergeService.h"

#include <algorithm>

#include "workspace/services/EditorTabService.h"

namespace microide::workspace {

std::span<const EditorBannerButton> EditorBannerButtonsFor(EditorBannerState::Kind kind) {
  static constexpr EditorBannerButton kExternalChange[] = {
      {EditorBannerAction::Compare, "Compare", 72.0f},
      {EditorBannerAction::Reload, "Reload", 64.0f},
      {EditorBannerAction::KeepMyEdits, "Keep my edits", 116.0f},
  };
  static constexpr EditorBannerButton kOpenFailed[] = {
      {EditorBannerAction::Retry, "Retry", 58.0f},
  };
  static constexpr EditorBannerButton kReadOnly[] = {
      {EditorBannerAction::OverwriteReadOnly, "Overwrite", 78.0f},
      {EditorBannerAction::SaveAs, "Save As…", 78.0f},
  };
  static constexpr EditorBannerButton kHostDisconnected[] = {
      {EditorBannerAction::Reconnect, "Reconnect", 84.0f},
      {EditorBannerAction::CopySshCommand, "Copy ssh command", 140.0f},
  };
  static constexpr EditorBannerButton kHostInstallFailed[] = {
      {EditorBannerAction::Reconnect, "Reconnect", 84.0f},
      {EditorBannerAction::CopySshCommand, "Copy ssh command", 140.0f},
      {EditorBannerAction::CopyInstallCommand, "Copy install command", 164.0f},
  };
  static constexpr EditorBannerButton kMergeStaleIndex[] = {
      {EditorBannerAction::MergeReload, "Reload", 64.0f},
  };
  static constexpr EditorBannerButton kMergeStaleResult[] = {
      {EditorBannerAction::MergeReload, "Reload", 64.0f},
      {EditorBannerAction::MergeKeepMyEdits, "Keep my edits", 116.0f},
  };
  switch (kind) {
    case EditorBannerState::Kind::ExternalChange:
      return kExternalChange;
    case EditorBannerState::Kind::OpenFailed:
      return kOpenFailed;
    case EditorBannerState::Kind::ReadOnly:
      return kReadOnly;
    case EditorBannerState::Kind::MergeStaleIndex:
      return kMergeStaleIndex;
    case EditorBannerState::Kind::MergeStaleResult:
      return kMergeStaleResult;
    case EditorBannerState::Kind::HostDisconnected:
      return kHostDisconnected;
    case EditorBannerState::Kind::HostInstallFailed:
      return kHostInstallFailed;
  }
  return {};
}

EditorBannerButtonLayout EditorBannerLayoutFor(const SDL_FRect& strip, EditorBannerState::Kind kind) {
  return ComputeEditorBannerButtonRects(strip, EditorBannerButtonsFor(kind), EditorBannerIsDismissible(kind));
}

std::optional<EditorBannerState::Kind> HostBannerKind(const editor::WelcomeRemoteStatus& status) {
  if (!status.link_down) {
    return std::nullopt;
  }
  return status.install_failed ? EditorBannerState::Kind::HostInstallFailed : EditorBannerState::Kind::HostDisconnected;
}

StatusTone EditorBannerTone(EditorBannerState::Kind kind) {
  switch (kind) {
    case EditorBannerState::Kind::ExternalChange:
    case EditorBannerState::Kind::ReadOnly:
    case EditorBannerState::Kind::MergeStaleIndex:
    case EditorBannerState::Kind::MergeStaleResult:
      return StatusTone::Warning;
    case EditorBannerState::Kind::OpenFailed:
    case EditorBannerState::Kind::HostDisconnected:
    case EditorBannerState::Kind::HostInstallFailed:
      return StatusTone::Error;
  }
  return StatusTone::Info;
}

std::optional<ActiveEditorBanner> ActiveEditorBannerForTab(const ProjectWorkspaceState& state) {
  const EditorGroup& group = state.focused_group();
  if (!group.has_active_tab()) {
    return std::nullopt;
  }
  const TabEntry& tab = group.active_tab();
  if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value()) {
    const MergeTabState& merge = *tab.merge;
    if (!merge.index_stale && !merge.external_result_stale) {
      return std::nullopt;
    }
    return ActiveEditorBanner{.kind = merge.index_stale ? EditorBannerState::Kind::MergeStaleIndex
                                                        : EditorBannerState::Kind::MergeStaleResult,
                              .path = &merge.output_path};
  }
  if (state.editor_banners.empty() || tab.kind != TabEntry::Kind::Editor || !tab.editor_state.has_value()) {
    return std::nullopt;
  }
  const std::filesystem::path active_path =
      tab.editor_state->viewport.path().lexically_normal();
  const bool failed = tab.editor_state->content == TabEntry::EditorTabState::Content::Failed;
  for (const EditorBannerState& banner : state.editor_banners) {
    if (active_path == banner.path &&
        (banner.kind != EditorBannerState::Kind::OpenFailed || failed)) {
      return ActiveEditorBanner{.kind = banner.kind, .path = &banner.path, .reason = banner.reason};
    }
  }
  return std::nullopt;
}

namespace {

std::string_view WithoutEllipsis(std::string_view text) {
  for (const std::string_view ellipsis : {std::string_view("\u2026"), std::string_view("...")}) {
    if (text.ends_with(ellipsis)) {
      text.remove_suffix(ellipsis.size());
    }
  }
  return text;
}

const EditorBannerButton* ButtonLabelled(EditorBannerState::Kind kind, std::string_view label) {
  const std::string wanted = util::ToLowerAscii(WithoutEllipsis(label));
  for (const EditorBannerButton& button : EditorBannerButtonsFor(kind)) {
    if (util::EqualsAsciiCaseInsensitive(WithoutEllipsis(button.label), wanted)) {
      return &button;
    }
  }
  return nullptr;
}

}

std::optional<EditorBannerPress> FindEditorBannerButton(const ProjectWorkspaceState& state, std::string_view label,
                                                        std::string* error) {
  const std::optional<ActiveEditorBanner> tab_banner = ActiveEditorBannerForTab(state);
  const std::optional<EditorBannerState::Kind> host_banner = HostBannerKind(state.remote_status);
  if (!tab_banner.has_value() && !host_banner.has_value()) {
    *error = "no banner is shown";
    return std::nullopt;
  }
  if (const EditorBannerButton* button = tab_banner.has_value() ? ButtonLabelled(tab_banner->kind, label) : nullptr) {
    return EditorBannerPress{.action = button->action, .path = *tab_banner->path};
  }
  if (const EditorBannerButton* button = host_banner.has_value() ? ButtonLabelled(*host_banner, label) : nullptr) {
    return EditorBannerPress{.action = button->action, .path = state.root};
  }
  *error = "the banner has no \"" + std::string(label) + "\" button";
  return std::nullopt;
}

SDL_FRect ActiveEditorBannerStripRect(const ProjectWorkspaceState& state,
                                      const EditorGroupRectsLayout& group_rects) {
  const std::size_t focused = state.clamped_focused_group_index();
  if (focused >= group_rects.groups.size() || !ActiveEditorBannerForTab(state).has_value()) {
    return SDL_FRect{};
  }
  return ComputeEditorBannerStripRect(group_rects.groups[focused].editor_surface);
}

ShownBanners ShownBannersOf(const ProjectWorkspaceState& state, const WorkspaceLayout& layout,
                            const EditorGroupRectsLayout& group_rects) {
  ShownBanners shown;
  if (const std::optional<EditorBannerState::Kind> kind = HostBannerKind(state.remote_status);
      kind.has_value() && layout.host_banner.h > 0.0f) {
    shown[0] = ShownBanner{.kind = *kind, .strip = layout.host_banner, .path = &state.root};
  }
  if (const std::optional<ActiveEditorBanner> banner = ActiveEditorBannerForTab(state); banner.has_value()) {
    if (const SDL_FRect strip = ActiveEditorBannerStripRect(state, group_rects); strip.h > 0.0f) {
      shown[1] = ShownBanner{.kind = banner->kind, .strip = strip, .path = banner->path};
    }
  }
  return shown;
}

std::optional<EditorBannerAction> BannerActionAt(const ShownBanner& banner, float x, float y) {
  const EditorBannerButtonLayout buttons = EditorBannerLayoutFor(banner.strip, banner.kind);
  for (std::size_t i = 0; i < buttons.buttons.size(); ++i) {
    if (Contains(buttons.rects[i], x, y)) {
      return buttons.buttons[i].action;
    }
  }
  if (Contains(buttons.dismiss, x, y)) {
    return EditorBannerAction::Dismiss;
  }
  return std::nullopt;
}

void SetEditorBanner(ProjectWorkspaceState& state, EditorBannerState::Kind kind,
                     const std::filesystem::path& path, std::string reason) {
  if (path.empty()) {
    return;
  }
  const std::filesystem::path normalized = path.lexically_normal();
  for (EditorBannerState& banner : state.editor_banners) {
    if (banner.path == normalized) {
      banner.kind = kind;
      banner.reason = std::move(reason);
      return;
    }
  }
  state.editor_banners.push_back(EditorBannerState{kind, normalized, std::move(reason)});
}

bool DismissEditorBannerForPath(ProjectWorkspaceState& state, const std::filesystem::path& path) {
  const std::filesystem::path normalized = path.lexically_normal();
  auto& banners = state.editor_banners;
  const auto before = banners.size();
  banners.erase(std::remove_if(banners.begin(), banners.end(),
                               [&](const EditorBannerState& banner) {
                                 return banner.path == normalized;
                               }),
                banners.end());
  return banners.size() != before;
}

void WorkspaceShell::ActivateEditorBannerAction(EditorBannerAction action,
                                                const std::filesystem::path& path) {
  switch (action) {
    case EditorBannerAction::Compare: {
      const editor::TextViewport* viewport = nullptr;
      for (const EditorGroup& group : context_.current_project_state.editor_groups) {
        for (const TabEntry& tab : group.open_tabs) {
          if (viewport == nullptr && tab.editor_state.has_value() &&
              tab.editor_state->viewport.path().lexically_normal() == path.lexically_normal()) {
            viewport = &tab.editor_state->viewport;
          }
        }
      }
      std::optional<CompareInput> on_disk = ReadFileCompareInput(path, false);
      if (viewport != nullptr && on_disk.has_value()) {
        on_disk->label = path.filename().string() + " (on disk)";
        CompareInput unsaved{
            .content = compare::MakeCompareText(viewport->SerializeDocumentText()),
            .label = path.filename().string() + " (unsaved)",
            .path = {},
            .editable = false,
        };
        (void)MakeCompareMergeService().diff_tabs().OpenPlainComparison(std::move(*on_disk), std::move(unsaved));
      }
      RequestPreparedFrame();
      return;
    }
    case EditorBannerAction::Reload:
      MakeEditorTabService().ReloadEditorTabsForPathFromDisk(path);
      RefreshOpenCompareTabsForPath(path);
      break;
    case EditorBannerAction::KeepMyEdits:
      (void)MakeEditorTabService().KeepEditorTabsForPath(path);
      break;
    case EditorBannerAction::Dismiss:
      break;
    case EditorBannerAction::Reconnect:
      (void)ExecuteCommandName("remote-reconnect", {context_.current_project_state.remote_status.host},
                               ActionSource::Menu, nullptr);
      return;
    case EditorBannerAction::CopySshCommand:
    case EditorBannerAction::CopyInstallCommand:
      (void)ExecuteCommandName("remote-copy-command",
                               {context_.current_project_state.remote_status.host,
                                action == EditorBannerAction::CopySshCommand ? "ssh" : "install"},
                               ActionSource::Menu, nullptr);
      return;
    case EditorBannerAction::Retry: {
      MakeEditorTabService().RetryFailedOpen(path);
      SyncActiveEditorTabMetadata();
      RequestPreparedFrame();
      return;
    }
    case EditorBannerAction::OverwriteReadOnly:
      if (!context_.current_project_state.write_gate().MakeWritable(path)) {
        Notify(NotificationService::Tone::Error,
               "Could not make " + path.filename().string() + " writable");
        return;
      }
      DismissEditorBannerForPath(context_.current_project_state, path);
      (void)ExecuteCommandName("save", {}, ActionSource::Menu, nullptr);
      RequestPreparedFrame();
      return;
    case EditorBannerAction::SaveAs:
      DismissEditorBannerForPath(context_.current_project_state, path);
      (void)ExecuteCommandName("save-as", {}, ActionSource::Menu, nullptr);
      RequestPreparedFrame();
      return;
    case EditorBannerAction::MergeReload:
      (void)ExecuteCommandName("merge-reload", {}, ActionSource::Menu, nullptr);
      return;
    case EditorBannerAction::MergeKeepMyEdits:
      (void)ExecuteCommandName("merge-keep-my-edits", {}, ActionSource::Menu, nullptr);
      return;
  }
  DismissEditorBannerForPath(context_.current_project_state, path);
  RequestPreparedFrame();
}

}

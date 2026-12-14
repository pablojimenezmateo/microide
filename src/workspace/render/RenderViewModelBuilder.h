#pragma once

#include <array>
#include <memory>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>

#include "util/InlineVector.h"
#include "util/SmallVector.h"
#include "editor/EditorInsetLayout.h"
#include "editor/EditorViewModel.h"
#include "editor/PluginDecorationStore.h"
#include "editor/WelcomeView.h"
#include "workspace/registries/WorkspaceKeybindingRegistry.h"
#include "workspace/UiMetrics.h"
#include "workspace/debug/DebugViewModel.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/git/WorkspaceGitSidebarPresentation.h"
#include "workspace/render/NotificationLayout.h"
#include "workspace/services/NotificationService.h"
#include "workspace/services/TabStripService.h"
#include "workspace/WorkspaceContext.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/services/SettingsViewService.h"
#include "workspace/services/StatusBarService.h"
#include "workspace/state/WorkspaceTabState.h"

#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

namespace microide::render {
class TextRenderer;
}

namespace microide::editor {
struct SurfaceContent;
}

namespace microide::workspace {

class DebugVariablesModel;
class DebugWatchModel;
class DebugBreakpointsModel;

int ParseStickyScrollMaxDepthSetting(const std::optional<std::string>& value);

void ComputeStickyScrollLinesUncached(const editor::TextViewport& viewport,
                                      const editor::FoldingModel* folding_model,
                                      bool sticky_scroll_enabled,
                                      int sticky_max_depth,
                                      std::size_t pane_rows,
                                      std::vector<std::size_t>& out_opener_lines);

struct EditorBannerViewModel {
  std::span<const EditorBannerButton> buttons;
  std::string message;
  StatusTone tone = StatusTone::Info;
  bool dismissible = true;
};

struct NotificationButtonViewModel {
  std::string_view label;
  float label_width = 0.0f;
  SDL_FRect rect{};
  bool hovered = false;
  bool focused = false;
};

struct NotificationEntryViewModel {
  std::size_t index = 0;
  NotificationService::Tone tone = NotificationService::Tone::Info;
  std::string_view message;
  util::InlineVector<std::string_view, kNotificationMaxMessageLines> lines;
  std::optional<float> progress;
  NotificationToastLayout layout{};
  util::InlineVector<NotificationButtonViewModel, NotificationService::MaxActions()> buttons;
  bool focused = false;
};

inline constexpr std::size_t kMaxNotificationRows =
    NotificationService::MaxVisible() + NotificationService::MaxSticky();

struct NotificationsViewModel {
  util::InlineVector<NotificationEntryViewModel, kMaxNotificationRows> entries;
};

struct NotificationHit {
  std::size_t index = 0;
  std::optional<std::size_t> action;
};

std::optional<NotificationHit> NotificationHitAt(const NotificationsViewModel& vm, float x,
                                                 float y);

struct FrameSurfaceViewModel {
  struct CompareSurfaceViewModel {
    TabEntry::Kind kind = TabEntry::Kind::Editor;
  };

  WorkspaceLayout layout{};
  bool sidebar_visible = false;
  bool bottom_panel_visible = false;
  std::optional<CompareSurfaceViewModel> compare_surface;
  std::optional<EditorBannerViewModel> editor_banner;
  std::optional<EditorBannerViewModel> host_banner;
  ProjectWorkspaceState* project_state = nullptr;
};

struct OverlayMatchSpan {
  std::uint32_t start = 0;
  std::uint32_t length = 0;
  float x = 0.0f;
  float width = 0.0f;
};

struct OverlayListRowViewModel {
  std::string_view kind;
  std::string_view primary;
  std::span<const OverlayMatchSpan> matches;
  std::string_view detail;
  float detail_offset = 0.0f;
  std::string_view secondary;
  float secondary_width = 0.0f;
};

struct FindWidgetToggleViewModel {
  std::string_view label;
  bool active = false;
};

struct OverlayFindWidgetViewModel {
  FindWidgetLayout fw{};
  bool replace_mode = false;
  bool search_focused = false;
  bool replace_focused = false;
  std::array<FindWidgetToggleViewModel, kFindWidgetMaxToggles> toggles{};
  bool has_matches = false;
  bool has_query = false;
  std::string_view search_display_text;
  std::string_view replace_display_text;
  std::string_view count_text;
};

inline constexpr float kOverlayInset = kWorkspaceOverlayFieldInset + ui::kGapM;

struct OverlaySurfaceViewModel {
  bool visible = false;
  OverlayMode mode = OverlayMode::FileFinder;
  int scroll_row = 0;
  TextInputSurface current_surface = TextInputSurface::None;
  std::string_view buffer_search_query_text;

  bool caret_anchored = false;
  SDL_FRect overlay_rect{};
  ScrollableListLayout list_layout{};
  std::size_t total_rows = 0;
  int selected_row = 0;

  std::string_view title;
  bool has_query_field = false;
  TextInputSurface query_surface = TextInputSurface::None;
  SDL_FRect query_field{};
  std::string_view query_display_text;
  std::string_view query_placeholder;
  float query_placeholder_offset = 0.0f;
  SDL_FRect count_rect{};
  std::string_view count_text;
  std::string_view error_line;
  bool error_at_title_row = false;
  std::string_view empty_label;
  float kind_width = 0.0f;
  SDL_FRect footer_rect{};
  std::string_view footer;

  std::vector<OverlayListRowViewModel> rows;
  std::vector<OverlayMatchSpan> match_spans;
  OverlayFindWidgetViewModel find_widget;

  std::string label_storage;
};

struct TextInputSurfaceViewModel {
  TextInputSurface current_surface = TextInputSurface::None;
  const editor::SingleLineEditor* prompt_input = nullptr;
  const editor::SingleLineEditor* buffer_search_query = nullptr;
  const editor::SingleLineEditor* buffer_search_replace = nullptr;
  const editor::SingleLineEditor* project_search_edit_buffer = nullptr;
  const editor::SingleLineEditor* commit_picker_query = nullptr;
  const editor::SingleLineEditor* quick_pick_query = nullptr;
  const editor::SingleLineEditor* command_palette_query = nullptr;
  const editor::SingleLineEditor* file_finder_query = nullptr;
  const editor::SingleLineEditor* notes_filter_query = nullptr;
};

struct SidebarSurfaceViewModel {
  bool visible = false;
  SidebarMode mode = SidebarMode::Tree;
  int scroll_row = 0;
  bool project_search_editing = false;
  std::string_view query_fallback_text;
  std::string_view replace_fallback_text;
  std::string_view include_fallback_text;
  std::string_view exclude_fallback_text;
  bool project_search_scope_expanded = false;
  std::string_view project_search_status_text;
  std::string_view project_search_empty_text;
  std::shared_ptr<const GitSidebarPresentation> git_presentation;
  const GitSidebarViewModel* git_sidebar = nullptr;
  const std::vector<GitSidebarLine>* git_sidebar_lines = nullptr;
  bool commit_field_owns_caret = false;
  ProjectWorkspaceState* project_state = nullptr;
};

struct BottomPanelTabDragViewModel {
  bool active = false;
  std::size_t source_index = 0;
  float pointer_x = 0.0f;
  float grab_offset_x = 0.0f;
  bool sliding = false;
  std::span<const float> offsets;
};

struct BottomPanelSurfaceViewModel {
  PanelContentKind content = PanelContentKind::None;
  float height = 0.0f;
  std::string_view output_channel_id;
  const std::filesystem::path* project_root = nullptr;
  FocusTarget focus = FocusTarget::Sidebar;
  BottomPanelTabDragViewModel tab_drag;
  const std::vector<VisibleStripTab>* tabs = nullptr;
  TabStripOverflowControls tab_overflow{};
  const editor::SurfaceContent* plugin_surface = nullptr;
  float plugin_surface_scroll_y = 0.0f;
  std::string_view empty_label;

  bool find_visible = false;
  OverlayFindWidgetViewModel find{};
  const editor::SingleLineEditor* find_query = nullptr;
  const std::vector<terminal::TerminalSearchMatch>* find_matches = nullptr;
  std::size_t find_selected_index = 0;

  TerminalTabState* terminal_tab = nullptr;
  TerminalPaneRectsLayout terminal_panes;
};

struct DebugPaneSurfaceViewModel {
  bool visible = false;
  DebugPaneMode mode = DebugPaneMode::CallStack;
  FocusTarget focus = FocusTarget::Sidebar;
  const DebugExecutionView* execution = nullptr;
  const DebugVariablesModel* variables = nullptr;
  const DebugWatchModel* watch = nullptr;
  const DebugBreakpointsModel* breakpoints = nullptr;
  int breakpoints_selected_row = -1;
};

struct HoverPopupViewModel {
  bool visible = false;
  bool has_active_target = false;
};

struct HoverTargetsViewModel {
  bool hover_enabled = false;
  const editor::DiagnosticsStore* diagnostics_store = nullptr;
  const editor::PluginDecorationStore* decoration_store = nullptr;
  const DebugExecutionView* debug_execution = nullptr;
  const DebugHoverModel* debug_hover = nullptr;
};

struct StatusBarSegmentViewModel {
  StatusBarSegmentId id = StatusBarSegmentId::Branch;
  std::string_view text;
  std::string_view tooltip;
  bool clickable = false;
  std::string_view command;
  std::string_view command_arg;
  MenuId menu = MenuId::None;
  StatusTone tone = StatusTone::Default;
  util::InlineVector<StatusRunView, kMaxStatusRuns> runs;
  bool dirty = false;
};

inline constexpr float kStatusGlyphSlot = ui::kGapL + ui::kGapXs;
inline constexpr float kStatusDirtyDotSlot = ui::kGapM;

struct PlacedStatusRun {
  SDL_FRect glyph{};
  float text_x = 0.0f;
};

struct StatusSegmentPlacement {
  util::InlineVector<PlacedStatusRun, kMaxStatusRuns> runs;
  SDL_FRect dirty_dot{};
  float width = 0.0f;
};

template <typename TextRendererT>
StatusSegmentPlacement PlaceStatusSegment(const StatusBarSegmentViewModel& segment, const SDL_FRect& row,
                                          const TextRendererT& text_renderer) {
  StatusSegmentPlacement placement;
  float x = row.x;
  for (std::size_t i = 0; i < segment.runs.size(); ++i) {
    const StatusRunView& run = segment.runs[i];
    if (i > 0) {
      x += ui::kGapL;
    }
    PlacedStatusRun& placed = placement.runs.emplace_back();
    if (run.glyph != StatusGlyph::None) {
      placed.glyph = SDL_FRect{x, row.y, kStatusGlyphSlot, row.h};
      x += kStatusGlyphSlot + (run.text.empty() ? 0.0f : ui::kGapS);
    }
    placed.text_x = x;
    x += text_renderer.MeasureWidth(run.text);
  }
  if (segment.dirty) {
    x += ui::kGapS;
    placement.dirty_dot = SDL_FRect{x, row.y, kStatusDirtyDotSlot, row.h};
    x += kStatusDirtyDotSlot;
  }
  placement.width = x - row.x;
  return placement;
}

using StatusBarSegmentList = util::SmallVector<StatusBarSegmentViewModel, 8>;

struct StatusBarViewModel {
  bool visible = false;
  SDL_FRect rect{};
  LayoutMode layout_mode = LayoutMode::Regular;
  StatusBarSegmentList left_segments;
  StatusBarSegmentList right_segments;
};

inline constexpr StatusBarSegmentId kStatusDropOrder[] = {
    StatusBarSegmentId::Language, StatusBarSegmentId::Indent,   StatusBarSegmentId::Encoding,
    StatusBarSegmentId::LineEnding, StatusBarSegmentId::Message, StatusBarSegmentId::Worktrees,
    StatusBarSegmentId::StartupMode,
};

inline StatusBarSegmentViewModel GlyphsOnly(const StatusBarSegmentViewModel& segment) {
  StatusBarSegmentViewModel glyphs = segment;
  for (StatusRunView& run : glyphs.runs) {
    if (run.glyph != StatusGlyph::None) {
      run.text = {};
    }
  }
  return glyphs;
}

template <typename TextRendererT, typename Visit>
void ForEachStatusBarSegmentRect(const StatusBarViewModel& vm,
                                 const TextRendererT& text_renderer,
                                 Visit&& visit) {
  constexpr float kStatusPadding = ui::kGapL;
  constexpr float kStatusGap = ui::kGapL;
  const float left_edge = vm.rect.x + kStatusPadding;
  const float right_edge = vm.rect.x + vm.rect.w - kStatusPadding;

  constexpr std::size_t kSegmentCount = static_cast<std::size_t>(StatusBarSegmentId::Count);
  std::array<float, kSegmentCount> width{};
  std::array<bool, kSegmentCount> shown{};
  float host_glyph_width = 0.0f;
  const auto slot = [](StatusBarSegmentId id) { return static_cast<std::size_t>(id); };
  for (const StatusBarSegmentList* group : {&vm.left_segments, &vm.right_segments}) {
    for (const StatusBarSegmentViewModel& segment : *group) {
      width[slot(segment.id)] = PlaceStatusSegment(segment, vm.rect, text_renderer).width;
      shown[slot(segment.id)] = true;
      if (segment.id == StatusBarSegmentId::Remote) {
        host_glyph_width = PlaceStatusSegment(GlyphsOnly(segment), vm.rect, text_renderer).width;
      }
    }
  }
  const auto needed = [&]() {
    float total = 0.0f;
    std::size_t count = 0;
    for (std::size_t i = 0; i < kSegmentCount; ++i) {
      if (shown[i]) {
        total += width[i];
        ++count;
      }
    }
    return total + kStatusGap * static_cast<float>(count > 0 ? count - 1 : 0);
  };
  for (const StatusBarSegmentId id : kStatusDropOrder) {
    if (needed() <= right_edge - left_edge) {
      break;
    }
    shown[slot(id)] = false;
  }
  const bool host_glyph_only = shown[slot(StatusBarSegmentId::Remote)] && needed() > right_edge - left_edge;
  if (host_glyph_only) {
    width[slot(StatusBarSegmentId::Remote)] = host_glyph_width;
  }
  if (needed() > right_edge - left_edge) {
    shown[slot(StatusBarSegmentId::Lsp)] = false;
  }

  std::size_t right_fit = 0;
  float right_start = right_edge;
  {
    float right_x = right_edge;
    for (std::size_t i = vm.right_segments.size(); i > 0; --i) {
      const StatusBarSegmentId id = vm.right_segments[i - 1].id;
      if (!shown[slot(id)]) {
        continue;
      }
      if (right_x - width[slot(id)] < left_edge) {
        break;
      }
      right_x -= width[slot(id)];
      right_start = right_x;
      ++right_fit;
      right_x -= kStatusGap;
    }
  }
  const float left_limit = right_fit > 0 ? right_start - kStatusGap : right_edge;

  float left_x = left_edge;
  for (const StatusBarSegmentViewModel& segment : vm.left_segments) {
    if (!shown[slot(segment.id)]) {
      continue;
    }
    const float segment_width = width[slot(segment.id)];
    if (left_x + segment_width > left_limit) {
      break;
    }
    const SDL_FRect rect{left_x, vm.rect.y, segment_width, vm.rect.h};
    if (segment.id == StatusBarSegmentId::Remote && host_glyph_only) {
      visit(GlyphsOnly(segment), rect);
    } else {
      visit(segment, rect);
    }
    left_x += segment_width + kStatusGap;
  }
  float right_x = right_edge;
  std::size_t placed = 0;
  for (std::size_t i = vm.right_segments.size(); i > 0 && placed < right_fit; --i) {
    const StatusBarSegmentViewModel& segment = vm.right_segments[i - 1];
    if (!shown[slot(segment.id)]) {
      continue;
    }
    right_x -= width[slot(segment.id)];
    visit(segment, SDL_FRect{right_x, vm.rect.y, width[slot(segment.id)], vm.rect.h});
    right_x -= kStatusGap;
    ++placed;
  }
}

struct SettingsCategoryViewModel {
  std::string_view label;
  std::string count_text;
  SDL_FRect rect{};
  bool selected = false;
};

inline constexpr std::string_view kSettingsModifiedOnlyLabel = "Modified only";

struct SettingsScopeSegmentViewModel {
  SettingScope scope = SettingScope::User;
  std::string_view label;
  SDL_FRect rect{};
  bool chosen = false;
};

struct SettingsControlViewModel {
  SettingsControlKind kind = SettingsControlKind::None;
  bool checkbox_on = false;
  std::string_view display_value;
  bool editing = false;
  std::size_t edit_caret = 0;
  std::string shown_value;
  bool value_is_placeholder = false;
  float caret_offset_x = 0.0f;
  SDL_FRect checkbox_rect{};
  SDL_FRect dec_rect{};
  SDL_FRect inc_rect{};
  SDL_FRect value_rect{};
};

struct SettingsRowViewModel {
  std::string_view id;
  std::string_view label;
  std::string_view description;
  float label_right = 0.0f;
  std::string_view group_subheader;
  SettingsControlViewModel control;
  SDL_FRect row_rect{};
  SDL_FRect dot_rect{};
  SDL_FRect reset_rect{};
  int row_in_category = 0;
  float advance_height = 0.0f;
  bool selected = false;
  bool modified = false;
};

inline float SettingsRowTextX(const SettingsRowViewModel& row) { return row.row_rect.x + 12.0f; }

inline float SettingsRowTextWidth(const SettingsRowViewModel& row) {
  return std::max(0.0f, row.label_right - 8.0f - SettingsRowTextX(row));
}

struct SettingsPickerItemViewModel {
  std::string_view text;
  SDL_FRect rect{};
  bool highlighted = false;
  bool is_choose_file = false;
  int dropdown_index = -1;
};

struct SettingsPickerViewModel {
  bool visible = false;
  SDL_FRect rect{};
  std::vector<SettingsPickerItemViewModel> items;
  std::optional<ScrollbarGeometry> scrollbar;
  int max_scroll = 0;
};

struct SettingsOverlayViewModel {
  bool visible = false;
  SDL_FRect rect{};
  SDL_FRect filter_rect{};
  SDL_FRect left_pane_rect{};
  SDL_FRect right_pane_rect{};
  int scroll_row = 0;
  int max_scroll = 0;
  int visible_rows = 0;
  std::optional<ScrollbarGeometry> scrollbar;
  int category_scroll_row = 0;
  int category_max_scroll = 0;
  int category_visible_rows = 0;
  std::optional<ScrollbarGeometry> category_scrollbar;
  SettingsPane focused_pane = SettingsPane::Filter;
  std::array<SettingsScopeSegmentViewModel, 2> scope_segments{};
  SDL_FRect modified_only_rect{};
  bool modified_only = false;
  std::string_view query;
  std::string_view query_display() const {
    return query_display_owned ? std::string_view(query_display_storage) : query_display_view;
  }
  std::string_view query_display_view;
  std::string query_display_storage;
  bool query_display_owned = false;
  float query_caret_x = 0.0f;
  std::string_view filter_placeholder;
  bool query_empty = true;
  std::vector<SettingsCategoryViewModel> categories;
  SDL_FRect section_header_rect{};
  std::string_view section_title;
  std::string_view section_subtitle;
  std::vector<SettingsRowViewModel> rows;
  SDL_FRect footer_rect{};
  std::string footer_summary;
  std::string_view footer_hint;
  std::string_view empty_label;
  SettingsPickerViewModel value_picker;
};

struct ShortcutRowViewModel {
  std::string_view label;
  std::string_view chord;
  std::string_view when;
  SDL_FRect rect{};
  bool selected = false;
};

struct ShortcutsTabViewModel {
  bool visible = false;
  SDL_FRect rect{};
  SDL_FRect filter_rect{};
  SDL_FRect count_rect{};
  SDL_FRect columns_rect{};
  SDL_FRect list_rect{};
  std::string_view filter_placeholder = "Type a command, a key such as ctrl+k, or a view";
  bool query_empty = true;
  std::string query_display;
  float query_caret_x = 0.0f;
  std::string count_text;
  float chord_x = 0.0f;
  float when_x = 0.0f;
  float label_width = 0.0f;
  float chord_width = 0.0f;
  float when_width = 0.0f;
  std::vector<ShortcutRowViewModel> rows;
  int first_row = 0;
  int visible_rows = 0;
  int match_count = 0;
  std::optional<ScrollbarGeometry> scrollbar;
  std::string_view empty_label;
  SDL_FRect empty_rect{};
};

inline bool SettingsOverlayContains(const SettingsOverlayViewModel& vm, float x, float y) {
  const auto inside = [x, y](const SDL_FRect& rect) {
    return x >= rect.x && y >= rect.y && x < rect.x + rect.w && y < rect.y + rect.h;
  };
  return inside(vm.rect) || (vm.value_picker.visible && inside(vm.value_picker.rect));
}

inline bool SettingsRowShownIn(const SDL_FRect& pane, const SDL_FRect& rect) {
  const float bottom = pane.y + pane.h;
  if (rect.y < pane.y - 0.5f || rect.y >= bottom) {
    return false;
  }
  return rect.y + rect.h <= bottom + 0.5f || rect.h > pane.h;
}

inline SDL_FRect SettingsRowVisibleRect(const SDL_FRect& pane, const SDL_FRect& rect) {
  const float top = std::max(rect.y, pane.y);
  const float bottom = std::min(rect.y + rect.h, pane.y + pane.h);
  return SDL_FRect{rect.x, top, rect.w, std::max(0.0f, bottom - top)};
}

struct WelcomeInputs {
  const class RecentsService& recents;
  std::string_view branch;
  std::span<const ResolvedKeybinding> bindings;
  std::uint64_t bindings_generation = 0;
};

struct ClipViewModels {
  const FrameSurfaceViewModel& frame;
  const OverlaySurfaceViewModel& overlay;
};

class RenderViewModelBuilder {
 public:
  explicit RenderViewModelBuilder(const WorkspaceContext& context);

  FrameSurfaceViewModel BuildFrameSurface(const WorkspaceLayout& layout) const;
  void BuildOverlaySurfaceInto(OverlaySurfaceViewModel& out,
                               const WorkspaceLayout& layout,
                               const SDL_FRect& overlay_rect,
                               const render::TextRenderer& text_renderer) const;
  TextInputSurfaceViewModel BuildTextInputSurface() const;
  SidebarSurfaceViewModel BuildSidebarSurface() const;
  DebugPaneSurfaceViewModel BuildDebugPaneSurface() const;
  std::span<const editor::OccurrenceRange> OccurrenceRanges(const editor::TextViewport& viewport,
                                                             std::size_t visible_rows,
                                                             bool occurrences_case_sensitive) const;

  static std::span<const std::size_t> StickyScrollLines(const editor::TextViewport& viewport,
                                                        const editor::FoldingModel* folding_model,
                                                        bool sticky_scroll_enabled,
                                                        int sticky_max_depth,
                                                        std::size_t pane_rows);

  void BuildEditorViewModelInto(editor::EditorViewModel& out,
                                const editor::TextViewport& viewport,
                                std::size_t visible_rows,
                                const editor::FoldingModel* folding_model,
                                bool occurrences_highlight_enabled,
                                bool occurrences_case_sensitive,
                                bool sticky_scroll_enabled = false,
                                int sticky_max_depth = 3,
                                bool render_whitespace_enabled = false,
                                bool debug_enabled = false,
                                const editor::BreakpointStore* breakpoints = nullptr,
                                const DebugExecutionView* debug_execution = nullptr,
                                editor::InsetGapFeatureFlags inset_flags = {},
                                float line_height = 0.0f) const;

  editor::EditorViewModel BuildEditorViewModel(const editor::TextViewport& viewport,
                                               std::size_t visible_rows,
                                               const editor::FoldingModel* folding_model,
                                               bool occurrences_highlight_enabled,
                                               bool occurrences_case_sensitive,
                                               bool sticky_scroll_enabled = false,
                                               int sticky_max_depth = 3,
                                               bool render_whitespace_enabled = false) const;
  BottomPanelSurfaceViewModel BuildBottomPanelSurface() const;
  HoverPopupViewModel BuildHoverPopup(bool has_active_target) const;
  HoverTargetsViewModel BuildHoverTargets(bool debug_hover_enabled = false) const;
  StatusBarViewModel BuildStatusBar(const WorkspaceLayout& layout,
                                    const class StatusBarService& service) const;
  NotificationsViewModel BuildNotifications(const NotificationService& service,
                                            const SDL_FRect& status_bar,
                                            const render::TextRenderer& text_renderer) const;
  const editor::WelcomeViewModel& BuildWelcomeView(const WelcomeInputs& inputs) const;
  std::optional<SDL_FRect> ToolTabSurface(const WorkspaceLayout& layout, TabEntry::Kind kind) const;
  ShortcutsTabViewModel BuildShortcutsTab(const WorkspaceLayout& layout, const class ShortcutsViewService& service,
                                          const render::TextRenderer& text_renderer) const;
  SettingsOverlayViewModel BuildSettingsOverlay(
      const WorkspaceLayout& layout,
      const class SettingsViewService& service,
      const render::TextRenderer& text_renderer) const;

  static void ResetStickyScrollCacheForTesting();
  static std::uint64_t StickyScrollCacheHitsForTesting();
  static std::uint64_t StickyScrollCacheMissesForTesting();
  static void ResetWelcomeViewCacheForTesting();
  static std::uint64_t WelcomeViewCacheHitsForTesting();
  static std::uint64_t WelcomeViewCacheMissesForTesting();

  static void ResetOccurrenceCachesForTesting();
  static std::uint64_t OccurrenceSeedCacheHitsForTesting();
  static std::uint64_t OccurrenceSeedCacheMissesForTesting();
  static std::uint64_t OccurrenceScanCacheHitsForTesting();
  static std::uint64_t OccurrenceScanCacheMissesForTesting();

 private:
  void BuildEditorInsetGaps(editor::EditorViewModel& out, const editor::TextViewport& viewport,
                            std::size_t visible_rows, editor::InsetGapFeatureFlags inset_flags,
                            float line_height) const;

  const WorkspaceContext& context_;
};

}

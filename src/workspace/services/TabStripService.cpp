#include "workspace/WorkspaceUiText.h"
#include "workspace/state/WorkspaceAgentState.h"
#include "workspace/services/TabStripService.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <limits>
#include <utility>
#include <vector>

#include "workspace/WorkspaceLayout.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/UiMetrics.h"
#include "util/Fnv1a.h"
#include "project/NotesLibrary.h"
#include "util/StringUtil.h"

namespace microide::workspace {
namespace {

constexpr float kBottomPanelHeaderButtonSize = 18.0f;
constexpr float kProjectTabBadgeWidth = 24.0f;
constexpr float kTabStripOverflowReserve = 32.0f;

StripTabGlyph EditorTabGlyph(const TabEntry& tab) {
  if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() && tab.compare->review_file_reviewed) {
    return StripTabGlyph::Reviewed;
  }
  if (tab.kind == TabEntry::Kind::Compare || tab.kind == TabEntry::Kind::Merge) {
    return StripTabGlyph::Changes;
  }
  if ((tab.kind == TabEntry::Kind::Editor || tab.kind == TabEntry::Kind::MarkdownView) &&
      project::notes::IsNote(tab.path)) {
    return StripTabGlyph::Note;
  }
  return tab.kind == TabEntry::Kind::MarkdownView ? StripTabGlyph::ReadingView : StripTabGlyph::None;
}

const std::vector<VisibleStripTab>& WithLeadingGlyphs(std::vector<VisibleStripTab>& tabs, const EditorGroup& group) {
  for (VisibleStripTab& tab : tabs) {
    tab.leading_glyph =
        tab.index < group.open_tabs.size() ? EditorTabGlyph(group.open_tabs[tab.index]) : StripTabGlyph::None;
  }
  return tabs;
}

float OverflowButtonWidthForHiddenCount(std::size_t hidden_count) {
  float button_w = kTabStripOverflowReserve;
  for (std::size_t rest = hidden_count / 10; rest > 0; rest /= 10) {
    button_w += ui::kGapS + ui::kGapXs;
  }
  return button_w;
}

float OverflowStripReserveForHiddenCount(std::size_t hidden_count) {
  return hidden_count > 0 ? OverflowButtonWidthForHiddenCount(hidden_count) + 12.0f : 0.0f;
}

void CutVisibleTabsAt(std::vector<VisibleStripTab>& tabs, float end) {
  std::erase_if(tabs, [end](const VisibleStripTab& tab) { return tab.rect.x >= end; });
  for (VisibleStripTab& tab : tabs) {
    const float overhang = tab.rect.x + tab.rect.w - end;
    if (overhang <= 0.0f) {
      continue;
    }
    tab.rect.w -= overhang;
    tab.close_rect.x -= overhang;
    if (tab.close_rect.x < tab.rect.x) {
      tab.close_rect = SDL_FRect{};
    }
  }
}

template <typename OverflowOf>
void CutVisibleTabsAtOverflowButton(std::vector<VisibleStripTab>& tabs, float gap, const OverflowOf& overflow_of) {
  for (int pass = 0; pass < 2 && !tabs.empty(); ++pass) {
    const TabStripOverflowControls overflow = overflow_of(tabs);
    if (overflow.hidden() == 0) {
      return;
    }
    CutVisibleTabsAt(tabs, overflow.button.x - gap);
  }
}

template <typename Build, typename OverflowOf>
void LayOutBeforeOverflowButton(std::vector<VisibleStripTab>& tabs, std::size_t total, float strip_right, float gap,
                                const Build& build, const OverflowOf& overflow_of) {
  build(0.0f);
  const bool all_shown = !tabs.empty() && tabs.front().index == 0 && tabs.back().index + 1 == total;
  if (!all_shown) {
    float reserve = OverflowStripReserveForHiddenCount(1);
    for (int pass = 0; pass < 3; ++pass) {
      build(reserve);
      if (tabs.empty()) {
        break;
      }
      const float next_reserve = OverflowStripReserveForHiddenCount(overflow_of(tabs).hidden());
      if (next_reserve == reserve) {
        break;
      }
      reserve = next_reserve;
    }
  }
  CutVisibleTabsAt(tabs, strip_right);
  CutVisibleTabsAtOverflowButton(tabs, gap, overflow_of);
}

constexpr std::uint64_t kFnvOffset = util::kFnv1aOffsetBasis;

std::uint64_t HashMix(std::uint64_t hash, std::uint64_t value) {
  return util::Fnv1aValue(hash, value);
}

std::uint64_t HashMix(std::uint64_t hash, std::string_view text) {
  return util::Fnv1aBytes(util::Fnv1aValue(hash, text.size()), text);
}

}

std::string TabStripService::BuildProjectBadgeText(std::string_view label) const {
  for (const unsigned char ch : label) {
    if (util::IsAsciiAlnum(static_cast<unsigned char>(ch)) != 0) {
      return std::string(1, util::ToUpperAsciiChar(static_cast<char>(ch)));
    }
  }
  return "P";
}

float TabStripService::MeasureProjectTabWidth(std::string_view display_title,
                                              std::string_view secondary_title,
                                              const MeasureWidthFn& measure_width) const {
  const float secondary = secondary_title.empty() ? 0.0f : measure_width(secondary_title);
  return std::clamp(measure_width(display_title) + secondary + 58.0f + kProjectTabBadgeWidth, 156.0f,
                    260.0f);
}

float TabStripService::MeasureEditorTabWidth(std::string_view display_title,
                                             const MeasureWidthFn& measure_width) const {
  return std::clamp(measure_width(display_title) + 58.0f, 132.0f, 220.0f);
}

void TabStripService::BuildVisibleStripTabsInto(
    std::vector<VisibleStripTab>& out,
    const std::vector<float>& widths,
    float start_x,
    float gap,
    float max_tab_x,
    std::size_t scroll_index,
    float tab_y,
    float tab_height,
    std::span<const std::size_t> model_indices,
    std::size_t active_index,
    std::span<const std::string> display_titles,
    std::span<const std::string> tooltip_labels) const {
  ComputeVisibleStripLayoutsInto(strip_slot_scratch_, widths, start_x, gap, max_tab_x,
                                 scroll_index);
  BuildChromeTabRenderItemsInto(chrome_item_scratch_, strip_slot_scratch_, tab_y, tab_height,
                                model_indices, active_index, display_titles, tooltip_labels,
                                kWorkspaceTabCloseButtonSize, kWorkspaceTabCloseButtonRightInset);

  out.resize(chrome_item_scratch_.size());
  for (std::size_t i = 0; i < chrome_item_scratch_.size(); ++i) {
    const ChromeTabRenderItem& model = chrome_item_scratch_[i];
    VisibleStripTab& tab = out[i];
    tab.index = model.index;
    tab.rect = model.rect;
    tab.close_rect = model.close_rect;
    tab.active = model.active;
    tab.display_title.assign(model.display_title);
    tab.tooltip_label.assign(model.tooltip_label);
    tab.badge_text.clear();
    tab.badge_color = SDL_Color{};
    tab.show_badge = false;
    tab.attention = false;
    tab.failed_exit_code = 0;
  }
}

std::vector<VisibleStripTab> TabStripService::BuildVisibleStripTabs(
    const std::vector<float>& widths,
    float start_x,
    float gap,
    float max_tab_x,
    std::size_t scroll_index,
    float tab_y,
    float tab_height,
    std::span<const std::size_t> model_indices,
    std::size_t active_index,
    std::span<const std::string> display_titles,
    std::span<const std::string> tooltip_labels) const {
  std::vector<VisibleStripTab> tabs;
  BuildVisibleStripTabsInto(tabs, widths, start_x, gap, max_tab_x, scroll_index, tab_y, tab_height,
                            model_indices, active_index, display_titles, tooltip_labels);
  return tabs;
}

void TabStripService::EnsureActiveProjectVisible(ProjectCatalogState& catalog,
                                                 float strip_width,
                                                 const std::vector<float>& widths) const {
  if (catalog.entries.empty()) {
    catalog.tab_scroll_index = 0;
    return;
  }

  const float gap = kWorkspaceDividerThickness;
  const float max_tab_x = std::max(120.0f, strip_width - 12.0f - OverflowStripReserveForHiddenCount(1));
  catalog.tab_scroll_index = static_cast<int>(EnsureVisibleStripIndex(
      widths, 0.0f, gap, max_tab_x,
      static_cast<std::size_t>(std::max(0, catalog.tab_scroll_index)), catalog.active_index));
}

std::vector<VisibleStripTab> TabStripService::ComputeVisibleProjectTabs(
    const ProjectCatalogState& catalog,
    const SDL_FRect& project_tab_strip,
    const std::vector<float>& widths,
    std::span<const std::string> display_titles,
    std::span<const std::string> tooltip_labels,
    std::span<const ProjectTabBadgeStyle> badge_styles) const {
  if (catalog.entries.empty()) {
    return {};
  }

  const float tab_y = project_tab_strip.y + 2.0f;
  const float tab_height = std::max(0.0f, project_tab_strip.h - 2.0f);
  const float gap = kWorkspaceDividerThickness;
  std::vector<VisibleStripTab> tabs;
  LayOutBeforeOverflowButton(
      tabs, catalog.entries.size(), project_tab_strip.x + project_tab_strip.w, gap,
      [&](float right_overflow_reserve) {
        const float max_tab_x = std::max(project_tab_strip.x + 120.0f,
                                         project_tab_strip.x + project_tab_strip.w - 12.0f - right_overflow_reserve);
        BuildVisibleStripTabsInto(
            tabs, widths, project_tab_strip.x, gap, max_tab_x,
            static_cast<std::size_t>(std::clamp(catalog.tab_scroll_index, 0,
                                                std::max(0, static_cast<int>(catalog.entries.size()) - 1))),
            tab_y, tab_height, {}, catalog.active_index, display_titles, tooltip_labels);
      },
      [&](const std::vector<VisibleStripTab>& laid_out) {
        return ComputeProjectTabOverflowControls(project_tab_strip, laid_out, catalog);
      });
  for (VisibleStripTab& tab : tabs) {
    if (tab.index < badge_styles.size()) {
      tab.badge_text = badge_styles[tab.index].text;
      tab.badge_color = badge_styles[tab.index].color;
      tab.show_badge = badge_styles[tab.index].show_badge;
      tab.secondary_title = badge_styles[tab.index].secondary_title;
      tab.remote_state = badge_styles[tab.index].remote_state;
      tab.attention = badge_styles[tab.index].needs_you || badge_styles[tab.index].unseen_activity;
      tab.dirty = badge_styles[tab.index].dirty;
    }
  }
  return tabs;
}

void TabStripService::RefreshEditorGeometryCache(const EditorGroup& group,
                                                 std::size_t group_index,
                                                 float strip_width,
                                                 const MeasureWidthFn& measure_width,
                                                 const TitleProvider& display_title,
                                                 const TitleProvider& tooltip_label,
                                                 std::uint64_t dirty_fingerprint) const {
  TabStripGeometryCache& geometry = editor_tab_geometry_cache_[group_index];
  const std::size_t tab_count = group.open_tabs.size();
  const bool cache_hit = geometry.valid && geometry.tab_count == tab_count &&
                         geometry.strip_width == strip_width &&
                         geometry.dirty_fingerprint == dirty_fingerprint;
  if (cache_hit) {
    return;
  }

  geometry.tab_count = tab_count;
  geometry.strip_width = strip_width;
  geometry.dirty_fingerprint = dirty_fingerprint;
  geometry.widths.clear();
  geometry.display_titles.clear();
  geometry.tooltip_labels.clear();
  geometry.widths.reserve(tab_count);
  geometry.display_titles.reserve(tab_count);
  geometry.tooltip_labels.reserve(tab_count);
  for (std::size_t i = 0; i < tab_count; ++i) {
    geometry.display_titles.push_back(display_title(i));
    geometry.tooltip_labels.push_back(tooltip_label(i));
    geometry.widths.push_back(
        MeasureEditorTabWidth(geometry.display_titles.back(), measure_width) +
        (EditorTabGlyph(group.open_tabs[i]) != StripTabGlyph::None ? kStripTabLeadingGlyphAdvance : 0.0f));
  }
  ++geometry.version;
  geometry.valid = true;
  visible_editor_tabs_cache_[group_index].valid = false;
}

void TabStripService::EnsureActiveEditorTabVisible(EditorGroup& group,
                                                   std::size_t group_index,
                                                   float strip_width,
                                                   const MeasureWidthFn& measure_width,
                                                   const TitleProvider& display_title,
                                                   const TitleProvider& tooltip_label,
                                                   std::uint64_t dirty_fingerprint) const {
  TabStripGeometryCache& geometry = editor_tab_geometry_cache_[group_index];
  if (group.open_tabs.empty()) {
    group.tab_scroll_index = 0;
    geometry.valid = false;
    return;
  }

  RefreshEditorGeometryCache(group, group_index, strip_width, measure_width, display_title,
                             tooltip_label, dirty_fingerprint);

  const float gap = kWorkspaceDividerThickness;
  const float max_tab_x = std::max(120.0f, strip_width - OverflowStripReserveForHiddenCount(1));
  std::size_t first_visible = EnsureVisibleStripIndex(
      geometry.widths, 0.0f, gap, max_tab_x,
      static_cast<std::size_t>(std::max(0, group.tab_scroll_index)), group.active_tab_index);

  const auto active_fits_from = [&](std::size_t candidate_first) {
    float candidate_right_reserve = OverflowStripReserveForHiddenCount(1);
    std::vector<StripSlotLayout>& visible = strip_slot_scratch_;
    for (int pass = 0; pass < 3; ++pass) {
      const float candidate_max_x = std::max(120.0f, strip_width - candidate_right_reserve);
      ComputeVisibleStripLayoutsInto(visible, geometry.widths, 0.0f, gap, candidate_max_x, candidate_first);
      if (visible.empty()) {
        return false;
      }
      const std::size_t last_visible = visible.back().index;
      const float next_right_reserve =
          OverflowStripReserveForHiddenCount(candidate_first + (group.open_tabs.size() - (last_visible + 1)));
      if (next_right_reserve == candidate_right_reserve) {
        break;
      }
      candidate_right_reserve = next_right_reserve;
    }
    return group.active_tab_index >= visible.front().index &&
           group.active_tab_index <= visible.back().index;
  };
  while (first_visible > 0 && active_fits_from(first_visible - 1)) {
    --first_visible;
  }

  group.tab_scroll_index = static_cast<int>(first_visible);
}

std::span<const std::string> TabStripService::EditorTabDisplayTitles(std::size_t group_index) const {
  if (group_index >= editor_tab_geometry_cache_.size() || !editor_tab_geometry_cache_[group_index].valid) {
    return {};
  }
  return editor_tab_geometry_cache_[group_index].display_titles;
}

const std::vector<VisibleStripTab>& TabStripService::EmptyVisibleTabs() {
  static const std::vector<VisibleStripTab> kEmpty;
  return kEmpty;
}

const std::vector<VisibleStripTab>& TabStripService::ComputeVisibleEditorTabs(
    const EditorGroup& group,
    std::size_t group_index,
    const SDL_FRect& tab_strip,
    const MeasureWidthFn& measure_width,
    const TitleProvider& display_title,
    const TitleProvider& tooltip_label,
    std::uint64_t dirty_fingerprint) const {
  TabStripGeometryCache& geometry = editor_tab_geometry_cache_[group_index];
  VisibleEditorTabsCache& visible_cache = visible_editor_tabs_cache_[group_index];
  if (group.open_tabs.empty()) {
    geometry.valid = false;
    visible_cache.valid = false;
    return EmptyVisibleTabs();
  }
  if (tab_strip.h <= 0.0f || tab_strip.w <= 0.0f) {
    return EmptyVisibleTabs();
  }

  RefreshEditorGeometryCache(group, group_index, tab_strip.w, measure_width, display_title,
                             tooltip_label, dirty_fingerprint);

  const auto strip_matches = [&] {
    return visible_cache.strip.x == tab_strip.x && visible_cache.strip.y == tab_strip.y &&
           visible_cache.strip.w == tab_strip.w && visible_cache.strip.h == tab_strip.h;
  };
  if (visible_cache.valid && visible_cache.geometry_version == geometry.version &&
      visible_cache.active_tab_index == group.active_tab_index &&
      visible_cache.tab_scroll_index == group.tab_scroll_index && strip_matches()) {
    return WithLeadingGlyphs(visible_cache.tabs, group);
  }

  const float tab_y = tab_strip.y + 2.0f;
  const float tab_height = std::max(0.0f, tab_strip.h - 2.0f);
  const float gap = kWorkspaceDividerThickness;
  std::vector<VisibleStripTab>& tabs = visible_cache.tabs;
  LayOutBeforeOverflowButton(
      tabs, group.open_tabs.size(), tab_strip.x + tab_strip.w, gap,
      [&](float right_overflow_reserve) {
        const float max_tab_x = std::max(tab_strip.x + 120.0f, tab_strip.x + tab_strip.w - right_overflow_reserve);
        BuildVisibleStripTabsInto(
            tabs, geometry.widths, tab_strip.x, gap, max_tab_x,
            static_cast<std::size_t>(std::clamp(group.tab_scroll_index, 0,
                                                std::max(0, static_cast<int>(group.open_tabs.size()) - 1))),
            tab_y, tab_height, {}, group.active_tab_index, geometry.display_titles, geometry.tooltip_labels);
      },
      [&](const std::vector<VisibleStripTab>& laid_out) {
        return ComputeEditorTabOverflowControls(tab_strip, laid_out, group);
      });

  WithLeadingGlyphs(tabs, group);
  visible_cache.geometry_version = geometry.version;
  visible_cache.strip = tab_strip;
  visible_cache.active_tab_index = group.active_tab_index;
  visible_cache.tab_scroll_index = group.tab_scroll_index;
  visible_cache.valid = true;
  return visible_cache.tabs;
}

void TabStripService::InvalidateTabStripGeometry() {
  for (TabStripGeometryCache& geometry : editor_tab_geometry_cache_) {
    geometry.valid = false;
  }
  for (VisibleEditorTabsCache& visible_cache : visible_editor_tabs_cache_) {
    visible_cache.valid = false;
  }
  ++geometry_epoch_;
}

TabStripOverflowControls TabStripService::BuildOverflowControls(
    const SDL_FRect& strip,
    const std::vector<VisibleStripTab>& visible_tabs,
    std::size_t total_count) const {
  TabStripOverflowControls controls;
  if (total_count == 0 || visible_tabs.empty()) {
    return controls;
  }
  const std::size_t first_visible = visible_tabs.front().index;
  const std::size_t last_visible = visible_tabs.back().index;
  controls.hidden_left = first_visible;
  controls.hidden_right = last_visible + 1 < total_count ? total_count - (last_visible + 1) : 0;

  if (controls.hidden() == 0) {
    return controls;
  }
  const float button_w = OverflowButtonWidthForHiddenCount(controls.hidden());
  const float button_h = std::min(std::max(0.0f, strip.h), std::max(16.0f, strip.h - 8.0f));
  const float button_y = strip.y + std::floor((strip.h - button_h) * 0.5f);
  controls.button = MakeRect(strip.x + strip.w - button_w - 8.0f, button_y, button_w, button_h);
  return controls;
}

TabStripOverflowControls TabStripService::ComputeProjectTabOverflowControls(
    const SDL_FRect& project_tab_strip,
    const std::vector<VisibleStripTab>& visible_tabs,
    const ProjectCatalogState& catalog) const {
  return BuildOverflowControls(project_tab_strip, visible_tabs, catalog.entries.size());
}

TabStripOverflowControls TabStripService::ComputeEditorTabOverflowControls(
    const SDL_FRect& tab_strip,
    const std::vector<VisibleStripTab>& visible_tabs,
    const EditorGroup& group) const {
  return BuildOverflowControls(tab_strip, visible_tabs, group.open_tabs.size());
}

bool TabStripService::ScrollTabIndex(int& scroll_index, int direction, std::size_t total) const {
  if (total == 0) {
    return false;
  }
  const int max_index = static_cast<int>(total) - 1;
  const int next = std::clamp(scroll_index + (direction > 0 ? 1 : -1), 0, std::max(0, max_index));
  if (next == scroll_index) {
    return false;
  }
  scroll_index = next;
  return true;
}

bool TabStripService::ScrollProjectTabStrip(ProjectCatalogState& catalog, int direction) const {
  return ScrollTabIndex(catalog.tab_scroll_index, direction, catalog.entries.size());
}

bool TabStripService::ScrollEditorTabStrip(EditorGroup& group, std::size_t group_index,
                                           int direction) {
  if (ScrollTabIndex(group.tab_scroll_index, direction, group.open_tabs.size())) {
    editor_tab_geometry_cache_[group_index].valid = false;
    visible_editor_tabs_cache_[group_index].valid = false;
    return true;
  }
  return false;
}

namespace {

bool TerminalsAreMixed(const ProjectWorkspaceState& state) {
  bool host = false;
  bool local = false;
  for (const auto& terminal_tab : state.terminal_tabs) {
    const TerminalPaneState* pane = terminal_tab != nullptr ? terminal_tab->active() : nullptr;
    if (pane != nullptr) {
      (pane->session.is_host_terminal() ? host : local) = true;
    }
  }
  return host && local;
}

constexpr std::string_view kDetachedSuffix = " \xc2\xb7 detached";

void AppendTerminalLabelPrefix(std::string& label, const ProjectWorkspaceState& state, const TerminalPaneState& pane,
                               bool mixed) {
  if (!pane.label_prefix.empty() || !mixed) {
    label.append(pane.label_prefix);
    return;
  }
  if (!pane.session.is_host_terminal()) {
    label.append("local").append(kFactSeparator);
    return;
  }
  std::string_view host = state.launcher().description();
  if (host.rfind("ssh ", 0) == 0) {
    host.remove_prefix(4);
  }
  label.append(host).append(kFactSeparator);
}

void AssignTerminalTabLabel(std::string& label, const ProjectWorkspaceState& state, const TerminalTabState& tab,
                            const TerminalPaneState& pane, bool mixed) {
  label.clear();
  AppendTerminalLabelPrefix(label, state, pane, mixed);
  tab.VisitTitle([&label](std::string_view title) { label.append(title.empty() ? std::string_view("Terminal") : title); });
  if (pane.session.host_status().detached) {
    label.append(kDetachedSuffix);
  }
}

std::string TerminalTabLabel(const ProjectWorkspaceState& state, const TerminalTabState& tab,
                             const TerminalPaneState& pane, bool mixed) {
  std::string label;
  AssignTerminalTabLabel(label, state, tab, pane, mixed);
  return label;
}

bool TerminalTabMarksAttention(const TerminalTabState& tab) {
  return tab.has_unseen_output || TerminalTabWantsAttention(tab);
}

std::size_t OutputGroupStart(const std::vector<BottomPanelTabModel>& tabs) {
  const auto first = std::find_if(tabs.begin(), tabs.end(),
                                  [](const BottomPanelTabModel& tab) { return tab.kind == BottomPanelTabKind::Output; });
  return first == tabs.begin() || first == tabs.end() ? std::numeric_limits<std::size_t>::max()
                                                      : static_cast<std::size_t>(first - tabs.begin());
}

float TerminalTabWidth(const std::function<float(std::string_view)>& measure_width, std::string_view label,
                       bool attention, int failed_exit_code) {
  ExitCodeTextBuffer buffer;
  const std::string_view code = failed_exit_code > 0 ? ExitCodeText(failed_exit_code, buffer) : std::string_view{};
  return std::clamp(measure_width(label) + kPanelTabTextInset + kPanelTabCloseReserve, 84.0f, 220.0f) +
         StripTabMarksWidth(attention, code.empty() ? 0.0f : measure_width(code));
}

}

std::string TerminalPaneLabelPrefix(const ProjectWorkspaceState& state, const TerminalPaneState& pane) {
  std::string prefix;
  AppendTerminalLabelPrefix(prefix, state, pane, TerminalsAreMixed(state));
  return prefix;
}

std::string TerminalTitleLabel(const ProjectWorkspaceState& state, const TerminalTabState& tab,
                               const TerminalPaneState& pane) {
  return TerminalTabLabel(state, tab, pane, TerminalsAreMixed(state));
}

std::uint64_t FoldTerminalTitleLabel(std::uint64_t hash, const ProjectWorkspaceState& state,
                                     const TerminalTabState& tab, const TerminalPaneState& pane) {
  hash = tab.FoldTitle(hash);
  hash = util::Fnv1aBytes(hash, pane.label_prefix);
  hash = util::Fnv1aValue(hash, (TerminalsAreMixed(state) ? 1u : 0u) | (pane.session.is_host_terminal() ? 2u : 0u) |
                                    (pane.session.host_status().detached ? 4u : 0u));
  return util::Fnv1aBytes(hash, state.launcher().description());
}

std::uint64_t TabStripService::ComputeBottomPanelTabsFingerprint(
    const ProjectWorkspaceState& state,
    std::span<const WorkspaceOutputChannels::ChannelInfo> channels) const {
  std::uint64_t hash = kFnvOffset;
  hash = HashMix(hash, state.terminal_tabs.size());
  hash = HashMix(hash, state.launcher().description());
  for (const auto& terminal_tab : state.terminal_tabs) {
    if (terminal_tab == nullptr) {
      hash = HashMix(hash, std::uint64_t{0});
      continue;
    }
    hash = HashMix(hash, std::uint64_t{1});
    const TerminalPaneState* pane = terminal_tab->active();
    hash = terminal_tab->VisitTitle([hash](std::string_view title) { return HashMix(hash, title); });
    hash = HashMix(hash, pane != nullptr ? static_cast<std::uint64_t>(pane->session.failed_exit_code())
                                         : std::uint64_t{0});
    hash = HashMix(hash, pane != nullptr ? std::string_view{pane->label_prefix} : std::string_view{});
    hash = HashMix(hash, pane != nullptr && pane->session.is_host_terminal() ? std::uint64_t{1}
                                                                            : std::uint64_t{0});
    hash = HashMix(hash, TerminalTabMarksAttention(*terminal_tab) ? std::uint64_t{1} : std::uint64_t{0});
    hash = HashMix(hash, pane != nullptr && pane->session.host_status().detached ? std::uint64_t{1} : std::uint64_t{0});
  }
  hash = HashMix(hash, static_cast<std::uint64_t>(state.panel.content));
  hash = HashMix(hash, std::string_view{state.panel.output.channel_id});
  hash = HashMix(hash, state.panel.output.open_channel_ids.size());
  for (const std::string& id : state.panel.output.open_channel_ids) {
    hash = HashMix(hash, std::string_view{id});
  }
  hash = HashMix(hash, channels.size());
  for (const auto& channel : channels) {
    hash = HashMix(hash, std::string_view{channel.id});
    hash = HashMix(hash, std::string_view{channel.label});
  }
  if (const auto* pres = state.plugin_presentation_if_present()) {
    for (const editor::SurfaceRef& ref : pres->surfaces.PreviewSurfaces()) {
      if (ref.content == nullptr || ref.content->preview != editor::SurfacePreviewSlot::Bottom) {
        continue;
      }
      hash = HashMix(hash, std::string_view{ref.owner});
      hash = HashMix(hash, std::string_view{ref.surface_id});
      hash = HashMix(hash, std::string_view{ref.content->title});
    }
  }
  return hash;
}

const std::vector<BottomPanelTabModel>& TabStripService::BuildBottomPanelTabs(
    const ProjectWorkspaceState& state,
    std::span<const WorkspaceOutputChannels::ChannelInfo> channels) const {
  const std::uint64_t fingerprint = ComputeBottomPanelTabsFingerprint(state, channels);
  if (bottom_panel_tabs_cache_.valid && bottom_panel_tabs_cache_.fingerprint == fingerprint) {
    return bottom_panel_tabs_cache_.tabs;
  }

  std::vector<BottomPanelTabModel>& tabs = bottom_panel_tabs_cache_.tabs;
  std::size_t count = 0;
  const auto next_tab = [&tabs, &count](BottomPanelTabKind kind) -> BottomPanelTabModel& {
    if (count == tabs.size()) {
      tabs.emplace_back();
    }
    BottomPanelTabModel& tab = tabs[count++];
    tab.kind = kind;
    tab.terminal_index = 0;
    tab.output_channel_id.clear();
    tab.surface_owner.clear();
    tab.surface_id.clear();
    tab.attention = false;
    tab.failed_exit_code = 0;
    tab.detached = false;
    return tab;
  };
  const bool mixed = TerminalsAreMixed(state);

  for (std::size_t i = 0; i < state.terminal_tabs.size(); ++i) {
    const TerminalTabState* terminal_tab = state.terminal_tabs[i].get();
    const TerminalPaneState* pane = terminal_tab != nullptr ? terminal_tab->active() : nullptr;
    if (pane == nullptr) {
      continue;
    }

    BottomPanelTabModel& tab = next_tab(BottomPanelTabKind::Terminal);
    tab.terminal_index = i;
    AssignTerminalTabLabel(tab.label, state, *terminal_tab, *pane, mixed);
    tab.tooltip_label.assign(tab.label);
    tab.attention = TerminalTabMarksAttention(*terminal_tab);
    tab.failed_exit_code = pane->session.failed_exit_code();
    tab.detached = pane->session.host_status().detached;
  }

  const auto add_output_tab = [&](const std::string& channel_id) {
    if (channel_id.empty()) {
      return;
    }
    BottomPanelTabModel& tab = next_tab(BottomPanelTabKind::Output);
    tab.output_channel_id.assign(channel_id);
    const auto channel = std::ranges::find(channels, channel_id, &WorkspaceOutputChannels::ChannelInfo::id);
    tab.label.assign(channel == channels.end() || channel->label.empty() ? channel_id : channel->label);
    tab.tooltip_label.assign(tab.label);
  };
  const std::vector<std::string>& open_channel_ids = state.panel.output.open_channel_ids;
  for (const std::string& channel_id : open_channel_ids) {
    add_output_tab(channel_id);
  }
  if (state.panel.content == PanelContentKind::Output &&
      std::ranges::find(open_channel_ids, state.panel.output.channel_id) == open_channel_ids.end()) {
    add_output_tab(state.panel.output.channel_id);
  }

  if (const auto* pres = state.plugin_presentation_if_present()) {
    for (const editor::SurfaceRef& ref : pres->surfaces.PreviewSurfaces()) {
      if (ref.content == nullptr || ref.content->preview != editor::SurfacePreviewSlot::Bottom) {
        continue;
      }
      BottomPanelTabModel& tab = next_tab(BottomPanelTabKind::PluginSurface);
      tab.surface_owner.assign(ref.owner);
      tab.surface_id.assign(ref.surface_id);
      tab.label.assign(ref.content->title.empty() ? ref.surface_id : ref.content->title);
      tab.tooltip_label.assign(tab.label);
    }
  }
  tabs.resize(count);

  bottom_panel_tabs_cache_.fingerprint = fingerprint;
  bottom_panel_tabs_cache_.valid = true;
  visible_bottom_panel_tabs_cache_.valid = false;
  return bottom_panel_tabs_cache_.tabs;
}

const std::vector<VisibleStripTab>& TabStripService::ComputeVisibleBottomPanelTabs(
    const ProjectWorkspaceState& state,
    const SDL_FRect& panel_header,
    LayoutMode layout_mode,
    const MeasureWidthFn& measure_width,
    std::span<const WorkspaceOutputChannels::ChannelInfo> channels) const {
  const std::vector<BottomPanelTabModel>& tabs = BuildBottomPanelTabs(state, channels);
  VisibleBottomPanelTabsCache& cache = visible_bottom_panel_tabs_cache_;
  if (tabs.empty()) {
    cache.valid = false;
    cache.tabs.clear();
    return cache.tabs;
  }

  const bool header_matches = cache.header.x == panel_header.x && cache.header.y == panel_header.y &&
                              cache.header.w == panel_header.w && cache.header.h == panel_header.h;
  if (cache.valid && cache.model_fingerprint == bottom_panel_tabs_cache_.fingerprint &&
      cache.geometry_epoch == geometry_epoch_ && header_matches &&
      cache.layout_mode == layout_mode &&
      cache.active_terminal_tab_index == state.active_terminal_tab_index &&
      cache.tab_scroll_index == state.panel.tab_scroll_index) {
    return cache.tabs;
  }

  std::vector<float>& widths = cache.widths;
  std::vector<std::string>& display_titles = cache.display_titles;
  std::vector<std::string>& tooltip_labels = cache.tooltip_labels;
  std::vector<std::size_t>& model_indices = cache.model_indices;
  widths.resize(tabs.size());
  display_titles.resize(tabs.size());
  tooltip_labels.resize(tabs.size());
  model_indices.resize(tabs.size());
  std::size_t active_model_index = std::numeric_limits<std::size_t>::max();
  const std::size_t first_output = OutputGroupStart(tabs);
  for (std::size_t i = 0; i < tabs.size(); ++i) {
    model_indices[i] = i;
    display_titles[i].assign(tabs[i].label);
    tooltip_labels[i].assign(tabs[i].tooltip_label);
    const bool output = tabs[i].kind == BottomPanelTabKind::Output;
    widths[i] = TerminalTabWidth(measure_width, display_titles[i], tabs[i].attention, tabs[i].failed_exit_code) +
                (output ? kStripTabLeadingGlyphAdvance : 0.0f) + (i == first_output ? kStripGroupDividerCell : 0.0f);

    if (state.panel.content == PanelContentKind::Terminal &&
        tabs[i].kind == BottomPanelTabKind::Terminal &&
        tabs[i].terminal_index == state.active_terminal_tab_index) {
      active_model_index = i;
    } else if (state.panel.content == PanelContentKind::Output &&
               tabs[i].kind == BottomPanelTabKind::Output &&
               tabs[i].output_channel_id == state.panel.output.channel_id) {
      active_model_index = i;
    }
  }

  if (active_model_index == std::numeric_limits<std::size_t>::max()) {
    for (std::size_t i = 0; i < tabs.size(); ++i) {
      if (tabs[i].kind == BottomPanelTabKind::Terminal &&
          tabs[i].terminal_index == state.active_terminal_tab_index) {
        active_model_index = i;
        break;
      }
    }
  }

  const float tab_y = panel_header.y + 2.0f;
  const float tab_height = std::max(0.0f, panel_header.h - 2.0f);
  const float gap = kWorkspaceDividerThickness;
  const SDL_FRect new_tab_rect = BottomPanelTerminalNewTabRect(layout_mode, panel_header);
  const float strip_right = std::max(panel_header.x, new_tab_rect.x - 8.0f);
  const std::size_t scroll_index = static_cast<std::size_t>(
      std::clamp(state.panel.tab_scroll_index, 0, std::max(0, static_cast<int>(tabs.size()) - 1)));
  std::vector<VisibleStripTab>& visible = cache.tabs;
  LayOutBeforeOverflowButton(
      visible, tabs.size(), strip_right, gap,
      [&](float right_overflow_reserve) {
        const float max_tab_x = std::max(panel_header.x, strip_right - right_overflow_reserve);
        BuildVisibleStripTabsInto(visible, widths, panel_header.x, gap, max_tab_x, scroll_index, tab_y, tab_height,
                                  model_indices, active_model_index, display_titles, tooltip_labels);
      },
      [&](const std::vector<VisibleStripTab>& laid_out) {
        return ComputeBottomPanelTabOverflowControls(state, panel_header, layout_mode, laid_out, channels);
      });
  for (VisibleStripTab& tab : visible) {
    tab.attention = tab.index < tabs.size() && tabs[tab.index].attention;
    tab.failed_exit_code = tab.index < tabs.size() ? tabs[tab.index].failed_exit_code : 0;
    tab.dimmed = tab.index < tabs.size() && tabs[tab.index].detached;
    tab.panel_kind = tab.index < tabs.size() ? std::optional(tabs[tab.index].kind) : std::nullopt;
    tab.leading_glyph = tab.panel_kind == BottomPanelTabKind::Output ? StripTabGlyph::List : StripTabGlyph::None;
    tab.group_divider = {};
    if (tab.index == first_output && tab.rect.w > kStripGroupDividerCell) {
      tab.group_divider = SDL_FRect{tab.rect.x, tab.rect.y, kStripGroupDividerCell, tab.rect.h};
      tab.rect.x += kStripGroupDividerCell;
      tab.rect.w -= kStripGroupDividerCell;
    }
  }
  cache.model_fingerprint = bottom_panel_tabs_cache_.fingerprint;
  cache.geometry_epoch = geometry_epoch_;
  cache.header = panel_header;
  cache.layout_mode = layout_mode;
  cache.active_terminal_tab_index = state.active_terminal_tab_index;
  cache.tab_scroll_index = state.panel.tab_scroll_index;
  cache.valid = true;
  return cache.tabs;
}

std::vector<VisibleStripTab> TabStripService::ComputeVisibleTerminalTabs(
    const ProjectWorkspaceState& state,
    const SDL_FRect& panel_header,
    LayoutMode layout_mode,
    const MeasureWidthFn& measure_width) const {
  if (state.terminal_tabs.empty()) {
    return {};
  }

  std::vector<std::size_t> terminal_indices;
  std::vector<float> widths;
  std::vector<std::string> display_titles;
  std::vector<std::string> tooltip_labels;
  terminal_indices.reserve(state.terminal_tabs.size());
  widths.reserve(state.terminal_tabs.size());
  display_titles.reserve(state.terminal_tabs.size());
  tooltip_labels.reserve(state.terminal_tabs.size());
  const bool mixed = TerminalsAreMixed(state);
  for (std::size_t i = 0; i < state.terminal_tabs.size(); ++i) {
    const TerminalTabState* terminal_tab = state.terminal_tabs[i].get();
    const TerminalPaneState* pane = terminal_tab != nullptr ? terminal_tab->active() : nullptr;
    if (pane == nullptr) {
      continue;
    }

    std::string label = TerminalTabLabel(state, *terminal_tab, *pane, mixed);
    terminal_indices.push_back(i);
    display_titles.push_back(label);
    tooltip_labels.push_back(std::move(label));
    widths.push_back(TerminalTabWidth(measure_width, display_titles.back(), TerminalTabMarksAttention(*terminal_tab),
                                      pane->session.failed_exit_code()));
  }

  const float tab_y = panel_header.y + 2.0f;
  const float tab_height = std::max(0.0f, panel_header.h - 2.0f);
  const float gap = kWorkspaceDividerThickness;
  const float start_x = panel_header.x;
  const SDL_FRect new_tab_rect = BottomPanelTerminalNewTabRect(layout_mode, panel_header);
  const float max_tab_x = std::max(start_x, new_tab_rect.x - 8.0f);
  return BuildVisibleStripTabs(widths, start_x, gap, max_tab_x, 0, tab_y, tab_height,
                               terminal_indices, state.active_terminal_tab_index, display_titles,
                               tooltip_labels);
}

bool TabStripService::BottomPanelTabIsTerminal(
    const ProjectWorkspaceState& state,
    std::size_t model_index,
    std::span<const WorkspaceOutputChannels::ChannelInfo> channels) const {
  const std::vector<BottomPanelTabModel>& tabs = BuildBottomPanelTabs(state, channels);
  return model_index < tabs.size() && tabs[model_index].kind == BottomPanelTabKind::Terminal;
}

TabStripOverflowControls TabStripService::ComputeBottomPanelTabOverflowControls(
    const ProjectWorkspaceState& state,
    const SDL_FRect& panel_header,
    LayoutMode layout_mode,
    const std::vector<VisibleStripTab>& visible_tabs,
    std::span<const WorkspaceOutputChannels::ChannelInfo> channels) const {
  const std::size_t total = BuildBottomPanelTabs(state, channels).size();
  const SDL_FRect new_tab_rect = BottomPanelTerminalNewTabRect(layout_mode, panel_header);
  const SDL_FRect band = MakeRect(panel_header.x, panel_header.y,
                                  std::max(0.0f, new_tab_rect.x - panel_header.x), panel_header.h);
  return BuildOverflowControls(band, visible_tabs, total);
}

bool TabStripService::ScrollBottomPanelTabStrip(
    ProjectWorkspaceState& state,
    int direction,
    std::span<const WorkspaceOutputChannels::ChannelInfo> channels) const {
  const std::size_t total = BuildBottomPanelTabs(state, channels).size();
  return ScrollTabIndex(state.panel.tab_scroll_index, direction, total);
}

namespace {

float BottomPanelHeaderButtonSize(LayoutMode mode, const SDL_FRect& panel_header) {
  const float compact_max = mode == LayoutMode::Compact ? 14.0f : kBottomPanelHeaderButtonSize;
  return std::min(compact_max, std::max(14.0f, panel_header.h - 8.0f));
}

}

SDL_FRect TabStripService::BottomPanelMaximizeButtonRect(LayoutMode mode,
                                                         const SDL_FRect& panel_header) const {
  const float button_size = BottomPanelHeaderButtonSize(mode, panel_header);
  return MakeRect(panel_header.x + panel_header.w - button_size - 8.0f,
                  panel_header.y + (panel_header.h - button_size) * 0.5f, button_size,
                  button_size);
}

SDL_FRect TabStripService::BottomPanelTerminalNewTabRect(LayoutMode mode,
                                                         const SDL_FRect& panel_header) const {
  const float button_size = BottomPanelHeaderButtonSize(mode, panel_header);
  const SDL_FRect maximize = BottomPanelMaximizeButtonRect(mode, panel_header);
  return MakeRect(maximize.x - button_size - 6.0f,
                  panel_header.y + (panel_header.h - button_size) * 0.5f, button_size,
                  button_size);
}

}

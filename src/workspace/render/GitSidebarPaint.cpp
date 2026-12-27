#include "workspace/render/WorkspaceShellRenderPrimitives.h"
#include "workspace/TextFieldMetrics.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string_view>

#include "render/DevicePixelSnap.h"
#include "render/PaintElement.h"
#include "workspace/SidebarMetrics.h"
#include "workspace/git/CommitWorkflowLayout.h"
#include "workspace/git/GitSidebarHeaderLayout.h"
#include "workspace/render/EmptyStateRowPaint.h"
#include "workspace/render/GitSidebarPaint.h"
#include "workspace/render/SingleLineViewMetrics.h"

namespace microide::workspace {

using namespace detail;

namespace {

constexpr float kInset = kCommitWorkflowFieldInset;

SDL_Color InkColor(const render::Theme& theme, GitPanelInk ink) {
  switch (ink) {
    case GitPanelInk::Secondary:
      return theme.text_secondary;
    case GitPanelInk::Primary:
      return theme.text_primary;
    case GitPanelInk::Error:
      return theme.diff_deleted;
    case GitPanelInk::Muted:
      break;
  }
  return theme.text_muted;
}

constexpr std::string_view kMessagePlaceholder = "Message";

void LayOutMessageField(PreparedFrameState::GitPanelPaint& head, const GitPanelInputs& inputs, const SDL_FRect& frame) {
  const render::TextRenderer& tr = *inputs.text_renderer;
  const float line_height = tr.LineHeight();
  const bool focused = inputs.workflow != nullptr && inputs.panel_focused &&
                       inputs.workflow->focus_field == CommitWorkflowFocusField::Subject;
  GitPanelFieldPaint& field = head.subject;
  field.frame = frame;
  field.focused = focused;
  field.text_x = field.frame.x + kTextFieldTextInset;
  field.text_width = TextFieldTextWidth(field.frame.w);
  const float text_y = field.frame.y + std::floor((field.frame.h - line_height) * 0.5f);
  if (inputs.subject == nullptr || (inputs.subject->text().empty() && !focused)) {
    field.placeholder = kMessagePlaceholder;
    field.placeholder_y = text_y;
    return;
  }
  SingleLineViewMetrics metrics = ComputeSingleLineViewMetrics(tr, *inputs.subject, "", field.text_width);
  head.subject_text.swap(metrics.displayed_text);
  const std::string_view shown = head.subject_text;
  SDL_FRect selection{};
  if (focused && metrics.selection_bytes.has_value()) {
    const auto [start, end] = *metrics.selection_bytes;
    if (end <= shown.size() && start < end) {
      selection = MakeRect(field.text_x + tr.MeasureWidth(shown.substr(0, start)), field.frame.y + 2.0f,
                           tr.MeasureWidth(shown.substr(start, end - start)), field.frame.h - 4.0f);
    }
  }
  field.lines.push_back(GitPanelFieldLine{.y = text_y, .text = shown, .selection = selection});
  if (focused) {
    head.caret = MakeRect(field.text_x + metrics.cursor_x, field.frame.y + 2.0f, 1.0f, field.frame.h - 4.0f);
  }
}

void LayOutBodyRows(PreparedFrameState::GitPanelPaint& head, const render::TextRenderer& tr,
                    const editor::TextViewport& body, int body_rows, float top_y, bool focused) {
  GitPanelFieldPaint& field = head.body;
  const float line_height = tr.LineHeight();
  const std::optional<editor::SelectionRange> selection = body.selection_range();
  const std::size_t caret_row = body.cursor_visual_row();
  for (int shown = 0; shown < body_rows; ++shown) {
    const std::size_t visual_row = body.scroll_line() + static_cast<std::size_t>(shown);
    if (visual_row >= body.visual_line_count()) {
      return;
    }
    const auto placed = body.WrappedVisualRowLayout(visual_row);
    const std::size_t first = body.TextColumnAtVisualColumn(placed.line_index, placed.visual_start);
    const std::size_t last = body.TextColumnAtVisualColumn(placed.line_index, placed.visual_end);
    const std::string_view text = body.lines().LineView(placed.line_index).substr(first, last - first);
    const float indent = static_cast<float>(placed.indent) * tr.CharWidth();
    const float row_y = top_y + static_cast<float>(shown) * line_height;
    const auto x_of = [&](std::size_t column) {
      return field.text_x + indent + tr.MeasureWidth(text.substr(0, std::clamp(column, first, last) - first));
    };
    SDL_FRect selected{};
    if (selection.has_value() && placed.line_index >= selection->start.line &&
        placed.line_index <= selection->end.line) {
      const float left = x_of(placed.line_index == selection->start.line ? selection->start.column : first);
      const float right = std::min(x_of(placed.line_index == selection->end.line ? selection->end.column : last),
                                   field.text_x + field.text_width);
      if (right > left) {
        selected = MakeRect(left, row_y - 1.0f, right - left, line_height);
      }
    }
    field.lines.push_back(GitPanelFieldLine{.y = row_y, .indent = indent, .text = text, .selection = selected});
    if (focused && visual_row == caret_row) {
      head.caret = MakeRect(std::min(x_of(body.cursor_column()), field.frame.x + field.frame.w - 2.0f), row_y - 1.0f,
                            1.0f, line_height);
    }
  }
}

void LayOutCommitDraft(PreparedFrameState::GitPanelPaint& head, const GitPanelInputs& inputs, float top) {
  const CommitWorkflowState& workflow = *inputs.workflow;
  const render::TextRenderer& tr = *inputs.text_renderer;
  const float field_x = inputs.sidebar.x + kInset;
  const float field_w = inputs.sidebar.w - kInset * 2.0f;
  const float line_height = tr.LineHeight();
  const float bottom = inputs.sidebar.y + inputs.sidebar.h;
  const bool body_focused = inputs.panel_focused && workflow.focus_field == CommitWorkflowFocusField::Body;
  const int body_rows =
      FitCommitWorkflowBodyRows(top, bottom, line_height, workflow.checks.size(), !workflow.status_message.empty());
  const CommitWorkflowLayout panel = ComputeCommitWorkflowLayout(
      top, field_x, field_w, line_height, body_rows, workflow.checks.size(), !workflow.status_message.empty());
  head.body_visible_rows = body_rows;
  const auto fits = [bottom](const SDL_FRect& rect) { return rect.y + rect.h <= bottom; };
  const auto line = [&](float x, float y, float width, std::string_view text, GitPanelInk ink) {
    const SDL_FRect rect = MakeRect(x, y, std::max(0.0f, width), line_height);
    if (fits(rect)) {
      head.lines.push_back(GitPanelTextPaint{.rect = rect, .text = text, .ink = ink});
      return true;
    }
    return false;
  };

  line(field_x, panel.staged_summary_y, field_w, workflow.staged_summary_line, GitPanelInk::Primary);

  if (fits(panel.body_field)) {
    line(field_x, panel.body_label_y, field_w, "Body:", GitPanelInk::Muted);
    GitPanelFieldPaint& field = head.body;
    field.frame = panel.body_field;
    field.focused = body_focused;
    field.text_x = field.frame.x + kTextFieldTextInset;
    field.text_width = TextFieldTextWidth(field.frame.w);
    const float top_y = field.frame.y + 3.0f;
    const editor::TextViewport& body = workflow.body;
    const editor::TextBuffer& body_lines = body.lines();
    if (body_lines.size() == 1 && body_lines.LineView(0).empty() && !body_focused) {
      field.placeholder = "<optional>";
      field.placeholder_y = top_y;
    } else {
      LayOutBodyRows(head, tr, body, body_rows, top_y, body_focused);
    }
  }

  float check_y = panel.checks_y;
  for (const project::CommitPreCheck& check : workflow.checks) {
    const GitPanelInk ink = check.severity == project::CommitPreCheckSeverity::Blocking ? GitPanelInk::Primary
                                                                                         : GitPanelInk::Muted;
    if (!line(field_x, check_y, field_w, check.message, ink)) {
      break;
    }
    check_y += kCommitWorkflowCheckLineHeight;
  }
  if (!workflow.status_message.empty()) {
    line(field_x, panel.status_y, field_w, workflow.status_message, GitPanelInk::Muted);
  }
}

void PaintField(SDL_Renderer* renderer, const GitPanelFieldPaint& field, const render::Theme& theme,
                const render::TextRenderer& tr, const char* name) {
  if (field.frame.w <= 0.0f || field.frame.h <= 0.0f) {
    return;
  }
  const render::PaintElement element(renderer, field.frame, name);
  DrawTextFieldFrame(renderer, theme, field.frame, field.focused);
  if (!field.placeholder.empty()) {
    DrawTextOn(tr, renderer, field.text_x, field.placeholder_y, theme.text_muted, theme.surface_background,
               tr.TruncateToWidthEphemeralView(field.placeholder, field.text_width));
  }
  for (const GitPanelFieldLine& line : field.lines) {
    if (line.selection.w > 0.0f) {
      FillRect(renderer, line.selection, theme.selection_fill);
    }
    DrawTextOn(tr, renderer, field.text_x + line.indent, line.y, theme.text_primary, theme.surface_background,
               tr.TruncateToWidthEphemeralView(line.text, field.text_width - line.indent));
  }
}

void LayOutGitList(PreparedFrameState::GitPanelPaint& head, const GitPanelInputs& inputs) {
  const GitSidebarPresentation& presentation = *head.presentation;
  const std::vector<GitSidebarLine>& lines = presentation.lines;
  head.list = inputs.list;
  std::vector<const GitSidebarRowViewModel*>& row_by_entry = head.row_by_entry;
  row_by_entry.clear();
  for (const GitSidebarSectionViewModel& section : presentation.view_model.sections) {
    for (const GitSidebarRowViewModel& row : section.rows) {
      if (row.entry_index < 0) {
        continue;
      }
      const auto index = static_cast<std::size_t>(row.entry_index);
      if (index >= row_by_entry.size()) {
        row_by_entry.resize(index + 1, nullptr);
      }
      row_by_entry[index] = &row;
    }
  }
  const ScrollableListLayout& list = head.list;
  for (int visible = 0; visible < list.visible_rows; ++visible) {
    const int index = list.scroll_row + visible;
    if (index < 0 || static_cast<std::size_t>(index) >= lines.size()) {
      break;
    }
    const GitSidebarLine& line = lines[static_cast<std::size_t>(index)];
    GitPanelRowPaint row{.rect = ScrollableListRowRect(list, visible),
                         .kind = line.kind,
                         .label = line.label,
                         .indent = static_cast<float>(line.depth) * kWorkspaceSidebarTreeIndentWidth,
                         .expanded = line.expanded};
    switch (line.kind) {
      case GitSidebarLine::Kind::Header:
        row.count = line.count;
        row.detail = line.detail;
        if (line.section == GitSidebarEntry::Section::Outgoing && inputs.outgoing_base_button.has_value()) {
          row.base_button = *inputs.outgoing_base_button;
          row.base_button_hovered = inputs.pointer_over(row.base_button);
          row.base_menu_open = inputs.outgoing_base_menu_open;
        }
        if (inputs.section_actions.has_value() && inputs.section_actions->section == line.section &&
            inputs.section_actions->row.y == row.rect.y) {
          const git_sidebar_header::SectionActions& actions = inputs.section_actions->actions;
          row.stage_all = actions.stage_all;
          row.discard_all = actions.discard_all;
          row.stage_all_enabled = inputs.stage_all_enabled;
          row.discard_all_enabled = inputs.discard_all_enabled;
          row.stage_all_hovered = inputs.stage_all_enabled && inputs.pointer_over(actions.stage_all);
          row.discard_all_hovered = inputs.discard_all_enabled && inputs.pointer_over(actions.discard_all);
        }
        break;
      case GitSidebarLine::Kind::Directory:
        row.hovered = inputs.pointer_over(row.rect);
        break;
      case GitSidebarLine::Kind::Entry: {
        const GitSidebarRowViewModel* row_vm =
            line.entry_index >= 0 && static_cast<std::size_t>(line.entry_index) < row_by_entry.size()
                ? row_by_entry[static_cast<std::size_t>(line.entry_index)]
                : nullptr;
        if (row_vm == nullptr) {
          row.kind = GitSidebarLine::Kind::Empty;
          row.label = {};
          break;
        }
        row.label = line.display_label;
        row.detail = IsHostSection(line.section) ? std::string_view(row_vm->secondary_label) : std::string_view{};
        row.status = row_vm->status;
        row.reviewed = inputs.entry_reviewed && inputs.entry_reviewed(line.entry_index);
        row.selected = static_cast<std::size_t>(line.entry_index) == inputs.selected_entry;
        row.hovered = inputs.pointer_over(row.rect);
        break;
      }
      case GitSidebarLine::Kind::Empty: {
        const render::TextRenderer& tr = *inputs.text_renderer;
        row.label_width = tr.MeasureWidth(row.label);
        if (line.offers_init) {
          constexpr util::StaticText kInitialize = "Initialize Repository";
          row.empty_action = EmptyStateAction{
              .action = ActionId::GitInit, .label = kInitialize, .label_width = tr.MeasureWidth(kInitialize)};
        }
        const SDL_FRect area{row.rect.x + kSidebarRowLabelInset, row.rect.y,
                             std::max(0.0f, row.rect.w - 2.0f * kSidebarRowLabelInset), row.rect.h};
        row.empty_layout =
            LayOutEmptyStateRow(area, EmptyStateRow{row.label, row.label_width, row.empty_action, tr.LineHeight()});
        row.empty_action_hovered = row.empty_layout.action.has_value() && inputs.pointer_over(*row.empty_layout.action);
        break;
      }
    }
    head.rows.push_back(row);
  }
  if (const auto geometry =
          MakeVerticalScrollbarGeometry(list.list_rect, static_cast<float>(lines.size()), list.visible_units,
                                        static_cast<float>(list.scroll_row), false);
      geometry.has_value()) {
    head.scrollbar =
        PanelScrollbarPaint{.track = geometry->track, .thumb = geometry->thumb, .active = inputs.scrollbar_active};
  }
}

constexpr float kGitEntryBadgeSlot = 18.0f;

float GitRowLabelX(const GitPanelRowPaint& row) {
  return SidebarRowLabelAfterMark(row.rect.x + SidebarRowMarkOffset(row.indent));
}

float GitDirectoryLabelWidth(const GitPanelRowPaint& row) {
  return std::max(0.0f, row.rect.x + row.rect.w - GitRowLabelX(row) - kSidebarRowLabelInset);
}

float GitEntryNameX(const GitPanelRowPaint& row) {
  return GitRowLabelX(row) + (GitMarker(row.status) != ' ' ? kGitEntryBadgeSlot : 0.0f);
}

float GitEntryNameRightEdge(const GitPanelRowPaint& row) {
  return row.rect.x + row.rect.w - kSidebarRowLabelInset;
}

void PaintGitRow(SDL_Renderer* renderer, const GitPanelRowPaint& row, const render::Theme& theme,
                 const render::TextRenderer& tr) {
  const SDL_FRect& rect = row.rect;
  const float tree_x = rect.x + SidebarRowMarkOffset(row.indent);
  const float label_x = GitRowLabelX(row);
  const float right = rect.x + rect.w;
  switch (row.kind) {
    case GitSidebarLine::Kind::Header: {
      FillRect(renderer, rect, theme.surface_raised);
      render::FillHairline(renderer, MakeRect(rect.x, rect.y, rect.w, 1.0f), theme.border);
      float label_width = rect.w - kSidebarRowLabelInset;
      if (row.base_button.w > 0.0f) {
        const SDL_FRect& button = row.base_button;
        const bool lit = row.base_menu_open || row.base_button_hovered;
        FillRect(renderer, button, lit ? theme.row_highlight : theme.surface_background);
        OutlineRect(renderer, button,
                    row.base_menu_open        ? theme.accent
                    : row.base_button_hovered ? theme.text_secondary
                                              : theme.border);
        DrawChevron(renderer, std::floor(button.x + (button.w - ui::kChevronWidth) * 0.5f), std::floor(button.y + button.h * 0.5f),
                    true, lit ? theme.text_primary : theme.text_muted);
        label_width = std::max(0.0f, button.x - rect.x - kSidebarRowLabelInset);
      }
      if (row.stage_all.w > 0.0f) {
        const auto glyph = [&](const SDL_FRect& button, bool enabled, bool hovered, auto draw) {
          if (hovered) {
            FillRect(renderer, button, theme.row_highlight);
          }
          draw(renderer, button, !enabled ? theme.text_disabled : hovered ? theme.text_primary : theme.text_secondary);
        };
        glyph(row.stage_all, row.stage_all_enabled, row.stage_all_hovered, DrawPlusGlyph);
        glyph(row.discard_all, row.discard_all_enabled, row.discard_all_hovered, DrawDiscardGlyph);
        label_width = std::max(0.0f, row.stage_all.x - rect.x - kSidebarRowLabelInset);
      }
      DrawSectionHeaderText(tr, renderer, theme, MakeRect(rect.x + kSidebarRowLabelInset, rect.y, label_width, rect.h),
                            SectionHeaderText{.label = row.label, .count = row.count, .detail = row.detail},
                            theme.surface_raised);
      return;
    }
    case GitSidebarLine::Kind::Directory: {
      DrawSelectableRowBackground(renderer, theme, rect, theme.surface_background, row.hovered, false);
      if (label_x > right) {
        return;
      }
      DrawChevron(renderer, tree_x, rect.y + rect.h * 0.5f, row.expanded, theme.text_muted);
      const float label_width = GitDirectoryLabelWidth(row);
      DrawVCenteredTextOn(tr, renderer, MakeRect(label_x, rect.y, label_width, rect.h), 0.0f, theme.text_primary,
                          row.hovered ? theme.row_highlight : theme.surface_background,
                          tr.TruncateToWidthEphemeralView(row.label, label_width));
      return;
    }
    case GitSidebarLine::Kind::Entry: {
      const bool emphasized = row.selected || row.hovered;
      const SDL_Color background = emphasized ? theme.row_highlight : theme.surface_background;
      DrawSelectableRowBackground(renderer, theme, rect, theme.surface_background, emphasized, row.selected);
      const char marker = GitMarker(row.status);
      const SDL_Color marker_color = row.selected ? theme.text_primary : GitMarkerColor(theme, row.status);
      if (row.reviewed && label_x <= right) {
        DrawCheckGlyph(renderer, MakeRect(tree_x, rect.y, kWorkspaceSidebarTreeChevronSlotWidth, rect.h), marker_color);
      }
      if (marker != ' ' && label_x + kGitEntryBadgeSlot <= right) {
        DrawCenteredTextOn(tr, renderer, MakeRect(label_x, rect.y, kGitEntryBadgeSlot, rect.h), marker_color, background,
                           std::string_view(&marker, 1));
      }
      DrawPrimarySecondaryRowText(tr, renderer, rect, GitEntryNameX(row), GitEntryNameRightEdge(row),
                                  emphasized ? theme.text_primary : theme.text_secondary,
                                  emphasized ? theme.text_secondary : theme.text_muted, background, row.label,
                                  row.detail, kPrimaryShareBesideSecondary);
      return;
    }
    case GitSidebarLine::Kind::Empty:
      PaintEmptyStateRow(renderer, theme, tr, row.empty_layout,
                         EmptyStateRow{row.label, row.label_width, row.empty_action}, row.empty_action_hovered,
                         theme.surface_background);
      return;
  }
}

constexpr float kChipCountGap = ui::kGapM;
constexpr float kChipArrowWidth = ui::kGapM + ui::kGapXs;

std::string_view ChipCountText(int value, std::array<char, 12>& buffer) {
  const std::to_chars_result written = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  return std::string_view(buffer.data(), static_cast<std::size_t>(written.ptr - buffer.data()));
}

void PaintBranchChip(SDL_Renderer* renderer, const GitBranchChipPaint& chip, const render::Theme& theme,
                     const render::TextRenderer& tr) {
  if (chip.rect.w <= 0.0f || chip.rect.h <= 0.0f) {
    return;
  }
  const render::PaintElement element(renderer, chip.rect, "git-branch-chip");
  FillUnboxedAction(renderer, theme, chip.rect, TextActionState{.hovered = chip.hovered});
  const SDL_Color fill = chip.hovered ? theme.row_highlight : theme.surface_background;

  struct Count {
    int value = 0;
    bool up = false;
    std::array<char, 12> digits{};
    std::string_view text;
    float width = 0.0f;
  };
  std::array<Count, 2> counts{Count{.value = chip.behind, .up = false}, Count{.value = chip.ahead, .up = true}};
  const float room = std::max(0.0f, chip.rect.w - 2.0f * kSidebarRowLabelInset);
  float counts_width = 0.0f;
  for (Count& count : counts) {
    if (count.value <= 0) {
      continue;
    }
    count.text = ChipCountText(count.value, count.digits);
    count.width = tr.MeasureWidth(count.text);
    counts_width += kChipCountGap + count.width + kChipArrowWidth;
  }
  const bool counts_fit = counts_width <= room;
  if (!counts_fit) {
    counts_width = 0.0f;
  }
  const std::string_view label = tr.TruncateToWidthEphemeralView(chip.label, room - counts_width);
  const float label_width = tr.MeasureWidth(label);
  float x = chip.rect.x + kSidebarRowLabelInset;
  DrawVCenteredTextOn(tr, renderer, MakeRect(x, chip.rect.y, label_width, chip.rect.h), 0.0f, theme.accent, fill,
                      label);
  if (!counts_fit) {
    return;
  }
  x += label_width;
  for (const Count& count : counts) {
    if (count.text.empty()) {
      continue;
    }
    x += kChipCountGap;
    DrawVCenteredTextOn(tr, renderer, MakeRect(x, chip.rect.y, count.width, chip.rect.h), 0.0f,
                        theme.text_secondary, fill, count.text);
    x += count.width;
    DrawChevronGlyph(renderer, MakeRect(x, chip.rect.y, kChipArrowWidth, chip.rect.h),
                     count.up ? GlyphDirection::Up : GlyphDirection::Down, theme.text_secondary);
    x += kChipArrowWidth;
  }
}

void DropHeadBelow(PreparedFrameState::GitPanelPaint& head, float bottom) {
  const auto below = [bottom](const SDL_FRect& rect) { return rect.y >= bottom; };
  if (below(head.branch_chip.rect)) {
    head.branch_chip = GitBranchChipPaint{};
  }
  if (below(head.commit.rect)) {
    head.commit = GitPanelButtonPaint{};
  }
  std::erase_if(head.lines, [&](const GitPanelTextPaint& line) { return below(line.rect); });
  for (GitPanelFieldPaint* field : {&head.subject, &head.body}) {
    if (below(field->frame)) {
      *field = GitPanelFieldPaint{};
    }
  }
  if (below(head.caret)) {
    head.caret = SDL_FRect{};
    head.caret_on = false;
  }
}

}

std::optional<CutRowLabel> CutGitSidebarRowLabel(const PreparedFrameState::GitPanelPaint& panel, SDL_FPoint point,
                                                 const render::TextRenderer& text_renderer) {
  if (!panel.visible) {
    return std::nullopt;
  }
  const auto row = std::ranges::find_if(
      panel.rows, [point](const GitPanelRowPaint& candidate) { return SDL_PointInRectFloat(&point, &candidate.rect); });
  if (row == panel.rows.end() || row->label.empty()) {
    return std::nullopt;
  }
  float label_width = 0.0f;
  switch (row->kind) {
    case GitSidebarLine::Kind::Directory:
      label_width = GitDirectoryLabelWidth(*row);
      break;
    case GitSidebarLine::Kind::Entry:
      label_width = PrimaryRowTextWidth(GitEntryNameX(*row), GitEntryNameRightEdge(*row), !row->detail.empty(),
                                        kPrimaryShareBesideSecondary);
      break;
    case GitSidebarLine::Kind::Header:
    case GitSidebarLine::Kind::Empty:
      return std::nullopt;
  }
  if (text_renderer.MeasureWidth(row->label) <= label_width) {
    return std::nullopt;
  }
  return CutRowLabel{.label = row->label, .row = row->rect};
}

void PrepareGitPanelFrame(PreparedFrameState& frame, const GitPanelInputs& inputs) {
  PreparedFrameState::GitPanelPaint& head = frame.git_panel;
  head.visible = false;
  head.presentation.reset();
  head.branch_chip = GitBranchChipPaint{};
  head.commit = GitPanelButtonPaint{};
  head.lines.clear();
  head.subject = GitPanelFieldPaint{};
  head.body = GitPanelFieldPaint{};
  head.caret = SDL_FRect{};
  head.caret_on = false;
  head.body_visible_rows = 0;
  head.list = ScrollableListLayout{};
  head.rows.clear();
  head.scrollbar.reset();
  std::vector<DerivedDamage::Unit>& units = frame.derived_damage.Begin(DerivedSurface::GitPanel);
  if (inputs.visible && inputs.presentation != nullptr) {
    head.visible = true;
    head.presentation = inputs.presentation;
    const GitSidebarViewModel& git = head.presentation->view_model;
    const render::TextRenderer& tr = *inputs.text_renderer;
    const float line_height = tr.LineHeight();
    const SDL_FRect& sidebar = inputs.sidebar;
    const float text_width = sidebar.w - kInset * 2.0f;

    const git_sidebar_header::ChangesHeader changes =
        git_sidebar_header::LayOutChangesHeader(sidebar, inputs.repository);
    if (changes.branch_chip.w > 0.0f) {
      head.branch_chip = GitBranchChipPaint{.rect = changes.branch_chip,
                                            .label = git.branch_button_label,
                                            .behind = git.branch_behind,
                                            .ahead = git.branch_ahead,
                                            .hovered = inputs.pointer_over(changes.branch_chip)};
    }
    if (changes.message_field.w > 0.0f) {
      LayOutMessageField(head, inputs, changes.message_field);
    }
    if (changes.commit_button.w > 0.0f) {
      head.commit = GitPanelButtonPaint{.rect = changes.commit_button,
                                        .label = "Commit",
                                        .enabled = inputs.commit_enabled,
                                        .hovered = inputs.commit_enabled &&
                                                   inputs.pointer_over(changes.commit_button)};
    }
    float y = changes.bottom;
    using git_sidebar_header::kSummaryLineHeight;
    for (const std::string& banner : git.summary_lines) {
      head.lines.push_back(GitPanelTextPaint{
          .rect = MakeRect(sidebar.x + kInset, y, text_width, line_height),
          .text = banner,
          .ink = banner == git.error_banner ? GitPanelInk::Error : GitPanelInk::Secondary});
      y += kSummaryLineHeight;
    }
    if (inputs.workflow != nullptr) {
      LayOutCommitDraft(head, inputs, y);
    }
    head.caret_on = inputs.caret_on && head.caret.w > 0.0f;
    DropHeadBelow(head, sidebar.y + sidebar.h);

    const render::Theme& theme = *inputs.theme;
    const std::uint64_t style = PaintFingerprint()
                                    .Add(theme.surface_background)
                                    .Add(theme.text_muted)
                                    .Add(theme.text_secondary)
                                    .Add(theme.text_primary)
                                    .Add(theme.diff_deleted)
                                    .Add(theme.selection_fill)
                                    .Add(theme.accent)
                                    .Add(theme.border)
                                    .Add(theme.row_highlight)
                                    .Add(tr.MetricsGeneration())
                                    .value();
    const auto unit = [&](const SDL_FRect& rect, std::uint64_t fingerprint) {
      units.push_back(
          DerivedDamage::Unit{.rect = render::SnapToDevicePixelsF(inputs.renderer, rect), .fingerprint = fingerprint});
    };
    unit(head.branch_chip.rect, FingerprintOf(head.branch_chip, style));
    unit(head.commit.rect, FingerprintOf(head.commit, style));
    for (const GitPanelTextPaint& text : head.lines) {
      unit(text.rect, FingerprintOf(text, style));
    }
    unit(head.subject.frame, FingerprintOf(head.subject, style));
    unit(head.body.frame, FingerprintOf(head.body, style));
    unit(head.caret, PaintFingerprint().Add(head.caret).Add(head.caret_on).Add(style).value());
    LayOutGitList(head, inputs);
    for (const GitPanelRowPaint& row : head.rows) {
      unit(row.rect, FingerprintOf(row, style));
    }
    if (head.scrollbar.has_value()) {
      unit(head.scrollbar->track, FingerprintOf(*head.scrollbar, style));
    }
  }
  frame.derived_damage.Commit(DerivedSurface::GitPanel, inputs.damage);
}

void PaintGitPanel(SDL_Renderer* renderer, const PreparedFrameState& frame, const render::Theme& theme,
                   const render::TextRenderer& text_renderer) {
  const PreparedFrameState::GitPanelPaint& head = frame.git_panel;
  if (!head.visible) {
    return;
  }
  PaintBranchChip(renderer, head.branch_chip, theme, text_renderer);
  if (head.commit.rect.w > 0.0f && head.commit.rect.h > 0.0f) {
    const render::PaintElement element(renderer, head.commit.rect, "git-commit");
    DrawPrimaryAction(text_renderer, renderer, theme, head.commit.rect, head.commit.label,
                      TextActionState{.enabled = head.commit.enabled, .hovered = head.commit.hovered});
  }
  for (const GitPanelTextPaint& line : head.lines) {
    if (line.rect.w <= 0.0f || line.text.empty()) {
      continue;
    }
    const render::PaintElement element(renderer, line.rect, "git-line");
    DrawTextOn(text_renderer, renderer, line.rect.x, line.rect.y, InkColor(theme, line.ink), theme.surface_background,
               text_renderer.TruncateToWidthEphemeralView(line.text, line.rect.w));
  }
  PaintField(renderer, head.subject, theme, text_renderer, "git-subject");
  PaintField(renderer, head.body, theme, text_renderer, "git-body");
  if (head.caret_on) {
    const render::PaintElement element(renderer, head.caret, "git-caret");
    FillRect(renderer, head.caret, theme.text_primary);
  }
  for (const GitPanelRowPaint& row : head.rows) {
    const render::PaintElement element(renderer, row.rect, "git-row");
    PaintGitRow(renderer, row, theme, text_renderer);
  }
  if (head.scrollbar.has_value()) {
    const render::PaintElement element(renderer, head.scrollbar->track, "git-scrollbar");
    DrawScrollbar(renderer, theme, head.scrollbar->track, head.scrollbar->thumb, head.scrollbar->active);
  }
}

PaintedGitSidebarList PaintedGitSidebarListOf(const PreparedFrameState& frame) {
  const PreparedFrameState::GitPanelPaint& panel = frame.git_panel;
  if (!panel.visible || panel.presentation == nullptr) {
    return {};
  }
  return PaintedGitSidebarList{.lines = &panel.presentation->lines, .layout = &panel.list};
}

std::optional<std::size_t> ResolvePaintedGitEntry(const PreparedFrameState& frame, const GitSidebarLine& line,
                                                  const GitSidebarState& git) {
  if (line.kind != GitSidebarLine::Kind::Entry || line.entry_index < 0) {
    return std::nullopt;
  }
  const auto painted_index = static_cast<std::size_t>(line.entry_index);
  const PreparedFrameState::GitPanelPaint& panel = frame.git_panel;
  std::string_view relative_path;
  if (panel.presentation != nullptr) {
    for (const GitSidebarSectionViewModel& section : panel.presentation->view_model.sections) {
      for (const GitSidebarRowViewModel& row : section.rows) {
        if (row.entry_index == line.entry_index) {
          relative_path = row.relative_path;
        }
      }
    }
  }
  if (relative_path.empty()) {
    return painted_index < git.entries.size() ? std::optional<std::size_t>(painted_index) : std::nullopt;
  }
  const auto same = [&](const GitSidebarEntry& entry) {
    return entry.section == line.section && entry.relative_path == relative_path;
  };
  if (painted_index < git.entries.size() && same(git.entries[painted_index])) {
    return painted_index;
  }
  for (std::size_t i = 0; i < git.entries.size(); ++i) {
    if (same(git.entries[i])) {
      return i;
    }
  }
  return std::nullopt;
}

}

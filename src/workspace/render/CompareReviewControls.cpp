#include "workspace/render/CompareReviewControls.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>

#include "render/TextRenderer.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/render/CompareMergeRender.h"

namespace microide::workspace {

namespace {

SDL_FRect LineBand(float x, float line_y, float width, float line_height) {
  return MakeRect(x, line_y - 1.0f, width, line_height);
}

std::optional<int> VisibleRowAt(const CompareControlGeometry& geometry, float y) {
  const float offset = y - geometry.rows_y;
  if (offset < 0.0f || geometry.line_height <= 0.0f) {
    return std::nullopt;
  }
  return static_cast<int>(offset / geometry.line_height);
}

}

std::string_view CompareHunkToggleLabel(compare::BranchReviewMarkerStatus status) {
  return status == compare::BranchReviewMarkerStatus::Reviewed ? std::string_view("Unmark")
                                                               : std::string_view("Mark Reviewed");
}

std::string_view CompareHeaderPosition(const CompareTabState& compare_tab,
                                       std::array<char, kComparePositionBytes>& buffer) {
  char* out = buffer.data();
  char* const end = buffer.data() + buffer.size();
  const auto append = [&](std::string_view text) {
    const std::size_t count = std::min<std::size_t>(text.size(), static_cast<std::size_t>(end - out));
    out = std::copy_n(text.data(), count, out);
  };
  const auto append_number = [&](std::size_t value) { out = std::to_chars(out, end, value).ptr; };
  if (compare_tab.load_pending) {
    return {};
  }
  const std::size_t total = compare_tab.model.hunks.size();
  const int selected = CompareTabSelectedHunkIndex(compare_tab);
  if (total == 0) {
    append("No changes");
  } else if (selected < 0) {
    append_number(total);
    append(total == 1 ? " change" : " changes");
  } else {
    append("Change ");
    append_number(static_cast<std::size_t>(selected) + 1);
    append(" of ");
    append_number(total);
  }
  if (total > 0 && CompareTabTakesReviewMarks(compare_tab)) {
    const std::size_t files = std::max<std::size_t>(compare_tab.review_files.size(), 1);
    append(kFactSeparator);
    append_number(compare_tab.review_reviewed_file_count);
    append(" of ");
    append_number(files);
    append(files == 1 ? " file reviewed" : " files reviewed");
  }
  return std::string_view(buffer.data(), static_cast<std::size_t>(out - buffer.data()));
}

CompareHeaderFactsText CompareHeaderFacts(const CompareTabState& compare_tab,
                                          std::array<char, kCompareHeaderFactsBytes>& buffer) {
  char* out = buffer.data();
  char* const end = buffer.data() + buffer.size();
  const auto append = [&](std::string_view text) {
    const std::size_t count = std::min<std::size_t>(text.size(), static_cast<std::size_t>(end - out));
    out = std::copy_n(text.data(), count, out);
  };
  const auto append_fact = [&](std::string_view fact) {
    if (fact.empty()) {
      return;
    }
    if (out != buffer.data()) {
      append(kFactSeparator);
    }
    append(fact);
  };
  append_fact(compare_tab.review_header.kind_line);
  if (compare_tab.review_kind != compare::ReviewKind::None && compare_tab.review_files.size() > 1) {
    std::array<char, 48> file_position{};
    char* file_out = file_position.data();
    char* const file_end = file_position.data() + file_position.size();
    const auto file_append = [&](std::string_view text) {
      file_out = std::copy_n(text.data(), std::min<std::size_t>(text.size(), static_cast<std::size_t>(file_end - file_out)),
                             file_out);
    };
    file_append("File ");
    file_out = std::to_chars(file_out, file_end, compare_tab.review_file_index + 1).ptr;
    file_append(" of ");
    file_out = std::to_chars(file_out, file_end, compare_tab.review_files.size()).ptr;
    append_fact(std::string_view(file_position.data(), static_cast<std::size_t>(file_out - file_position.data())));
  }
  const std::size_t stable_length = static_cast<std::size_t>(out - buffer.data());
  std::array<char, kComparePositionBytes> position{};
  append_fact(CompareHeaderPosition(compare_tab, position));
  append_fact(compare_tab.review_header.summary_line);
  return CompareHeaderFactsText{
      .facts = std::string_view(buffer.data(), static_cast<std::size_t>(out - buffer.data())),
      .stable_length = stable_length,
  };
}

bool CompareFileFullyReviewed(const CompareTabState& compare_tab) {
  return !compare_tab.model.hunks.empty() &&
         compare_tab.review_reviewed_hunk_count >= compare_tab.model.hunks.size();
}

compare::BranchReviewMarkerStatus CompareHunkReviewStatus(const CompareTabState& compare_tab, int hunk) {
  if (!CompareTabTakesReviewMarks(compare_tab) || hunk < 0 ||
      static_cast<std::size_t>(hunk) >= compare_tab.review_hunk_markers.size()) {
    return compare::BranchReviewMarkerStatus::Unreviewed;
  }
  return compare_tab.review_hunk_markers[static_cast<std::size_t>(hunk)].status;
}

bool CompareNoteSent(const CompareTabState& compare_tab, int note_hunk) {
  if (compare::IsCompareLineNoteHunk(note_hunk)) {
    const std::size_t index = compare::CompareLineNoteIndex(note_hunk);
    return index < compare_tab.review_line_notes.size() && compare_tab.review_line_notes[index].sent;
  }
  if (compare::IsCompareDetachedNoteHunk(note_hunk)) {
    const std::size_t index = compare::CompareDetachedNoteIndex(note_hunk);
    return index < compare_tab.review_detached_notes.size() &&
           compare_tab.review_detached_notes[index].sent_at_unix_ms != 0;
  }
  if (note_hunk == compare::kCompareFileNoteHunk) {
    return compare_tab.review_file_note_sent;
  }
  return note_hunk >= 0 && static_cast<std::size_t>(note_hunk) < compare_tab.review_hunk_markers.size() &&
         compare_tab.review_hunk_markers[static_cast<std::size_t>(note_hunk)].note_sent;
}

std::string_view CompareNoteCaption(const CompareTabState& compare_tab, int note_hunk) {
  const bool sent = CompareNoteSent(compare_tab, note_hunk);
  if (compare::IsCompareDetachedNoteHunk(note_hunk)) {
    return sent ? "Comment (change gone) \u00b7 sent, " : "Comment (change gone), ";
  }
  if (note_hunk == compare::kCompareFileNoteHunk) {
    return sent ? "File comment \u00b7 sent: " : "File comment: ";
  }
  const bool outdated =
      compare::IsCompareLineNoteHunk(note_hunk)
          ? compare::CompareLineNoteIndex(note_hunk) < compare_tab.review_line_notes.size() &&
                compare_tab.review_line_notes[compare::CompareLineNoteIndex(note_hunk)].outdated
          : static_cast<std::size_t>(note_hunk) < compare_tab.review_hunk_markers.size() &&
                compare_tab.review_hunk_markers[static_cast<std::size_t>(note_hunk)].note_outdated;
  if (outdated) {
    return sent ? "Comment (change edited since) \u00b7 sent: " : "Comment (change edited since): ";
  }
  return sent ? "Comment \u00b7 sent: " : "Comment: ";
}

bool CompareHunkHasNote(const CompareTabState& compare_tab, int hunk) {
  return hunk >= 0 && static_cast<std::size_t>(hunk) < compare_tab.review_hunk_markers.size() &&
         compare_tab.review_hunk_markers[static_cast<std::size_t>(hunk)].has_note;
}

bool CompareHunkShowsReviewButtons(const CompareTabState& compare_tab, int hunk) {
  return hunk >= 0 && CompareTabTakesReviewMarks(compare_tab) &&
         (hunk == CompareHoveredHunk(compare_tab) || hunk == CompareTabSelectedHunkIndex(compare_tab));
}

int CompareHunkStartingAt(const CompareTabState& compare_tab, std::size_t presentation_row) {
  const compare::ComparePresentationRow* row = CompareTabPresentationRowAt(compare_tab, presentation_row);
  if (row == nullptr || row->kind != compare::ComparePresentationRowKind::Model ||
      row->model_row_index >= compare_tab.model.rows.size()) {
    return -1;
  }
  const std::size_t model_index = row->model_row_index;
  const int hunk = compare_tab.model.rows[model_index].hunk;
  if (hunk < 0 || (model_index > 0 && compare_tab.model.rows[model_index - 1].hunk == hunk)) {
    return -1;
  }
  return hunk;
}

int CompareHunkControlsOnRow(const CompareTabState& compare_tab, const DiffWrapRow& wrap, int visible_row) {
  if (!CompareTabTakesReviewMarks(compare_tab)) {
    return -1;
  }
  if (wrap.first) {
    if (const int hunk = CompareHunkStartingAt(compare_tab, wrap.unit); hunk >= 0) {
      return hunk;
    }
  }
  if (visible_row != 0) {
    return -1;
  }
  const compare::ComparePresentationRow* row = CompareTabPresentationRowAt(compare_tab, wrap.unit);
  return row != nullptr && row->kind == compare::ComparePresentationRowKind::Model &&
                 row->model_row_index < compare_tab.model.rows.size()
             ? compare_tab.model.rows[row->model_row_index].hunk
             : -1;
}

std::optional<CompareControlRow> CompareControlRowAt(const CompareTabState& compare_tab, int visible_row) {
  const int visual_index = compare_tab.scroll_row + visible_row;
  if (visible_row < 0 || visual_index < 0 ||
      static_cast<std::size_t>(visual_index) >= CompareTabVisualRowCount(compare_tab)) {
    return std::nullopt;
  }
  const DiffWrapRow wrap = compare_tab.wrap_layout.RowAt(static_cast<std::size_t>(visual_index));
  const compare::ComparePresentationRow* row = CompareTabPresentationRowAt(compare_tab, wrap.unit);
  if (row == nullptr) {
    return std::nullopt;
  }
  const bool note = row->kind == compare::ComparePresentationRowKind::ReviewNote;
  return CompareControlRow{
      .presentation_row = wrap.unit,
      .row = row,
      .note = note,
      .controls_hunk = note ? -1 : CompareHunkControlsOnRow(compare_tab, wrap, visible_row),
  };
}

int CompareHunkOfPresentationRow(const CompareTabState& compare_tab, std::size_t presentation_row) {
  const compare::ComparePresentationRow* row = CompareTabPresentationRowAt(compare_tab, presentation_row);
  if (row == nullptr) {
    return -1;
  }
  if (row->kind == compare::ComparePresentationRowKind::ReviewNote) {
    if (compare::IsCompareLineNoteHunk(row->hunk_index)) {
      const std::size_t index = compare::CompareLineNoteIndex(row->hunk_index);
      return index < compare_tab.review_line_notes.size() ? static_cast<int>(compare_tab.review_line_notes[index].hunk)
                                                          : -1;
    }
    return row->hunk_index;
  }
  if (row->kind != compare::ComparePresentationRowKind::Model ||
      row->model_row_index >= compare_tab.model.rows.size()) {
    return -1;
  }
  return compare_tab.model.rows[row->model_row_index].hunk;
}

CompareHeaderText LayOutCompareHeaderText(const render::TextRenderer& text_renderer,
                                          const SDL_FRect& status,
                                          const CompareTabState& compare_tab,
                                          std::array<char, kCompareHeaderFactsBytes>& facts_buffer) {
  const CompareHeaderFactsText composed = CompareHeaderFacts(compare_tab, facts_buffer);
  CompareHeaderText text{
      .facts = text_renderer.FitWholeSegmentsEphemeralView(composed.facts, kFactSeparator, status.w), .rect = status};
  const bool whole_facts = text.facts.data() == composed.facts.data();
  text.primary_length = whole_facts ? std::min(text.facts.size(), compare_tab.review_header.kind_line.size())
                                    : text.facts.size();
  text.stable_length = whole_facts ? std::min(text.facts.size(), composed.stable_length) : 0;
  const float stable_width =
      std::min(status.w, text_renderer.MeasureWidth(text.facts.substr(0, text.stable_length)));
  text.stable_rect = SDL_FRect{status.x, status.y, stable_width, status.h};
  const float text_width = std::min(status.w, text_renderer.MeasureWidth(text.facts));
  text.changing_rect =
      SDL_FRect{status.x + stable_width, status.y, std::max(0.0f, text_width - stable_width), status.h};
  text.text_y = status.y + std::floor((status.h - text_renderer.LineHeight()) * 0.5f);
  return text;
}

CompareHunkReviewRects BuildCompareHunkReviewRects(const CompareControlGeometry& geometry,
                                                   const CompareTabState& compare_tab,
                                                   int hunk,
                                                   int visible_row) {
  CompareHunkReviewRects rects;
  if (hunk < 0 || !CompareTabTakesReviewMarks(compare_tab)) {
    return rects;
  }
  const bool buttons = CompareHunkShowsReviewButtons(compare_tab, hunk);
  const bool marked = CompareHunkReviewStatus(compare_tab, hunk) != compare::BranchReviewMarkerStatus::Unreviewed;
  const float line_y = geometry.rows_y + static_cast<float>(visible_row) * geometry.line_height;
  const auto slot = [&](int index) -> std::optional<SDL_FRect> {
    const float left = static_cast<float>(index) * ui::kGlyphButtonWidth;
    if (left + ui::kGlyphButtonWidth > geometry.gutter_width) {
      return std::nullopt;
    }
    return LineBand(geometry.right_x + left, line_y, ui::kGlyphButtonWidth, geometry.line_height);
  };
  if (buttons || marked) {
    rects.toggle = slot(0);
  }
  if (buttons && !CompareHunkHasNote(compare_tab, hunk)) {
    rects.comment = slot(1);
  }
  return rects;
}

CompareNoteActionRects BuildCompareNoteActionRects(const render::TextRenderer& text_renderer,
                                                   const CompareControlGeometry& geometry,
                                                   int visible_row) {
  CompareNoteActionRects rects;
  rects.block = CompareCollapsedContextBlockRect(geometry.surface, geometry.rows_y, geometry.line_height,
                                                 geometry.show_vertical, visible_row);
  CompareButtonRowPlacer placer{.text_renderer = text_renderer,
                                .row_rect = rects.block,
                                .right = rects.block.x + rects.block.w - 4.0f,
                                .left_limit = -std::numeric_limits<float>::infinity()};
  rects.remove = placer.Place(kCompareNoteDeleteLabel).value_or(SDL_FRect{});
  rects.edit = placer.Place(kCompareNoteEditLabel).value_or(SDL_FRect{});
  rects.text_x = rects.block.x + 10.0f;
  rects.text_right_edge = std::max(rects.block.x, rects.edit.x - 10.0f);
  return rects;
}

std::optional<CompareClippedNote> CompareClippedNoteAt(const render::TextRenderer& text_renderer,
                                                       const CompareControlGeometry& geometry,
                                                       const CompareTabState& compare_tab,
                                                       float x,
                                                       float y) {
  const std::optional<int> visible_row = Contains(geometry.surface, x, y) ? VisibleRowAt(geometry, y) : std::nullopt;
  const std::optional<CompareControlRow> row =
      visible_row.has_value() ? CompareControlRowAt(compare_tab, *visible_row) : std::nullopt;
  if (!row.has_value() || !row->note) {
    return std::nullopt;
  }
  const CompareNoteActionRects rects = BuildCompareNoteActionRects(text_renderer, geometry, *visible_row);
  if (x < rects.block.x || x >= rects.text_right_edge) {
    return std::nullopt;
  }
  const float room = rects.text_right_edge - rects.text_x -
                     text_renderer.MeasureWidth(CompareNoteCaption(compare_tab, row->row->hunk_index));
  if (text_renderer.MeasureWidth(row->row->summary_text) <= room) {
    return std::nullopt;
  }
  return CompareClippedNote{.text = row->row->summary_text, .block = rects.block};
}

std::optional<CompareControlHit> CompareControlAt(const render::TextRenderer& text_renderer,
                                                  const CompareControlGeometry& geometry,
                                                  const CompareTabState& compare_tab,
                                                  float x,
                                                  float y) {
  if (!Contains(geometry.surface, x, y)) {
    return std::nullopt;
  }
  if (y < geometry.rows_y) {
    return std::nullopt;
  }
  const std::optional<int> visible_row = VisibleRowAt(geometry, y);
  const std::optional<CompareControlRow> row =
      visible_row.has_value() ? CompareControlRowAt(compare_tab, *visible_row) : std::nullopt;
  if (!row.has_value()) {
    return std::nullopt;
  }
  const auto hit = [&](CompareHoverKind kind, int hunk, const SDL_FRect& rect) {
    return CompareControlHit{.kind = kind, .presentation_row = row->presentation_row, .hunk = hunk, .rect = rect};
  };
  if (row->note) {
    const CompareNoteActionRects rects = BuildCompareNoteActionRects(text_renderer, geometry, *visible_row);
    if (Contains(rects.edit, x, y)) {
      return hit(CompareHoverKind::NoteEdit, row->row->hunk_index, rects.edit);
    }
    if (Contains(rects.remove, x, y)) {
      return hit(CompareHoverKind::NoteDelete, row->row->hunk_index, rects.remove);
    }
    return std::nullopt;
  }
  if (row->controls_hunk < 0) {
    return std::nullopt;
  }
  const CompareHunkReviewRects rects = BuildCompareHunkReviewRects(geometry, compare_tab, row->controls_hunk, *visible_row);
  if (rects.toggle.has_value() && Contains(*rects.toggle, x, y)) {
    return hit(CompareHoverKind::HunkToggleReviewed, row->controls_hunk, *rects.toggle);
  }
  if (rects.comment.has_value() && Contains(*rects.comment, x, y)) {
    return hit(CompareHoverKind::HunkComment, row->controls_hunk, *rects.comment);
  }
  return std::nullopt;
}

int CompareHoverRowAtY(const CompareControlGeometry& geometry, const CompareTabState& compare_tab, float y) {
  return CompareTabTakesReviewMarks(compare_tab) ? VisibleRowAt(geometry, y).value_or(-1) : -1;
}

int CompareHoveredHunk(const CompareTabState& compare_tab) {
  const int visual_index = compare_tab.scroll_row + compare_tab.review_hover_visible_row;
  if (compare_tab.review_hover_visible_row < 0 || visual_index < 0 ||
      static_cast<std::size_t>(visual_index) >= CompareTabVisualRowCount(compare_tab)) {
    return -1;
  }
  return std::max(-1, CompareHunkOfPresentationRow(
                          compare_tab, CompareVisualRowToPresentationRow(compare_tab, static_cast<std::size_t>(visual_index))));
}

}

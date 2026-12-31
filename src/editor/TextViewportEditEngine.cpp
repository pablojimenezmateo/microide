#include "editor/TextViewport.h"
#include "editor/TextViewportInternal.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "editor/TextLayout.h"
#include "util/PerformanceCounters.h"
#include "util/PerformanceTrace.h"
#include "util/StringUtil.h"

namespace microide::editor {


bool TextViewport::AdmitsEdit() {
  if (read_only_) {
    ++refused_edits_;
    return false;
  }
  RetireRowInsets();
  return true;
}

void TextViewport::InsertCharacter(char character) {
  if (!AdmitsEdit()) {
    return;
  }
  SyncCaretsIfDocumentChangedElsewhere();

  if (has_multiple_carets()) {
    if (TryMultiCaretPairInsert(character)) {
      return;
    }
    const std::string text(1, character);
    (void)ApplyMultiCaretInsert(text, true);
    return;
  }
  if (TrySurroundInsert(character)) {
    return;
  }
  if (TrySkipOverClose(character)) {
    return;
  }
  (void)MaybeDedentOnClose(character);
  if (TryAutoCloseInsert(character)) {
    return;
  }
  const SelectionRange range = selection_range().value_or(
      SelectionRange{TextPosition{cursor_line_, cursor_column_},
                     TextPosition{cursor_line_, cursor_column_}});
  const std::string text(1, character);
  const CoalesceHint hint{
      .kind = CoalesceKind::Insert,
      .changed_is_space = util::IsAsciiSpace(static_cast<unsigned char>(character)) != 0,
  };
  (void)ApplyRangeEdit(range, text, true, hint);
}

void TextViewport::InsertText(std::string_view text, bool record_undo) {
  SyncCaretsIfDocumentChangedElsewhere();

  if (text.empty()) {
    return;
  }
  if (text.size() == 1 && text.front() != '\n' && record_undo) {
    InsertCharacter(text.front());
    return;
  }
  if (has_multiple_carets()) {
    (void)ApplyMultiCaretInsert(text, record_undo);
    return;
  }

  const SelectionRange range = selection_range().value_or(
      SelectionRange{TextPosition{cursor_line_, cursor_column_},
                     TextPosition{cursor_line_, cursor_column_}});
  const bool one_typed_character =
      record_undo && text.front() != '\n' && util::NextUtf8Boundary(text, 0) == text.size();
  (void)ApplyRangeEdit(range, text, record_undo,
                       one_typed_character ? CoalesceHint{.kind = CoalesceKind::Insert} : CoalesceHint{});
}

void TextViewport::InsertNewline() {
  SyncCaretsIfDocumentChangedElsewhere();

  if (has_multiple_carets()) {
    (void)ApplyMultiCaretInsert("\n", true);
    return;
  }
  if (TryInsertNewlineSplitBraces()) {
    return;
  }
  if (!has_selection() && cursor_line_ < document_->lines.size()) {
    std::string list_text;
    const std::size_t column = TextLayout::ClampTextColumn(document_->lines[cursor_line_], cursor_column_);
    if (const std::optional<SelectionRange> list = ListContinuationRange(cursor_line_, column, list_text)) {
      (void)ApplyRangeEdit(*list, list_text, true);
      return;
    }
  }
  const SelectionRange range = selection_range().value_or(
      SelectionRange{TextPosition{cursor_line_, cursor_column_},
                     TextPosition{cursor_line_, cursor_column_}});
  const std::string newline_text =
      "\n" + AutoIndentForNewline(range.start.line, range.start.column);
  (void)ApplyRangeEdit(range, newline_text, true);
}

void TextViewport::InsertTab() {
  SyncCaretsIfDocumentChangedElsewhere();

  if (!has_multiple_carets() && !has_selection() && cursor_line_ < document_->lines.size()) {
    std::string prefix;
    const std::size_t column = TextLayout::ClampTextColumn(document_->lines[cursor_line_], cursor_column_);
    if (const std::optional<SelectionRange> nest = ListNestRange(cursor_line_, column, prefix)) {
      (void)ApplyRangeEdit(*nest, prefix, true);
      return;
    }
  }

  if (has_multiple_carets()) {
    (void)(soft_tabs_ ? ApplyMultiCaretSoftTab(true) : ApplyMultiCaretInsert("\t", true));
    return;
  }

  if (!soft_tabs_) {
    InsertCharacter('\t');
    return;
  }

  const std::size_t safe_indent_width = std::max<std::size_t>(1, indent_width_);
  const std::optional<SelectionRange> replaced = selection_range();
  const TextPosition at = replaced.has_value() ? replaced->start : TextPosition{cursor_line_, cursor_column_};
  const std::size_t remainder = VisualColumnAt(at.line, at.column) % safe_indent_width;
  const std::size_t spaces =
      remainder == 0 ? safe_indent_width : safe_indent_width - remainder;
  InsertText(std::string(std::max<std::size_t>(1, spaces), ' '));
}

std::optional<std::size_t> TextViewport::IndentStopBackspaceStart(std::size_t line,
                                                                   std::size_t column) const {
  if (!soft_tabs_ || column == 0 || line >= document_->lines.size()) {
    return std::nullopt;
  }
  constexpr std::size_t kMaxIndentScan = 4096;
  if (column > kMaxIndentScan) {
    return std::nullopt;
  }
  std::string scratch;
  const std::string_view prefix = document_->lines.LineWindow(line, 0, column, scratch);
  if (prefix.size() != column ||
      prefix.find_first_not_of(" \t") != std::string_view::npos) {
    return std::nullopt;
  }
  const std::size_t width = std::max<std::size_t>(1, indent_width_);
  const std::size_t visual = TextLayout::VisualColumnForTextColumn(prefix, column, tab_size_);
  if (visual == 0) {
    return std::nullopt;
  }
  const std::size_t target_visual = ((visual - 1) / width) * width;
  const std::size_t target = TextLayout::TextColumnForVisualColumn(prefix, target_visual, tab_size_);
  if (target >= column) {
    return std::nullopt;
  }
  return target;
}

void TextViewport::Backspace() {
  SyncCaretsIfDocumentChangedElsewhere();

  util::PerformanceTrace::Scope perf_scope("TextViewport::Backspace");
  if (document_->lines.empty()) {
    return;
  }
  if (has_multiple_carets()) {
    (void)ApplyMultiCaretBackspace(true);
    return;
  }

  if (const auto selected = selection_range(); selected.has_value()) {
    (void)ApplyRangeEdit(*selected, "", true);
    return;
  }

  if (cursor_column_ > 0) {
    const CaretNeighborhood at = ReadCaretNeighborhood(cursor_line_, cursor_column_);
    const bool prev_is_space = at.has_prev && (at.prev_char == ' ' || at.prev_char == '\t');
    const std::size_t erase_start =
        prev_is_space
            ? IndentStopBackspaceStart(cursor_line_, at.clamped_column).value_or(at.prev_column)
            : (at.has_prev ? at.prev_column : 0);
    const std::size_t erase_end = CaretSitsInsideAutoClosedPair(cursor_line_, at.clamped_column)
                                      ? at.clamped_column + 1
                                      : cursor_column_;
    const CoalesceHint hint{
        .kind = CoalesceKind::DeleteBackward,
        .changed_is_space =
            at.has_prev && util::IsAsciiSpace(static_cast<unsigned char>(at.prev_char)) != 0,
    };
    (void)ApplyRangeEdit(
        SelectionRange{
            .start = TextPosition{cursor_line_, erase_start},
            .end = TextPosition{cursor_line_, erase_end},
        },
        "", true, hint);
    return;
  }

  if (cursor_line_ == 0) {
    return;
  }

  (void)ApplyRangeEdit(
      SelectionRange{
          .start = TextPosition{cursor_line_ - 1, document_->lines.LineLength(cursor_line_ - 1)},
          .end = TextPosition{cursor_line_, 0},
      },
      "", true);
}

void TextViewport::DeleteWord(int direction) {
  SyncCaretsIfDocumentChangedElsewhere();

  util::PerformanceTrace::Scope perf_scope("TextViewport::DeleteWord");
  if (document_->lines.empty() || direction == 0) {
    return;
  }
  if (has_multiple_carets()) {
    (void)ApplyMultiCaretEdit(direction < 0 ? MultiCaretEditKind::DeleteWordBackward
                                            : MultiCaretEditKind::DeleteWordForward,
                              "", true);
    return;
  }

  if (const auto selected = selection_range(); selected.has_value()) {
    (void)ApplyRangeEdit(*selected, "", true);
    return;
  }

  const TextPosition caret{cursor_line_, cursor_column_};
  const TextPosition target = WordTargetForCaret(caret, direction, true);
  if (target.line == caret.line && target.column == caret.column) {
    return;
  }
  (void)ApplyRangeEdit(direction < 0 ? SelectionRange{target, caret} : SelectionRange{caret, target},
                       "", true);
}

void TextViewport::DeleteForward() {
  SyncCaretsIfDocumentChangedElsewhere();

  util::PerformanceTrace::Scope perf_scope("TextViewport::DeleteForward");
  if (document_->lines.empty()) {
    return;
  }
  if (has_multiple_carets()) {
    (void)ApplyMultiCaretDeleteForward(true);
    return;
  }

  if (const auto selected = selection_range(); selected.has_value()) {
    (void)ApplyRangeEdit(*selected, "", true);
    return;
  }

  const std::string_view line = document_->lines.LineView(cursor_line_);
  if (cursor_column_ < line.size()) {
    const std::size_t erase_end = TextLayout::NextTextColumn(line, cursor_column_);
    const CoalesceHint hint{
        .kind = CoalesceKind::DeleteForward,
        .changed_is_space = util::IsAsciiSpace(static_cast<unsigned char>(line[cursor_column_])) != 0,
    };
    (void)ApplyRangeEdit(
        SelectionRange{
            .start = TextPosition{cursor_line_, cursor_column_},
            .end = TextPosition{cursor_line_, erase_end},
        },
        "", true, hint);
    return;
  }

  if (cursor_line_ + 1 >= document_->lines.size()) {
    return;
  }

  (void)ApplyRangeEdit(
      SelectionRange{
          .start = TextPosition{cursor_line_, cursor_column_},
          .end = TextPosition{cursor_line_ + 1, 0},
      },
      "", true);
}

bool TextViewport::ApplyHistoryStep(bool redo) {
  if (!AdmitsEdit()) {
    return false;
  }
  SyncCaretsIfDocumentChangedElsewhere();

  util::PerformanceTrace::Scope perf_scope(redo ? "TextViewport::Redo" : "TextViewport::Undo");
  while (document_->undo_history.IsGroupActive()) {
    FlushActiveUndoGroup();
  }
  if (redo ? !document_->undo_history.CanRedo() : !document_->undo_history.CanUndo()) {
    return false;
  }

  HistoryEntry entry = redo ? document_->undo_history.PopRedo() : document_->undo_history.PopUndo();
  const std::uint64_t edit_base_revision = document_->content_revision;
  (redo ? entry.before_state : entry.after_state) = CaptureViewState();
  {
    util::PerformanceTrace::Scope scope(redo ? "TextViewport::Redo::ApplyHistoryEntry"
                                             : "TextViewport::Undo::ApplyHistoryEntry");
    ApplyHistoryEntry(entry, redo);
  }
  ClampCaretSetToDocument();
  DedupeSecondaryCaretsAgainstPrimary();
  preferred_columns_stale_ = true;
  {
    util::PerformanceTrace::Scope scope(redo ? "TextViewport::Redo::BuildAppliedEdit"
                                             : "TextViewport::Undo::BuildAppliedEdit");
    SetLastAppliedEditFromEntry(entry, redo, edit_base_revision);
  }
  if (redo) {
    document_->undo_history.PushUndo(std::move(entry));
  } else {
    document_->undo_history.PushRedo(std::move(entry));
  }
  return true;
}

bool TextViewport::TopUndoEntryIsColumnScopedForTesting() const {
  const HistoryEntry* top = document_->undo_history.TopUndoEntry();
  return top != nullptr && top->is_inline;
}

bool TextViewport::Undo() {
  const bool was_dirty = document_ != nullptr && document_->dirty;
  const bool applied = ApplyHistoryStep(false);
  if (applied && was_dirty && !document_->dirty) {
    TraceBufferIo("undo-to-clean");
  }
  return applied;
}

bool TextViewport::Redo() {
  const bool was_dirty = document_ != nullptr && document_->dirty;
  const bool applied = ApplyHistoryStep(true);
  if (applied && was_dirty && !document_->dirty) {
    TraceBufferIo("redo-to-clean");
  }
  return applied;
}

bool TextViewport::ReplaceRange(const SelectionRange& range,
                                std::string_view replacement,
                                bool record_undo) {
  return ApplyRangeEdit(range, replacement, record_undo);
}

bool TextViewport::ReplaceLines(std::size_t start_line,
                                std::size_t end_line,
                                std::vector<std::string> replacement,
                                bool record_undo) {
  return ApplyLineEdit(start_line, end_line, LineBlob(replacement), record_undo);
}

bool TextViewport::ReplaceLines(std::size_t start_line,
                                std::size_t end_line,
                                LineBlob replacement,
                                bool record_undo) {
  return ApplyLineEdit(start_line, end_line, std::move(replacement), record_undo);
}

void TextViewport::CarryCaretsThroughReplacements(std::span<const RangeReplacement> top_down) {
  const auto carry = [top_down](TextPosition position) {
    for (const RangeReplacement& edit : std::views::reverse(top_down)) {
      position = MapPositionThroughReplacement(position, edit);
    }
    return position;
  };
  const TextPosition caret = carry(TextPosition{cursor_line_, cursor_column_});
  cursor_line_ = caret.line;
  cursor_column_ = caret.column;
  if (selection_anchor_.has_value()) {
    selection_anchor_ = carry(*selection_anchor_);
  }
  for (TextViewportUndoHistory::SecondaryCaret& other : secondary_carets_) {
    other.position = carry(other.position);
    if (other.selection_anchor.has_value()) {
      other.selection_anchor = carry(*other.selection_anchor);
    }
  }
  PruneCoincidentSecondaryCarets();
}

bool TextViewport::CommitChangedLines(std::vector<ChangedLines> parts_top_down, const ViewState& before_state,
                                      ReversibleLineMoves moves, bool record_undo) {
  HistoryEntry entry = TextViewportUndoHistory::BuildEntryOfParts(std::move(parts_top_down), before_state, {});
  if (entry.changes_nothing()) {
    return false;
  }
  SettleDeferredLineWidth();
  ApplyEntryParts(entry, true);
  document_->dirty = true;
  document_->placeholder = false;
  RecordLineMoves(entry, std::move(moves));
  RefreshPreferredColumns();
  EnsureCursorVisible();
  if (!record_undo) {
    document_->undo_history.ClearRedo();
    return true;
  }
  entry.after_state = CaptureViewState();
  PushHistoryEntry(std::move(entry));
  return true;
}

std::vector<TextViewport::ChangedLines> TextViewport::LinesReplacedBy(
    std::span<const RangeReplacement> top_down) const {
  std::vector<ChangedLines> parts;
  std::string joined;
  for (std::size_t next = 0; next < top_down.size();) {
    const std::size_t first_line = top_down[next].range.start.line;
    std::size_t last_line = first_line;
    std::size_t copied_to = 0;
    joined.clear();
    for (; next < top_down.size() && top_down[next].range.start.line == last_line; ++next) {
      const auto& [range, text] = top_down[next];
      joined.append(document_->lines.LineView(last_line), copied_to, range.start.column - copied_to);
      joined.append(text);
      last_line = range.end.line;
      copied_to = range.end.column;
    }
    joined.append(document_->lines.LineView(last_line), copied_to);

    if (parts.empty() || parts.back().start_line + parts.back().before_lines.size() != first_line) {
      parts.push_back(ChangedLines{.start_line = first_line});
    }
    ChangedLines& part = parts.back();
    for (std::size_t line = first_line; line <= last_line; ++line) {
      part.before_lines.push_back(document_->lines.LineView(line));
    }
    for (const std::string_view line : util::SplitLineViews(joined)) {
      part.after_lines.push_back(line);
    }
  }
  return parts;
}

bool TextViewport::ReplaceEach(std::span<const RangeReplacement> top_down, bool record_undo) {
  if (top_down.empty() || !AdmitsEdit()) {
    return false;
  }
  EnsureDocument();
  SyncCaretsIfDocumentChangedElsewhere();
  if (document_->lines.empty()) {
    document_->lines.PushBackLine("");
  }
  std::vector<RangeReplacement> placed(top_down.begin(), top_down.end());
  std::deque<std::string> with_document_line_breaks;
  for (auto& [range, text] : placed) {
    range = OrderedRange(range);
    range = {ClampedToDocument(range.start), ClampedToDocument(range.end)};
    if (text.find('\r') != std::string_view::npos) {
      text = with_document_line_breaks.emplace_back(util::NormalizeLineEndings(text));
    }
  }
  const ViewState before_state = CaptureViewState();
  std::vector<ChangedLines> parts = LinesReplacedBy(placed);
  CarryCaretsThroughReplacements(placed);
  return CommitChangedLines(std::move(parts), before_state, ReversibleLineMoves::OfReplacingEach(placed), record_undo);
}

std::optional<std::size_t> TextViewport::ReplaceAllRanges(
    const std::vector<SelectionRange>& matches, std::string_view replacement) {
  if (matches.empty() || document_->lines.empty() || !AdmitsEdit()) {
    return std::size_t{0};
  }

  std::size_t prev_line = 0;
  std::size_t prev_end_column = 0;
  bool have_prev = false;
  for (const SelectionRange& match : matches) {
    if (match.start.line != match.end.line || match.start.line >= document_->lines.size()) {
      return std::nullopt;
    }
    const std::string_view line = document_->lines.LineView(match.start.line);
    if (match.start.column >= match.end.column || match.end.column > line.size()) {
      return std::nullopt;
    }
    if (have_prev && (match.start.line < prev_line ||
                      (match.start.line == prev_line && match.start.column < prev_end_column))) {
      return std::nullopt;
    }
    prev_line = match.start.line;
    prev_end_column = match.end.column;
    have_prev = true;
  }

  std::vector<RangeReplacement> edits;
  edits.reserve(matches.size());
  for (const SelectionRange& match : matches) {
    edits.push_back({.range = match, .text = replacement});
  }
  (void)ReplaceEach(edits);
  return matches.size();
}

bool TextViewport::SurroundRangeBoundaries(const SelectionRange& norm,
                                           std::string_view open,
                                           std::string_view close) {
  if (norm.start.line >= document_->lines.size() || norm.end.line >= document_->lines.size() ||
      norm.start.line > norm.end.line) {
    return false;
  }

  const ViewState before_state = CaptureViewState();
  const std::size_t first = norm.start.line;
  const std::size_t last = norm.end.line;
  const auto part_with = [&](std::size_t line_index, auto&&... pieces) {
    ChangedLines part{.start_line = line_index};
    part.before_lines.push_back(document_->lines.LineView(line_index));
    part.after_lines.push_joined(std::forward<decltype(pieces)>(pieces)...);
    return part;
  };
  const std::string_view first_line = document_->lines.LineView(first);
  std::vector<ChangedLines> parts;
  if (first == last) {
    parts.push_back(part_with(first, first_line.substr(0, norm.start.column), open,
                              first_line.substr(norm.start.column, norm.end.column - norm.start.column), close,
                              first_line.substr(norm.end.column)));
  } else {
    parts.push_back(part_with(first, first_line.substr(0, norm.start.column), open, first_line.substr(norm.start.column)));
    const std::string_view last_line = document_->lines.LineView(last);
    parts.push_back(part_with(last, last_line.substr(0, norm.end.column), close, last_line.substr(norm.end.column)));
  }
  (void)CommitChangedLines(std::move(parts), before_state, {});
  return true;
}

bool TextViewport::DeleteSelection() {
  const auto range = selection_range();
  if (!range.has_value()) {
    return false;
  }
  if (secondary_carets_.empty()) {
    return ApplyRangeEdit(*range, "", true);
  }
  std::vector<TextViewportUndoHistory::SecondaryCaret> others = std::move(secondary_carets_);
  secondary_carets_.clear();
  if (!ApplyRangeEdit(*range, "", true) || !last_applied_edit_.has_value()) {
    secondary_carets_ = std::move(others);
    return false;
  }
  for (TextViewportUndoHistory::SecondaryCaret& caret : others) {
    caret.position = MapPositionThroughEdit(caret.position, *last_applied_edit_);
    if (caret.selection_anchor.has_value()) {
      caret.selection_anchor = MapPositionThroughEdit(*caret.selection_anchor, *last_applied_edit_);
    }
  }
  AssignPreferredColumns(others);
  secondary_carets_ = std::move(others);
  DedupeSecondaryCaretsAgainstPrimary();
  return true;
}

TextViewport::ViewState TextViewport::CaptureViewStateImpl(bool with_secondary_carets) const {
  ViewState state{
      .cursor_line = cursor_line_,
      .cursor_column = cursor_column_,
      .preferred_column = preferred_column_,
      .top = multi_site_edit_ ? static_cast<RowPlace>(multi_site_top_) : TopPlaceForHistory(),
      .horizontal_scroll = horizontal_scroll_,
      .selection_anchor = selection_anchor_,
      .secondary_carets = {},
      .placeholder = document_->placeholder,
      .dirty = document_->dirty,
      .encoding = document_->encoding,
  };
  if (with_secondary_carets) {
    state.secondary_carets = secondary_carets_;
    util::AddPerformanceCounter(util::PerfCounterId::EditorHistoryCaretCopies, secondary_carets_.size());
  }
  return state;
}

TextViewport::ViewState TextViewport::CaptureViewState() const {
  return CaptureViewStateImpl(true);
}

TextViewport::ViewState TextViewport::CaptureViewStateForGroupedEntry() const {
  const bool entry_state_is_discarded =
      document_->undo_history.IsGroupActive() || multi_site_edit_;
  return CaptureViewStateImpl(!entry_state_is_discarded);
}

void TextViewport::RestoreViewState(const ViewState& state) {
  util::PerformanceTrace::Scope perf_scope("TextViewport::RestoreViewState");
  cursor_line_ = state.cursor_line;
  cursor_column_ = state.cursor_column;
  preferred_column_ = state.preferred_column;
  horizontal_scroll_ = state.horizontal_scroll;
  selection_anchor_ = state.selection_anchor;
  secondary_carets_ = state.secondary_carets;
  util::AddPerformanceCounter(util::PerfCounterId::EditorHistoryCaretCopies, state.secondary_carets.size());
  document_->placeholder = state.placeholder;
  document_->encoding = state.encoding;
  document_->dirty = state.dirty;
}

void TextViewport::PushHistoryEntry(HistoryEntry entry, CoalesceHint hint) {
  if (entry.is_inline && document_->undo_history.IsGroupActive()) {
    WidenInlineEntryToLines(entry);
  }
  document_->undo_history.RecordEntry(std::move(entry), hint);
}


void TextViewport::BeginUndoGroup() {
  if (!UndoGroupActive()) {
    undo_group_base_revision_ = document_->content_revision;
  }
  RetireRowInsets();
  document_->undo_history.BeginGroup(CaptureViewState());
}

void TextViewport::EndUndoGroup() { FlushActiveUndoGroup(); }

void TextViewport::FlushActiveUndoGroup() {
  std::optional<HistoryEntry> aggregate =
      document_->undo_history.FinishActiveGroup(CaptureViewState());
  if (!aggregate.has_value()) {
    return;
  }
  if (UndoGroupActive()) {
    return;
  }
  SetLastAppliedEditFromEntry(*aggregate, true, undo_group_base_revision_);
  PushHistoryEntry(std::move(*aggregate));
}

void TextViewport::ApplyEntryParts(const HistoryEntry& entry, bool forward) {
  util::PerformanceTrace::Scope scope("TextViewport::ApplyEntryParts");
  constexpr std::size_t kMostPartsMovedInTheWidths = 64;
  const bool widths_follow = entry.extra_parts.size() < kMostPartsMovedInTheWidths || !entry.changes_line_count();
  const MultiSiteEdit wraps_once(*this);
  entry.ForEachPartInApplyOrder(
      forward, [this, widths_follow](std::size_t start, const LineBlob& removed, const LineBlob& inserted) {
        const std::size_t clamped = std::min(start, document_->lines.size());
        PrepareWrapSpliceAt(clamped, removed.size());
        document_->lines.ReplaceLineRange(clamped, removed.size(), inserted);
        UpgradeEncodingForInsertedLines(inserted);
        InvalidateDerivedCaches(InvalidationReason::ContentEdit, clamped,
                                ContentSplice{.removed = removed.size(), .inserted = inserted.size()});
        if (widths_follow) {
          UpdateVisualColumnCacheAfterEdit(clamped, removed.size(), inserted.size(), InlineLineSplice{});
        }
        UpdateWrappedRowsAfterEdit(clamped, removed.size(), inserted.size());
      });
  if (document_->lines.empty()) {
    document_->lines.PushBackLine("");
  }
}

void TextViewport::ApplyHistoryEntry(const HistoryEntry& entry, bool forward) {
  util::PerformanceTrace::Scope perf_scope("TextViewport::ApplyHistoryEntry");
  if (deferred_line_width_.has_value() && !(entry.is_inline && entry.start_line == deferred_line_width_->line)) {
    SettleDeferredLineWidth();
  }

  const ViewState& state = forward ? entry.after_state : entry.before_state;
  if (entry.is_multi_range()) {
    ApplyEntryParts(entry, forward);
    RestoreViewState(state);
    ScrollToPlace(state.top);
    SettleCaretAfterEdit();
    return;
  }

  const std::size_t start_line = std::min(entry.start_line, document_->lines.size());
  const std::size_t removed_count =
      forward ? entry.before_line_count() : entry.after_line_count();
  const std::size_t inserted_count =
      forward ? entry.after_line_count() : entry.before_line_count();
  PrepareWrapSpliceAt(start_line, removed_count);
  {
    util::PerformanceTrace::Scope scope("TextViewport::ApplyHistoryEntry::ApplyEntryToBuffer");
    TextViewportUndoHistory::ApplyEntryToBuffer(document_->lines, entry, forward);
  }
  if (entry.line_ending_after.has_value() && entry.line_ending_before.has_value()) {
    document_->line_ending = forward ? *entry.line_ending_after : *entry.line_ending_before;
    document_->mixed_line_endings = !forward && entry.mixed_line_endings_before;
    TraceBufferIo(forward ? "redo-eol" : "undo-eol");
  }

  RestoreViewState(state);
  if (entry.is_inline) {
    UpgradeEncodingForInsertedText(forward ? entry.inserted_text : entry.removed_text);
  } else {
    UpgradeEncodingForInsertedLines(forward ? entry.after_lines : entry.before_lines);
  }
  InvalidateDerivedCaches(
      InvalidationReason::ContentEdit, start_line,
      ContentSplice{.removed = removed_count,
                    .inserted = inserted_count,
                    .edit_column = entry.is_inline ? entry.start_column : TextLayoutCache::kNoEditColumn});
  UpdateVisualColumnCacheAfterEdit(
      start_line, removed_count, inserted_count,
      entry.is_inline
          ? InlineLineSplice{.inserted_text = forward ? entry.inserted_text : entry.removed_text,
                             .valid = true}
          : InlineLineSplice{});
  UpdateWrappedRowsAfterEdit(start_line, removed_count, inserted_count,
                             entry.is_inline ? entry.start_column
                                             : TextLayoutCache::kNoEditColumn);
  if (!multi_site_edit_) {
    ScrollToPlace(state.top);
  }
  SettleCaretAfterEdit();
}

void TextViewport::SettleCaretAfterEdit() {
  if (multi_site_edit_) {
    return;
  }
  if (soft_wrap_) {
    preferred_column_ = PreferredColumnForCaret(TextPosition{cursor_line_, cursor_column_});
  }
  EnsureCursorVisible();
}

std::optional<TextViewport::HistoryEntry> TextViewport::BuildRangeHistoryEntry(
    const SelectionRange& range,
    std::string_view replacement) const {
  util::PerformanceTrace::Scope perf_scope("TextViewport::BuildRangeHistoryEntry");
  if (document_->lines.empty()) {
    return std::nullopt;
  }

  const SelectionRange normalized = NormalizeRange(range);
  const auto clamp_position = [&](TextPosition position) {
    const std::size_t line = std::min(position.line, document_->lines.size() - 1);
    return TextPosition{
        .line = line,
        .column = ReadCaretNeighborhood(line, position.column).clamped_column,
    };
  };

  const TextPosition start = clamp_position(normalized.start);
  const TextPosition end = clamp_position(normalized.end);
  if (start.line == end.line && start.column == end.column && replacement.empty()) {
    return std::nullopt;
  }

  if (start.line == end.line && replacement.find('\n') == std::string_view::npos &&
      replacement.find('\r') == std::string_view::npos) {
    return BuildInlineHistoryEntry(start.line, start.column, end.column, replacement);
  }

  LineBlob before_lines;
  {
    util::PerformanceTrace::Scope slice_scope("TextViewport::BuildRangeHistoryEntry::SliceBefore");
    before_lines = document_->lines.SliceLinesBlob(start.line, end.line + 1);
  }
  const std::vector<std::string_view> replacement_lines = util::SplitLineViews(replacement);

  LineBlob after_lines;
  after_lines.reserve_lines(std::max<std::size_t>(1, replacement_lines.size()));
  const std::size_t prefix_size = start.column;
  {
    util::PerformanceTrace::Scope compose_scope(
        "TextViewport::BuildRangeHistoryEntry::ComposeAfter");
    const std::string_view prefix = document_->lines.LineView(start.line).substr(0, start.column);
    const std::string_view suffix = document_->lines.LineView(end.line).substr(end.column);
    after_lines.reserve_bytes(prefix.size() + replacement.size() + suffix.size());
    if (replacement_lines.size() == 1) {
      after_lines.push_joined(prefix, std::string_view(replacement_lines.front()), suffix);
    } else {
      after_lines.push_joined(prefix, std::string_view(replacement_lines.front()));
      for (std::size_t i = 1; i + 1 < replacement_lines.size(); ++i) {
        after_lines.push_back(replacement_lines[i]);
      }
      after_lines.push_joined(std::string_view(replacement_lines.back()), suffix);
    }
  }

  if (after_lines == before_lines) {
    return std::nullopt;
  }

  ViewState after_state = CaptureViewStateImpl(false);
  after_state.cursor_line = start.line + after_lines.size() - 1;
  after_state.cursor_column =
      after_lines.size() == 1 ? prefix_size + replacement_lines.front().size()
                              : replacement_lines.back().size();
  after_state.preferred_column =
      TextLayout::VisualColumnForTextColumn(after_lines.back(), after_state.cursor_column, tab_size_);
  after_state.selection_anchor.reset();
  after_state.placeholder = false;
  after_state.dirty = true;

  return HistoryEntry{
      .start_line = start.line,
      .before_lines = std::move(before_lines),
      .after_lines = std::move(after_lines),
      .before_state = CaptureViewStateForGroupedEntry(),
      .after_state = after_state,
  };
}

std::optional<TextViewport::HistoryEntry> TextViewport::BuildInlineHistoryEntry(
    std::size_t line, std::size_t start_column, std::size_t end_column,
    std::string_view replacement) const {
  util::PerformanceTrace::Scope perf_scope("TextViewport::BuildInlineHistoryEntry");
  std::string removed;
  if (end_column > start_column) {
    removed.reserve(end_column - start_column);
    document_->lines.AppendTextRange(line, start_column, line, end_column, removed);
  }
  if (removed.size() == replacement.size() &&
      std::equal(removed.begin(), removed.end(), replacement.begin())) {
    return std::nullopt;
  }

  ViewState after_state = CaptureViewStateImpl(false);
  after_state.cursor_line = line;
  after_state.cursor_column = start_column + replacement.size();
  after_state.preferred_column =
      multi_site_edit_ ? 0
                       : TextLayout::AdvanceVisualColumnsOver(VisualColumnAt(line, start_column),
                                                              replacement, tab_size_);
  after_state.selection_anchor.reset();
  after_state.placeholder = false;
  after_state.dirty = true;

  HistoryEntry entry;
  entry.is_inline = true;
  entry.start_line = line;
  entry.start_column = start_column;
  entry.removed_text = std::move(removed);
  entry.inserted_text.assign(replacement);
  entry.before_state = CaptureViewStateForGroupedEntry();
  entry.after_state = std::move(after_state);
  return entry;
}

void TextViewport::WidenInlineEntryToLines(HistoryEntry& entry) const {
  if (!entry.is_inline || document_->lines.empty()) {
    return;
  }
  const std::size_t line = std::min(entry.start_line, document_->lines.size() - 1);
  std::string after_line(document_->lines.LineView(line));
  std::string before_line = after_line;
  const std::size_t column = std::min(entry.start_column, before_line.size());
  before_line.replace(column, std::min(entry.inserted_text.size(), before_line.size() - column),
                      entry.removed_text);
  entry.before_lines.clear();
  entry.before_lines.push_back(before_line);
  entry.after_lines.clear();
  entry.after_lines.push_back(after_line);
  entry.is_inline = false;
  entry.start_line = line;
  entry.start_column = 0;
  entry.removed_text.clear();
  entry.inserted_text.clear();
}

TextViewport::HistoryEntry TextViewport::BuildLineHistoryEntry(
    std::size_t start_line,
    std::size_t end_line,
    LineBlob replacement) const {
  const std::size_t clamped_start = std::min(start_line, document_->lines.size());
  const std::size_t clamped_end = std::clamp(end_line, clamped_start, document_->lines.size());

  LineBlob after_lines = std::move(replacement);
  const bool leaves_no_line = clamped_start == 0 && clamped_end == document_->lines.size();
  if (after_lines.empty() && leaves_no_line) {
    after_lines.push_back("");
  }

  ViewState after_state = CaptureViewStateForGroupedEntry();
  const std::size_t total_after_lines =
      document_->lines.size() - (clamped_end - clamped_start) + after_lines.size();
  after_state.cursor_line = std::min(clamped_start, total_after_lines - 1);
  after_state.cursor_column = 0;
  after_state.preferred_column = 0;
  after_state.selection_anchor.reset();
  after_state.placeholder = false;
  after_state.dirty = true;

  return HistoryEntry{
      .start_line = clamped_start,
      .before_lines = document_->lines.SliceLinesBlob(clamped_start, clamped_end),
      .after_lines = std::move(after_lines),
      .before_state = CaptureViewStateForGroupedEntry(),
      .after_state = after_state,
  };
}

void TextViewport::CollapseSelectionAfterNoOpEdit(const SelectionRange& range,
                                                  std::string_view replacement) {
  const std::optional<SelectionRange> selected = selection_range();
  const SelectionRange normalized = NormalizeRange(range);
  const TextPosition caret{cursor_line_, cursor_column_};
  const bool at_selection = selected.has_value() && selected->start == normalized.start &&
                            selected->end == normalized.end;
  const bool at_caret = !selected.has_value() && normalized.start == caret &&
                        normalized.end == caret;
  if (!at_selection && !at_caret) {
    return;
  }
  const detail::ReplacementShape shape = detail::ComputeReplacementShape(replacement);
  TextPosition landed{normalized.start.line + shape.inserted_newlines,
                      shape.inserted_newlines == 0
                          ? normalized.start.column + shape.last_segment_cols
                          : shape.last_segment_cols};
  landed.line = std::min(landed.line, document_->lines.size() - 1);
  landed.column = TextLayout::ClampTextColumn(document_->lines.LineView(landed.line), landed.column);
  cursor_line_ = landed.line;
  cursor_column_ = landed.column;
  selection_anchor_.reset();
  preferred_column_ = PreferredColumnForCaret(landed);
  EnsureCursorVisible();
}

bool TextViewport::ApplyRangeEdit(const SelectionRange& range,
                                  std::string_view replacement,
                                  bool record_undo,
                                  CoalesceHint hint) {
  if (!AdmitsEdit()) {
    return false;
  }
  EnsureDocument();
  if (document_->lines.empty()) {
    document_->lines.PushBackLine("");
  }

  std::optional<HistoryEntry> entry = BuildRangeHistoryEntry(range, replacement);
  if (!entry.has_value()) {
    ClearLastAppliedEdit();
    CollapseSelectionAfterNoOpEdit(range, replacement);
    return false;
  }

  const std::uint64_t edit_base_revision = document_->content_revision;
  ApplyHistoryEntry(*entry, true);
  SetLastAppliedEditFromEntry(*entry, true, edit_base_revision);
  if (record_undo) {
    util::PerformanceTrace::Scope scope("TextViewport::ApplyRangeEdit::PushHistoryEntry");
    HistoryEntry saved_entry = std::move(*entry);
    saved_entry.after_state = CaptureViewStateForGroupedEntry();
    PushHistoryEntry(std::move(saved_entry), hint);
  } else {
    document_->undo_history.ClearRedo();
  }
  return true;
}

bool TextViewport::SetLineEnding(LineEnding ending) {
  if (!AdmitsEdit()) {
    return false;
  }
  EnsureDocument();
  if ((document_->line_ending == ending && !document_->mixed_line_endings) ||
      document_->undo_history.IsGroupActive()) {
    return false;
  }
  HistoryEntry entry;
  entry.line_ending_before = document_->line_ending;
  entry.line_ending_after = ending;
  entry.mixed_line_endings_before = document_->mixed_line_endings;
  entry.before_state = CaptureViewState();
  document_->line_ending = ending;
  document_->mixed_line_endings = false;
  document_->dirty = true;
  InvalidateDerivedCaches(InvalidationReason::ContentEdit);
  ClearLastAppliedEdit();
  entry.after_state = CaptureViewState();
  document_->undo_history.ClearRedo();
  PushHistoryEntry(std::move(entry));
  TraceBufferIo("convert-eol");
  return true;
}

bool TextViewport::ApplyLineEdit(std::size_t start_line,
                                 std::size_t end_line,
                                 LineBlob replacement,
                                 bool record_undo) {
  if (!AdmitsEdit()) {
    return false;
  }
  EnsureDocument();
  if (document_->lines.empty()) {
    document_->lines.PushBackLine("");
  }

  HistoryEntry entry = BuildLineHistoryEntry(start_line, end_line, std::move(replacement));
  if (entry.after_lines == entry.before_lines) {
    ClearLastAppliedEdit();
    return false;
  }
  const std::uint64_t edit_base_revision = document_->content_revision;
  ApplyHistoryEntry(entry, true);
  SetLastAppliedEditFromEntry(entry, true, edit_base_revision);
  if (record_undo) {
    HistoryEntry saved_entry = std::move(entry);
    saved_entry.after_state = CaptureViewStateForGroupedEntry();
    PushHistoryEntry(std::move(saved_entry));
  } else {
    document_->undo_history.ClearRedo();
  }
  return true;
}

}

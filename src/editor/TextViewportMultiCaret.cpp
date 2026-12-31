#include "editor/TextViewport.h"
#include "editor/TextViewportInternal.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "editor/MarkdownListItem.h"
#include "editor/TextLayout.h"
#include "util/StringUtil.h"

namespace microide::editor {

namespace {

struct PlannedCaretEdit {
  SelectionRange removed;
  std::string replacement;
  std::optional<TextPosition> landed_override;
};

struct MultiCaretSite {
  TextPosition position;
  std::optional<SelectionRange> selection;
  bool edit_only = false;
};

std::optional<SelectionRange> NormalizedSelection(const TextPosition& caret,
                                                  const std::optional<TextPosition>& anchor) {
  if (!anchor.has_value() || *anchor == caret) {
    return std::nullopt;
  }
  if (detail::PositionLess(*anchor, caret)) {
    return SelectionRange{*anchor, caret};
  }
  return SelectionRange{caret, *anchor};
}

bool RemovesOnly(const std::optional<PlannedCaretEdit>& plan) {
  return plan.has_value() && plan->replacement.empty() && !plan->landed_override.has_value();
}

bool RangesOverlap(const SelectionRange& lhs, const SelectionRange& rhs) {
  return detail::PositionLess(lhs.start, rhs.end) && detail::PositionLess(rhs.start, lhs.end);
}

struct ListNestParts {
  std::size_t step = 0;
  std::size_t changed_from = 0;
  std::size_t changed_to = 0;
  std::size_t changed_size = 0;

  static ListNestParts Of(std::string_view prefix, std::string_view nested_prefix, std::size_t step) {
    const std::string_view moved = nested_prefix.substr(step);
    const std::size_t head = util::CommonPrefixBytes(prefix, moved);
    const std::size_t tail = util::CommonSuffixBytes(prefix.substr(head), moved.substr(head));
    return ListNestParts{.step = step,
                         .changed_from = head,
                         .changed_to = prefix.size() - tail,
                         .changed_size = moved.size() - tail - head};
  }

  std::size_t Moved(std::size_t column) const {
    if (column == 0) {
      return 0;
    }
    if (column <= changed_from) {
      return step + column;
    }
    return step + changed_from + changed_size + (column >= changed_to ? column - changed_to : 0);
  }
};

std::string SoftTabText(std::size_t visual_column, std::size_t indent_width) {
  const std::size_t width = std::max<std::size_t>(1, indent_width);
  return std::string(width - visual_column % width, ' ');
}

PlannedCaretEdit InsertionAt(std::size_t line, std::size_t column, std::string text) {
  const TextPosition at{line, column};
  return PlannedCaretEdit{SelectionRange{at, at}, std::move(text), std::nullopt};
}

PlannedCaretEdit ChangedMiddle(std::size_t first, std::string_view first_line, std::size_t last,
                               std::string_view last_line, std::string_view after) {
  const std::size_t head = util::CommonPrefixBytes(first_line, after);
  const std::size_t tail =
      util::CommonSuffixBytes(first == last ? last_line.substr(head) : last_line, after.substr(head));
  return PlannedCaretEdit{
      SelectionRange{TextPosition{first, head}, TextPosition{last, last_line.size() - tail}},
      std::string(after.substr(head, after.size() - tail - head)), std::nullopt};
}

TextPosition SiteStart(const MultiCaretSite& site) {
  return site.selection.has_value() ? site.selection->start : site.position;
}

TextPosition SiteEnd(const MultiCaretSite& site) {
  return site.selection.has_value() ? site.selection->end : site.position;
}

std::size_t SitesLinkedByTheirLines(std::span<const MultiCaretSite> carets, std::size_t first) {
  std::size_t end = first + 1;
  while (end < carets.size() && SiteEnd(carets[end - 1]).line == SiteStart(carets[end]).line) {
    ++end;
  }
  return end - first;
}

template <typename Clamp, typename LineText, typename TabInTurn>
void TabSitesSharingALineInTurn(std::vector<MultiCaretSite>& carets,
                                std::vector<std::optional<PlannedCaretEdit>>& planned, const Clamp& clamp,
                                const LineText& line_text, const TabInTurn& tab_in_turn) {
  std::vector<MultiCaretSite> in_turn_carets;
  std::vector<std::optional<PlannedCaretEdit>> in_turn_plans;
  for (std::size_t first = 0; first < carets.size();) {
    const std::size_t together = SitesLinkedByTheirLines(carets, first);
    if (together < 2) {
      in_turn_carets.push_back(carets[first]);
      in_turn_plans.push_back(std::move(planned[first]));
      ++first;
      continue;
    }
    std::vector<SelectionRange> sites;
    for (std::size_t site = first; site < first + together; ++site) {
      sites.push_back(SelectionRange{clamp(SiteStart(carets[site])), clamp(SiteEnd(carets[site]))});
    }
    const std::size_t line = sites.front().start.line;
    const std::size_t last_line = sites.back().end.line;
    std::vector<std::size_t> landed;
    const std::string after = tab_in_turn(std::move(sites), landed);
    for (std::size_t site = first; site < first + together; ++site) {
      in_turn_carets.push_back(carets[site]);
      in_turn_plans.push_back(InsertionAt(line, landed[site - first], {}));
    }
    const std::string first_text = line_text(line);
    PlannedCaretEdit edit = ChangedMiddle(line, first_text, last_line, line_text(last_line), after);
    in_turn_carets.push_back(
        MultiCaretSite{.position = edit.removed.start, .selection = std::nullopt, .edit_only = true});
    in_turn_plans.push_back(std::move(edit));
    first += together;
  }
  carets = std::move(in_turn_carets);
  planned = std::move(in_turn_plans);
}

template <typename IsPrimary>
void MergeOverlappingRemovals(std::vector<MultiCaretSite>& carets,
                              std::vector<std::optional<PlannedCaretEdit>>& planned,
                              const IsPrimary& is_primary) {
  std::vector<MultiCaretSite> merged_carets;
  std::vector<std::optional<PlannedCaretEdit>> merged_plans;
  merged_carets.reserve(carets.size());
  merged_plans.reserve(planned.size());
  for (std::size_t i = 0; i < carets.size(); ++i) {
    MultiCaretSite site = carets[i];
    std::optional<PlannedCaretEdit> plan = std::move(planned[i]);
    while (RemovesOnly(plan) && !merged_plans.empty() && RemovesOnly(merged_plans.back()) &&
           RangesOverlap(merged_plans.back()->removed, plan->removed)) {
      const SelectionRange& earlier = merged_plans.back()->removed;
      plan->removed.start = std::min(earlier.start, plan->removed.start, detail::PositionLess);
      plan->removed.end = std::max(earlier.end, plan->removed.end, detail::PositionLess);
      if (is_primary(merged_carets.back())) {
        site = merged_carets.back();
      }
      merged_carets.pop_back();
      merged_plans.pop_back();
    }
    merged_carets.push_back(site);
    merged_plans.push_back(std::move(plan));
  }
  carets = std::move(merged_carets);
  planned = std::move(merged_plans);
}

}

bool TextViewport::MultiCaretSelectionsOverlap() const {
  std::vector<SelectionRange> ranges;
  ranges.reserve(secondary_carets_.size() + 1);
  const TextPosition primary{cursor_line_, cursor_column_};
  ranges.push_back(selection_range().value_or(SelectionRange{primary, primary}));
  for (const SecondaryCaret& secondary : secondary_carets_) {
    const std::optional<SelectionRange> selection =
        detail::SelectionRangeForSecondaryCaret(secondary.position, secondary.selection_anchor);
    ranges.push_back(selection.value_or(SelectionRange{secondary.position, secondary.position}));
  }
  std::sort(ranges.begin(), ranges.end(), [](const SelectionRange& lhs, const SelectionRange& rhs) {
    if (detail::PositionLess(lhs.start, rhs.start)) {
      return true;
    }
    if (detail::PositionLess(rhs.start, lhs.start)) {
      return false;
    }
    return detail::PositionLess(lhs.end, rhs.end);
  });
  ranges.erase(std::unique(ranges.begin(), ranges.end(),
                           [](const SelectionRange& lhs, const SelectionRange& rhs) {
                             return lhs.start == rhs.start && lhs.end == rhs.end;
                           }),
               ranges.end());
  for (std::size_t i = 1; i < ranges.size(); ++i) {
    if (ranges[i].start == ranges[i - 1].start ||
        detail::PositionLess(ranges[i].start, ranges[i - 1].end)) {
      return true;
    }
  }
  return false;
}

CoalesceHint TextViewport::MultiCaretCoalesceHint(MultiCaretEditKind kind, std::string_view text) {
  switch (kind) {
    case MultiCaretEditKind::Insert: {
      const auto code_points = std::count_if(text.begin(), text.end(), [](char c) {
        return (static_cast<unsigned char>(c) & 0xC0u) != 0x80u;
      });
      if (code_points != 1 || text == "\n" || text == "\t") {
        return {};
      }
      return CoalesceHint{.kind = CoalesceKind::Insert, .changed_is_space = text == " "};
    }
    case MultiCaretEditKind::Backspace:
      return CoalesceHint{.kind = CoalesceKind::DeleteBackward};
    case MultiCaretEditKind::DeleteForward:
      return CoalesceHint{.kind = CoalesceKind::DeleteForward};
    case MultiCaretEditKind::Paste:
    case MultiCaretEditKind::SoftTab:
    case MultiCaretEditKind::DeleteWordBackward:
    case MultiCaretEditKind::DeleteWordForward:
      break;
  }
  return {};
}

bool TextViewport::ApplyMultiCaretInsert(std::string_view text, bool record_undo) {
  return ApplyMultiCaretEdit(MultiCaretEditKind::Insert, text, record_undo);
}

bool TextViewport::ApplyMultiCaretBackspace(bool record_undo) {
  return ApplyMultiCaretEdit(MultiCaretEditKind::Backspace, "", record_undo);
}

bool TextViewport::ApplyMultiCaretDeleteForward(bool record_undo) {
  return ApplyMultiCaretEdit(MultiCaretEditKind::DeleteForward, "", record_undo);
}

ReversibleLineMoves TextViewport::LineMovesOfSites(std::span<const detail::MultiCaretRemapSite> sites_bottom_last) {
  ReversibleLineMoves moves;
  for (std::size_t i = sites_bottom_last.size(); i-- > 0;) {
    const detail::MultiCaretRemapSite& site = sites_bottom_last[i];
    if (site.has_edit) {
      moves.AppendEdit(site.removed, site.shape.inserted_newlines, site.shape.last_segment_cols);
    }
  }
  return moves;
}

void TextViewport::RecordLineMovesOfSites(HistoryEntry& aggregate,
                                          std::span<const detail::MultiCaretRemapSite> sites_bottom_last,
                                          std::uint64_t base_revision) {
  if (!aggregate.is_multi_range() &&
      std::ranges::count_if(sites_bottom_last, &detail::MultiCaretRemapSite::has_edit) <= 1) {
    SetLastAppliedEditFromEntry(aggregate, true, base_revision);
    return;
  }
  RecordLineMoves(aggregate, LineMovesOfSites(sites_bottom_last));
}

void TextViewport::CommitSiteEdits(detail::DisjointEditCapture& capture, const ViewState& before_state,
                                   std::span<const detail::MultiCaretRemapSite> sites_bottom_last,
                                   std::uint64_t base_revision, const std::optional<CoalesceHint>& undo_as) {
  document_->placeholder = false;
  document_->dirty = true;
  HistoryEntry aggregate = capture.Build(before_state, CaptureViewState());
  RecordLineMovesOfSites(aggregate, sites_bottom_last, base_revision);
  if (undo_as.has_value()) {
    PushHistoryEntry(std::move(aggregate), *undo_as);
  } else {
    document_->undo_history.ClearRedo();
  }
}

void TextViewport::RecordLineMoves(HistoryEntry& aggregate, ReversibleLineMoves moves) {
  aggregate.site_line_moves = std::move(moves);
  ClearLastAppliedEdit();
  last_applied_line_moves_ = aggregate.site_line_moves.forward;
  last_applied_edit_revision_ = document_->content_revision;
}

bool TextViewport::TabsNestListItems(MultiCaretEditKind kind, std::string_view insert_text) const {
  const LanguageContractView& contract = language_contract_view();
  return contract.smart_indent_enabled && contract.continues_lists &&
         (kind == MultiCaretEditKind::SoftTab || (kind == MultiCaretEditKind::Insert && insert_text == "\t"));
}

std::string TextViewport::TabSitesInTurn(std::vector<SelectionRange> sites, std::vector<std::size_t>& landed,
                                         bool soft_tab) const {
  const std::string step = ListIndentStep();
  std::size_t line = sites.back().end.line;
  std::string text = document_->lines[line];
  const auto line_at = [&](std::size_t at) {
    return at == line ? std::string_view(text) : std::string_view(document_->lines[at]);
  };
  landed.assign(sites.size(), 0);
  bool joins_the_site_after = false;
  for (std::size_t site = sites.size(); site-- > 0;) {
    const auto [start, end] = sites[site];
    const bool joined = joins_the_site_after;
    joins_the_site_after = site > 0 && sites[site - 1].start == start && sites[site - 1].end == end;
    if (joined) {
      landed[site] = landed[site + 1];
      continue;
    }
    const std::optional<MarkdownListPrefix> nest =
        start == end ? NestMarkdownListItem(line_at, line, start.column, step) : std::nullopt;
    if (nest.has_value()) {
      const ListNestParts parts =
          ListNestParts::Of(std::string_view(text).substr(0, nest->replace_to), nest->text, step.size());
      for (std::size_t earlier = 0; earlier < site; ++earlier) {
        for (TextPosition* position : {&sites[earlier].start, &sites[earlier].end}) {
          position->column = position->line == line ? parts.Moved(position->column) : position->column;
        }
      }
      landed[site] = nest->text.size();
      text.replace(0, nest->replace_to, nest->text);
    } else {
      std::string kept = std::string(line_at(start.line).substr(0, start.column));
      kept += soft_tab ? SoftTabText(TextLayout::VisualColumnForTextColumn(kept, start.column, tab_size_), indent_width_)
                       : std::string("\t");
      landed[site] = kept.size();
      line = start.line;
      text = kept.append(text, end.column, std::string::npos);
    }
    for (std::size_t later = site + 1; later < sites.size(); ++later) {
      landed[later] = landed[later] - end.column + landed[site];
    }
  }
  return text;
}

bool TextViewport::ApplyMultiCaretEdit(MultiCaretEditKind kind, std::string_view insert_text,
                                       bool record_undo,
                                       const std::vector<std::string>* per_caret_insert) {
  if (!AdmitsEdit()) {
    return false;
  }
  ClearLastAppliedEdit();
  EnsureDocument();
  if (document_->lines.empty()) {
    document_->lines.PushBackLine("");
  }

  std::vector<MultiCaretSite> carets;
  carets.reserve(secondary_carets_.size() + 1);
  for (const SecondaryCaret& secondary : secondary_carets_) {
    carets.push_back(
        {secondary.position, NormalizedSelection(secondary.position, secondary.selection_anchor)});
  }
  const TextPosition primary_caret{cursor_line_, cursor_column_};
  carets.push_back({primary_caret, NormalizedSelection(primary_caret, selection_anchor_)});
  std::sort(carets.begin(), carets.end(), [&](const MultiCaretSite& lhs, const MultiCaretSite& rhs) {
    const TextPosition lhs_start = SiteStart(lhs);
    const TextPosition rhs_start = SiteStart(rhs);
    if (detail::PositionLess(lhs_start, rhs_start)) {
      return true;
    }
    if (detail::PositionLess(rhs_start, lhs_start)) {
      return false;
    }
    return detail::PositionLess(SiteEnd(lhs), SiteEnd(rhs));
  });
  carets.erase(std::unique(carets.begin(), carets.end(),
                           [](const MultiCaretSite& lhs, const MultiCaretSite& rhs) {
                             if (!(lhs.position == rhs.position)) {
                               return false;
                             }
                             if (lhs.selection.has_value() != rhs.selection.has_value()) {
                               return false;
                             }
                             return !lhs.selection.has_value() ||
                                    (lhs.selection->start == rhs.selection->start &&
                                     lhs.selection->end == rhs.selection->end);
                           }),
               carets.end());
  if (carets.empty()) {
    return false;
  }

  if (MultiCaretSelectionsOverlap()) {
    return false;
  }

  const auto clamp_position = [&](TextPosition position) -> TextPosition {
    position.line = std::min(position.line, document_->lines.size() - 1);
    position.column = TextLayout::ClampTextColumn(document_->lines[position.line], position.column);
    return position;
  };

  const auto soft_tab_at = [&](std::size_t line, std::size_t column) {
    return SoftTabText(VisualColumnAt(line, column), indent_width_);
  };

  const auto plan_list_nest = [&](std::size_t line, std::size_t column) -> std::optional<PlannedCaretEdit> {
    std::string prefix;
    if (const std::optional<SelectionRange> nest = ListNestRange(line, column, prefix)) {
      return PlannedCaretEdit{*nest, std::move(prefix), std::nullopt};
    }
    return std::nullopt;
  };

  const auto plan_edit = [&](std::size_t line, std::size_t column,
                             const std::optional<SelectionRange>& selection,
                             std::string_view caret_insert)
      -> std::optional<PlannedCaretEdit> {
    if (selection.has_value()) {
      const SelectionRange removed{clamp_position(selection->start),
                                   clamp_position(selection->end)};
      if (kind == MultiCaretEditKind::SoftTab) {
        return PlannedCaretEdit{removed, soft_tab_at(removed.start.line, removed.start.column),
                                std::nullopt};
      }
      if (kind == MultiCaretEditKind::Insert) {
        if (caret_insert == "\n") {
          return PlannedCaretEdit{
              removed, "\n" + AutoIndentForNewline(removed.start.line, removed.start.column),
              std::nullopt};
        }
      }
      return PlannedCaretEdit{removed, std::string(caret_insert), std::nullopt};
    }
    const SelectionRange at_caret{TextPosition{line, column}, TextPosition{line, column}};
    switch (kind) {
      case MultiCaretEditKind::SoftTab:
        if (std::optional<PlannedCaretEdit> nest = plan_list_nest(line, column)) {
          return nest;
        }
        return PlannedCaretEdit{at_caret, soft_tab_at(line, column), std::nullopt};
      case MultiCaretEditKind::Paste:
        return PlannedCaretEdit{at_caret, std::string(caret_insert), std::nullopt};
      case MultiCaretEditKind::Insert: {
        if (caret_insert == "\t") {
          if (std::optional<PlannedCaretEdit> nest = plan_list_nest(line, column)) {
            return nest;
          }
        }
        if (caret_insert == "\n") {
          std::string list_text;
          if (const std::optional<SelectionRange> list = ListContinuationRange(line, column, list_text)) {
            return PlannedCaretEdit{*list, std::move(list_text), std::nullopt};
          }
          if (std::optional<NewlineBraceSplit> split = ComputeNewlineBraceSplit(line, column);
              split.has_value()) {
            return PlannedCaretEdit{at_caret, std::move(split->text),
                                    TextPosition{line + 1, split->inner_indent.size()}};
          }
          return PlannedCaretEdit{at_caret, "\n" + AutoIndentForNewline(line, column), std::nullopt};
        }
        return PlannedCaretEdit{at_caret, std::string(caret_insert), std::nullopt};
      }
      case MultiCaretEditKind::Backspace: {
        if (column > 0) {
          const std::size_t erase_start =
              IndentStopBackspaceStart(line, column)
                  .value_or(TextLayout::PreviousTextColumn(document_->lines[line], column));
          const std::size_t erase_end =
              CaretSitsInsideAutoClosedPair(line, column) ? column + 1 : column;
          return PlannedCaretEdit{
              SelectionRange{TextPosition{line, erase_start}, TextPosition{line, erase_end}}, "",
              std::nullopt};
        }
        if (line > 0) {
          return PlannedCaretEdit{
              SelectionRange{TextPosition{line - 1, document_->lines[line - 1].size()},
                             TextPosition{line, 0}},
              "", std::nullopt};
        }
        return std::nullopt;
      }
      case MultiCaretEditKind::DeleteForward: {
        if (column < document_->lines[line].size()) {
          const std::size_t erase_end =
              TextLayout::NextTextColumn(document_->lines[line], column);
          return PlannedCaretEdit{
              SelectionRange{TextPosition{line, column}, TextPosition{line, erase_end}}, "",
              std::nullopt};
        }
        if (line + 1 < document_->lines.size()) {
          return PlannedCaretEdit{
              SelectionRange{TextPosition{line, column}, TextPosition{line + 1, 0}}, "",
              std::nullopt};
        }
        return std::nullopt;
      }
      case MultiCaretEditKind::DeleteWordBackward:
      case MultiCaretEditKind::DeleteWordForward: {
        const int direction = kind == MultiCaretEditKind::DeleteWordBackward ? -1 : 1;
        const TextPosition caret{line, column};
        const TextPosition target = WordTargetForCaret(caret, direction, true);
        if (target.line == caret.line && target.column == caret.column) {
          return std::nullopt;
        }
        return PlannedCaretEdit{direction < 0 ? SelectionRange{target, caret}
                                              : SelectionRange{caret, target},
                                "", std::nullopt};
      }
    }
    return std::nullopt;
  };

  const bool distribute = per_caret_insert != nullptr &&
                          kind == MultiCaretEditKind::Paste &&
                          per_caret_insert->size() == carets.size();

  std::vector<std::optional<PlannedCaretEdit>> planned;
  planned.reserve(carets.size());
  bool has_candidate_edit = false;
  for (std::size_t caret_index = 0; caret_index < carets.size(); ++caret_index) {
    const MultiCaretSite& caret = carets[caret_index];
    const std::size_t line = std::min(caret.position.line, document_->lines.size() - 1);
    const std::size_t column =
        TextLayout::ClampTextColumn(document_->lines[line], caret.position.column);
    const std::string_view caret_insert =
        distribute ? std::string_view((*per_caret_insert)[caret_index]) : insert_text;
    std::optional<PlannedCaretEdit> edit = plan_edit(line, column, caret.selection, caret_insert);
    if (edit.has_value()) {
      has_candidate_edit = true;
    }
    planned.push_back(std::move(edit));
  }
  if (!has_candidate_edit) {
    return false;
  }

  const TextPosition primary_before{cursor_line_, cursor_column_};
  const std::optional<SelectionRange> primary_selection =
      NormalizedSelection(primary_before, selection_anchor_);
  const auto is_primary = [&](const MultiCaretSite& site) {
    if (site.edit_only || !(site.position == primary_before) ||
        site.selection.has_value() != primary_selection.has_value()) {
      return false;
    }
    return !site.selection.has_value() ||
           (site.selection->start == primary_selection->start && site.selection->end == primary_selection->end);
  };
  MergeOverlappingRemovals(carets, planned, is_primary);
  if (TabsNestListItems(kind, insert_text)) {
    TabSitesSharingALineInTurn(
        carets, planned, clamp_position, [&](std::size_t line) { return std::string(document_->lines[line]); },
        [&](std::vector<SelectionRange> sites, std::vector<std::size_t>& landed) {
          return TabSitesInTurn(std::move(sites), landed, kind == MultiCaretEditKind::SoftTab);
        });
  }

  detail::DisjointEditCapture capture(document_->lines);
  {
    std::vector<std::optional<detail::DisjointEditCapture::LineRange>> site_lines(planned.size());
    for (std::size_t i = 0; i < planned.size(); ++i) {
      if (const std::optional<PlannedCaretEdit>& plan = planned[i]; plan.has_value()) {
        site_lines[i] = detail::DisjointEditCapture::LineRange{.first = plan->removed.start.line,
                                                               .last = plan->removed.end.line};
      }
    }
    capture.PlanFootprints(site_lines);
  }

  const ViewState before_state = CaptureViewState();
  const std::size_t primary_index =
      static_cast<std::size_t>(std::find_if(carets.begin(), carets.end(), is_primary) - carets.begin());
  std::vector<detail::MultiCaretRemapSite> sites(carets.size());
  bool changed = false;
  bool collapsed_no_op = false;
  const std::uint64_t edit_base_revision = document_->content_revision;
  std::optional<MultiSiteEdit> multi_site_edit;
  multi_site_edit.emplace(*this);
  for (std::size_t i = carets.size(); i-- > 0;) {
    capture.EnterSite(i);
    const std::size_t line = std::min(carets[i].position.line, document_->lines.size() - 1);
    const std::size_t column =
        TextLayout::ClampTextColumn(document_->lines[line], carets[i].position.column);
    const std::optional<PlannedCaretEdit>& plan = planned[i];
    if (!plan.has_value()) {
      sites[i] = detail::MultiCaretRemapSite{.landed = TextPosition{line, column}};
      capture.LeaveSite(i);
      continue;
    }
    std::optional<HistoryEntry> entry = BuildRangeHistoryEntry(plan->removed, plan->replacement);
    if (!entry.has_value()) {
      const detail::ReplacementShape shape = detail::ComputeReplacementShape(plan->replacement);
      sites[i] = detail::MultiCaretRemapSite{
          .landed = TextPosition{plan->removed.start.line + shape.inserted_newlines,
                                 shape.inserted_newlines == 0 ? plan->removed.start.column + shape.last_segment_cols
                                                              : shape.last_segment_cols}};
      collapsed_no_op = true;
    } else {
      changed = true;
      ApplyHistoryEntry(*entry, true);
      const TextPosition landed = plan->landed_override.value_or(
          TextPosition{entry->after_state.cursor_line, entry->after_state.cursor_column});
      sites[i] = detail::MultiCaretRemapSite{.landed = landed,
                                             .has_edit = true,
                                             .removed = plan->removed,
                                             .shape = detail::ComputeReplacementShape(plan->replacement)};
    }
    capture.LeaveSite(i);
  }
  multi_site_edit.reset();

  if (!changed && !collapsed_no_op) {
    return false;
  }

  detail::ResolveMultiCaretRemapSites(sites);

  TextPosition primary_after = primary_before;
  std::vector<TextPosition> updated_secondary_carets;
  updated_secondary_carets.reserve(sites.size());
  for (std::size_t i = 0; i < sites.size(); ++i) {
    if (i == primary_index) {
      primary_after = sites[i].landed;
    } else if (!carets[i].edit_only) {
      updated_secondary_carets.push_back(sites[i].landed);
    }
  }

  cursor_line_ = primary_after.line;
  cursor_column_ = primary_after.column;
  SetSecondaryCarets(std::move(updated_secondary_carets));
  preferred_column_ = PreferredColumnForCaret(TextPosition{cursor_line_, cursor_column_});
  selection_anchor_.reset();
  if (!changed) {
    EnsureCursorVisible();
    return false;
  }
  EnsureCursorVisible();
  CommitSiteEdits(capture, before_state, sites, edit_base_revision,
                  record_undo ? std::optional(MultiCaretCoalesceHint(kind, insert_text)) : std::nullopt);
  return true;
}

namespace {

std::vector<MultiCaretSite> CollectSortedCaretSites(
    const TextPosition& primary, const std::optional<TextPosition>& primary_anchor,
    const std::vector<TextViewportUndoHistory::SecondaryCaret>& secondaries) {
  std::vector<MultiCaretSite> carets;
  carets.reserve(secondaries.size() + 1);
  for (const TextViewportUndoHistory::SecondaryCaret& secondary : secondaries) {
    carets.push_back(
        {secondary.position, NormalizedSelection(secondary.position, secondary.selection_anchor)});
  }
  carets.push_back({primary, NormalizedSelection(primary, primary_anchor)});
  std::sort(carets.begin(), carets.end(), [](const MultiCaretSite& lhs, const MultiCaretSite& rhs) {
    return detail::PositionLess(lhs.position, rhs.position);
  });
  carets.erase(std::unique(carets.begin(), carets.end(),
                           [](const MultiCaretSite& lhs, const MultiCaretSite& rhs) {
                             return lhs.position == rhs.position;
                           }),
               carets.end());
  return carets;
}

}

std::optional<std::string> TextViewport::MultiCaretSelectedText() const {
  if (secondary_carets_.empty()) {
    return std::nullopt;
  }
  const std::vector<MultiCaretSite> carets = CollectSortedCaretSites(
      TextPosition{cursor_line_, cursor_column_}, selection_anchor_, secondary_carets_);
  for (const MultiCaretSite& caret : carets) {
    if (!caret.selection.has_value()) {
      return std::nullopt;
    }
  }
  std::string out;
  for (std::size_t i = 0; i < carets.size(); ++i) {
    if (i != 0) {
      out.push_back('\n');
    }
    out += TextInRange(*carets[i].selection);
  }
  return out;
}

bool TextViewport::DeleteMultiCaretSelections(bool record_undo) {
  return ApplyMultiCaretEdit(MultiCaretEditKind::Backspace, "", record_undo);
}

bool TextViewport::ApplyMultiCaretSoftTab(bool record_undo) {
  return ApplyMultiCaretEdit(MultiCaretEditKind::SoftTab, "", record_undo);
}

bool TextViewport::PasteText(std::string_view text, bool record_undo) {
  SyncCaretsIfDocumentChangedElsewhere();

  if (!has_multiple_carets()) {
    return InsertLiteralText(text, record_undo);
  }
  std::string_view lines = text;
  if (lines.ends_with('\n')) {
    lines.remove_suffix(1);
  }
  if (lines.ends_with('\r')) {
    lines.remove_suffix(1);
  }
  std::vector<std::string> parts;
  std::size_t start = 0;
  for (std::size_t i = 0; i <= lines.size(); ++i) {
    if (i == lines.size() || lines[i] == '\n') {
      std::string_view line = lines.substr(start, i - start);
      if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
      }
      parts.emplace_back(line);
      start = i + 1;
    }
  }
  if (parts.size() == secondary_carets_.size() + 1) {
    return ApplyMultiCaretEdit(MultiCaretEditKind::Paste, text, record_undo, &parts);
  }
  return InsertLiteralText(text, record_undo);
}

bool TextViewport::InsertLiteralText(std::string_view text, bool record_undo) {
  SyncCaretsIfDocumentChangedElsewhere();

  if (text.empty()) {
    return false;
  }
  if (has_multiple_carets()) {
    return ApplyMultiCaretEdit(MultiCaretEditKind::Paste, text, record_undo);
  }
  const TextPosition caret{cursor_line_, cursor_column_};
  return ApplyRangeEdit(selection_range().value_or(SelectionRange{caret, caret}), text, record_undo);
}


bool TextViewport::AddCaretVertical(int delta) {
  SyncCaretsIfDocumentChangedElsewhere();

  if (document_->lines.empty() || delta == 0) {
    return false;
  }
  document_->undo_history.NotifyCursorMoved();

  struct Seed {
    TextPosition position;
    std::size_t preferred_column;
    WrapRowAffinity affinity;
  };
  std::vector<Seed> seeds;
  seeds.reserve(secondary_carets_.size() + 1);
  seeds.push_back(Seed{TextPosition{cursor_line_, cursor_column_}, preferred_column_,
                       EffectiveCaretAffinity()});
  for (const SecondaryCaret& caret : secondary_carets_) {
    seeds.push_back(Seed{caret.position, caret.preferred_column, caret.wrap_affinity});
  }

  std::vector<Seed> added;
  added.reserve(seeds.size());
  for (const Seed& seed : seeds) {
    Seed next = seed;
    AdvanceCaretVertical(next.position, next.preferred_column, next.affinity, delta,
                         VerticalEdgePolicy::kClamp);
    if (!(next.position == seed.position)) {
      added.push_back(next);
    }
  }
  if (added.empty()) {
    return false;
  }

  const auto farther = [delta](const Seed& lhs, const Seed& rhs) {
    return delta > 0 ? detail::PositionLess(lhs.position, rhs.position)
                     : detail::PositionLess(rhs.position, lhs.position);
  };
  const Seed& lead = *std::max_element(added.begin(), added.end(), farther);

  std::vector<SecondaryCaret> others;
  others.reserve(seeds.size() + added.size());
  for (const std::vector<Seed>& from : {std::cref(seeds), std::cref(added)}) {
    for (const Seed& seed : from) {
      if (!(seed.position == lead.position)) {
        others.push_back(SecondaryCaret{.position = seed.position,
                                        .preferred_column = seed.preferred_column,
                                        .selection_anchor = std::nullopt,
                                        .wrap_affinity = seed.affinity});
      }
    }
  }

  selection_anchor_.reset();
  PlacePrimaryCaret(lead.position.line, lead.position.column, false,
                    lead.affinity);
  preferred_column_ = lead.preferred_column;
  secondary_carets_ = std::move(others);
  DedupeSecondaryCaretsAgainstPrimary();
  EnsureCursorVisible();
  return true;
}

bool TextViewport::AddCaretsAtSelectedLineEnds() {
  SyncCaretsIfDocumentChangedElsewhere();

  if (document_->lines.empty()) {
    return false;
  }
  document_->undo_history.NotifyCursorMoved();

  std::size_t first = cursor_line_;
  std::size_t last = cursor_line_;
  if (const auto selection = selection_range(); selection.has_value()) {
    first = selection->start.line;
    last = selection->end.line;
    if (last > first && selection->end.column == 0) {
      --last;
    }
  }
  const std::size_t line_count = document_->lines.size();
  first = std::min(first, line_count - 1);
  last = std::min(last, line_count - 1);

  std::vector<TextPosition> ends;
  ends.reserve(last - first + 1);
  for (std::size_t line = first; line <= last; ++line) {
    ends.push_back(TextPosition{line, document_->lines.LineLength(line)});
  }
  if (ends.empty()) {
    return false;
  }

  selection_anchor_.reset();
  const TextPosition primary = ends.back();
  ends.pop_back();
  PlacePrimaryCaret(primary.line, primary.column);
  SetSecondaryCarets(std::move(ends));
  EnsureCursorVisible();
  return true;
}


bool TextViewport::AnySelectionContains(const TextPosition& position) const {
  const auto within = [&](const SelectionRange& range) {
    const SelectionRange normalized = NormalizeRange(range);
    return !detail::PositionLess(position, normalized.start) &&
           !detail::PositionLess(normalized.end, position);
  };
  if (const auto primary = selection_range(); primary.has_value() && within(*primary)) {
    return true;
  }
  for (const SecondaryCaret& caret : secondary_carets_) {
    if (const auto range = detail::SelectionRangeForSecondaryCaret(caret.position, caret.selection_anchor);
        range.has_value() && within(*range)) {
      return true;
    }
  }
  return false;
}

bool TextViewport::ExpandSelectionToWholeLines() {
  if (document_->lines.empty()) {
    return false;
  }
  document_->undo_history.NotifyCursorMoved();
  const std::size_t line_count = document_->lines.size();

  const auto whole_lines = [&](std::size_t first, std::size_t last) {
    first = std::min(first, line_count - 1);
    last = std::min(last, line_count - 1);
    return last + 1 < line_count
               ? SelectionRange{TextPosition{first, 0}, TextPosition{last + 1, 0}}
               : SelectionRange{TextPosition{first, 0},
                                TextPosition{last, document_->lines.LineLength(last)}};
  };
  const auto expand = [&](const std::optional<SelectionRange>& selection,
                          const TextPosition& caret) {
    if (!selection.has_value()) {
      return whole_lines(caret.line, caret.line);
    }
    const SelectionRange range = NormalizeRange(*selection);
    return whole_lines(range.start.line, range.end.line);
  };

  std::vector<SelectionRange> ranges;
  ranges.reserve(secondary_carets_.size() + 1);
  ranges.push_back(expand(selection_range(), TextPosition{cursor_line_, cursor_column_}));
  for (const SecondaryCaret& caret : secondary_carets_) {
    ranges.push_back(expand(
        detail::SelectionRangeForSecondaryCaret(caret.position, caret.selection_anchor),
        caret.position));
  }

  std::sort(ranges.begin(), ranges.end(), [](const SelectionRange& a, const SelectionRange& b) {
    return detail::PositionLess(a.start, b.start);
  });
  std::vector<SelectionRange> merged;
  for (const SelectionRange& range : ranges) {
    if (!merged.empty() && !detail::PositionLess(merged.back().end, range.start)) {
      if (detail::PositionLess(merged.back().end, range.end)) {
        merged.back().end = range.end;
      }
      continue;
    }
    merged.push_back(range);
  }

  const TextPosition previous{cursor_line_, cursor_column_};
  std::size_t primary_index = 0;
  for (std::size_t i = 0; i < merged.size(); ++i) {
    if (!detail::PositionLess(previous, merged[i].start) &&
        !detail::PositionLess(merged[i].end, previous)) {
      primary_index = i;
      break;
    }
  }
  const SelectionRange primary = merged[primary_index];
  merged.erase(merged.begin() + static_cast<std::ptrdiff_t>(primary_index));

  MoveCursorTo(primary.start.line, primary.start.column, false);
  MoveCursorTo(primary.end.line, primary.end.column, true);
  SetSecondaryCaretsWithRanges(merged);
  EnsureCursorVisible();
  return true;
}

}

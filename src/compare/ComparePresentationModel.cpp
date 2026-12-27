#include "compare/ComparePresentationModel.h"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

#include "util/StringUtil.h"
#include "util/TextSeparators.h"

namespace microide::compare {

namespace {

void AppendMetadataSummary(const CompareSemanticFileMetadata& semantic, std::string& out) {
  const auto separate = [&out] {
    if (!out.empty()) {
      out += util::kFactSeparator;
    }
  };
  switch (semantic.file_kind) {
    case CompareSemanticFileKind::Binary:
      out += "Binary file";
      break;
    case CompareSemanticFileKind::Submodule:
      out += "Submodule";
      if (semantic.submodule_pointer_changed) {
        out += " (";
        out += semantic.old_submodule_oid;
        out += util::kDirectionArrow;
        out += semantic.new_submodule_oid;
        out += ')';
      }
      break;
    case CompareSemanticFileKind::Text:
    default:
      break;
  }
  if (semantic.renamed) {
    separate();
    out += "Renamed ";
    out += semantic.old_path.generic_string();
    out += util::kDirectionArrow;
    out += semantic.new_path.generic_string();
  }
  if (semantic.mode_changed) {
    separate();
    out += "Mode ";
    out += semantic.old_executable ? "executable" : "non-executable";
    out += util::kDirectionArrow;
    out += semantic.new_executable ? "executable" : "non-executable";
  }
  if (semantic.line_ending_only) {
    separate();
    out += "Line endings only";
  }
}

bool RowIsChanged(const CompareRow& row) {
  return row.kind != CompareRowKind::Unchanged;
}

ComparePresentationRow& ClaimRow(ComparePresentationModel& presentation, std::size_t& cursor) {
  if (cursor == presentation.rows.size()) {
    presentation.rows.emplace_back();
  }
  ComparePresentationRow& row = presentation.rows[cursor];
  ++cursor;
  row.kind = ComparePresentationRowKind::Model;
  row.model_row_index = 0;
  row.summary_text.clear();
  row.display_summary_text.clear();
  row.hunk_index = -1;
  row.collapsed_line_count = 0;
  row.collapsed_run_start_model_row = 0;
  row.collapsed_run_length = 0;
  row.context_above = false;
  row.previous_hunk_index = -1;
  row.next_hunk_index = -1;
  row.review_marker_label.clear();
  row.has_review_note = false;
  return row;
}

struct NoteAnchor {
  std::size_t row = 0;
  int note = 0;
  int line = 0;
  auto operator<=>(const NoteAnchor&) const = default;
};

BranchReviewPlaceOfGoneChange AnchorOfDetachedNote(const CompareModel& model, const BranchReviewNote& detached) {
  return detached.hunk_identity.has_value() ? PlaceOfGoneChange(model, *detached.hunk_identity)
                                            : BranchReviewPlaceOfGoneChange{};
}

std::vector<NoteAnchor> NoteAnchorsOf(const CompareModel& model, const ComparePresentationOptions& options) {
  std::vector<NoteAnchor> anchors;
  if (options.detached_notes != nullptr) {
    for (std::size_t i = 0; i < options.detached_notes->size(); ++i) {
      const BranchReviewPlaceOfGoneChange place = AnchorOfDetachedNote(model, (*options.detached_notes)[i]);
      if (place.row.has_value()) {
        anchors.push_back(NoteAnchor{.row = *place.row, .note = CompareDetachedNoteHunk(i), .line = place.new_line});
      }
    }
  }
  if (options.line_notes != nullptr) {
    anchors.reserve(anchors.size() + options.line_notes->size());
    for (std::size_t i = 0; i < options.line_notes->size(); ++i) {
      const BranchReviewLineNotePlacement& placed = (*options.line_notes)[i];
      if (placed.hunk >= model.hunks.size()) {
        continue;
      }
      const CompareHunk& hunk = model.hunks[placed.hunk];
      const std::optional<std::size_t> row = BranchReviewHunkSideRow(
          model, hunk, placed.span.side, placed.span.first_offset + placed.span.line_count - 1);
      anchors.push_back(NoteAnchor{.row = row.value_or(static_cast<std::size_t>(std::max(0, hunk.end_row))),
                                   .note = CompareLineNoteHunk(i)});
    }
  }
  std::ranges::sort(anchors);
  return anchors;
}

ComparePresentationRow& ClaimDetachedNote(ComparePresentationModel& presentation, std::size_t& cursor,
                                          std::size_t index, const BranchReviewNote& detached, int line) {
  ComparePresentationRow& note = ClaimRow(presentation, cursor);
  note.kind = ComparePresentationRowKind::ReviewNote;
  note.hunk_index = CompareDetachedNoteHunk(index);
  note.summary_text.assign("line ");
  util::AppendUnsigned(note.summary_text, static_cast<std::size_t>(std::max(0, line)));
  note.summary_text += ": ";
  note.summary_text += detached.text;
  return note;
}

void FinishPresentationRows(ComparePresentationModel& presentation, std::size_t cursor) {
  presentation.rows.resize(cursor);
  for (ComparePresentationRow& row : presentation.rows) {
    ComposeComparePresentationDisplaySummary(row);
  }
}

}

ComparePresentationCollapsedRunState* FindCollapsedRunState(
    std::vector<ComparePresentationCollapsedRunState>& collapsed_runs,
    std::size_t run_start_model_row,
    std::size_t run_length) {
  for (ComparePresentationCollapsedRunState& state : collapsed_runs) {
    if (state.run_start_model_row == run_start_model_row && state.run_length == run_length) {
      return &state;
    }
  }
  return nullptr;
}

const ComparePresentationCollapsedRunState* FindCollapsedRunState(
    const std::vector<ComparePresentationCollapsedRunState>& collapsed_runs,
    std::size_t run_start_model_row,
    std::size_t run_length) {
  for (const ComparePresentationCollapsedRunState& state : collapsed_runs) {
    if (state.run_start_model_row == run_start_model_row && state.run_length == run_length) {
      return &state;
    }
  }
  return nullptr;
}

ComparePresentationModel BuildComparePresentationModel(
    const CompareModel& model,
    const CompareSemanticFileMetadata& semantic,
    const ComparePresentationOptions& options,
    ComparePresentationCollapseState collapse_state) {
  ComparePresentationModel presentation;
  presentation.collapse_state = std::move(collapse_state);
  BuildComparePresentationModelInto(presentation, model, semantic, options);
  return presentation;
}

void BuildComparePresentationModelInto(ComparePresentationModel& presentation,
                                       const CompareModel& model,
                                       const CompareSemanticFileMetadata& semantic,
                                       const ComparePresentationOptions& options) {
  presentation.previous_collapsed_runs.swap(presentation.collapse_state.collapsed_runs);
  presentation.collapse_state.collapsed_runs.clear();
  const std::vector<ComparePresentationCollapsedRunState>& previous_collapsed_runs =
      presentation.previous_collapsed_runs;

  std::size_t cursor = 0;
  {
    ComparePresentationRow& metadata_row = ClaimRow(presentation, cursor);
    AppendMetadataSummary(semantic, metadata_row.summary_text);
    if (metadata_row.summary_text.empty()) {
      --cursor;
    } else {
      metadata_row.kind = ComparePresentationRowKind::Metadata;
    }
  }

  if (!options.file_note.empty()) {
    ComparePresentationRow& note = ClaimRow(presentation, cursor);
    note.kind = ComparePresentationRowKind::ReviewNote;
    note.hunk_index = kCompareFileNoteHunk;
    note.summary_text.assign(options.file_note);
  }
  const bool binary = semantic.file_kind == CompareSemanticFileKind::Binary;
  const std::vector<NoteAnchor> note_anchors =
      binary ? std::vector<NoteAnchor>() : NoteAnchorsOf(model, options);
  if (options.detached_notes != nullptr) {
    for (std::size_t i = 0; i < options.detached_notes->size(); ++i) {
      const BranchReviewNote& detached = (*options.detached_notes)[i];
      if (binary) {
        ClaimDetachedNote(presentation, cursor, i, detached, BranchReviewNoteFirstLine(detached));
      } else if (!AnchorOfDetachedNote(model, detached).row.has_value()) {
        ClaimDetachedNote(presentation, cursor, i, detached, 1);
      }
    }
  }

  if (binary) {
    FinishPresentationRows(presentation, cursor);
    return;
  }

  std::size_t next_note = 0;
  const auto claim_line_notes_through = [&](std::size_t index) {
    while (next_note < note_anchors.size() && note_anchors[next_note].row <= index) {
      const NoteAnchor& anchor = note_anchors[next_note];
      if (IsCompareDetachedNoteHunk(anchor.note)) {
        const std::size_t detached = CompareDetachedNoteIndex(anchor.note);
        ClaimDetachedNote(presentation, cursor, detached, (*options.detached_notes)[detached], anchor.line)
            .model_row_index = anchor.row;
      } else {
        ComparePresentationRow& note = ClaimRow(presentation, cursor);
        note.kind = ComparePresentationRowKind::ReviewNote;
        note.hunk_index = anchor.note;
        note.model_row_index = anchor.row;
        note.summary_text.assign((*options.line_notes)[CompareLineNoteIndex(anchor.note)].text);
      }
      ++next_note;
    }
  };
  const auto a_note_is_anchored_before = [&](std::size_t row) {
    return next_note < note_anchors.size() && note_anchors[next_note].row < row;
  };

  const auto claim_model_row = [&](std::size_t index) {
    ClaimRow(presentation, cursor).model_row_index = index;
    claim_line_notes_through(index);
    const int hunk = model.rows[index].hunk;
    if (hunk < 0 || options.hunk_markers == nullptr || static_cast<std::size_t>(hunk) >= options.hunk_markers->size() ||
        !(*options.hunk_markers)[static_cast<std::size_t>(hunk)].has_note ||
        (index + 1 < model.rows.size() && model.rows[index + 1].hunk == hunk)) {
      return;
    }
    ComparePresentationRow& note = ClaimRow(presentation, cursor);
    note.kind = ComparePresentationRowKind::ReviewNote;
    note.hunk_index = hunk;
    note.model_row_index = index;
    note.summary_text.assign((*options.hunk_markers)[static_cast<std::size_t>(hunk)].note_text);
  };

  std::size_t row_index = 0;
  while (row_index < model.rows.size()) {
    const CompareRow& row = model.rows[row_index];
    if (!RowIsChanged(row)) {
      std::size_t run_start = row_index;
      while (row_index < model.rows.size() && !RowIsChanged(model.rows[row_index])) {
        ++row_index;
      }
      const std::size_t run_length = row_index - run_start;
      const int previous_hunk_index = run_start > 0 ? model.rows[run_start - 1].hunk : -1;
      const int next_hunk_index =
          row_index < model.rows.size() ? model.rows[row_index].hunk : -1;
      ComparePresentationCollapsedRunState collapsed_run_state;
      collapsed_run_state.run_start_model_row = run_start;
      collapsed_run_state.run_length = run_length;
      if (const ComparePresentationCollapsedRunState* previous_state =
              FindCollapsedRunState(previous_collapsed_runs, run_start, run_length);
          previous_state != nullptr) {
        collapsed_run_state.expanded_above = previous_state->expanded_above;
        collapsed_run_state.expanded_below = previous_state->expanded_below;
      }
      const std::size_t expanded_above = collapsed_run_state.expanded_above;
      const std::size_t expanded_below = collapsed_run_state.expanded_below;
      const std::size_t default_prefix =
          previous_hunk_index >= 0 ? std::min(options.context_lines, run_length) : 0;
      const std::size_t default_suffix =
          next_hunk_index >= 0 ? std::min(options.context_lines, run_length) : 0;
      const std::size_t max_prefix = run_length > default_suffix ? run_length - default_suffix : 0;
      const std::size_t visible_prefix =
          std::min(max_prefix, default_prefix + expanded_above);
      const std::size_t max_suffix = run_length - visible_prefix;
      const std::size_t visible_suffix =
          std::min(max_suffix, default_suffix + expanded_below);
      const std::size_t collapsed_count =
          run_length > visible_prefix + visible_suffix
              ? run_length - visible_prefix - visible_suffix
              : 0;

      for (std::size_t i = 0; i < visible_prefix; ++i) {
        claim_model_row(run_start + i);
      }
      if (collapsed_count >= options.collapse_threshold &&
          !a_note_is_anchored_before(run_start + run_length - visible_suffix)) {
        ComparePresentationRow& summary = ClaimRow(presentation, cursor);
        summary.kind = ComparePresentationRowKind::CollapsedContext;
        util::AppendUnsigned(summary.summary_text, collapsed_count);
        summary.summary_text += " unchanged lines hidden";
        summary.collapsed_line_count = static_cast<int>(collapsed_count);
        summary.collapsed_run_start_model_row = run_start;
        summary.collapsed_run_length = run_length;
        summary.context_above = visible_prefix > 0;
        summary.previous_hunk_index = previous_hunk_index;
        summary.next_hunk_index = next_hunk_index;
        if (expanded_above > 0 || expanded_below > 0) {
          presentation.collapse_state.collapsed_runs.push_back(collapsed_run_state);
        }
      } else {
        for (std::size_t i = visible_prefix; i < run_length - visible_suffix; ++i) {
          claim_model_row(run_start + i);
        }
        if (run_length >= options.collapse_threshold &&
            (expanded_above > 0 || expanded_below > 0)) {
          presentation.collapse_state.collapsed_runs.push_back(collapsed_run_state);
        }
      }
      for (std::size_t i = run_length - visible_suffix; i < run_length; ++i) {
        claim_model_row(run_start + i);
      }
      continue;
    }

    claim_model_row(row_index);
    ++row_index;
  }
  claim_line_notes_through(std::numeric_limits<std::size_t>::max());

  FinishPresentationRows(presentation, cursor);
}

void ComposeComparePresentationDisplaySummary(ComparePresentationRow& row) {
  row.display_summary_text.clear();
  if (!row.review_marker_label.empty()) {
    row.display_summary_text.reserve(row.review_marker_label.size() +
                                     row.summary_text.size() + 4);
    row.display_summary_text += '[';
    row.display_summary_text += row.review_marker_label;
    row.display_summary_text += ']';
    if (row.has_review_note) {
      row.display_summary_text += '*';
    }
    row.display_summary_text += ' ';
    row.display_summary_text += row.summary_text;
  } else if (row.has_review_note) {
    row.display_summary_text = "* ";
    row.display_summary_text += row.summary_text;
  } else {
    row.display_summary_text = row.summary_text;
  }
}

std::size_t ComparePresentationRowForModelRow(const ComparePresentationModel& presentation,
                                              std::size_t model_row_index) {
  std::size_t best = 0;
  bool found = false;
  for (std::size_t i = 0; i < presentation.rows.size(); ++i) {
    const ComparePresentationRow& row = presentation.rows[i];
    std::size_t representative_start = 0;
    if (row.kind == ComparePresentationRowKind::Model) {
      if (row.model_row_index == model_row_index) {
        return i;
      }
      representative_start = row.model_row_index;
    } else if (row.kind == ComparePresentationRowKind::CollapsedContext) {
      representative_start = row.collapsed_run_start_model_row;
    } else {
      continue;
    }
    if (representative_start <= model_row_index) {
      best = i;
      found = true;
    }
  }
  return found ? best : 0;
}

std::size_t ComparePresentationToModelRow(const ComparePresentationModel& presentation,
                                          std::size_t presentation_row_index) {
  if (presentation_row_index >= presentation.rows.size()) {
    return 0;
  }
  const auto& row = presentation.rows[presentation_row_index];
  if (row.kind == ComparePresentationRowKind::Model) {
    return row.model_row_index;
  }
  for (std::size_t i = presentation_row_index + 1; i < presentation.rows.size(); ++i) {
    if (presentation.rows[i].kind == ComparePresentationRowKind::Model) {
      return presentation.rows[i].model_row_index;
    }
  }
  for (std::size_t i = presentation_row_index; i-- > 0;) {
    if (presentation.rows[i].kind == ComparePresentationRowKind::Model) {
      return presentation.rows[i].model_row_index;
    }
  }
  return 0;
}

}

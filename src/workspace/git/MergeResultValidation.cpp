#include "workspace/git/MergeResultValidation.h"


#include "util/GitConflictMarkers.h"
#include "util/TextFileIO.h"

namespace microide::workspace {

bool MergeResultContainsConflictMarkers(std::string_view text) {
  return util::ContainsCompleteConflictMarkers(text);
}

bool ResolvedResultShouldExist(const MergeTabState& merge_tab) {
  if (!merge_tab.file_conflict.requires_existence_choice) {
    return true;
  }
  const editor::TextBuffer& lines = merge_tab.result_viewport.lines();
  const bool result_empty =
      lines.size() == 0 || (lines.size() == 1 && lines.LineView(0).empty());
  return !result_empty;
}

std::size_t CountRemainingMergeConflicts(std::span<const MergeTrackedConflict> conflicts) {
  std::size_t remaining = 0;
  for (const MergeTrackedConflict& conflict : conflicts) {
    if (conflict.valid && !conflict.resolved) {
      ++remaining;
    }
  }
  return remaining;
}

MergeResultState ComputeMergeResultState(const MergeTabState& merge_tab,
                                         const compare::MergeFileConflictMetadata& metadata) {
  if (merge_tab.index_stale || merge_tab.external_result_stale) {
    return MergeResultState::Stale;
  }
  if (merge_tab.marked_resolved) {
    return MergeResultState::Resolved;
  }
  if (merge_tab.result_viewport.dirty()) {
    return MergeResultState::Dirty;
  }
  if (!metadata.text_hunks_available) {
    return MergeResultState::Invalid;
  }
  const editor::TextViewport& result = merge_tab.result_viewport;
  if (!merge_tab.marker_scan_valid || merge_tab.marker_scan_document != result.document_identity() ||
      merge_tab.marker_scan_revision != result.content_revision()) {
    merge_tab.marker_scan_complete = util::ScanConflictMarkers(result.lines()).complete;
    merge_tab.marker_scan_document = result.document_identity();
    merge_tab.marker_scan_revision = result.content_revision();
    merge_tab.marker_scan_valid = true;
  }
  return merge_tab.marker_scan_complete ? MergeResultState::Invalid : MergeResultState::Saved;
}

bool MergeResultChangedOnDisk(const MergeTabState& merge_tab) {
  if (merge_tab.output_path.empty()) {
    return false;
  }
  const std::optional<std::uint64_t> disk_tick = util::FileModificationTick(merge_tab.output_path);
  if (!disk_tick.has_value() || !merge_tab.disk_result_tick.has_value() ||
      *disk_tick == *merge_tab.disk_result_tick) {
    return false;
  }
  if (!merge_tab.persisted_output_baseline.has_value()) {
    return true;
  }
  const std::optional<std::string> on_disk = util::ReadTextFile(merge_tab.output_path);
  return !on_disk.has_value() || *on_disk != *merge_tab.persisted_output_baseline;
}

void RebaselineMergeResult(MergeTabState& merge_tab, std::optional<std::string> on_disk) {
  merge_tab.persisted_output_baseline = std::move(on_disk);
  merge_tab.disk_result_tick = util::FileModificationTick(merge_tab.output_path);
  merge_tab.external_result_stale = false;
}

void SyncMergeResultDirtyWithBaseline(MergeTabState& merge_tab) {
  merge_tab.result_viewport.SetDirty(
      !merge_tab.persisted_output_baseline.has_value() ||
      *merge_tab.persisted_output_baseline !=
          merge_tab.result_viewport.SerializeDocumentText(merge_tab.result_line_ending));
}

std::optional<MergeValidationResult> StaleMergeIssue(const MergeTabState& merge_tab) {
  if (merge_tab.external_result_stale || MergeResultChangedOnDisk(merge_tab)) {
    return MergeValidationResult{
        .ok = false,
        .issue = MergeValidationIssue::ExternalModification,
        .message = "The merge result changed on disk; choose Reload or Keep my edits in the banner first.",
        .marker_line = std::nullopt,
    };
  }
  if (merge_tab.index_stale) {
    return MergeValidationResult{
        .ok = false,
        .issue = MergeValidationIssue::StaleIndexGeneration,
        .message = "Git's conflict state for this file changed; choose Reload in the banner first.",
        .marker_line = std::nullopt,
    };
  }
  return std::nullopt;
}

MergeValidationResult ValidateMergeResult(const MergeValidationRequest& request) {
  const MergeTabState& merge_tab = request.merge_tab;
  if (merge_tab.result_viewport.dirty()) {
    return MergeValidationResult{
        .ok = false,
        .issue = MergeValidationIssue::Unsaved,
        .message = "Save the merge result before marking the file resolved.",
        .marker_line = std::nullopt,
    };
  }

  const util::ConflictMarkerScan conflicts =
      util::ScanConflictMarkers(merge_tab.result_viewport.lines());
  if (conflicts.complete && !request.allow_conflict_marker_override) {
    return MergeValidationResult{
        .ok = false,
        .issue = MergeValidationIssue::ConflictMarkers,
        .message = "Conflict markers remain in the merge result.",
        .marker_line = conflicts.first_marker_line,
    };
  }

  std::error_code output_exists_ec;
  const bool output_exists = !merge_tab.output_path.empty() &&
                             std::filesystem::exists(merge_tab.output_path, output_exists_ec) &&
                             !output_exists_ec;
  if (request.result_should_exist != output_exists) {
    return MergeValidationResult{
        .ok = false,
        .issue = MergeValidationIssue::ExpectedExistenceMismatch,
        .message = request.result_should_exist
                       ? "The merge result file must exist before marking resolved."
                       : "Remove the merge result file before marking this delete conflict resolved.",
        .marker_line = std::nullopt,
    };
  }

  if (std::optional<MergeValidationResult> stale = StaleMergeIssue(merge_tab); stale.has_value()) {
    return std::move(*stale);
  }

  if (merge_tab.persisted_output_baseline.has_value() &&
      merge_tab.persisted_output_baseline->find_first_of("\r\n") != std::string::npos) {
    const auto baseline_ending = util::DetectLineEnding(*merge_tab.persisted_output_baseline);
    if (baseline_ending != merge_tab.result_line_ending) {
      return MergeValidationResult{
          .ok = false,
          .issue = MergeValidationIssue::LineEndingMismatch,
          .message = "Line endings differ from the opened result file.",
          .marker_line = std::nullopt,
      };
    }
  }

  return MergeValidationResult{
      .ok = true,
      .message = {},
      .marker_line = std::nullopt,
  };
}

}

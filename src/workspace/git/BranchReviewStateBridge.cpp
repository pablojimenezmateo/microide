#include "workspace/git/BranchReviewStateBridge.h"

#include <algorithm>

#include "workspace/git/CompareTabReview.h"
#include "workspace/persistence/RoamingReview.h"
#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

namespace {

PersistedBranchReviewHunkIdentity ToPersistedHunkIdentity(
    const compare::BranchReviewHunkIdentity& identity) {
  return PersistedBranchReviewHunkIdentity{
      .path = identity.path,
      .old_start = identity.old_start,
      .old_count = identity.old_count,
      .new_start = identity.new_start,
      .new_count = identity.new_count,
      .content_hash = identity.content_hash,
  };
}

compare::BranchReviewHunkIdentity FromPersistedHunkIdentity(
    const std::filesystem::path& repository_root,
    const PersistedBranchReviewHunkIdentity& identity) {
  return compare::BranchReviewHunkIdentity{
      .path = compare::NormalizeReviewPath(repository_root, identity.path),
      .old_start = identity.old_start,
      .old_count = identity.old_count,
      .new_start = identity.new_start,
      .new_count = identity.new_count,
      .content_hash = identity.content_hash,
  };
}

std::string PersistedNoteScope(compare::BranchReviewNoteScope scope) {
  switch (scope) {
    case compare::BranchReviewNoteScope::File:
      return "file";
    case compare::BranchReviewNoteScope::Hunk:
      return "hunk";
    case compare::BranchReviewNoteScope::Line:
      return "line";
  }
  return "file";
}

PersistedBranchReviewTarget ToPersistedTarget(const compare::BranchReviewTargetState& target_state) {
  PersistedBranchReviewTarget persisted{
      .repository_root = target_state.target.repository_root,
      .base_commit = target_state.target.base_commit,
      .head_commit = target_state.target.head_commit,
      .snapshot_generation = target_state.target.snapshot_generation,
      .last_accessed_unix_ms = target_state.last_accessed_unix_ms,
      .reviewed_files = {},
      .reviewed_hunks = {},
      .notes = {},
  };
  for (const compare::BranchReviewFileReviewEntry& file : target_state.reviewed_files) {
    persisted.reviewed_files.push_back(PersistedBranchReviewFileEntry{
        .path = file.path,
        .reviewed_diff_fingerprint = file.reviewed_diff_fingerprint,
        .reviewed_at_unix_ms = file.reviewed_at_unix_ms,
    });
  }
  for (const compare::BranchReviewHunkReviewEntry& hunk : target_state.reviewed_hunks) {
    persisted.reviewed_hunks.push_back(PersistedBranchReviewHunkEntry{
        .identity = ToPersistedHunkIdentity(hunk.identity),
        .reviewed_at_unix_ms = hunk.reviewed_at_unix_ms,
    });
  }
  for (const compare::BranchReviewNote& note : target_state.notes) {
    persisted.notes.push_back(PersistedBranchReviewNote{
        .scope = PersistedNoteScope(note.scope),
        .path = note.path,
        .hunk_identity =
            note.hunk_identity.has_value()
                ? std::optional<PersistedBranchReviewHunkIdentity>(
                      ToPersistedHunkIdentity(*note.hunk_identity))
                : std::nullopt,
        .lines = note.lines.has_value()
                     ? std::optional<PersistedBranchReviewLineSpan>(PersistedBranchReviewLineSpan{
                           .old_side = note.lines->side == compare::BranchReviewLineSide::Old,
                           .first_offset = note.lines->first_offset,
                           .line_count = note.lines->line_count,
                           .lines_hash = note.lines->lines_hash})
                     : std::nullopt,
        .text = note.text,
        .updated_at_unix_ms = note.updated_at_unix_ms,
        .sent_at_unix_ms = note.sent_at_unix_ms,
    });
  }
  return persisted;
}

compare::BranchReviewTargetState FromPersistedTarget(const PersistedBranchReviewTarget& persisted) {
  compare::BranchReviewTargetState target_state{
      .target =
          compare::BranchReviewTargetIdentity{
              .repository_root = persisted.repository_root,
              .base_commit = persisted.base_commit,
              .head_commit = persisted.head_commit,
              .snapshot_generation = persisted.snapshot_generation,
          },
      .reviewed_files = {},
      .reviewed_hunks = {},
      .notes = {},
      .last_accessed_unix_ms = persisted.last_accessed_unix_ms,
  };
  for (const PersistedBranchReviewFileEntry& file : persisted.reviewed_files) {
    target_state.reviewed_files.push_back(compare::BranchReviewFileReviewEntry{
        .path = compare::NormalizeReviewPath(persisted.repository_root, file.path),
        .reviewed_diff_fingerprint = file.reviewed_diff_fingerprint,
        .reviewed_at_unix_ms = file.reviewed_at_unix_ms,
    });
  }
  for (const PersistedBranchReviewHunkEntry& hunk : persisted.reviewed_hunks) {
    target_state.reviewed_hunks.push_back(compare::BranchReviewHunkReviewEntry{
        .identity = FromPersistedHunkIdentity(persisted.repository_root, hunk.identity),
        .reviewed_at_unix_ms = hunk.reviewed_at_unix_ms,
    });
  }
  for (const PersistedBranchReviewNote& note : persisted.notes) {
    std::optional<compare::BranchReviewHunkIdentity> hunk_identity;
    if (note.hunk_identity.has_value()) {
      hunk_identity = FromPersistedHunkIdentity(persisted.repository_root, *note.hunk_identity);
    }
    const bool line_note = note.scope == "line";
    if (line_note && (!hunk_identity.has_value() || !note.lines.has_value())) {
      continue;
    }
    target_state.notes.push_back(compare::BranchReviewNote{
        .scope = line_note            ? compare::BranchReviewNoteScope::Line
                 : note.scope == "hunk" ? compare::BranchReviewNoteScope::Hunk
                                        : compare::BranchReviewNoteScope::File,
        .path = compare::NormalizeReviewPath(persisted.repository_root, note.path),
        .hunk_identity = hunk_identity,
        .lines = line_note ? std::optional<compare::BranchReviewLineSpan>(compare::BranchReviewLineSpan{
                                 .side = note.lines->old_side ? compare::BranchReviewLineSide::Old
                                                              : compare::BranchReviewLineSide::New,
                                 .first_offset = note.lines->first_offset,
                                 .line_count = note.lines->line_count,
                                 .lines_hash = note.lines->lines_hash})
                           : std::nullopt,
        .text = note.text,
        .updated_at_unix_ms = note.updated_at_unix_ms,
        .sent_at_unix_ms = note.sent_at_unix_ms,
    });
  }
  return target_state;
}

}

PersistedBranchReviewState ToPersistedBranchReviewState(
    const compare::BranchReviewStateService& service) {
  PersistedBranchReviewState persisted;
  for (const compare::BranchReviewTargetState& target_state : service.targets()) {
    persisted.targets.push_back(ToPersistedTarget(target_state));
  }
  return persisted;
}

void LoadBranchReviewStateFromPersisted(const PersistedBranchReviewState& persisted,
                                        compare::BranchReviewStateService* service) {
  if (service == nullptr) {
    return;
  }
  std::vector<compare::BranchReviewTargetState>& targets = service->targets();
  targets.clear();
  for (const PersistedBranchReviewTarget& target : persisted.targets) {
    compare::BranchReviewTargetState loaded = FromPersistedTarget(target);
    const auto held = std::ranges::find_if(
        targets, [&](const compare::BranchReviewTargetState& state) { return state.target == loaded.target; });
    if (held == targets.end()) {
      targets.push_back(std::move(loaded));
    } else if (loaded.last_accessed_unix_ms > held->last_accessed_unix_ms) {
      *held = std::move(loaded);
    }
  }
}

std::string RoamingReviewText(const ProjectWorkspaceState& state) {
  return EncodeRoamingReview(ToPersistedBranchReviewState(state.branch_review), state.root);
}

bool TakeRoamingReview(std::string_view text, ProjectWorkspaceState* state) {
  std::optional<std::vector<PersistedBranchReviewTarget>> theirs = DecodeRoamingReview(text, state->root);
  if (!theirs.has_value() || theirs->empty()) {
    return false;
  }
  PersistedBranchReviewState mine = ToPersistedBranchReviewState(state->branch_review);
  if (!MergeRoamingReview(std::move(*theirs), &mine)) {
    return false;
  }
  LoadBranchReviewStateFromPersisted(mine, &state->branch_review);
  state->branch_review.PruneForRepository(state->root, nullptr);
  for (EditorGroup& group : state->editor_groups) {
    for (TabEntry& tab : group.open_tabs) {
      if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value()) {
        ApplyBranchReviewPresentationMarkers(*tab.compare, state->branch_review);
      }
    }
  }
  return true;
}

std::optional<compare::BranchReviewTargetIdentity> OutgoingBranchReviewTarget(
    const GitSidebarState& git_state,
    const std::filesystem::path& repository_root) {
  if (!git_state.repo_available || git_state.base_ref.empty() || repository_root.empty()) {
    return std::nullopt;
  }
  return compare::MakeBranchReviewTargetIdentity(repository_root, git_state.base_ref, "HEAD", git_state.snapshot_generation);
}

}

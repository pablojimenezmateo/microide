#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compare/BranchReviewStateTypes.h"
#include "compare/CompareModel.h"

namespace microide::compare {

struct BranchReviewStateQueryInput {
  BranchReviewTargetIdentity target;
  std::filesystem::path path;
  const CompareModel* model = nullptr;
  int selected_hunk_index = -1;
};

struct BranchReviewNoteKey;

class BranchReviewStateService {
 public:
  static constexpr std::size_t kMaxTargetsPerRepository = 12;
  static constexpr std::size_t kMaxFileEntriesPerTarget = 512;
  static constexpr std::size_t kMaxHunkEntriesPerTarget = 1024;
  static constexpr std::size_t kMaxNotesPerTarget = 256;

  const std::vector<BranchReviewTargetState>& targets() const { return targets_; }
  std::vector<BranchReviewTargetState>& targets() { return targets_; }

  std::uint64_t revision() const { return revision_; }

  BranchReviewTargetState* FindOrCreateTarget(const BranchReviewTargetIdentity& target);
  const BranchReviewTargetState* FindTarget(const BranchReviewTargetIdentity& target) const;

  void MarkFileReviewed(const BranchReviewTargetIdentity& target,
                        const std::filesystem::path& path,
                        std::uint64_t diff_fingerprint = 0);
  void MarkFileUnreviewed(const BranchReviewTargetIdentity& target,
                          const std::filesystem::path& path);
  void MarkHunkReviewed(const BranchReviewTargetIdentity& target,
                        const BranchReviewHunkIdentity& identity);
  void SetHunkReviewed(const BranchReviewTargetIdentity& target,
                       const std::filesystem::path& path,
                       const CompareModel& model,
                       int hunk_index,
                       bool reviewed);

  void SetFileReviewed(const BranchReviewTargetIdentity& target,
                       const std::filesystem::path& path,
                       const CompareModel& model,
                       bool reviewed);
  bool ReconcileFileMark(const BranchReviewTargetIdentity& target, const std::filesystem::path& path,
                         const CompareModel& model);

  void SetNote(const BranchReviewTargetIdentity& target,
               BranchReviewNoteScope scope,
               const std::filesystem::path& path,
               const std::optional<BranchReviewHunkIdentity>& hunk_identity,
               std::string_view text);
  void DeleteNote(const BranchReviewTargetIdentity& target,
                  BranchReviewNoteScope scope,
                  const std::filesystem::path& path,
                  const std::optional<BranchReviewHunkIdentity>& hunk_identity);
  void SetLineNote(const BranchReviewTargetIdentity& target, const std::filesystem::path& path,
                   const BranchReviewHunkIdentity& hunk_identity, const BranchReviewLineSpan& lines,
                   std::string_view text);
  void DeleteLineNote(const BranchReviewTargetIdentity& target, const std::filesystem::path& path,
                      const BranchReviewHunkIdentity& hunk_identity, const BranchReviewLineSpan& lines);
  void MoveLineNote(const BranchReviewTargetIdentity& target, const std::filesystem::path& path,
                    const BranchReviewHunkIdentity& from_hunk, const BranchReviewLineSpan& from_lines,
                    const BranchReviewHunkIdentity& to_hunk, const BranchReviewLineSpan& to_lines);

  void PlaceNotesOfGoneChanges(const BranchReviewStateQueryInput& input);

  void ClearTarget(const BranchReviewTargetIdentity& target);
  void PruneForRepository(const std::filesystem::path& repository_root,
                          const BranchReviewTargetIdentity* active_target);

  BranchReviewMarkerStatus FileStatus(const BranchReviewStateQueryInput& input) const;

  bool FileMarkedReviewed(const BranchReviewTargetIdentity& target, std::string_view normalized_relative_path) const;

  void ResolveHunkMarkers(const BranchReviewStateQueryInput& input,
                          std::vector<BranchReviewHunkMarker>* out,
                          std::vector<BranchReviewNote>* detached = nullptr) const;
  const BranchReviewNote* NoteOnHunk(const BranchReviewStateQueryInput& input) const;
  void ResolveLineNotes(const BranchReviewStateQueryInput& input, std::vector<BranchReviewLineNotePlacement>* placed,
                        std::vector<BranchReviewNote>* detached) const;

  bool HasNote(const BranchReviewStateQueryInput& input, BranchReviewNoteScope scope) const;
  std::optional<std::string> NoteText(const BranchReviewStateQueryInput& input,
                                      BranchReviewNoteScope scope) const;
  const BranchReviewNote* Note(const BranchReviewStateQueryInput& input, BranchReviewNoteScope scope) const;
  std::string NotesAsReferences(const BranchReviewTargetIdentity& target,
                                const std::filesystem::path& scope = {}) const;
  std::size_t NoteCount(const BranchReviewTargetIdentity& target,
                        const std::filesystem::path& scope = {}) const;
  std::size_t MarkNotesSent(const BranchReviewTargetIdentity& target, const std::filesystem::path& scope = {});

  const BranchReviewTargetState* MostRecentTarget(const std::filesystem::path& repository_root) const;

 private:
  void UnmarkHunk(const BranchReviewTargetIdentity& target, const std::filesystem::path& path,
                  const CompareModel& model, std::size_t unmarked);
  void PutNote(const BranchReviewTargetIdentity& target, const BranchReviewNoteKey& key, std::string_view text);
  void EraseNote(const BranchReviewTargetIdentity& target, const BranchReviewNoteKey& key);
  static std::uint64_t NowUnixMs();
  BranchReviewTargetState* FindMutableTarget(const BranchReviewTargetIdentity& target);
  void TouchTarget(BranchReviewTargetState& target_state);
  void PruneTarget(BranchReviewTargetState& target_state);

  std::vector<BranchReviewTargetState> targets_;
  std::uint64_t revision_ = 0;
};

}

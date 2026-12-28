#include "TestSupport.h"

#include <algorithm>
#include <string>

#include "compare/BranchReviewStateService.h"
#include "compare/BranchReviewStateTypes.h"
#include "compare/CompareModel.h"
#include "perf/AllocationCounter.h"
#include "workspace/git/BranchReviewPersistence.h"
#include "workspace/git/BranchReviewStateBridge.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"

namespace microide::tests {

using microide::compare::BranchReviewMarkerStatus;
using microide::compare::BranchReviewNoteScope;
using microide::compare::BranchReviewStateQueryInput;
using microide::compare::BranchReviewStateService;
using microide::compare::BranchReviewTargetIdentity;
using microide::compare::BuildCompareModel;
using microide::compare::ComputeBranchReviewHunkIdentity;
using microide::compare::MakeBranchReviewTargetIdentity;

namespace {

BranchReviewMarkerStatus HunkStatusOf(const BranchReviewStateService& service, BranchReviewStateQueryInput query) {
  std::vector<microide::compare::BranchReviewHunkMarker> markers;
  service.ResolveHunkMarkers(query, &markers);
  return query.selected_hunk_index >= 0 && static_cast<std::size_t>(query.selected_hunk_index) < markers.size()
             ? markers[static_cast<std::size_t>(query.selected_hunk_index)].status
             : BranchReviewMarkerStatus::Unreviewed;
}

}
using microide::workspace::DecodeProjectConfigRecord;
using microide::workspace::EncodeProjectConfigRecord;
using microide::workspace::LoadBranchReviewStateFromPersisted;
using microide::workspace::PersistedProjectConfigState;
using microide::workspace::ToPersistedBranchReviewState;

void RegisterBranchReviewStateTests(std::vector<TestCase>& tests) {
  tests.push_back({"BranchReviewState/FileMarkedReviewedAgreesWithFileStatus",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const BranchReviewTargetIdentity other =
                         MakeBranchReviewTargetIdentity("/repo", "base", "other-head");
                     BranchReviewStateService service;
                     const auto agree = [&](const BranchReviewTargetIdentity& t, const std::string& path,
                                            const bool expected, const char* what) {
                       const bool status =
                           service.FileStatus(microide::compare::BranchReviewStateQueryInput{.target = t, .path = path}) ==
                           microide::compare::BranchReviewMarkerStatus::Reviewed;
                       Expect(service.FileMarkedReviewed(t, path) == expected && status == expected,
                              std::string(what) + ": " + path);
                     };
                     agree(target, "src/a.cpp", false, "nothing is marked on a target the service never saw");
                     service.MarkFileReviewed(target, std::filesystem::path("/repo/src/./a.cpp"));
                     agree(target, "src/a.cpp", true, "a mark made through an absolute path reads by its relative one");
                     agree(target, "src/b.cpp", false, "another file stays unmarked");
                     agree(target, "src", false, "the file's folder is not the file");
                     agree(other, "src/a.cpp", false, "a mark belongs to its target");
                     service.MarkFileUnreviewed(target, std::filesystem::path("src/a.cpp"));
                     agree(target, "src/a.cpp", false, "an unmarked file reads unmarked");
                   }});
  tests.push_back({"BranchReviewState/UnreviewMissingTargetIsNoOp",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     BranchReviewStateService service;
                     const std::uint64_t before = service.revision();
                     service.MarkFileUnreviewed(target, std::filesystem::path("nope.cpp"));
                     Expect(service.FindTarget(target) == nullptr,
                            "unreviewing an unknown target must not create state");
                     Expect(service.revision() == before,
                            "a no-op unreview must not bump the revision");

                     service.MarkFileReviewed(target, std::filesystem::path("a.cpp"));
                     const std::uint64_t after_review = service.revision();
                     service.MarkFileUnreviewed(target, std::filesystem::path("a.cpp"));
                     Expect(service.revision() > after_review,
                            "removing a real review bumps the revision");
                   }});

  tests.push_back({"BranchReviewState/EveryHunkReviewedMarksTheFile",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const auto model = BuildCompareModel("a\nb\nc\nd\ne\nf\ng\nh\ni\nj\n",
                                                          "A\nb\nc\nd\ne\nf\ng\nh\ni\nJ\n");
                     Expect(model.hunks.size() == 2, "the fixture diff has two hunks");
                     const std::filesystem::path path("f.txt");
                     BranchReviewStateService service;
                     const BranchReviewStateQueryInput file_only{.target = target, .path = path};
                     service.SetHunkReviewed(target, path, model, 0, true);
                     Expect(service.FileStatus(file_only) == BranchReviewMarkerStatus::Unreviewed,
                            "one hunk of two reviewed leaves the file unreviewed");
                     service.SetHunkReviewed(target, path, model, 1, true);
                     Expect(service.FileStatus(file_only) == BranchReviewMarkerStatus::Reviewed,
                            "the last hunk reviewed marks the file reviewed");
                     service.SetHunkReviewed(target, path, model, 0, false);
                     Expect(service.FileStatus(file_only) == BranchReviewMarkerStatus::Unreviewed,
                            "unmarking a hunk takes the file's mark back");
                     const BranchReviewStateQueryInput hunk1{.target = target, .path = path, .model = &model,
                                                             .selected_hunk_index = 1};
                     Expect(HunkStatusOf(service, hunk1) == BranchReviewMarkerStatus::Reviewed,
                            "and leaves the other hunk's mark alone");
                   }});

  tests.push_back({"BranchReviewState/HunkIdentityAndChangedMarker",
                   [] {
                     const auto model = BuildCompareModel("old line\n", "new line\n");
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const auto identity =
                         ComputeBranchReviewHunkIdentity(model, 0, std::filesystem::path("a.cpp"));

                     BranchReviewStateService service;
                     service.MarkHunkReviewed(target, identity);

                     BranchReviewStateQueryInput query{
                         .target = target,
                         .path = std::filesystem::path("a.cpp"),
                         .model = &model,
                         .selected_hunk_index = 0,
                     };
                     Expect(HunkStatusOf(service, query) == BranchReviewMarkerStatus::Reviewed,
                            "reviewed hunk should stay reviewed");

                     const auto changed_model = BuildCompareModel("old line\n", "changed line\n");
                     query.model = &changed_model;
                     Expect(HunkStatusOf(service, query) == BranchReviewMarkerStatus::Unreviewed,
                            "an edited change is unmarked");
                   }});

  tests.push_back({"BranchReviewState/ResolveHunkMarkersMatchesPerHunkOracle",
                   [] {
                     std::string left;
                     std::string right;
                     for (int i = 0; i < 40; ++i) {
                       const std::string n = std::to_string(i);
                       left += "line " + n + " original\n";
                       right += (i % 5 == 0 ? "line " + n + " MODIFIED\n"
                                            : "line " + n + " original\n");
                     }
                     const auto model = BuildCompareModel(left, right);
                     Expect(model.hunks.size() >= 4, "the fixture needs several hunks");

                     const std::filesystem::path path("src/a.cpp");
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const BranchReviewTargetIdentity stale_target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");

                     std::string moved_right = right;
                     const std::string moved_marker = "line 5 MODIFIED";
                     const std::size_t at = moved_right.find(moved_marker);
                     Expect(at != std::string::npos, "the fixture line should exist");
                     moved_right.replace(at, moved_marker.size(), "line 5 EDITED-X");
                     const auto moved_model = BuildCompareModel(left, moved_right);

                     bool saw_reviewed = false;
                     bool saw_unreviewed = false;
                     bool saw_note = false;

                     const auto check = [&](const char* what,
                                            const BranchReviewStateService& service,
                                            const BranchReviewTargetIdentity& query_target,
                                            const compare::CompareModel& query_model) {
                       std::vector<compare::BranchReviewHunkMarker> batched;
                       BranchReviewStateQueryInput query{
                           .target = query_target,
                           .path = path,
                           .model = &query_model,
                       };
                       service.ResolveHunkMarkers(query, &batched);
                       Expect(batched.size() == query_model.hunks.size(),
                              "the resolve must produce one marker per hunk");
                       for (std::size_t i = 0; i < query_model.hunks.size(); ++i) {
                         query.selected_hunk_index = static_cast<int>(i);
                         Expect((batched[i].has_note && !batched[i].note_outdated) ==
                                    service.NoteText(query, BranchReviewNoteScope::Hunk).has_value(),
                                std::string("an up-to-date batched note must match NoteText: ") + what);
                         saw_reviewed |= batched[i].status == BranchReviewMarkerStatus::Reviewed;
                         saw_unreviewed |=
                             batched[i].status == BranchReviewMarkerStatus::Unreviewed;
                         saw_note |= batched[i].has_note;
                       }
                     };

                     BranchReviewStateService service;
                     check("empty state", service, target, model);

                     service.MarkHunkReviewed(
                         target, ComputeBranchReviewHunkIdentity(model, 1, path));
                     service.MarkHunkReviewed(
                         target, ComputeBranchReviewHunkIdentity(model, 3, path));
                     check("hunk reviews only", service, target, model);
                     check("hunk reviews, content moved", service, target, moved_model);

                     service.MarkFileReviewed(target, path);
                     check("file review supplies the fallback", service, target, model);
                     check("file review, content moved", service, target, moved_model);
                     check("stale snapshot generation", service, stale_target, model);

                     service.SetNote(target, BranchReviewNoteScope::Hunk, path,
                                     ComputeBranchReviewHunkIdentity(model, 2, path), "look");
                     service.SetNote(target, BranchReviewNoteScope::Hunk, path,
                                     ComputeBranchReviewHunkIdentity(model, 1, path), "and here");
                     service.SetNote(target, BranchReviewNoteScope::File, path, std::nullopt,
                                     "file-scoped, must not leak onto a hunk");
                     check("hunk notes", service, target, model);
                     check("hunk notes, content moved", service, target, moved_model);

                     Expect(saw_reviewed && saw_unreviewed && saw_note,
                            "the fixture must exercise every marker status and a live note");
                   }});

  tests.push_back({"BranchReviewState/HunkContentHashSeparatesLeftAndRight",
                   [] {
                     auto make_model = [](std::string_view left, std::string_view right) {
                       compare::CompareModel model;
                       model.left_source = compare::MakeCompareText(std::string(left));
                       model.right_source = compare::MakeCompareText(std::string(right));
                       compare::CompareRow row;
                       row.kind = compare::CompareRowKind::Modified;
                       row.left_text = *model.left_source;
                       row.right_text = *model.right_source;
                       row.left_line = 1;
                       row.right_line = 1;
                       model.rows.push_back(std::move(row));
                       model.hunks.push_back(compare::CompareHunk{.start_row = 0, .end_row = 0});
                       return model;
                     };
                     const auto model_a = make_model("hello", "world");
                     const auto model_b = make_model("hell", "oworld");
                     const auto id_a = ComputeBranchReviewHunkIdentity(
                         model_a, 0, std::filesystem::path("a.cpp"));
                     const auto id_b = ComputeBranchReviewHunkIdentity(
                         model_b, 0, std::filesystem::path("a.cpp"));
                     Expect(id_a.old_start == id_b.old_start && id_a.new_start == id_b.new_start &&
                                id_a.old_count == id_b.old_count && id_a.new_count == id_b.new_count,
                            "the two hunks share identical line ranges");
                     Expect(id_a.content_hash != id_b.content_hash,
                            "differently-split left/right text must not share a content hash");
                     Expect(!(id_a == id_b),
                            "the hunk identities must differ so a changed hunk is not stale-reviewed");
                   }});

  tests.push_back({"BranchReviewState/AMarkBelongsToItsChangesText",
                   [] {
                     std::string base;
                     for (int line = 1; line <= 20; ++line) {
                       base += "line " + std::to_string(line) + "\n";
                     }
                     const auto edit = [](std::string text, int line, std::string_view replacement) {
                       const std::string from = "line " + std::to_string(line) + "\n";
                       text.replace(text.find(from), from.size(), replacement);
                       return text;
                     };
                     const std::string reviewed_text =
                         edit(edit(edit(base, 3, "THREE\n"), 9, "NINE\n"), 15, "FIFTEEN\n");
                     const auto reviewed = BuildCompareModel(base, reviewed_text);
                     Expect(reviewed.hunks.size() == 3, "the fixture has three changes");
                     std::string later_text = "header 1\nheader 2\nheader 3\n" + edit(reviewed_text, 20, "TWENTY\n");
                     later_text.replace(later_text.find("NINE\n"), 5, "NINE?\n");
                     const auto later = BuildCompareModel(base, later_text);
                     Expect(later.hunks.size() == 5,
                            "the later diff adds a header change, edits one change and adds another: " +
                                std::to_string(later.hunks.size()));

                     const std::filesystem::path path("long.cpp");
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "main", "WORKTREE");
                     BranchReviewStateService service;
                     for (int hunk = 0; hunk < 3; ++hunk) {
                       service.SetHunkReviewed(target, path, reviewed, hunk, true);
                     }
                     const BranchReviewStateQueryInput unloaded{.target = target, .path = path};
                     Expect(service.FileStatus({.target = target, .path = path, .model = &reviewed}) ==
                                    BranchReviewMarkerStatus::Reviewed &&
                                service.FileStatus(unloaded) == BranchReviewMarkerStatus::Reviewed,
                            "every change marked makes the file reviewed");

                     const auto statuses = [&](const microide::compare::CompareModel& model) {
                       std::vector<microide::compare::BranchReviewHunkMarker> markers;
                       service.ResolveHunkMarkers({.target = target, .path = path, .model = &model}, &markers);
                       std::string out;
                       for (const auto& marker : markers) {
                         out += marker.status == BranchReviewMarkerStatus::Reviewed ? 'R' : '-';
                       }
                       return out;
                     };
                     Expect(statuses(later) == "-R-R-",
                            "a change whose text is the same keeps its mark where it moved; a new or edited one "
                            "is unmarked: " +
                                statuses(later));
                     Expect(service.FileStatus({.target = target, .path = path, .model = &later}) ==
                                BranchReviewMarkerStatus::Unreviewed,
                            "a reviewed file that gains a change is no longer reviewed");
                     Expect(service.ReconcileFileMark(target, path, later), "settling the later diff changes the state");
                     Expect(service.FileStatus(unloaded) == BranchReviewMarkerStatus::Unreviewed,
                            "once settled, a surface without the diff agrees the file is not reviewed");
                     Expect(!service.ReconcileFileMark(target, path, later), "settling it again changes nothing");
                     Expect(statuses(later) == "-R-R-", "the moved marks still read where they are");

                     for (const int hunk : {0, 2, 4}) {
                       service.SetHunkReviewed(target, path, later, hunk, true);
                     }
                     Expect(statuses(later) == "RRRRR" &&
                                service.FileStatus(unloaded) == BranchReviewMarkerStatus::Reviewed,
                            "marking the rest makes the file reviewed again: " + statuses(later));
                     service.SetHunkReviewed(target, path, later, 1, false);
                     Expect(statuses(later) == "R-RRR" &&
                                service.FileStatus(unloaded) == BranchReviewMarkerStatus::Unreviewed,
                            "unmarking a moved change unmarks it and the file: " + statuses(later));

                     const std::filesystem::path extra("extra.cpp");
                     const auto one_change = BuildCompareModel(base, edit(base, 5, "FIVE\n"));
                     const auto two_changes = BuildCompareModel(base, edit(edit(base, 5, "FIVE\n"), 17, "SEVENTEEN\n"));
                     service.SetFileReviewed(target, extra, one_change, true);
                     std::vector<microide::compare::BranchReviewHunkMarker> markers;
                     service.ResolveHunkMarkers({.target = target, .path = extra, .model = &two_changes}, &markers);
                     Expect(markers.size() == 2 && markers[0].status == BranchReviewMarkerStatus::Reviewed &&
                                markers[1].status == BranchReviewMarkerStatus::Unreviewed &&
                                service.FileStatus({.target = target, .path = extra, .model = &two_changes}) ==
                                    BranchReviewMarkerStatus::Unreviewed,
                            "a file marked whole that gains a change keeps the old change's mark and is not reviewed");
                   }});

  tests.push_back({"BranchReviewState/AFileMarkOutlivesRefreshesAndFollowsTheDiff",
                   [] {
                     const auto reviewed_model = microide::compare::BuildCompareModel("old\n", "new\n");
                     const auto changed_model = microide::compare::BuildCompareModel("old\n", "newer\n");
                     BranchReviewStateService service;
                     service.MarkFileReviewed(MakeBranchReviewTargetIdentity("/repo", "base", "HEAD"),
                                              std::filesystem::path("/repo/src/a.cpp"),
                                              microide::compare::DiffContentFingerprint(reviewed_model));
                     const BranchReviewTargetIdentity later =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     Expect(service.FileStatus({.target = later, .path = "src/a.cpp"}) ==
                                BranchReviewMarkerStatus::Reviewed,
                            "a later snapshot (a refresh, a restart) still sees the mark, by relative path");
                     Expect(service.FileStatus({.target = later, .path = "/repo/src/a.cpp", .model = &reviewed_model}) ==
                                BranchReviewMarkerStatus::Reviewed,
                            "the same diff still reads as reviewed");
                     Expect(service.FileStatus({.target = later, .path = "/repo/src/a.cpp", .model = &changed_model}) ==
                                BranchReviewMarkerStatus::Unreviewed,
                            "a diff whose change was edited is no longer reviewed");
                   }});

  tests.push_back({"BranchReviewState/FileReviewSurvivesTargetReload",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     BranchReviewStateService service;
                     service.MarkFileReviewed(target, std::filesystem::path("src/a.cpp"));

                     PersistedProjectConfigState persisted{
                         .settings = {},
                         .commit_draft = std::nullopt,
                         .branch_review = ToPersistedBranchReviewState(service),
                     };
                     std::vector<std::byte> encoded;
                     Expect(EncodeProjectConfigRecord(persisted, &encoded),
                            "project config with branch review should encode");

                     PersistedProjectConfigState decoded;
                     Expect(DecodeProjectConfigRecord(encoded, &decoded),
                            "project config with branch review should decode");
                     Expect(decoded.branch_review.targets.size() == 1,
                            "branch review target should round-trip");
                     Expect(decoded.branch_review.targets[0].reviewed_files.size() == 1,
                            "reviewed file entry should round-trip");

                     BranchReviewStateService reloaded;
                     LoadBranchReviewStateFromPersisted(decoded.branch_review, &reloaded);
                     BranchReviewStateQueryInput query{
                         .target = target,
                         .path = std::filesystem::path("src/a.cpp"),
                     };
                     Expect(reloaded.FileStatus(query) == BranchReviewMarkerStatus::Reviewed,
                            "reloaded review state should restore reviewed file");
                   }});

  tests.push_back({"BranchReviewState/TwoSavedTargetsOfOneReviewLoadAsTheLaterOne",
                   [] {
                     using microide::workspace::PersistedBranchReviewFileEntry;
                     using microide::workspace::PersistedBranchReviewState;
                     using microide::workspace::PersistedBranchReviewTarget;
                     const auto saved = [](std::uint64_t at, const char* file) {
                       return PersistedBranchReviewTarget{
                           .repository_root = "/repo",
                           .base_commit = "main",
                           .head_commit = "WORKTREE",
                           .last_accessed_unix_ms = at,
                           .reviewed_files = {PersistedBranchReviewFileEntry{
                               .path = file, .reviewed_diff_fingerprint = 0, .reviewed_at_unix_ms = at}},
                           .reviewed_hunks = {},
                           .notes = {},
                       };
                     };
                     PersistedBranchReviewState persisted;
                     persisted.targets.push_back(saved(10, "older.cpp"));
                     persisted.targets.push_back(saved(20, "later.cpp"));
                     persisted.targets.push_back(saved(15, "between.cpp"));

                     BranchReviewStateService service;
                     LoadBranchReviewStateFromPersisted(persisted, &service);
                     Expect(service.targets().size() == 1, "one review loads as one target");
                     Expect(!service.targets().empty() && service.targets()[0].last_accessed_unix_ms == 20 &&
                                service.targets()[0].reviewed_files.size() == 1 &&
                                service.targets()[0].reviewed_files[0].path == std::filesystem::path("later.cpp"),
                            "the most recently changed copy wins, as a roaming merge decides");
                   }});

  tests.push_back({"BranchReviewState/PersistedUnnormalizedPathsNormalizeOnLoad",
                   [] {
                     using microide::workspace::PersistedBranchReviewFileEntry;
                     using microide::workspace::PersistedBranchReviewHunkEntry;
                     using microide::workspace::PersistedBranchReviewHunkIdentity;
                     using microide::workspace::PersistedBranchReviewNote;
                     using microide::workspace::PersistedBranchReviewState;
                     using microide::workspace::PersistedBranchReviewTarget;

                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     PersistedBranchReviewHunkIdentity hunk_identity{
                         .path = std::filesystem::path("./src/./a.cpp"),
                         .old_start = 1,
                         .old_count = 2,
                         .new_start = 1,
                         .new_count = 2,
                         .content_hash = 0x1234,
                     };
                     PersistedBranchReviewTarget persisted_target{
                         .repository_root = target.repository_root,
                         .base_commit = target.base_commit,
                         .head_commit = target.head_commit,
                         .last_accessed_unix_ms = 1,
                         .reviewed_files = {PersistedBranchReviewFileEntry{
                             .path = std::filesystem::path("./src/./a.cpp"),
                             .reviewed_diff_fingerprint = 0,
                             .reviewed_at_unix_ms = 1,
                         }},
                         .reviewed_hunks = {PersistedBranchReviewHunkEntry{
                             .identity = hunk_identity,
                             .reviewed_at_unix_ms = 1,
                         }},
                         .notes = {PersistedBranchReviewNote{
                             .scope = "file",
                             .path = std::filesystem::path("./src/./a.cpp"),
                             .hunk_identity = std::nullopt,
                             .text = "look again",
                             .updated_at_unix_ms = 1,
                         }},
                     };
                     PersistedBranchReviewState persisted;
                     persisted.targets.push_back(std::move(persisted_target));

                     BranchReviewStateService service;
                     LoadBranchReviewStateFromPersisted(persisted, &service);
                     const compare::BranchReviewTargetState* loaded = service.FindTarget(target);
                     Expect(loaded != nullptr, "the persisted target should load");
                     Expect(loaded->reviewed_files[0].path == std::filesystem::path("src/a.cpp"),
                            "a persisted file path must be normalized on load");
                     Expect(loaded->reviewed_hunks[0].identity.path ==
                                std::filesystem::path("src/a.cpp"),
                            "a persisted hunk identity path must be normalized on load");
                     Expect(loaded->notes[0].path == std::filesystem::path("src/a.cpp"),
                            "a persisted note path must be normalized on load");

                     const BranchReviewStateQueryInput query{
                         .target = target,
                         .path = std::filesystem::path("src/a.cpp"),
                     };
                     Expect(service.FileStatus(query) == BranchReviewMarkerStatus::Reviewed,
                            "a normalized query must match a persisted un-normalized entry");
                     Expect(service.NoteText(query, BranchReviewNoteScope::File).has_value(),
                            "a normalized query must find a persisted un-normalized note");
                   }});

  tests.push_back({"BranchReviewState/HighBitContentHashSurvivesRoundTrip",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     compare::BranchReviewHunkIdentity identity;
                     identity.path = std::filesystem::path("hi.cpp");
                     identity.old_start = 1;
                     identity.old_count = 2;
                     identity.new_start = 3;
                     identity.new_count = 4;
                     identity.content_hash = 0x8000000000000001ULL;

                     BranchReviewStateService service;
                     service.MarkHunkReviewed(target, identity);

                     PersistedProjectConfigState persisted{
                         .settings = {},
                         .commit_draft = std::nullopt,
                         .branch_review = ToPersistedBranchReviewState(service),
                     };
                     std::vector<std::byte> encoded;
                     Expect(EncodeProjectConfigRecord(persisted, &encoded),
                            "project config with reviewed hunk should encode");

                     PersistedProjectConfigState decoded;
                     Expect(DecodeProjectConfigRecord(encoded, &decoded),
                            "high-bit content_hash must not fail whole-record decode");
                     Expect(decoded.branch_review.targets.size() == 1,
                            "target should round-trip");
                     Expect(decoded.branch_review.targets[0].reviewed_hunks.size() == 1,
                            "reviewed hunk should round-trip");
                     Expect(decoded.branch_review.targets[0].reviewed_hunks[0].identity.content_hash ==
                                0x8000000000000001ULL,
                            "high-bit content_hash must be preserved exactly");
                   }});

  tests.push_back({"BranchReviewState/HighBitFileFingerprintSurvivesRoundTrip",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "HEAD~2~1", "HEAD~2");
                     constexpr std::uint64_t kFingerprint = 0xDA2B853A67404A38ULL;
                     BranchReviewStateService service;
                     service.MarkFileReviewed(target, std::filesystem::path(".gitignore"), kFingerprint);

                     PersistedProjectConfigState persisted{
                         .settings = {},
                         .commit_draft = std::nullopt,
                         .branch_review = ToPersistedBranchReviewState(service),
                     };
                     std::vector<std::byte> encoded;
                     Expect(EncodeProjectConfigRecord(persisted, &encoded),
                            "project config with a reviewed file should encode");
                     PersistedProjectConfigState decoded;
                     Expect(DecodeProjectConfigRecord(encoded, &decoded),
                            "a high-bit file fingerprint must not fail whole-record decode");
                     Expect(decoded.branch_review.targets.size() == 1 &&
                                decoded.branch_review.targets[0].reviewed_files.size() == 1 &&
                                decoded.branch_review.targets[0].reviewed_files[0].reviewed_diff_fingerprint ==
                                    kFingerprint,
                            "and the fingerprint must be preserved exactly");
                   }});

  tests.push_back({"BranchReviewState/PersistedStateDecodeHonorsCaps",
                   [] {
                     using microide::workspace::PersistedBranchReviewFileEntry;
                     using microide::workspace::PersistedBranchReviewState;
                     using microide::workspace::PersistedBranchReviewTarget;

                     PersistedBranchReviewState review;
                     const std::size_t target_over =
                         BranchReviewStateService::kMaxTargetsPerRepository * 2;
                     const std::size_t file_over =
                         BranchReviewStateService::kMaxFileEntriesPerTarget + 5;
                     for (std::size_t t = 0; t < target_over; ++t) {
                       PersistedBranchReviewTarget target;
                       target.repository_root = std::filesystem::path("/repo");
                       target.base_commit = "base" + std::to_string(t);
                       target.head_commit = "HEAD";
                       for (std::size_t f = 0; f < file_over; ++f) {
                         target.reviewed_files.push_back(PersistedBranchReviewFileEntry{
                             .path = std::filesystem::path("f" + std::to_string(f) + ".cpp")});
                       }
                       review.targets.push_back(std::move(target));
                     }

                     PersistedProjectConfigState persisted;
                     persisted.branch_review = std::move(review);
                     std::vector<std::byte> encoded;
                     Expect(EncodeProjectConfigRecord(persisted, &encoded),
                            "oversized branch-review config should still encode");

                     PersistedProjectConfigState decoded;
                     Expect(DecodeProjectConfigRecord(encoded, &decoded),
                            "oversized branch-review config decodes (truncated, not rejected)");
                     Expect(decoded.branch_review.targets.size() ==
                                BranchReviewStateService::kMaxTargetsPerRepository,
                            "targets are capped at the per-repository limit on decode");
                     for (const auto& target : decoded.branch_review.targets) {
                       Expect(target.reviewed_files.size() <=
                                  BranchReviewStateService::kMaxFileEntriesPerTarget,
                              "per-target reviewed files are capped on decode");
                     }
                   }});

  tests.push_back({"BranchReviewState/ClearTargetPreservesOtherTargets",
                   [] {
                     const BranchReviewTargetIdentity active =
                         MakeBranchReviewTargetIdentity("/repo", "base-a", "HEAD");
                     const BranchReviewTargetIdentity other =
                         MakeBranchReviewTargetIdentity("/repo", "base-b", "HEAD");

                     BranchReviewStateService service;
                     service.MarkFileReviewed(active, std::filesystem::path("a.cpp"));
                     service.MarkFileReviewed(other, std::filesystem::path("b.cpp"));
                     service.ClearTarget(active);

                     BranchReviewStateQueryInput active_query{
                         .target = active,
                         .path = std::filesystem::path("a.cpp"),
                     };
                     BranchReviewStateQueryInput other_query{
                         .target = other,
                         .path = std::filesystem::path("b.cpp"),
                     };
                     Expect(service.FileStatus(active_query) == BranchReviewMarkerStatus::Unreviewed,
                            "cleared target should remove active review markers");
                     Expect(service.FileStatus(other_query) == BranchReviewMarkerStatus::Reviewed,
                            "clearing one target should not affect another");
                   }});

  tests.push_back({"BranchReviewState/PruneDropsOldestTarget",
                   [] {
                     BranchReviewStateService service;
                     const std::filesystem::path repo = "/repo";
                     for (std::size_t i = 0; i < BranchReviewStateService::kMaxTargetsPerRepository + 2;
                          ++i) {
                       const BranchReviewTargetIdentity target = MakeBranchReviewTargetIdentity(
                           repo, "base-" + std::to_string(i), "HEAD");
                       service.MarkFileReviewed(target, std::filesystem::path("file.cpp"));
                     }
                     const BranchReviewTargetIdentity preserved = MakeBranchReviewTargetIdentity(
                         repo, "base-preserve", "HEAD");
                     service.PruneForRepository(repo, &preserved);
                     Expect(service.targets().size() == BranchReviewStateService::kMaxTargetsPerRepository,
                            "prune should enforce per-repository target retention");
                     Expect(service.FindTarget(preserved) != nullptr,
                            "active target should survive pruning");
                   }});

  tests.push_back({"BranchReviewState/PruneKeepsTheMarksOfAnActiveTargetOlderThanTheKeptOnes",
                   [] {
                     BranchReviewStateService service;
                     const std::filesystem::path repo = "/repo";
                     const BranchReviewTargetIdentity active = MakeBranchReviewTargetIdentity(repo, "base-active", "HEAD");
                     service.MarkFileReviewed(active, std::filesystem::path("file.cpp"));
                     for (std::size_t i = 0; i < BranchReviewStateService::kMaxTargetsPerRepository + 2; ++i) {
                       service.MarkFileReviewed(MakeBranchReviewTargetIdentity(repo, "base-" + std::to_string(i), "HEAD"),
                                                std::filesystem::path("file.cpp"));
                     }
                     for (std::size_t i = 0; i < service.targets().size(); ++i) {
                       service.targets()[i].last_accessed_unix_ms = 1000 + i;
                     }
                     service.PruneForRepository(repo, &active);
                     Expect(service.targets().size() == BranchReviewStateService::kMaxTargetsPerRepository,
                            "the repository keeps its cap of targets");
                     Expect(service.FileStatus(BranchReviewStateQueryInput{.target = active,
                                                                           .path = std::filesystem::path("file.cpp")}) ==
                                BranchReviewMarkerStatus::Reviewed,
                            "the active target keeps its marks however long ago it was last used");
                   }});

  tests.push_back({"BranchReviewState/AMarkOnTheLaterOfTwoEqualHunksFollowsThatHunk",
                   [] {
                     const BranchReviewTargetIdentity target = MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const std::string base = "x\nA\ny\nz\nq\nA\nw\n";
                     const std::string head = "x\nB\ny\nz\nq\nB\nw\n";
                     const auto before = BuildCompareModel(base, head);
                     Expect(before.hunks.size() == 2, "the fixture has two hunks of the same content");
                     const std::filesystem::path path("f.cpp");
                     BranchReviewStateService service;
                     service.SetHunkReviewed(target, path, before, 1, true);
                     const auto after = BuildCompareModel(base, "new\n" + head);
                     Expect(after.hunks.size() == 3, "a line added at the top is a third hunk");
                     const auto status = [&](int hunk) {
                       return HunkStatusOf(service, BranchReviewStateQueryInput{.target = target, .path = path,
                                                                                .model = &after,
                                                                                .selected_hunk_index = hunk});
                     };
                     Expect(status(2) == BranchReviewMarkerStatus::Reviewed, "the reviewed hunk stays reviewed where it moved");
                     Expect(status(1) == BranchReviewMarkerStatus::Unreviewed,
                            "its twin above, never reviewed, takes no mark from it");
                   }});

  tests.push_back({"BranchReviewState/UnmarkingOneHunkOfAVeryLargeFileKeepsTheOthersReviewed",
                   [] {
                     const BranchReviewTargetIdentity target = MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const std::size_t hunks = BranchReviewStateService::kMaxHunkEntriesPerTarget + 76;
                     std::string base;
                     std::string head;
                     for (std::size_t i = 0; i < hunks; ++i) {
                       base += "line " + std::to_string(i) + "\nkeep a " + std::to_string(i) + "\nkeep b\n";
                       head += "LINE " + std::to_string(i) + "\nkeep a " + std::to_string(i) + "\nkeep b\n";
                     }
                     const auto model = BuildCompareModel(base, head);
                     Expect(model.hunks.size() == hunks, "the fixture has more hunks than the cap");
                     const std::filesystem::path path("big.cpp");
                     BranchReviewStateService service;
                     service.SetFileReviewed(target, path, model, true);
                     service.SetHunkReviewed(target, path, model, 5, false);
                     std::vector<microide::compare::BranchReviewHunkMarker> markers;
                     service.ResolveHunkMarkers(BranchReviewStateQueryInput{.target = target, .path = path, .model = &model},
                                                &markers);
                     std::size_t reviewed = 0;
                     for (const auto& marker : markers) {
                       reviewed += marker.status == BranchReviewMarkerStatus::Reviewed ? 1 : 0;
                     }
                     Expect(markers.size() == hunks && reviewed == hunks - 1,
                            "every hunk but the one unmarked is still reviewed: " + std::to_string(reviewed) + " of " +
                                std::to_string(hunks));
                     service.SetHunkReviewed(target, path, model, 6, false);
                     service.SetHunkReviewed(target, path, model, 5, true);
                     service.ResolveHunkMarkers(BranchReviewStateQueryInput{.target = target, .path = path, .model = &model},
                                                &markers);
                     const auto left = std::ranges::count_if(markers, [](const auto& marker) {
                       return marker.status == BranchReviewMarkerStatus::Reviewed;
                     });
                     Expect(static_cast<std::size_t>(left) == hunks - 1,
                            "marking it again takes no other hunk's mark: " + std::to_string(left) + " of " +
                                std::to_string(hunks));
                   }});

  tests.push_back({"BranchReviewState/NoteRoundTrip",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const auto model = BuildCompareModel("a\n", "b\n");
                     const auto identity =
                         ComputeBranchReviewHunkIdentity(model, 0, std::filesystem::path("note.cpp"));

                     BranchReviewStateService service;
                     service.SetNote(target, BranchReviewNoteScope::Hunk, std::filesystem::path("note.cpp"),
                                     identity, "needs follow-up");

                     BranchReviewStateQueryInput query{
                         .target = target,
                         .path = std::filesystem::path("note.cpp"),
                         .model = &model,
                         .selected_hunk_index = 0,
                     };
                     const auto note = service.NoteText(query, BranchReviewNoteScope::Hunk);
                     Expect(note.has_value() && *note == "needs follow-up",
                            "note text should be queryable for hunk scope");
                   }});

  tests.push_back({"BranchReviewState/NotesAsReferences",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     BranchReviewStateService service;
                     Expect(service.NotesAsReferences(target).empty(), "no notes, no text");
                     const auto hunk = [](std::string_view path, int old_start, int old_count, int new_start,
                                          int new_count) {
                       return microide::compare::BranchReviewHunkIdentity{.path = std::filesystem::path(path),
                                                                          .old_start = old_start,
                                                                          .old_count = old_count,
                                                                          .new_start = new_start,
                                                                          .new_count = new_count,
                                                                          .content_hash = static_cast<std::uint64_t>(new_start + 1)};
                     };
                     service.SetNote(target, BranchReviewNoteScope::Hunk, "src/b.cpp", hunk("src/b.cpp", 40, 2, 41, 5),
                                     "this loop leaks\nthe handle");
                     service.SetNote(target, BranchReviewNoteScope::Hunk, "src/b.cpp", hunk("src/b.cpp", 7, 1, 7, 1),
                                     "rename this");
                     service.SetNote(target, BranchReviewNoteScope::Hunk, "src/b.cpp", hunk("src/b.cpp", 90, 3, 0, 0),
                                     "why is this gone?");
                     service.SetNote(target, BranchReviewNoteScope::File, "src/b.cpp", std::nullopt, "needs a test");
                     service.SetNote(target, BranchReviewNoteScope::File, "/repo/a.txt", std::nullopt, "typo in the title");
                     const std::string text = service.NotesAsReferences(target);
                     Expect(text == "a.txt: typo in the title\n"
                                    "src/b.cpp: needs a test\n"
                                    "src/b.cpp:7: rename this\n"
                                    "src/b.cpp:41-45: this loop leaks the handle\n"
                                    "src/b.cpp (removed lines 90-92): why is this gone?",
                            "by path then line, one line a note, repository-relative:\n" + text);
                     const BranchReviewTargetIdentity other =
                         MakeBranchReviewTargetIdentity("/repo", "other", "HEAD");
                     Expect(service.NotesAsReferences(other).empty(), "another review's notes are not this one's");
                   }});

  tests.push_back({"BranchReviewState/NotesAsReferencesNarrowToAPath",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     BranchReviewStateService service;
                     service.SetNote(target, BranchReviewNoteScope::File, "src/a.cpp", std::nullopt, "in src");
                     service.SetNote(target, BranchReviewNoteScope::File, "srcx/b.cpp", std::nullopt, "beside src");
                     service.SetNote(target, BranchReviewNoteScope::File, "top.txt", std::nullopt, "at the top");
                     Expect(service.NoteCount(target) == 3 && service.NoteCount(target, "/repo") == 3,
                            "no scope, or the repository itself, is the whole review");
                     Expect(service.NotesAsReferences(target, "src") == "src/a.cpp: in src" &&
                                service.NotesAsReferences(target, "/repo/src/") == "src/a.cpp: in src" &&
                                service.NoteCount(target, "src") == 1,
                            "a directory, relative or absolute: its files only, not srcx/");
                     Expect(service.NotesAsReferences(target, "top.txt") == "top.txt: at the top",
                            "a file: its own notes");
                     Expect(service.NoteCount(target, "docs") == 0 && service.NotesAsReferences(target, "docs").empty(),
                            "nothing under a path with no notes");
                   }});

  tests.push_back({"BranchReviewState/MostRecentTargetIsTheLastTouched",
                   [] {
                     BranchReviewStateService service;
                     Expect(service.MostRecentTarget("/repo") == nullptr, "no review yet");
                     const BranchReviewTargetIdentity first =
                         MakeBranchReviewTargetIdentity("/repo", "main", "WORKTREE");
                     const BranchReviewTargetIdentity second =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     service.SetNote(first, BranchReviewNoteScope::File, "a.txt", std::nullopt, "one");
                     service.FindOrCreateTarget(second)->last_accessed_unix_ms = 1;
                     Expect(service.MostRecentTarget("/repo") != nullptr &&
                                service.MostRecentTarget("/repo")->target == first,
                            "the review touched last");
                     Expect(service.MostRecentTarget("/elsewhere") == nullptr, "another repository's are not");
                     Expect(service.MostRecentTarget("/work/../repo") != nullptr &&
                                service.MostRecentTarget("/work/../repo")->target == first,
                            "a root that is not written in its normal form finds the same review");
                   }});

  tests.push_back({"BranchReviewState/FindingTheMostRecentTargetAllocatesNothing",
                   [] {
                     BranchReviewStateService service;
                     const std::filesystem::path root = "/home/someone/projects/a-repository-with-a-long-path";
                     const BranchReviewTargetIdentity target = MakeBranchReviewTargetIdentity(root, "main", "HEAD");
                     service.SetNote(target, BranchReviewNoteScope::File, "a.txt", std::nullopt, "one");
                     const microide::compare::BranchReviewTargetState* found = nullptr;
#if MICROIDE_PERF_HARNESS_BUILD
                     const microide::tests::perf::AllocationSnapshot before =
                         microide::tests::perf::Allocations::Snapshot();
#endif
                     for (int i = 0; i < 10; ++i) {
                       found = service.MostRecentTarget(root);
                     }
#if MICROIDE_PERF_HARNESS_BUILD
                     const microide::tests::perf::AllocationDelta delta =
                         microide::tests::perf::Allocations::DeltaSince(before);
                     Expect(delta.allocations == 0,
                            "the lookup runs every frame and should not allocate, got " +
                                std::to_string(delta.allocations));
#endif
                     Expect(found != nullptr && found->target == target, "the review is found");
                   }});

  tests.push_back({"BranchReviewState/MarkingALargeFileKeepsOtherFilesMarks",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const auto small = BuildCompareModel("a\nb\nc\nd\ne\nf\ng\nh\ni\nj\n",
                                                          "A\nb\nc\nd\ne\nf\ng\nh\ni\nJ\n");
                     std::string left;
                     std::string right;
                     for (int line = 1; line <= 4400; ++line) {
                       left += "line " + std::to_string(line) + "\n";
                       right += (line % 4 == 0 ? "changed " : "line ") + std::to_string(line) + "\n";
                     }
                     const auto big = BuildCompareModel(left, right);
                     Expect(big.hunks.size() > BranchReviewStateService::kMaxHunkEntriesPerTarget,
                            "the fixture has more hunks than a review keeps entries for");
                     BranchReviewStateService service;
                     service.SetHunkReviewed(target, "small.txt", small, 0, true);
                     service.SetFileReviewed(target, "big.txt", big, true);

                     const auto reviewed_of = [&](const std::filesystem::path& path, const auto& model) {
                       std::vector<microide::compare::BranchReviewHunkMarker> markers;
                       service.ResolveHunkMarkers({.target = target, .path = path, .model = &model}, &markers);
                       return static_cast<std::size_t>(std::count_if(markers.begin(), markers.end(), [](const auto& m) {
                         return m.status == BranchReviewMarkerStatus::Reviewed;
                       }));
                     };
                     Expect(reviewed_of("big.txt", big) == big.hunks.size(), "every hunk of the file reads reviewed");
                     Expect(reviewed_of("small.txt", small) == 1, "the other file's mark is still there");
                     Expect(service.FindTarget(target)->reviewed_hunks.size() <=
                                BranchReviewStateService::kMaxHunkEntriesPerTarget,
                            "the cap holds");
                     service.SetFileReviewed(target, "big.txt", big, false);
                     Expect(reviewed_of("big.txt", big) == 0 &&
                                service.FileStatus({.target = target, .path = "big.txt"}) ==
                                    BranchReviewMarkerStatus::Unreviewed,
                            "Unmark File takes every hunk and the file back");
                     Expect(reviewed_of("small.txt", small) == 1, "and still not the other file's");

                     service.SetFileReviewed(target, "small.txt", small, true);
                     const auto edited = BuildCompareModel("a\nb\nc\nd\ne\nf\ng\nh\ni\nj\n",
                                                           "AA\nb\nc\nd\ne\nf\ng\nh\ni\nJ\n");
                     std::vector<microide::compare::BranchReviewHunkMarker> markers;
                     service.ResolveHunkMarkers({.target = target, .path = "small.txt", .model = &edited}, &markers);
                     Expect(markers.size() == 2 && markers[0].status == BranchReviewMarkerStatus::Unreviewed &&
                                markers[1].status == BranchReviewMarkerStatus::Reviewed,
                            "the edited hunk is unmarked, the other still reviewed");
                   }});

  tests.push_back({"BranchReviewState/ASentCommentIsLeftOutUntilItIsEdited",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     BranchReviewStateService service;
                     service.SetNote(target, BranchReviewNoteScope::File, "a.cpp", std::nullopt, "first");
                     service.SetNote(target, BranchReviewNoteScope::File, "b.cpp", std::nullopt, "second");
                     Expect(service.NoteCount(target) == 2, "two comments are waiting");
                     Expect(service.MarkNotesSent(target, "a.cpp") == 1, "sending a.cpp's stamps one");
                     Expect(service.NoteCount(target) == 1 && service.NotesAsReferences(target) == "b.cpp: second",
                            "a sent comment is left out of the count and the text: " +
                                service.NotesAsReferences(target));
                     const std::uint64_t before = service.revision();
                     Expect(service.MarkNotesSent(target) == 1 && service.revision() > before,
                            "sending the rest stamps the other and is a change");
                     Expect(service.MarkNotesSent(target) == 0 && service.NoteCount(target) == 0,
                            "nothing is left to send");
                     service.SetNote(target, BranchReviewNoteScope::File, "b.cpp", std::nullopt, "second");
                     Expect(service.NoteCount(target) == 0, "saving the same text keeps it sent");
                     service.SetNote(target, BranchReviewNoteScope::File, "a.cpp", std::nullopt, "first, edited");
                     Expect(service.NotesAsReferences(target) == "a.cpp: first, edited",
                            "editing a sent comment makes it unsent again");
                   }});

  tests.push_back({"BranchReviewState/ALineCommentFollowsItsLines",
                   [] {
                     using microide::compare::BranchReviewLineNotePlacement;
                     using microide::compare::BranchReviewLineSide;
                     using microide::compare::BranchReviewLineSpan;
                     using microide::compare::HashBranchReviewHunkLines;
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const std::string base = "a\nb\nc\nd\ne\nf\ng\nh\ni\nj\n";
                     const auto written_on = BuildCompareModel(base, "a\nb\nC1\nC2\nC3\nf\ng\nh\ni\nj\n");
                     const std::filesystem::path path("f.txt");
                     const auto hunk = ComputeBranchReviewHunkIdentity(written_on, 0, path);
                     const BranchReviewLineSpan span{
                         .side = BranchReviewLineSide::New,
                         .first_offset = 1,
                         .line_count = 2,
                         .lines_hash = HashBranchReviewHunkLines(written_on, written_on.hunks[0], BranchReviewLineSide::New, 1, 2)};
                     BranchReviewStateService service;
                     service.SetLineNote(target, path, hunk, span, "why C2 and C3?");
                     service.SetNote(target, BranchReviewNoteScope::Hunk, path, hunk, "the change as a whole");
                     service.SetLineNote(target, path, hunk,
                                         BranchReviewLineSpan{.side = BranchReviewLineSide::New,
                                                              .first_offset = 0,
                                                              .line_count = 1,
                                                              .lines_hash = HashBranchReviewHunkLines(
                                                                  written_on, written_on.hunks[0], BranchReviewLineSide::New, 0, 1)},
                                         "and C1");
                     Expect(service.NoteCount(target) == 3, "a change takes several comments, each its own");
                     service.SetLineNote(target, path, hunk, span, "why C2 and C3, really?");
                     Expect(service.NoteCount(target) == 3, "the same lines again edit that comment");
                     Expect(service.NotesAsReferences(target) ==
                                "f.txt:3-5: the change as a whole\nf.txt:3: and C1\nf.txt:4-5: why C2 and C3, really?",
                            "the comments name their lines: " + service.NotesAsReferences(target));

                     std::vector<BranchReviewLineNotePlacement> placed;
                     std::vector<microide::compare::BranchReviewNote> detached;
                     const auto resolve = [&](const auto& model) {
                       detached.clear();
                       service.ResolveLineNotes({.target = target, .path = path, .model = &model}, &placed, &detached);
                       for (const BranchReviewLineNotePlacement& one : placed) {
                         if (one.text == "why C2 and C3, really?") {
                           return std::optional<BranchReviewLineNotePlacement>(one);
                         }
                       }
                       return std::optional<BranchReviewLineNotePlacement>();
                     };
                     auto at = resolve(written_on);
                     Expect(placed.size() == 2 && at.has_value() && at->hunk == 0 && at->span.first_offset == 1 &&
                                at->span.line_count == 2 && !at->outdated && detached.empty(),
                            "on its lines, as written");

                     const auto moved = BuildCompareModel(base, "new\na\nb\nC1\nC2\nC3\nf\ng\nh\ni\nj\n");
                     at = resolve(moved);
                     Expect(at.has_value() && at->hunk == 1 && at->span.first_offset == 1 && !at->outdated,
                            "a line added above moved the change: the comment moved with it");

                     const auto grown = BuildCompareModel(base, "a\nb\nC0\nC1\nC2\nC3\nf\ng\nh\ni\nj\n");
                     at = resolve(grown);
                     Expect(at.has_value() && at->hunk == 0 && at->span.first_offset == 2 && at->span.line_count == 2 &&
                                !at->outdated,
                            "a line added inside the change above its lines: found by their text");

                     const auto edited = BuildCompareModel(base, "a\nb\nC1\nC2x\nC3\nf\ng\nh\ni\nj\n");
                     at = resolve(edited);
                     Expect(at.has_value() && at->hunk == 0 && at->outdated && at->span.first_offset == 1,
                            "its lines were edited: kept where it was, flagged");

                     at = resolve(BuildCompareModel(base, base));
                     Expect(!at.has_value() && placed.empty() && detached.size() == 2,
                            "the change is gone: the comments are detached");

                     Expect(service.MarkNotesSent(target) == 3, "all three are sent");
                     at = resolve(grown);
                     service.PlaceNotes({.target = target, .path = path, .model = &grown});
                     Expect(service.NoteCount(target) == 0, "writing a found place back keeps it sent");
                     at = resolve(grown);
                     Expect(at.has_value() && at->stored_span == at->span, "and stores the place it was found at");
                     service.SetLineNote(target, path, ComputeBranchReviewHunkIdentity(grown, 0, path), at->span,
                                         "moved");
                     Expect(service.NotesAsReferences(target) == "f.txt:5-6: moved",
                            "send names the lines it is on now: " + service.NotesAsReferences(target));
                   }});

  tests.push_back({"BranchReviewState/ACommentOnRemovedLinesSaysSo",
                   [] {
                     using microide::compare::BranchReviewLineSide;
                     using microide::compare::BranchReviewLineSpan;
                     using microide::compare::HashBranchReviewHunkLines;
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const auto model = BuildCompareModel("a\nb\nc\nd\ne\n", "a\nb\ne\n");
                     const std::filesystem::path path("f.txt");
                     BranchReviewStateService service;
                     service.SetLineNote(
                         target, path, ComputeBranchReviewHunkIdentity(model, 0, path),
                         BranchReviewLineSpan{.side = BranchReviewLineSide::Old,
                                              .first_offset = 0,
                                              .line_count = 2,
                                              .lines_hash = HashBranchReviewHunkLines(model, model.hunks[0],
                                                                                      BranchReviewLineSide::Old, 0, 2)},
                         "keep these");
                     Expect(service.NotesAsReferences(target) == "f.txt (removed lines 3-4): keep these",
                            "removed lines are named as removed: " + service.NotesAsReferences(target));

                     PersistedProjectConfigState persisted{
                         .settings = {},
                         .commit_draft = std::nullopt,
                         .branch_review = ToPersistedBranchReviewState(service),
                     };
                     std::vector<std::byte> encoded;
                     PersistedProjectConfigState decoded;
                     Expect(EncodeProjectConfigRecord(persisted, &encoded) && DecodeProjectConfigRecord(encoded, &decoded),
                            "a line comment saves and loads");
                     BranchReviewStateService restored;
                     LoadBranchReviewStateFromPersisted(decoded.branch_review, &restored);
                     Expect(restored.NotesAsReferences(target) == "f.txt (removed lines 3-4): keep these",
                            "and keeps its lines: " + restored.NotesAsReferences(target));
                   }});

  tests.push_back({"BranchReviewState/AHunkNoteFollowsItsChangeOrIsDetached",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const std::string base = "a\nb\nc\nd\ne\nf\ng\nh\ni\nj\n";
                     const auto written_on = BuildCompareModel(base, "A\nb\nc\nd\ne\nf\ng\nh\ni\nJ\n");
                     const std::filesystem::path path("f.txt");
                     BranchReviewStateService service;
                     service.SetNote(target, BranchReviewNoteScope::Hunk, path,
                                     ComputeBranchReviewHunkIdentity(written_on, 1, path), "why J?");

                     std::vector<microide::compare::BranchReviewHunkMarker> markers;
                     std::vector<microide::compare::BranchReviewNote> detached;
                     const auto resolve = [&](const auto& model) {
                       service.ResolveHunkMarkers({.target = target, .path = path, .model = &model}, &markers, &detached);
                     };
                     resolve(written_on);
                     Expect(markers[1].has_note && !markers[1].note_outdated && markers[1].note_text == "why J?" &&
                                !markers[0].has_note && detached.empty(),
                            "on its hunk, as written");

                     const auto edited = BuildCompareModel(base, "A\nb\nc\nd\ne\nf\ng\nh\ni\nJJ\n");
                     resolve(edited);
                     Expect(markers[1].has_note && markers[1].note_outdated && detached.empty(),
                            "the hunk's content changed: still on it, flagged");

                     const auto moved = BuildCompareModel(base, "new\nA\nb\nc\nd\ne\nf\ng\nh\ni\nJ\n");
                     resolve(moved);
                     Expect(moved.hunks.size() == 2 && markers[1].has_note && !markers[1].note_outdated && detached.empty(),
                            "a line added above moved the change: the note moved with it");
                     const microide::compare::BranchReviewNote* shown = service.NoteOnHunk(
                         {.target = target, .path = path, .model = &moved, .selected_hunk_index = 1});
                     Expect(shown != nullptr && shown->text == "why J?" &&
                                service.NoteOnHunk({.target = target, .path = path, .model = &moved,
                                                    .selected_hunk_index = 0}) == nullptr,
                            "NoteOnHunk names the note a hunk shows");

                     const auto gone = BuildCompareModel(base, "A\nb\nc\nd\ne\nf\ng\nh\ni\nj\n");
                     resolve(gone);
                     Expect(gone.hunks.size() == 1 && !markers[0].has_note && detached.size() == 1 &&
                                detached[0].text == "why J?",
                            "the change is gone: the note is detached, not lost");
                     Expect(service.NoteCount(target) == 1, "and the export counts what the diff shows");
                   }});

  tests.push_back({"BranchReviewState/ANoteOnAddedLinesStaysOnThem",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const std::string base = "a\nb\nc\nd\ne\nf\ng\nh\n";
                     const auto written_on = BuildCompareModel(base, "a\nfirst\nb\nc\nd\ne\nf\nsecond\ng\nh\n");
                     const std::filesystem::path path("f.txt");
                     BranchReviewStateService service;
                     service.SetNote(target, BranchReviewNoteScope::Hunk, path,
                                     ComputeBranchReviewHunkIdentity(written_on, 1, path), "why second?");

                     const auto edited =
                         BuildCompareModel(base, "a\nfirst\nand more\nb\nc\nd\ne\nf\nsecond, edited\ng\nh\n");
                     std::vector<microide::compare::BranchReviewHunkMarker> markers;
                     std::vector<microide::compare::BranchReviewNote> detached;
                     service.ResolveHunkMarkers({.target = target, .path = path, .model = &edited}, &markers, &detached);
                     Expect(markers.size() == 2 && !markers[0].has_note, "the other added block did not get the note");
                     Expect(markers.size() == 2 && markers[1].has_note && markers[1].note_outdated && detached.empty(),
                            "the block was moved and edited: the note is on it, flagged");
                   }});

  tests.push_back({"BranchReviewState/ANoteIsDetachedWhenTheDiffIsEmpty",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const auto written_on = BuildCompareModel("a\nb\n", "a\nB\n");
                     const std::filesystem::path path("f.txt");
                     BranchReviewStateService service;
                     service.SetNote(target, BranchReviewNoteScope::Hunk, path,
                                     ComputeBranchReviewHunkIdentity(written_on, 0, path), "why B?");
                     const auto reverted = BuildCompareModel("a\nb\n", "a\nb\n");
                     std::vector<microide::compare::BranchReviewHunkMarker> markers;
                     std::vector<microide::compare::BranchReviewNote> detached;
                     service.ResolveHunkMarkers({.target = target, .path = path, .model = &reverted}, &markers, &detached);
                     Expect(markers.empty() && detached.size() == 1 && detached[0].text == "why B?",
                            "the last change is gone: its note is still shown");
                   }});

  tests.push_back({"BranchReviewState/UnmarkingOneChangeKeepsMarksTheCapDropped",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const auto small = BuildCompareModel("a\n1\nb\n2\nc\n3\n", "a\nX\nb\nY\nc\nZ\n");
                     BranchReviewStateService service;
                     service.SetFileReviewed(target, "small.txt", small, true);
                     service.FindOrCreateTarget(target)->reviewed_hunks.clear();

                     service.SetHunkReviewed(target, "small.txt", small, 1, false);
                     std::vector<microide::compare::BranchReviewHunkMarker> markers;
                     service.ResolveHunkMarkers({.target = target, .path = "small.txt", .model = &small}, &markers);
                     Expect(markers.size() == 3 && markers[0].status == BranchReviewMarkerStatus::Reviewed &&
                                markers[1].status == BranchReviewMarkerStatus::Unreviewed &&
                                markers[2].status == BranchReviewMarkerStatus::Reviewed,
                            "the file's mark stood for changes whose entries the cap dropped");
                   }});

  tests.push_back({"BranchReviewState/UnmarkingAChangeIgnoresAnIdenticalOnesMark",
                   [] {
                     const BranchReviewTargetIdentity target =
                         MakeBranchReviewTargetIdentity("/repo", "base", "HEAD");
                     const std::string base = "a\nsame\nb\nc\nd\nsame\ne\nlast\n";
                     const auto both = BuildCompareModel(base, "a\nSAME\nb\nc\nd\nSAME\ne\nLAST\n");
                     Expect(both.hunks.size() == 3, "two identical changes and another");
                     const std::filesystem::path path("f.txt");
                     BranchReviewStateService service;
                     service.SetHunkReviewed(target, path, both, 0, true);
                     service.SetHunkReviewed(target, path, both, 1, true);

                     const auto one = BuildCompareModel(base, "a\nSAME\nb\nc\nd\nsame\ne\nLAST\n");
                     service.SetHunkReviewed(target, path, one, 0, false);
                     Expect(HunkStatusOf(service, {.target = target, .path = path, .model = &one,
                                                   .selected_hunk_index = 0}) == BranchReviewMarkerStatus::Unreviewed,
                            "the leftover mark of the reverted twin does not mark it again");
                   }});
}

}

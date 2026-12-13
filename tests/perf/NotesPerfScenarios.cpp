#include "perf/PerfHarness.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "perf/AllocationCounter.h"
#include "project/NotesLibrary.h"
#include "util/PerformanceCounters.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/services/NotesService.h"
#include "workspace/shell/WorkspaceShell.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

namespace microide::tests::perf {
namespace {

namespace notes = microide::project::notes;
using TA = workspace::WorkspaceShell::TestAccess;

const std::filesystem::path kQuietProject = "tests/perf/fixtures/switch_project_a";
const std::filesystem::path kNotesProject = "tests/perf/fixtures/switch_project_b";
constexpr std::size_t kUnusedNotes = 500;
constexpr std::size_t kPlaceNotes = 40;
constexpr int kComparisonRounds = 3;
constexpr int kSettlingFrames = 2;
constexpr std::chrono::milliseconds kSettlingTime{1000};

std::filesystem::path ProjectNotesFolder(const std::filesystem::path& project) {
  const std::filesystem::path root = std::filesystem::absolute(project).lexically_normal();
  return notes::ScopeFolder(notes::NotesRoot(),
                            notes::Scope{.kind = notes::ScopeKind::Project,
                                         .project_key = workspace::ProjectStateDirectoryName(root)});
}

void WriteNotes(const std::filesystem::path& folder, std::size_t count) {
  if (folder.empty()) {
    throw std::runtime_error("notes perf: no notes root; the harness sets XDG_DATA_HOME");
  }
  std::filesystem::create_directories(folder);
  for (std::size_t index = 0; index < count; ++index) {
    const std::filesystem::path note = folder / ("note_" + std::to_string(index) + ".md");
    if (!std::filesystem::exists(note)) {
      std::ofstream(note) << "# Note " << index << "\n\nSome text.\n";
    }
  }
}

std::uint64_t FolderListings() {
  return util::ReadPerformanceCounter(util::PerfCounterId::NotesFolderListings);
}

void RunNotesUnusedCostsNothing(ScenarioContext& context) {
  if (!RequireFixture(context, kQuietProject, "notes_unused_costs_nothing") ||
      !RequireFixture(context, kNotesProject, "notes_unused_costs_nothing")) {
    return;
  }
  const std::filesystem::path folder = ProjectNotesFolder(kNotesProject);
  const std::filesystem::path aside = folder.parent_path() / (folder.filename().string() + ".aside");
  WriteNotes(folder, kUnusedNotes);
  const auto open_and_settle = [&context] {
    (void)context.Open(kNotesProject);
    context.PumpFrames(4);
  };
  const auto allocations_to_open = [&](bool with_notes) {
    std::filesystem::rename(with_notes ? aside : folder, with_notes ? folder : aside);
    (void)context.Open(kQuietProject);
    context.PumpFrames(2);
    const AllocationSnapshot before = Allocations::Snapshot();
    open_and_settle();
    return Allocations::DeltaSince(before).allocations;
  };

  const std::uint64_t listings_before = FolderListings();
  std::int64_t fewest_without = std::numeric_limits<std::int64_t>::max();
  std::int64_t fewest_with = std::numeric_limits<std::int64_t>::max();
  for (int round = 0; round < kComparisonRounds; ++round) {
    fewest_without = std::min(fewest_without, allocations_to_open(false));
    fewest_with = std::min(fewest_with, allocations_to_open(true));
  }
  (void)context.Open(kQuietProject);
  context.PumpFrames(2);
  context.Measure("notes_unused_costs_nothing.open_with_500_notes", open_and_settle);

  if (FolderListings() != listings_before) {
    throw std::runtime_error("notes_unused_costs_nothing: a notes folder was listed " +
                             std::to_string(FolderListings() - listings_before) +
                             " times with the Notes place never shown");
  }
  const std::optional<notes::Scope> scope = TA::Notes(context.Shell()).CurrentProjectScope();
  if (!scope.has_value() || workspace::NotesService::FolderOf(*scope) != folder) {
    throw std::runtime_error("notes_unused_costs_nothing: the 500 notes are not in the open project's notes folder");
  }
  if (fewest_with > fewest_without) {
    throw std::runtime_error("notes_unused_costs_nothing: opening the project took at least " +
                             std::to_string(fewest_with) + " allocations with 500 notes in its folder and " +
                             std::to_string(fewest_without) + " with none");
  }
}

void RunNotesPlaceIdle(ScenarioContext& context) {
  if (!RequireFixture(context, kQuietProject, "notes_place_idle")) {
    return;
  }
  WriteNotes(ProjectNotesFolder(kQuietProject), kPlaceNotes);
  (void)context.Open(kQuietProject);
  if (!context.ExecuteCommand("sidebar-show notes")) {
    throw std::runtime_error("notes_place_idle: the Notes place did not show");
  }
  context.SettleFileWrites();
  context.PumpFrames(4);
  if (TA::PluginSidebarItems(context.Shell()).size() < kPlaceNotes) {
    throw std::runtime_error("notes_place_idle: the place lists " +
                             std::to_string(TA::PluginSidebarItems(context.Shell()).size()) + " rows for " +
                             std::to_string(kPlaceNotes) + " notes, so no listing is on screen");
  }
  workspace::WorkspaceShell::RenderInvalidation frame_only;
  frame_only.frame = true;
  (void)context.Wait(kSettlingTime);
  for (int frame = 0; frame < kSettlingFrames; ++frame) {
    (void)context.PumpPartialFrame(frame_only);
  }
  const std::uint64_t listings_before = FolderListings();
  std::uint64_t wakes = 0;
  bool damaged = false;
  context.Measure("notes_place_idle.settled_frames", [&] {
    for (int frame = 0; frame < 20; ++frame) {
      const ScenarioContext::PumpedFrameDamage damage = context.PumpPartialFrame(frame_only);
      damaged = damaged || damage.full || damage.area > 0.0;
    }
  });
  wakes = context.Wait(std::chrono::milliseconds(300));
  if (damaged) {
    throw std::runtime_error("notes_place_idle: a settled frame with the Notes place showing derived damage");
  }
  if (wakes != 0) {
    throw std::runtime_error("notes_place_idle: " + std::to_string(wakes) +
                             " wakes while the Notes place sat idle");
  }
  if (FolderListings() != listings_before) {
    throw std::runtime_error("notes_place_idle: an idle place listed a notes folder again");
  }
  (void)context.ExecuteCommand("sidebar-show tree");
}

const ScenarioRegistration g_notes_unused_costs_nothing({Scenario{
    .name = "notes_unused_costs_nothing",
    .smoke = true,
    .warmup_iterations = 1,
    .tolerance_p95_percent = tolerance::kJitterWallP95,
    .tolerance_max_percent = tolerance::kJitterWallMax,
    .run = RunNotesUnusedCostsNothing,
}});

const ScenarioRegistration g_notes_place_idle({Scenario{
    .name = "notes_place_idle",
    .smoke = true,
    .warmup_iterations = 1,
    .tolerance_p95_percent = tolerance::kJitterWallP95,
    .tolerance_max_percent = tolerance::kJitterWallMax,
    .run = RunNotesPlaceIdle,
}});

}
}

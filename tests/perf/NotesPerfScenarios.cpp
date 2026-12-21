#include "perf/PerfHarness.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "perf/AllocationCounter.h"
#include "project/NotesLibrary.h"
#include "util/PerformanceCounters.h"
#include "workspace/SidebarMetrics.h"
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

std::filesystem::path NotesFolder(std::string_view folder) { return notes::FolderPath(notes::NotesRoot(), folder); }

constexpr std::size_t kFilterWorkNotes = 800;
constexpr std::size_t kFilterGeneralNotes = 400;
constexpr std::size_t kFilterOtherFolders = 8;
constexpr std::size_t kFilterNotesPerOtherFolder = 100;
constexpr std::size_t kFilterMatchEvery = 50;
constexpr std::string_view kFilterWord = "deploy";

void WriteNotes(const std::filesystem::path& folder, std::size_t count, std::size_t match_every = 0) {
  if (folder.empty()) {
    throw std::runtime_error("notes perf: no notes root; the harness sets XDG_DATA_HOME");
  }
  std::filesystem::create_directories(folder);
  for (std::size_t index = 0; index < count; ++index) {
    const std::filesystem::path note = folder / ("note_" + std::to_string(index) + ".md");
    if (!PathExistsNoThrow(note)) {
      std::ofstream out(note);
      out << "# Note " << index << "\n\nSome text about the week.\nA second line of plain prose.\n";
      if (match_every != 0 && index % match_every == 0) {
        out << "Then " << kFilterWord << " the build to staging.\n";
      }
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
  const std::filesystem::path folder = NotesFolder("Work");
  const std::filesystem::path aside = NotesFolder(".Work.aside");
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
  if (!PathExistsNoThrow(folder / "note_0.md")) {
    throw std::runtime_error("notes_unused_costs_nothing: the 500 notes are not in the notes folder");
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
  WriteNotes(NotesFolder(""), kPlaceNotes);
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

std::size_t FilterMatches(std::size_t notes) { return (notes + kFilterMatchEvery - 1) / kFilterMatchEvery; }

void RunNotesFilterTyping(ScenarioContext& context) {
  if (!RequireFixture(context, kQuietProject, "notes_filter_typing")) {
    return;
  }
  WriteNotes(NotesFolder("Work"), kFilterWorkNotes, kFilterMatchEvery);
  WriteNotes(NotesFolder("General"), kFilterGeneralNotes, kFilterMatchEvery);
  for (std::size_t folder = 0; folder < kFilterOtherFolders; ++folder) {
    WriteNotes(NotesFolder("Archive/other" + std::to_string(folder)), kFilterNotesPerOtherFolder, kFilterMatchEvery);
  }
  (void)context.Open(kQuietProject);
  if (!context.ExecuteCommand("sidebar-show notes")) {
    throw std::runtime_error("notes_filter_typing: the Notes place did not show");
  }
  context.SettleFileWrites();
  context.PumpFrames(4);
  workspace::WorkspaceShell& shell = context.Shell();
  const SDL_FRect field = workspace::NotesFilterRect(TA::CurrentLayout(shell).sidebar);
  (void)context.MousePress(field.x + field.w / 2, field.y + field.h / 2);
  (void)context.MouseRelease(field.x + field.w / 2, field.y + field.h / 2);
  context.PumpFrames(2);

  const std::string_view prefix = kFilterWord.substr(0, kFilterWord.size() - 1);
  std::vector<std::string> keys;
  for (const char key : prefix) {
    keys.emplace_back(1, key);
  }
  const std::string last_key(1, kFilterWord.back());
  context.Measure("notes_filter_typing.keystrokes", [&] {
    for (const std::string& key : keys) {
      (void)context.PumpPartialFrame(context.Type(key));
    }
  });
  TA::FlushPendingFileReads(shell);
  context.PumpFrames(1);
  context.Measure("notes_filter_typing.search_lands", [&] {
    (void)context.Type(last_key);
    TA::FlushPendingFileReads(shell);
    context.PumpFrames(1);
  });

  const std::size_t expected = FilterMatches(kFilterWorkNotes) + FilterMatches(kFilterGeneralNotes) +
                               kFilterOtherFolders * FilterMatches(kFilterNotesPerOtherFolder);
  std::size_t listed = 0;
  for (const plugin::PluginHost::SidebarItem& item : TA::PluginSidebarItems(shell)) {
    listed += !item.collapsible && !item.empty_state && !item.detail.empty() ? 1 : 0;
  }
  if (TA::Notes(shell).Search().Filter() != kFilterWord) {
    throw std::runtime_error("notes_filter_typing: the typed text did not reach the filter");
  }
  if (listed != expected) {
    throw std::runtime_error("notes_filter_typing: the search listed " + std::to_string(listed) +
                             " content matches for " + std::to_string(expected) + " notes holding the word");
  }
  context.KeyDown(SDLK_ESCAPE);
  context.KeyDown(SDLK_ESCAPE);
  TA::FlushPendingFileReads(shell);
  context.PumpFrames(2);
  (void)context.ExecuteCommand("sidebar-show tree");
}

constexpr std::size_t kSyncedNoteLines = 400;
constexpr std::string_view kSyncedTyping = "a line typed in a synced note";

void RunNotesSyncedTyping(ScenarioContext& context) {
  if (!RequireFixture(context, kQuietProject, "notes_synced_typing")) {
    return;
  }
  const std::filesystem::path note = NotesFolder("") / "synced.md";
  if (!PathExistsNoThrow(note)) {
    std::filesystem::create_directories(note.parent_path());
    std::ofstream out(note);
    for (std::size_t line = 0; line < kSyncedNoteLines; ++line) {
      out << "Line " << line << " of a note kept in step with the hub.\n";
    }
  }
  (void)context.Open(kQuietProject);
  context.SetSetting("remote.ssh_command", "false");
  context.OpenTab(note);
  context.PumpFrames(2);
  const auto type_line = [&context] {
    for (const char key : kSyncedTyping) {
      (void)context.PumpPartialFrame(context.Type(std::string(1, key)));
    }
  };
  const auto allocations_to_type = [&](bool synced) {
    context.SetSetting("notes.sync_host", synced ? "perf@notes-hub" : "");
    context.PumpFrames(2);
    const AllocationSnapshot before = Allocations::Snapshot();
    type_line();
    return Allocations::DeltaSince(before).allocations;
  };
  std::int64_t fewest_unsynced = std::numeric_limits<std::int64_t>::max();
  std::int64_t fewest_synced = std::numeric_limits<std::int64_t>::max();
  for (int round = 0; round < kComparisonRounds; ++round) {
    fewest_unsynced = std::min(fewest_unsynced, allocations_to_type(false));
    fewest_synced = std::min(fewest_synced, allocations_to_type(true));
  }
  if (!TA::NotesSync(context.Shell()).Linked()) {
    throw std::runtime_error("notes_synced_typing: notes.sync_host is set but no link was made");
  }
  context.Measure("notes_synced_typing.keystrokes", type_line);
  context.RequireNoAllocationsDuringDraw("notes_synced_typing");
  if (fewest_synced > fewest_unsynced) {
    throw std::runtime_error("notes_synced_typing: typing a line took at least " + std::to_string(fewest_synced) +
                             " allocations with sync on and " + std::to_string(fewest_unsynced) + " with it off");
  }
  context.SetSetting("notes.sync_host", "");
  context.PumpFrames(2);
}

const ScenarioRegistration g_notes_synced_typing({Scenario{
    .name = "notes_synced_typing",
    .smoke = true,
    .warmup_iterations = 1,
    .tolerance_p95_percent = tolerance::kJitterWallP95,
    .tolerance_max_percent = tolerance::kJitterWallMax,
    .run = RunNotesSyncedTyping,
}});

const ScenarioRegistration g_notes_unused_costs_nothing({Scenario{
    .name = "notes_unused_costs_nothing",
    .smoke = true,
    .warmup_iterations = 1,
    .tolerance_p95_percent = tolerance::kJitterWallP95,
    .tolerance_max_percent = tolerance::kJitterWallMax,
    .run = RunNotesUnusedCostsNothing,
}});

const ScenarioRegistration g_notes_filter_typing({Scenario{
    .name = "notes_filter_typing",
    .smoke = true,
    .warmup_iterations = 1,
    .tolerance_p95_percent = tolerance::kJitterWallP95,
    .tolerance_max_percent = tolerance::kJitterWallMax,
    .run = RunNotesFilterTyping,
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

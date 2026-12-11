#include "TestSupport.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "WorkspaceShellEventHelpers.h"
#include "support/FlowFixture.h"
#include "support/ProjectSearchWait.h"
#include "util/StringUtil.h"
#include "workspace/PickerMatchSpans.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#if MICROIDE_PERF_HARNESS_BUILD
#include "perf/AllocationCounter.h"
#endif

namespace microide::tests {
namespace {

using TestAccess = workspace::WorkspaceShell::TestAccess;
using workspace::PickerMatchRule;
using workspace::PickerMatchSpan;

constexpr SDL_Keymod kCtrl = SDL_KMOD_CTRL;

void WriteProjectFiles(const std::filesystem::path& root) {
  WriteFile(root / "src" / "scheduler.cpp", "int main() {}\n");
  WriteFile(root / "src" / "net" / "socket.cpp", "int socket() {}\n");
  WriteFile(root / "docs" / "schedule.md", "# Schedule\n");
  WriteFile(root / (std::string(120, 'q') + "_tail.cpp"), "\n");
  for (int i = 0; i < 30; ++i) {
    WriteFile(root / "lib" / ("module_" + std::to_string(i) + ".cpp"), "\n");
  }
}

void Frame(FlowFixture& fixture, std::initializer_list<SDL_Event> events) {
  (void)DispatchEvents(fixture.shell, events);
  fixture.shell.Render(fixture.canvas.renderer(), fixture.width, fixture.height);
  (void)fixture.shell.ConsumePendingRenderInvalidation();
}

std::string Spans(std::string_view label, std::string_view query, PickerMatchRule rule) {
  std::vector<PickerMatchSpan> spans;
  workspace::AppendPickerMatchSpans(label, query, rule, spans);
  std::string text;
  for (const PickerMatchSpan& span : spans) {
    text += "[" + std::string(label.substr(span.start, span.length)) + "]";
  }
  return text;
}

void TestMatchSpansFollowEachModesMatcher() {
  Expect(Spans("scheduler.cpp", "sch", PickerMatchRule::Fuzzy) == "[sch]", "a fuzzy prefix is one span");
  Expect(Spans("SchedUler.cpp", "sul", PickerMatchRule::Fuzzy) == "[S][Ul]",
         "a fuzzy match folds case and marks each matched character; got " +
             Spans("SchedUler.cpp", "sul", PickerMatchRule::Fuzzy));
  Expect(Spans("a_b_xabc", "abc", PickerMatchRule::Fuzzy) == "[abc]",
         "the fuzzy marks are the tightest window the ranking scored, not the first a; got " +
             Spans("a_b_xabc", "abc", PickerMatchRule::Fuzzy));
  Expect(Spans("scheduler.cpp", "xyz", PickerMatchRule::Fuzzy).empty(), "no match marks nothing");
  Expect(Spans("Toggle Line Comment", "com line", PickerMatchRule::EveryWord) == "[Line][Com]",
         "every word of a command query is marked, in label order; got " +
             Spans("Toggle Line Comment", "com line", PickerMatchRule::EveryWord));
  Expect(Spans("Toggle Line Comment", "lin line", PickerMatchRule::EveryWord) == "[Line]",
         "overlapping word marks merge into one span");
  Expect(Spans("Select Color Theme", "or th", PickerMatchRule::Substring) == "[or Th]",
         "a quick pick marks its whole query as one substring");
  Expect(Spans("anything", "any", PickerMatchRule::None).empty(), "go to line marks nothing");
}

const workspace::OverlayListRowViewModel* RowNamed(const workspace::OverlaySurfaceViewModel& vm,
                                                   std::string_view primary) {
  for (const workspace::OverlayListRowViewModel& row : vm.rows) {
    if (row.primary == primary) {
      return &row;
    }
  }
  return nullptr;
}

std::string Marked(const workspace::OverlayListRowViewModel& row) {
  std::string text;
  for (const workspace::OverlayMatchSpan& span : row.matches) {
    text += "[" + std::string(row.primary.substr(span.start, span.length)) + "]";
  }
  return text;
}

void TestAFileRowShowsTheNameWithItsMatchAndTheFolderDim() {
  FlowFixture fixture("main.txt", "main\n", WriteProjectFiles);
  Expect(WaitForFileIndexSize(fixture.shell, 35, std::chrono::seconds(10)), "the project is indexed");
  Frame(fixture, {KeyDownEvent(SDLK_P, kCtrl)});
  Frame(fixture, {TextInputEvent("sch")});
  const workspace::OverlaySurfaceViewModel& vm = TestAccess::RebuildOverlayViewModel(fixture.shell);
  const workspace::OverlayListRowViewModel* scheduler = RowNamed(vm, "scheduler.cpp");
  Expect(scheduler != nullptr, "the row shows the file name, not its path");
  if (scheduler != nullptr) {
    Expect(Marked(*scheduler) == "[sch]", "sch is marked in the name; got " + Marked(*scheduler));
    Expect(scheduler->detail == "src", "the folder follows, dim; got '" + std::string(scheduler->detail) + "'");
    Expect(scheduler->detail_offset > scheduler->matches.front().x + scheduler->matches.front().width,
           "the folder sits after the name");
  }
  const workspace::OverlayListRowViewModel* schedule = RowNamed(vm, "schedule.md");
  Expect(schedule != nullptr && schedule->detail == "docs", "each row names its own folder");
}

void TestATruncatedLabelMarksOnlyWhatItShows() {
  FlowFixture fixture("main.txt", "main\n", WriteProjectFiles);
  Expect(WaitForFileIndexSize(fixture.shell, 35, std::chrono::seconds(10)), "the project is indexed");
  Frame(fixture, {KeyDownEvent(SDLK_P, kCtrl)});
  Frame(fixture, {TextInputEvent("qtail")});
  const workspace::OverlaySurfaceViewModel& vm = TestAccess::RebuildOverlayViewModel(fixture.shell);
  Expect(!vm.rows.empty() && vm.rows.front().primary.ends_with("\xE2\x80\xA6"), "the long name is cut with an ellipsis");
  for (const workspace::OverlayListRowViewModel& row : vm.rows) {
    for (const workspace::OverlayMatchSpan& span : row.matches) {
      Expect(span.start + span.length <= row.primary.size() - std::string_view("\xE2\x80\xA6").size(),
             "a mark never reaches past the shown text into the ellipsis");
    }
  }
}

void TestCommandRowsMarkEveryQueryWord() {
  FlowFixture fixture("main.txt", "main\n");
  Frame(fixture, {KeyDownEvent(SDLK_P, static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT))});
  Frame(fixture, {TextInputEvent("tog comm")});
  const workspace::OverlaySurfaceViewModel& vm = TestAccess::RebuildOverlayViewModel(fixture.shell);
  Expect(!vm.rows.empty(), "commands match tog comm");
  for (const workspace::OverlayListRowViewModel& row : vm.rows) {
    std::string marked;
    for (const workspace::OverlayMatchSpan& span : row.matches) {
      marked += util::ToLowerAscii(row.primary.substr(span.start, span.length)) + "|";
    }
    if (row.primary.find("Comment") != std::string_view::npos) {
      Expect(marked == "tog|comm|", "a command row marks both words in order; '" + std::string(row.primary) +
                                       "' marked " + marked);
    }
  }
}

void TestAnEmptyFileQueryListsRecentFilesFirst() {
  FlowFixture fixture("main.txt", "main\n", WriteProjectFiles);
  Expect(WaitForFileIndexSize(fixture.shell, 35, std::chrono::seconds(10)), "the project is indexed");
  Frame(fixture, {KeyDownEvent(SDLK_P, kCtrl)});
  const workspace::OverlaySurfaceViewModel& vm = TestAccess::RebuildOverlayViewModel(fixture.shell);
  Expect(!vm.rows.empty() && vm.rows.front().primary == "main.txt",
         "the open file is the first row of an empty query");
  Expect(!vm.rows.empty() && vm.rows.front().matches.empty(), "and nothing is marked without a query");
}

#if MICROIDE_PERF_HARNESS_BUILD
std::uint64_t SettledFrameAllocations(FlowFixture& fixture) {
  Frame(fixture, {});
  const perf::AllocationSnapshot before = perf::Allocations::Snapshot();
  for (int i = 0; i < 3; ++i) {
    fixture.shell.Render(fixture.canvas.renderer(), fixture.width, fixture.height);
  }
  return perf::Allocations::DeltaSince(before).allocations;
}
#endif

void TestASettledPickerFrameDoesNotAllocate() {
  FlowFixture fixture("main.txt", "main\n", WriteProjectFiles);
  Expect(WaitForFileIndexSize(fixture.shell, 35, std::chrono::seconds(10)), "the project is indexed");
#if MICROIDE_PERF_HARNESS_BUILD
  const std::uint64_t without_picker = SettledFrameAllocations(fixture);
#endif
  Frame(fixture, {KeyDownEvent(SDLK_P, kCtrl)});
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationSnapshot typing = perf::Allocations::Snapshot();
#endif
  for (const char* letter : {"m", "o", "d", "u", "l"}) {
    Frame(fixture, {TextInputEvent(letter)});
  }
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationDelta typed = perf::Allocations::DeltaSince(typing);
  Expect(typed.allocations <= 160, "typing five characters stays within its allocation bound; made " +
                                       std::to_string(typed.allocations));
#endif
  Expect(TestAccess::RebuildOverlayViewModel(fixture.shell).rows.size() >= 12, "the picker lists the modules");
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationSnapshot rebuilding = perf::Allocations::Snapshot();
  for (int i = 0; i < 3; ++i) {
    (void)TestAccess::RebuildOverlayViewModel(fixture.shell);
  }
  const perf::AllocationDelta rebuilt = perf::Allocations::DeltaSince(rebuilding);
  Expect(rebuilt.allocations == 0, "rebuilding the settled picker's rows and highlights allocates nothing; made " +
                                       std::to_string(rebuilt.allocations));
  const std::uint64_t with_picker = SettledFrameAllocations(fixture);
  Expect(with_picker == without_picker, "an open picker adds no allocation to a settled frame: " +
                                            std::to_string(with_picker) + " with it, " +
                                            std::to_string(without_picker) + " without");
#endif
}

}

void RegisterPickerRowsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "PickerRows/MatchSpansFollowEachModesMatcher", TestMatchSpansFollowEachModesMatcher);
  AddTest(tests, "PickerRows/AFileRowShowsTheNameWithItsMatchAndTheFolderDim",
          TestAFileRowShowsTheNameWithItsMatchAndTheFolderDim);
  AddTest(tests, "PickerRows/ATruncatedLabelMarksOnlyWhatItShows", TestATruncatedLabelMarksOnlyWhatItShows);
  AddTest(tests, "PickerRows/CommandRowsMarkEveryQueryWord", TestCommandRowsMarkEveryQueryWord);
  AddTest(tests, "PickerRows/AnEmptyFileQueryListsRecentFilesFirst", TestAnEmptyFileQueryListsRecentFilesFirst);
  AddTest(tests, "PickerRows/ASettledPickerFrameDoesNotAllocate", TestASettledPickerFrameDoesNotAllocate);
}

}

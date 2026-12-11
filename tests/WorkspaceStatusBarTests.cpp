#include "TestSupport.h"

#include "editor/DiagnosticsStore.h"
#include "editor/TextViewport.h"
#include "workspace/render/RenderViewModelBuilder.h"
#include "workspace/services/StatusBarModelService.h"
#include "workspace/services/StatusBarService.h"
#include "workspace/WorkspaceContext.h"
#include "perf/AllocationCounter.h"
#include "workspace/WorkspaceLayout.h"

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::ComputeLayout;
using microide::workspace::LayoutMode;
using microide::workspace::LayoutModeInputs;
using microide::workspace::RenderViewModelBuilder;
using microide::workspace::StatusBarSegmentId;
using microide::workspace::StatusTone;
using microide::workspace::StatusBarSegmentValue;
using microide::workspace::StatusBarService;
using microide::workspace::WorkspaceContext;

void SetSegment(StatusBarService& service,
                StatusBarSegmentId id,
                std::string text,
                bool clickable = false) {
  service.SetSegment(id, StatusBarSegmentValue{
                             .text = std::move(text),
                             .tooltip = {},
                             .command = clickable ? "sidebar-show" : "",
                             .visible = true,
                         });
}

void TestStatusBarSetSegmentReportsPaintedChanges() {
  StatusBarService service;
  const auto value = [](std::string text, std::string tooltip) {
    return StatusBarSegmentValue{.text = std::move(text), .tooltip = std::move(tooltip), .visible = true};
  };
  Expect(service.SetSegment(StatusBarSegmentId::Remote, value("worky", "a")), "new text paints");
  Expect(!service.SetSegment(StatusBarSegmentId::Remote, value("worky", "b")),
         "a tooltip-only change paints nothing");
  Expect(service.SetSegment(StatusBarSegmentId::Remote, value("worky · 1 port", "b")), "new text paints");
}

void TestStatusBarBuildsVisibleSegments() {
  WorkspaceContext context;
  StatusBarService service;
  SetSegment(service, StatusBarSegmentId::Branch, "main", true);
  SetSegment(service, StatusBarSegmentId::StartupMode, "Safe mode");
  SetSegment(service, StatusBarSegmentId::LineColumn, "Ln 4, Col 2");
  SetSegment(service, StatusBarSegmentId::Lsp, "LSP: Ready", true);

  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);
  const auto vm = RenderViewModelBuilder(context).BuildStatusBar(layout, service);

  Expect(vm.visible, "status bar view model should be visible when layout reserves the strip");
  Expect(vm.rect.h > 0.0f, "status bar view model should retain the reserved rect");
  Expect(vm.left_segments.size() == 2,
         "status bar should expose branch and startup mode on the left");
  Expect(vm.right_segments.size() == 2,
         "status bar should expose line/column and LSP on the right");
  Expect(vm.left_segments[0].text == "main" && vm.left_segments[0].clickable,
         "branch segment should preserve text and clickability");
  Expect(vm.left_segments[0].id == StatusBarSegmentId::Branch,
         "status bar view model should preserve segment ids for click routing");
  Expect(vm.right_segments[1].text == "LSP: Ready" && vm.right_segments[1].clickable,
         "right-side status segments should preserve clickability");
  Expect(vm.right_segments[1].id == StatusBarSegmentId::Lsp,
         "right-side status segments should preserve ids for action dispatch");
}

void TestStatusBarNoOpsWhenNotReserved() {
  WorkspaceContext context;
  StatusBarService service;
  SetSegment(service, StatusBarSegmentId::Branch, "main");

  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, false);
  const auto vm = RenderViewModelBuilder(context).BuildStatusBar(layout, service);

  Expect(!vm.visible, "status bar should be hidden when the layout does not reserve it");
  Expect(vm.left_segments.empty() && vm.right_segments.empty(),
         "hidden status bar view model should not carry stale segments");
}

struct FixedAdvanceMeasure {
  float MeasureWidth(std::string_view text) const { return 8.0f * static_cast<float>(text.size()); }
};

void TestStatusBarSegmentsNeverOverlapOnANarrowBar() {
  microide::workspace::StatusBarViewModel vm;
  vm.visible = true;
  vm.rect = SDL_FRect{0.0f, 140.0f, 213.0f, 20.0f};
  const auto seg = [](StatusBarSegmentId id, std::string_view text) {
    microide::workspace::StatusBarSegmentViewModel s;
    s.id = id;
    s.text = text;
    s.clickable = true;
    s.runs.push_back(microide::workspace::StatusRunView{.text = text});
    return s;
  };
  vm.left_segments.push_back(seg(StatusBarSegmentId::Remote, "taskflow"));
  vm.left_segments.push_back(seg(StatusBarSegmentId::Branch, "main"));
  vm.left_segments.push_back(seg(StatusBarSegmentId::Language, "Markdown"));
  vm.right_segments.push_back(seg(StatusBarSegmentId::LineColumn, "Ln 1, Col 1"));
  vm.right_segments.push_back(seg(StatusBarSegmentId::Lsp, "LSP: Idle"));

  std::vector<std::pair<StatusBarSegmentId, SDL_FRect>> visited;
  microide::workspace::ForEachStatusBarSegmentRect(
      vm, FixedAdvanceMeasure{},
      [&](const microide::workspace::StatusBarSegmentViewModel& segment, const SDL_FRect& rect) {
        visited.emplace_back(segment.id, rect);
      });

  for (std::size_t i = 0; i < visited.size(); ++i) {
    const SDL_FRect& a = visited[i].second;
    Expect(a.x >= vm.rect.x && a.x + a.w <= vm.rect.x + vm.rect.w,
           "every visited status segment must lie inside the bar");
    for (std::size_t j = i + 1; j < visited.size(); ++j) {
      const SDL_FRect& b = visited[j].second;
      Expect(a.x + a.w <= b.x || b.x + b.w <= a.x,
             "two status segments must never be laid over each other");
    }
  }
  const auto has = [&](StatusBarSegmentId id) {
    return std::any_of(visited.begin(), visited.end(),
                       [&](const auto& entry) { return entry.first == id; });
  };
  Expect(has(StatusBarSegmentId::LineColumn) && has(StatusBarSegmentId::Lsp),
         "the right cluster keeps priority when the bar is too narrow for everything");
  Expect(!has(StatusBarSegmentId::Language),
         "a left segment with no room left is dropped, not drawn under the right cluster");

  vm.rect.w = 1000.0f;
  visited.clear();
  microide::workspace::ForEachStatusBarSegmentRect(
      vm, FixedAdvanceMeasure{},
      [&](const microide::workspace::StatusBarSegmentViewModel& segment, const SDL_FRect& rect) {
        visited.emplace_back(segment.id, rect);
      });
  Expect(visited.size() == 5, "a wide bar must lay out every segment");
}

void TestStatusBarCompactDropOrder() {
  WorkspaceContext context;
  StatusBarService service;
  SetSegment(service, StatusBarSegmentId::Remote, "microide");
  SetSegment(service, StatusBarSegmentId::Branch, "main");
  SetSegment(service, StatusBarSegmentId::Language, "C++");
  SetSegment(service, StatusBarSegmentId::Indent, "Spaces: 2");
  SetSegment(service, StatusBarSegmentId::Encoding, "UTF-8");
  SetSegment(service, StatusBarSegmentId::LineColumn, "Ln 4, Col 2");
  SetSegment(service, StatusBarSegmentId::Problems, "0 problems");
  SetSegment(service, StatusBarSegmentId::Lsp, "LSP: Ready");

  LayoutModeInputs inputs;
  inputs.user_override = LayoutModeInputs::Override::Compact;
  const auto layout = ComputeLayout(640.0f, 480.0f, true, false, 240.0f, 0.0f,
                                    inputs, true);
  const auto vm = RenderViewModelBuilder(context).BuildStatusBar(layout, service);

  Expect(vm.layout_mode == LayoutMode::Compact,
         "compact status-bar fixture should resolve compact layout mode");
  Expect(vm.left_segments.size() == 2,
         "compact status bar should keep host and branch and drop lower-priority left segments");
  Expect(vm.left_segments[0].text == "microide" && vm.left_segments[1].text == "main",
         "compact status bar should preserve host and branch order");
  const auto find_segment = [&](StatusBarSegmentId id,
                                  const microide::workspace::StatusBarSegmentList& segments) {
    return std::any_of(segments.begin(), segments.end(),
                       [&](const auto& seg) { return seg.id == id; });
  };
  Expect(!find_segment(StatusBarSegmentId::Encoding, vm.left_segments),
         "compact mode should drop the Encoding segment");
  Expect(!find_segment(StatusBarSegmentId::Language, vm.left_segments),
         "compact mode should drop the Language segment");
  Expect(!find_segment(StatusBarSegmentId::Indent, vm.left_segments),
         "compact mode should drop the Indent segment");
  Expect(find_segment(StatusBarSegmentId::Problems, vm.right_segments),
         "compact mode must keep Problems visible per spec");
  Expect(find_segment(StatusBarSegmentId::Lsp, vm.right_segments),
         "compact mode must keep LSP visible per spec");
  Expect(find_segment(StatusBarSegmentId::LineColumn, vm.right_segments),
         "compact mode must keep LineColumn visible per spec");
}

void TestStatusBarPropagatesSemanticTone() {
  WorkspaceContext context;
  StatusBarService service;
  service.SetSegment(StatusBarSegmentId::Problems,
                     StatusBarSegmentValue{
                         .text = "10 errors, 0 warnings",
                         .tooltip = {},
                         .command = "sidebar-show",
                         .visible = true,
                         .tone = StatusTone::Error,
                     });

  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);
  const auto vm = RenderViewModelBuilder(context).BuildStatusBar(layout, service);

  Expect(vm.right_segments.size() == 1, "only the Problems segment should be present");
  Expect(vm.right_segments[0].id == StatusBarSegmentId::Problems,
         "the single segment should be Problems");
  Expect(vm.right_segments[0].tone == StatusTone::Error,
         "builder must propagate the semantic tone so the render path never re-parses text");
}

struct ModelFixture {
  WorkspaceContext context;
  StatusBarService service;
  microide::workspace::StatusBarModelService model;
  microide::workspace::StatusBarModelService::Operations ops;

  ModelFixture() {
    context.current_project_state.root = "/tmp/statusbar-model";
    ops.git_availability = [](const std::filesystem::path&) {
      return microide::project::GitAvailability::NotARepository;
    };
    ops.read_head_branch = [](const std::filesystem::path&) { return std::optional<std::string>("main"); };
    ops.lsp_footer = [](std::string&, std::string&) { return false; };
  }

  void Refresh(const editor::TextViewport* viewport = nullptr) {
    model.Refresh(service, ops, context.current_project_state, viewport);
  }
  const StatusBarSegmentValue& Segment(StatusBarSegmentId id) const { return service.Segment(id); }
};

void TestATransientMessageLastsTwoSecondsAndANewerOneReplacesIt() {
  using Model = microide::workspace::StatusBarModelService;
  ModelFixture fixture;
  fixture.Refresh();
  Expect(!fixture.Segment(StatusBarSegmentId::Message).visible && !fixture.model.MessageDelayMs(0).has_value(),
         "no message, no segment and no wake");
  fixture.model.PostMessage("No references to Task", StatusTone::Info, 1000);
  fixture.Refresh();
  const StatusBarSegmentValue& message = fixture.Segment(StatusBarSegmentId::Message);
  Expect(message.visible && message.text == "No references to Task" && message.tone == StatusTone::Info,
         "a posted message shows in its tone: " + message.text);
  Expect(fixture.model.MessageDelayMs(1000) == Model::kMessageLifetimeMs && Model::kMessageLifetimeMs == 2000,
         "its one wake is 2 s out");
  fixture.model.PostMessage("No code actions", StatusTone::Default, 2500);
  fixture.Refresh();
  Expect(fixture.Segment(StatusBarSegmentId::Message).text == "No code actions" &&
             fixture.model.MessageDelayMs(2500) == Model::kMessageLifetimeMs,
         "a newer message replaces it and restarts the 2 s");
  Expect(!fixture.model.ExpireMessage(4499), "it holds until its expiry");
  fixture.Refresh();
  Expect(fixture.Segment(StatusBarSegmentId::Message).visible, "and stays shown until then");
  Expect(fixture.model.ExpireMessage(4500), "it expires at 2 s");
  fixture.Refresh();
  Expect(!fixture.Segment(StatusBarSegmentId::Message).visible && !fixture.model.MessageDelayMs(4500).has_value(),
         "an expired message leaves no segment and no wake");
  Expect(!fixture.model.ExpireMessage(9000), "expiring nothing changes nothing");
}

editor::TextViewport ViewportWith(std::string_view content) {
  editor::TextViewport viewport;
  viewport.LoadContent(content, "/tmp/statusbar-model/main.cpp");
  viewport.SetSoftTabs(true);
  viewport.SetTabSize(4);
  return viewport;
}

void TestAStatusBarForACleanRepositoryShowsTheBranchAlone() {
  ModelFixture fixture;
  fixture.ops.git_availability = [](const std::filesystem::path&) {
    return microide::project::GitAvailability::Repository;
  };
  const editor::TextViewport viewport = ViewportWith("int main() {\n    return 0;\n}\n");
  fixture.Refresh(&viewport);
  const StatusBarSegmentValue& branch = fixture.Segment(StatusBarSegmentId::Branch);
  Expect(branch.visible && branch.text == "main" && !branch.dirty, "a clean repository names its branch: " +
                                                                        branch.text);
  Expect(branch.run_count == 1 && branch.runs[0].glyph == microide::workspace::StatusGlyph::Branch &&
             branch.runs[0].text == "main",
         "the branch is its glyph and its name");
  Expect(branch.command == "sidebar-show" && branch.command_arg == "git", "the branch opens Changes");
  for (const StatusBarSegmentId hidden : {StatusBarSegmentId::Indent, StatusBarSegmentId::Encoding,
                                          StatusBarSegmentId::LineEnding, StatusBarSegmentId::Problems,
                                          StatusBarSegmentId::Lsp, StatusBarSegmentId::Remote,
                                          StatusBarSegmentId::StartupMode}) {
    Expect(!fixture.Segment(hidden).visible, std::string("a default ") +
                                                 std::string(microide::workspace::StatusBarSegmentName(hidden)) +
                                                 " segment is not shown");
  }
  Expect(fixture.Segment(StatusBarSegmentId::LineColumn).visible &&
             fixture.Segment(StatusBarSegmentId::Language).visible,
         "line/column and language are always shown");
}

void TestAStatusBarForADirtyRepositoryAddsTheDirtyDot() {
  ModelFixture fixture;
  auto& git = fixture.context.current_project_state.sidebar.git;
  git.repo_available = true;
  git.branch_label = "feature/stable-sort";
  git.entries.push_back(workspace::GitSidebarEntry{.section = workspace::GitSidebarEntry::Section::Changed,
                                                   .path = "main.cpp"});
  ++git.snapshot_generation;
  fixture.Refresh();
  const StatusBarSegmentValue& branch = fixture.Segment(StatusBarSegmentId::Branch);
  Expect(branch.visible && branch.dirty && branch.runs[0].text == "feature/stable-sort",
         "a dirty repository marks the branch with the dirty dot");
  Expect(branch.text == "feature/stable-sort, uncommitted changes",
         "and its label says so for the ui query: " + branch.text);

  git.entries.clear();
  ++git.snapshot_generation;
  fixture.Refresh();
  Expect(!fixture.Segment(StatusBarSegmentId::Branch).dirty &&
             fixture.Segment(StatusBarSegmentId::Branch).text == "feature/stable-sort",
         "a commit that cleans the tree drops the dot");
}

void TestAStatusBarOutsideARepositoryShowsNoBranch() {
  for (const auto availability :
       {microide::project::GitAvailability::NotARepository, microide::project::GitAvailability::Unknown}) {
    ModelFixture fixture;
    fixture.ops.git_availability = [availability](const std::filesystem::path&) { return availability; };
    fixture.Refresh();
    const StatusBarSegmentValue& branch = fixture.Segment(StatusBarSegmentId::Branch);
    Expect(!branch.visible && branch.text.empty(),
           "a folder that is not a repository, or not known to be one yet, shows no branch segment");
    for (const StatusBarSegmentValue& segment : fixture.service.Snapshot()) {
      Expect(segment.text.find("scm-unknown") == std::string::npos &&
                 segment.text.find("no-scm") == std::string::npos,
             "no segment says scm-unknown or no-scm: " + segment.text);
    }
  }
}

void TestAStatusBarShowsOnlyTheNonDefaultFileFacts() {
  ModelFixture fixture;
  const editor::TextViewport crlf = ViewportWith("int a;\r\nint b;\r\n");
  fixture.Refresh(&crlf);
  Expect(fixture.Segment(StatusBarSegmentId::LineEnding).visible &&
             fixture.Segment(StatusBarSegmentId::LineEnding).text == "CRLF",
         "a CRLF file shows its line ending: " + fixture.Segment(StatusBarSegmentId::LineEnding).text);
  Expect(!fixture.Segment(StatusBarSegmentId::Encoding).visible, "and not its UTF-8 encoding");

  const editor::TextViewport bom = ViewportWith("\xEF\xBB\xBFint a;\n");
  fixture.Refresh(&bom);
  Expect(fixture.Segment(StatusBarSegmentId::Encoding).text == "UTF-8 with BOM" &&
             !fixture.Segment(StatusBarSegmentId::LineEnding).visible,
         "a file with a BOM shows its encoding and not its LF line ending");

  editor::TextViewport tabs = ViewportWith("int a;\n");
  tabs.SetSoftTabs(false);
  fixture.Refresh(&tabs);
  Expect(fixture.Segment(StatusBarSegmentId::Indent).visible &&
             fixture.Segment(StatusBarSegmentId::Indent).text == "Tabs: 4",
         "an indent that differs from the configured one is shown");
  fixture.context.current_project_state.editor_preferences.soft_tabs = false;
  fixture.Refresh(&tabs);
  Expect(!fixture.Segment(StatusBarSegmentId::Indent).visible, "and hidden once it is the configured one");
}

void TestAStatusBarShowsTheLspOnlyWhileItIsNotReady() {
  ModelFixture fixture;
  const editor::TextViewport viewport = ViewportWith("int a;\n");
  fixture.Refresh(&viewport);
  Expect(!fixture.Segment(StatusBarSegmentId::Lsp).visible,
         "a language without a server, or a ready server, shows no LSP segment");

  fixture.ops.lsp_footer = [](std::string& text, std::string& tooltip) {
    text = "LSP: Starting…";
    tooltip = "Language server: Starting…";
    return true;
  };
  fixture.Refresh(&viewport);
  const StatusBarSegmentValue& lsp = fixture.Segment(StatusBarSegmentId::Lsp);
  Expect(lsp.visible && lsp.text == "LSP: Starting…" && lsp.tone == StatusTone::Warning,
         "a starting server is shown in the warning tone");
  Expect(microide::workspace::StatusBarSegmentName(StatusBarSegmentId::Lsp) == "lsp",
         "and keeps its control name");
}

void TestAStatusBarCountsProblemsWithGlyphs() {
  ModelFixture fixture;
  fixture.Refresh();
  Expect(!fixture.Segment(StatusBarSegmentId::Problems).visible, "no problems, no segment");

  auto& store = fixture.context.current_project_state.diagnostics_store;
  using editor::DiagnosticSeverity;
  const auto diagnostics = [](std::initializer_list<DiagnosticSeverity> severities) {
    std::vector<editor::Diagnostic> list;
    for (const DiagnosticSeverity severity : severities) {
      list.push_back(editor::Diagnostic{.severity = severity, .message = "m" + std::to_string(list.size())});
    }
    return list;
  };
  store.ReplaceForOwnerFile("lsp", "/tmp/statusbar-model/main.cpp",
                            diagnostics({DiagnosticSeverity::Error, DiagnosticSeverity::Error,
                                         DiagnosticSeverity::Warning}));
  fixture.Refresh();
  const StatusBarSegmentValue& both = fixture.Segment(StatusBarSegmentId::Problems);
  Expect(both.visible && both.text == "2 errors, 1 warning", "the label counts both: " + both.text);
  Expect(both.run_count == 2 && both.runs[0].glyph == microide::workspace::StatusGlyph::Error &&
             both.runs[0].tone == StatusTone::Error && both.runs[0].text == "2" &&
             both.runs[1].glyph == microide::workspace::StatusGlyph::Warning &&
             both.runs[1].tone == StatusTone::Warning && both.runs[1].text == "1",
         "it paints an error glyph with its count and a warning glyph with its count");

  store.ReplaceForOwnerFile("lsp", "/tmp/statusbar-model/main.cpp", diagnostics({DiagnosticSeverity::Warning}));
  fixture.Refresh();
  const StatusBarSegmentValue& warnings = fixture.Segment(StatusBarSegmentId::Problems);
  Expect(warnings.run_count == 1 && warnings.runs[0].glyph == microide::workspace::StatusGlyph::Warning &&
             warnings.runs[0].text == "1",
         "a count at zero is not shown beside the other");
}

void TestStatusBarSteadyRefreshDoesNotAllocate() {
  ModelFixture fixture;
  fixture.ops.git_availability = [](const std::filesystem::path&) {
    return microide::project::GitAvailability::Repository;
  };
  fixture.ops.lsp_footer = [](std::string& text, std::string& tooltip) {
    text = "LSP: Indexing 12…";
    tooltip = "language server is indexing the workspace, some results may be partial";
    return true;
  };
  editor::TextViewport viewport = ViewportWith("int a;\r\n");
  viewport.SetSoftTabs(false);

  fixture.Refresh(&viewport);
  fixture.Refresh(&viewport);
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationSnapshot before = perf::Allocations::Snapshot();
#endif
  fixture.Refresh(&viewport);
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationDelta delta = perf::Allocations::DeltaSince(before);
  Expect(delta.allocations == 0, "a status-bar refresh that changes nothing should not allocate");
#endif
  Expect(fixture.Segment(StatusBarSegmentId::Lsp).text == "LSP: Indexing 12…" &&
             fixture.Segment(StatusBarSegmentId::LineEnding).text == "CRLF" &&
             fixture.Segment(StatusBarSegmentId::Indent).text == "Tabs: 4" &&
             fixture.Segment(StatusBarSegmentId::Branch).runs[0].text == "main",
         "the settled refresh still publishes every shown segment");
}

void TestStatusBarRepoAvailabilityReflectsInSessionGitInit() {
  ModelFixture fixture;
  bool repo_valid = false;
  std::size_t probes = 0;
  fixture.ops.git_availability = [&](const std::filesystem::path&) {
    ++probes;
    return repo_valid ? microide::project::GitAvailability::Repository
                      : microide::project::GitAvailability::NotARepository;
  };

  fixture.Refresh();
  Expect(!fixture.Segment(StatusBarSegmentId::Branch).visible, "a non-repo project shows no branch");
  Expect(probes == 1, "the first refresh probes");

  fixture.Refresh();
  fixture.Refresh();
  Expect(probes == 1, "an unchanged repository must not be re-probed per frame");

  repo_valid = true;
  ++fixture.context.current_project_state.sidebar.git.repository_marker_generation;
  fixture.Refresh();
  Expect(probes == 2, "a repository change re-probes");
  Expect(fixture.Segment(StatusBarSegmentId::Branch).text == "main",
         "an in-session git init must be reflected without a stale project_root cache");

  repo_valid = false;
  ++fixture.context.current_project_state.sidebar.git.repository_marker_generation;
  fixture.Refresh();
  Expect(!fixture.Segment(StatusBarSegmentId::Branch).visible, "removing .git in-session must be reflected too");
}

void TestStatusBarNamesBranchFromHeadBeforeFirstGitSnapshot() {
  ModelFixture fixture;
  fixture.ops.git_availability = [](const std::filesystem::path&) {
    return microide::project::GitAvailability::Repository;
  };
  std::size_t head_reads = 0;
  fixture.ops.read_head_branch = [&](const std::filesystem::path&) -> std::optional<std::string> {
    ++head_reads;
    return std::string("main");
  };

  fixture.Refresh();
  Expect(fixture.Segment(StatusBarSegmentId::Branch).text == "main",
         "a repo with no snapshot yet should name its branch");
  Expect(head_reads == 1, "the HEAD read should happen once");

  fixture.Refresh();
  fixture.Refresh();
  Expect(head_reads == 1, "the HEAD branch must be cached per project root, not re-read per frame");

  ++fixture.context.current_project_state.sidebar.git.repository_marker_generation;
  fixture.ops.read_head_branch = [&](const std::filesystem::path&) -> std::optional<std::string> {
    ++head_reads;
    return std::string("feature/stable-sort");
  };
  fixture.Refresh();
  Expect(head_reads == 2, "a repository change must re-read HEAD");
  Expect(fixture.Segment(StatusBarSegmentId::Branch).text == "feature/stable-sort",
         "a checkout with no snapshot yet should show the new branch");
  fixture.Refresh();
  Expect(head_reads == 2, "the re-read is cached until the next repository change");

  ModelFixture detached;
  detached.ops.git_availability = fixture.ops.git_availability;
  detached.ops.read_head_branch = [](const std::filesystem::path&) { return std::nullopt; };
  detached.Refresh();
  Expect(detached.Segment(StatusBarSegmentId::Branch).text == "detached", "a detached HEAD says so");
}

void TestStatusBarProblemsTextAgreesInNumber() {
  Expect(workspace::ProblemsSegmentText(1, 0) == "1 error, 0 warnings",
         "one error: " + workspace::ProblemsSegmentText(1, 0));
  Expect(workspace::ProblemsSegmentText(2, 1) == "2 errors, 1 warning",
         "one warning: " + workspace::ProblemsSegmentText(2, 1));
  Expect(workspace::ProblemsSegmentText(0, 3) == "0 errors, 3 warnings", "plural");
}

}

void RegisterWorkspaceStatusBarTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WorkspaceStatusBar/ProblemsTextAgreesInNumber", TestStatusBarProblemsTextAgreesInNumber);
  AddTest(tests, "WorkspaceStatusBar/SetSegmentReportsPaintedChanges",
          TestStatusBarSetSegmentReportsPaintedChanges);
  AddTest(tests, "WorkspaceStatusBar/ACleanRepositoryShowsTheBranchAlone",
          TestAStatusBarForACleanRepositoryShowsTheBranchAlone);
  AddTest(tests, "WorkspaceStatusBar/ADirtyRepositoryAddsTheDirtyDot",
          TestAStatusBarForADirtyRepositoryAddsTheDirtyDot);
  AddTest(tests, "WorkspaceStatusBar/OutsideARepositoryShowsNoBranch", TestAStatusBarOutsideARepositoryShowsNoBranch);
  AddTest(tests, "WorkspaceStatusBar/ShowsOnlyTheNonDefaultFileFacts", TestAStatusBarShowsOnlyTheNonDefaultFileFacts);
  AddTest(tests, "WorkspaceStatusBar/ShowsTheLspOnlyWhileItIsNotReady",
          TestAStatusBarShowsTheLspOnlyWhileItIsNotReady);
  AddTest(tests, "WorkspaceStatusBar/CountsProblemsWithGlyphs", TestAStatusBarCountsProblemsWithGlyphs);
  AddTest(tests, "WorkspaceStatusBar/NamesBranchFromHeadBeforeFirstGitSnapshot",
          TestStatusBarNamesBranchFromHeadBeforeFirstGitSnapshot);
  AddTest(tests, "WorkspaceStatusBar/RepoAvailabilityReflectsInSessionGitInit",
          TestStatusBarRepoAvailabilityReflectsInSessionGitInit);
  AddTest(tests, "WorkspaceStatusBar/SteadyRefreshDoesNotAllocate",
          TestStatusBarSteadyRefreshDoesNotAllocate);
  AddTest(tests, "WorkspaceStatusBar/BuildsVisibleSegments",
          TestStatusBarBuildsVisibleSegments);
  AddTest(tests, "WorkspaceStatusBar/NoOpsWhenNotReserved",
          TestStatusBarNoOpsWhenNotReserved);
  AddTest(tests, "WorkspaceStatusBar/CompactDropOrder",
          TestStatusBarCompactDropOrder);
  AddTest(tests, "WorkspaceStatusBar/SegmentsNeverOverlapOnANarrowBar",
          TestStatusBarSegmentsNeverOverlapOnANarrowBar);
  AddTest(tests, "WorkspaceStatusBar/PropagatesSemanticTone",
          TestStatusBarPropagatesSemanticTone);
  AddTest(tests, "WorkspaceStatusBar/ATransientMessageLastsTwoSecondsAndANewerOneReplacesIt",
          TestATransientMessageLastsTwoSecondsAndANewerOneReplacesIt);
}

}

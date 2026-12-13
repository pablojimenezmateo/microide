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

void TestStatusBarGroupsEditorFactsOnTheRight() {
  WorkspaceContext context;
  StatusBarService service;
  for (std::size_t i = 0; i < static_cast<std::size_t>(StatusBarSegmentId::Count); ++i) {
    SetSegment(service, static_cast<StatusBarSegmentId>(i), "x");
  }
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);
  const auto vm = RenderViewModelBuilder(context).BuildStatusBar(layout, service);
  const auto ids = [](const microide::workspace::StatusBarSegmentList& group) {
    std::vector<StatusBarSegmentId> out;
    for (const auto& segment : group) {
      out.push_back(segment.id);
    }
    return out;
  };
  Expect(ids(vm.left_segments) == std::vector<StatusBarSegmentId>{StatusBarSegmentId::Remote,
                                                                  StatusBarSegmentId::Branch,
                                                                  StatusBarSegmentId::Worktrees,
                                                                  StatusBarSegmentId::StartupMode},
         "the left group names the project: host, branch, worktrees and startup mode");
  Expect(ids(vm.right_segments) ==
             std::vector<StatusBarSegmentId>{StatusBarSegmentId::Message, StatusBarSegmentId::Problems,
                                             StatusBarSegmentId::LineColumn, StatusBarSegmentId::Language,
                                             StatusBarSegmentId::Indent, StatusBarSegmentId::Encoding,
                                             StatusBarSegmentId::LineEnding, StatusBarSegmentId::Lsp},
         "the right group names the file: message, problems, line/column, language, indent, encoding, line "
         "ending and LSP state");
  Expect(vm.left_segments.size() + vm.right_segments.size() ==
             static_cast<std::size_t>(StatusBarSegmentId::Count),
         "every segment id belongs to one group");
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
  vm.right_segments.push_back(seg(StatusBarSegmentId::LineColumn, "Ln 1, Col 1"));
  vm.right_segments.push_back(seg(StatusBarSegmentId::Language, "Markdown"));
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
  Expect(has(StatusBarSegmentId::LineColumn) && !has(StatusBarSegmentId::Lsp),
         "line/column stays and the LSP state goes, in the documented drop order");
  Expect(!has(StatusBarSegmentId::Language),
         "the language is the first to go when the row does not fit");

  vm.rect.w = 1000.0f;
  visited.clear();
  microide::workspace::ForEachStatusBarSegmentRect(
      vm, FixedAdvanceMeasure{},
      [&](const microide::workspace::StatusBarSegmentViewModel& segment, const SDL_FRect& rect) {
        visited.emplace_back(segment.id, rect);
      });
  Expect(visited.size() == 5, "a wide bar must lay out every segment");
}

struct CompactBar {
  WorkspaceContext context;
  StatusBarService service;

  void Set(StatusBarSegmentId id, std::string text,
           std::initializer_list<microide::workspace::StatusRun> runs = {}, bool dirty = false) {
    StatusBarSegmentValue value{.text = std::move(text), .visible = true, .dirty = dirty};
    for (const microide::workspace::StatusRun& run : runs) {
      value.runs[value.run_count++] = run;
    }
    service.SetSegment(id, std::move(value));
  }

  std::vector<std::pair<StatusBarSegmentId, std::string>> Laid(float window_width) {
    LayoutModeInputs inputs;
    inputs.user_override = LayoutModeInputs::Override::Compact;
    const auto layout = ComputeLayout(window_width, 480.0f, true, false, 240.0f, 0.0f, inputs, true);
    const auto vm = RenderViewModelBuilder(context).BuildStatusBar(layout, service);
    Expect(vm.layout_mode == LayoutMode::Compact, "the fixture resolves compact layout mode");
    std::vector<std::pair<StatusBarSegmentId, std::string>> laid;
    std::vector<SDL_FRect> rects;
    microide::workspace::ForEachStatusBarSegmentRect(
        vm, FixedAdvanceMeasure{},
        [&](const microide::workspace::StatusBarSegmentViewModel& segment, const SDL_FRect& rect) {
          std::string text;
          for (const auto& run : segment.runs) {
            text += run.text;
          }
          laid.emplace_back(segment.id, std::move(text));
          for (const SDL_FRect& other : rects) {
            Expect(rect.x + rect.w <= other.x || other.x + other.w <= rect.x,
                   "two status segments never overlap at " + std::to_string(window_width));
          }
          Expect(rect.x >= vm.rect.x && rect.x + rect.w <= vm.rect.x + vm.rect.w,
                 "every segment lies inside the bar at " + std::to_string(window_width));
          rects.push_back(rect);
        });
    return laid;
  }
};

bool Laid(const std::vector<std::pair<StatusBarSegmentId, std::string>>& laid, StatusBarSegmentId id) {
  return std::any_of(laid.begin(), laid.end(), [&](const auto& entry) { return entry.first == id; });
}

void FillCompactBar(CompactBar& bar, bool lsp_shown) {
  using microide::workspace::StatusGlyph;
  using microide::workspace::StatusRun;
  bar.Set(StatusBarSegmentId::Remote, "build-box · Connecting",
          {StatusRun{.glyph = StatusGlyph::Host, .text = "build-box · Connecting"}});
  bar.Set(StatusBarSegmentId::Branch, "main, uncommitted changes",
          {StatusRun{.glyph = StatusGlyph::Branch, .text = "main"}}, true);
  bar.Set(StatusBarSegmentId::Language, "C++");
  bar.Set(StatusBarSegmentId::Indent, "Tab Size: 8");
  bar.Set(StatusBarSegmentId::Encoding, "UTF-8 with BOM");
  bar.Set(StatusBarSegmentId::LineEnding, "CRLF");
  bar.Set(StatusBarSegmentId::LineColumn, "Ln 1, Col 1");
  bar.Set(StatusBarSegmentId::Problems, "3 errors, 12 warnings",
          {StatusRun{.glyph = StatusGlyph::Error, .tone = StatusTone::Error, .text = "3"},
           StatusRun{.glyph = StatusGlyph::Warning, .tone = StatusTone::Warning, .text = "12"}});
  if (lsp_shown) {
    bar.Set(StatusBarSegmentId::Lsp, "LSP: Starting…");
  }
}

void TestStatusBarCompactDropOrder() {
  constexpr float kBreakpoint = microide::workspace::kWorkspaceLayoutCompactBreakpointDefault;
  CompactBar bar;
  FillCompactBar(bar, true);
  const auto at_breakpoint = bar.Laid(kBreakpoint);
  for (const StatusBarSegmentId id : {StatusBarSegmentId::Remote, StatusBarSegmentId::Branch,
                                      StatusBarSegmentId::LineColumn, StatusBarSegmentId::Problems,
                                      StatusBarSegmentId::Lsp}) {
    Expect(Laid(at_breakpoint, id), "at the compact breakpoint the bar keeps " +
                                        std::string(microide::workspace::StatusBarSegmentName(id)));
  }
  Expect(!Laid(at_breakpoint, StatusBarSegmentId::Language), "and drops the language first");

  for (const bool lsp_shown : {false, true}) {
    CompactBar half;
    FillCompactBar(half, lsp_shown);
    const auto laid = half.Laid(kBreakpoint / 2.0f);
    const std::string what = lsp_shown ? "at half the breakpoint, with an LSP state" : "at half the breakpoint";
    for (const StatusBarSegmentId id :
         {StatusBarSegmentId::Remote, StatusBarSegmentId::Branch, StatusBarSegmentId::LineColumn,
          StatusBarSegmentId::Problems}) {
      Expect(Laid(laid, id), what + " the bar keeps " + std::string(microide::workspace::StatusBarSegmentName(id)));
    }
    const auto host = std::find_if(laid.begin(), laid.end(),
                                   [](const auto& entry) { return entry.first == StatusBarSegmentId::Remote; });
    Expect(host != laid.end() && host->second.empty(), what + " the host keeps its glyph and drops its text");
    for (const StatusBarSegmentId id : {StatusBarSegmentId::Language, StatusBarSegmentId::Indent,
                                        StatusBarSegmentId::Encoding, StatusBarSegmentId::LineEnding}) {
      Expect(!Laid(laid, id), what + " the file facts are dropped");
    }
    if (!lsp_shown) {
      continue;
    }
    Expect(!Laid(laid, StatusBarSegmentId::Lsp),
           "a shown LSP state is the last to go, after the host's text, when the kept four need the row");
  }
}

void TestStatusBarCompactDropsInItsDocumentedOrder() {
  CompactBar bar;
  FillCompactBar(bar, true);
  const StatusBarSegmentId order[] = {StatusBarSegmentId::Language, StatusBarSegmentId::Indent,
                                      StatusBarSegmentId::Encoding, StatusBarSegmentId::LineEnding};
  std::size_t dropped = 0;
  bool host_text_gone = false;
  bool lsp_gone = false;
  for (float width = 1400.0f; width >= 360.0f; width -= 4.0f) {
    const auto laid = bar.Laid(width);
    std::size_t now_dropped = 0;
    while (now_dropped < std::size(order) && !Laid(laid, order[now_dropped])) {
      ++now_dropped;
    }
    for (std::size_t i = now_dropped; i < std::size(order); ++i) {
      Expect(Laid(laid, order[i]), "at " + std::to_string(width) + " the drops are a prefix of the order");
    }
    Expect(now_dropped >= dropped, "narrowing never brings a dropped segment back");
    dropped = now_dropped;
    const auto host = std::find_if(laid.begin(), laid.end(),
                                   [](const auto& entry) { return entry.first == StatusBarSegmentId::Remote; });
    const bool host_text = host != laid.end() && !host->second.empty();
    Expect(!host_text_gone || !host_text, "the host's text, once gone, stays gone while narrowing");
    Expect(host_text || dropped == std::size(order), "the host's text goes only after the four file facts");
    host_text_gone = !host_text;
    const bool lsp = Laid(laid, StatusBarSegmentId::Lsp);
    Expect(lsp || host_text_gone, "the LSP state goes only after the host's text");
    Expect(!lsp_gone || !lsp, "and once gone stays gone");
    lsp_gone = !lsp;
  }
  Expect(dropped == std::size(order) && host_text_gone, "the sweep reached every stage");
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

void TestAHeldMessageStaysUntilReleased() {
  ModelFixture fixture;
  fixture.model.HoldMessage("docs/guide.md");
  fixture.Refresh();
  Expect(fixture.Segment(StatusBarSegmentId::Message).text == "docs/guide.md" &&
             !fixture.model.MessageDelayMs(0).has_value() && !fixture.model.ExpireMessage(1'000'000),
         "a held message shows, wakes nothing and does not expire");
  fixture.model.HoldMessage("");
  fixture.Refresh();
  Expect(!fixture.Segment(StatusBarSegmentId::Message).visible, "releasing it clears the segment");
  fixture.model.PostMessage("File not found: x.md", StatusTone::Default, 1000);
  fixture.model.HoldMessage("");
  fixture.Refresh();
  Expect(fixture.Segment(StatusBarSegmentId::Message).text == "File not found: x.md",
         "releasing a hold leaves a posted message alone");
  fixture.model.HoldMessage("https://example.com");
  fixture.model.PostMessage("Cannot open https://example.com", StatusTone::Default, 2000);
  Expect(fixture.model.MessageDelayMs(2000).has_value(), "a posted message replaces a held one and expires");
}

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
  Expect(fixture.model.GitAvailability() == microide::project::GitAvailability::NotARepository,
         "the probe's answer is what the menus read");

  fixture.Refresh();
  fixture.Refresh();
  Expect(probes == 1, "an unchanged repository must not be re-probed per frame");

  repo_valid = true;
  ++fixture.context.current_project_state.sidebar.git.repository_marker_generation;
  fixture.Refresh();
  Expect(probes == 2, "a repository change re-probes");
  Expect(fixture.Segment(StatusBarSegmentId::Branch).text == "main",
         "an in-session git init must be reflected without a stale project_root cache");
  Expect(fixture.model.GitAvailability() == microide::project::GitAvailability::Repository,
         "a repository is reported to the menus");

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
  AddTest(tests, "WorkspaceStatusBar/GroupsEditorFactsOnTheRight",
          TestStatusBarGroupsEditorFactsOnTheRight);
  AddTest(tests, "WorkspaceStatusBar/NoOpsWhenNotReserved",
          TestStatusBarNoOpsWhenNotReserved);
  AddTest(tests, "WorkspaceStatusBar/CompactDropOrder",
          TestStatusBarCompactDropOrder);
  AddTest(tests, "WorkspaceStatusBar/CompactDropsInItsDocumentedOrder",
          TestStatusBarCompactDropsInItsDocumentedOrder);
  AddTest(tests, "WorkspaceStatusBar/SegmentsNeverOverlapOnANarrowBar",
          TestStatusBarSegmentsNeverOverlapOnANarrowBar);
  AddTest(tests, "WorkspaceStatusBar/PropagatesSemanticTone",
          TestStatusBarPropagatesSemanticTone);
  AddTest(tests, "WorkspaceStatusBar/AHeldMessageStaysUntilReleased", TestAHeldMessageStaysUntilReleased);
  AddTest(tests, "WorkspaceStatusBar/ATransientMessageLastsTwoSecondsAndANewerOneReplacesIt",
          TestATransientMessageLastsTwoSecondsAndANewerOneReplacesIt);
}

}

#include "TestSupport.h"
#include "TerminalSessionTestAccess.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/RetainedRedraw.h"
#include "support/SoftwareCanvas.h"
#include "support/TinyPng.h"
#include "render/PaintElement.h"
#include "util/JsonValue.h"
#include "workspace/control/ControlInvariantsQuery.h"
#include "workspace/control/ControlUiMarkdownView.h"
#include "workspace/markdown/MarkdownImages.h"
#include "workspace/markdown/MarkdownLinks.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"
#include "workspace/state/ToolTab.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <random>
#include <thread>
#include <utility>
#include <vector>

#include "editor/TextViewport.h"
#include "workspace/markdown/MarkdownViewService.h"
#include "workspace/services/TabStripService.h"

#if MICROIDE_PERF_HARNESS_BUILD
#include "perf/AllocationCounter.h"
#endif

namespace microide::tests {
namespace {

using namespace std::string_literals;

using microide::editor::TextViewport;
namespace editor = microide::editor;
using microide::workspace::MarkdownLayout;
using microide::workspace::MarkdownLayoutMetrics;
using microide::workspace::MarkdownRowKind;
using microide::workspace::MarkdownViewService;
using microide::workspace::PreparedFrameState;
using microide::workspace::TabEntry;
using microide::workspace::WorkspaceShell;
using WorkspaceShellTestAccess = microide::workspace::WorkspaceShell::TestAccess;

std::string MarkdownDocumentOfBytes(std::size_t bytes) {
  std::string document;
  while (document.size() < bytes) {
    document.append("## Section\n\nSome *prose* with a [link](docs/guide.md) and `code`.\n- item one\n- item two\n\n");
  }
  return document;
}

std::uint64_t AllocationsPerSnapshot(std::size_t bytes) {
  TextViewport viewport;
  viewport.LoadContent(MarkdownDocumentOfBytes(bytes), "/tmp/markdown-view-snapshot.md");
  for (int i = 0; i < 200; ++i) {
    viewport.MoveCursorTo(static_cast<std::size_t>(i * 7) % viewport.line_count(), 0);
    viewport.InsertCharacter('x');
  }
  const auto start = std::chrono::steady_clock::now();
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationSnapshot before = perf::Allocations::Snapshot();
#endif
  constexpr int kSnapshots = 1000;
  for (int i = 0; i < kSnapshots; ++i) {
    const TextViewport::TextSnapshot snapshot = viewport.SnapshotText();
    Expect(snapshot.lines.ByteSize() >= bytes, "the snapshot holds the whole document");
  }
  const auto elapsed = std::chrono::steady_clock::now() - start;
  if (std::getenv("MICROIDE_REPORT_SNAPSHOT_COST") != nullptr) {
    std::fprintf(stderr, "SnapshotText %zu bytes after 200 edits: %.2f us per call\n", bytes,
                 std::chrono::duration<double, std::micro>(elapsed).count() / kSnapshots);
  }
#if MICROIDE_PERF_HARNESS_BUILD
  return static_cast<std::uint64_t>(perf::Allocations::DeltaSince(before).allocations) / kSnapshots;
#else
  return 0;
#endif
}

void TestSnapshotCostDoesNotGrowWithTheDocument() {
  const std::uint64_t small = AllocationsPerSnapshot(4 * 1024);
  const std::uint64_t large = AllocationsPerSnapshot(1024 * 1024);
  Expect(large <= small + 2, "a snapshot of 1 MB allocates as often as one of 4 KB: " + std::to_string(large) +
                                 " against " + std::to_string(small));
}

struct FakeJobs {
  std::deque<std::function<void()>> queued;

  void RunOne() {
    std::function<void()> job = std::move(queued.front());
    queued.pop_front();
    job();
  }
};

struct LiveSnapshot {
  std::shared_ptr<int> alive;
  std::string text;
};

struct CountedSource {
  std::shared_ptr<int> alive = std::make_shared<int>(0);
  std::string text;
  std::uint64_t revision = 0;
  std::size_t bytes_override = 0;
  int taken = 0;

  long Alive() const { return alive.use_count() - 1; }

  MarkdownViewService::Source Source() {
    return MarkdownViewService::Source{
        .revision = revision,
        .bytes = bytes_override != 0 ? bytes_override : text.size(),
        .snapshot =
            [this]() -> MarkdownViewService::Materialize {
              ++taken;
              return [held = std::make_shared<LiveSnapshot>(LiveSnapshot{alive, text})](std::string& out) {
                out.append(held->text);
              };
            },
    };
  }
};

MarkdownLayoutMetrics ViewMetrics(float width) {
  return MarkdownLayoutMetrics{.width = width,
                               .ui = {.cell = 8.0f, .line = 18.0f},
                               .code = {.cell = 7.0f, .line = 16.0f},
                               .heading1 = {.cell = 12.0f, .line = 26.0f},
                               .heading2 = {.cell = 10.0f, .line = 22.0f},
                               .block_gap = 9.0f,
                               .item_gap = 2.0f,
                               .list_indent = 24.0f,
                               .quote_indent = 16.0f,
                               .cell_pad = 8.0f,
                               .code_pad = 8.0f,
                               .edge = 1.0f};
}

MarkdownViewService::Hooks FakeHooks(FakeJobs& jobs, int* frames = nullptr) {
  return MarkdownViewService::Hooks{
      .post_job = [&jobs](std::function<void()> job) { jobs.queued.push_back(std::move(job)); },
      .request_frame =
          [frames] {
            if (frames != nullptr) {
              ++*frames;
            }
          },
  };
}

std::string LaidOutText(const MarkdownLayout& layout) {
  std::string text;
  for (const auto& span : layout.spans) {
    text.append(span.text);
  }
  return text;
}

void TestManyEditsKeepTwoSnapshotsAndEndOnTheLatest() {
  FakeJobs jobs;
  MarkdownViewService service(FakeHooks(jobs));
  service.Open(1, "/p/notes.md", {});
  CountedSource source;
  long most_alive = 0;
  for (int edit = 0; edit < 200; ++edit) {
    source.text = "# Title\n\nrevision " + std::to_string(edit) + "\n";
    source.revision = static_cast<std::uint64_t>(edit + 1);
    service.Show(1, source.Source(), ViewMetrics(400.0f), 300.0f);
    most_alive = std::max(most_alive, source.Alive());
    if (edit % 7 == 0 && !jobs.queued.empty()) {
      jobs.RunOne();
      most_alive = std::max(most_alive, source.Alive());
      service.DrainCompletions();
      most_alive = std::max(most_alive, source.Alive());
    }
  }
  while (!jobs.queued.empty()) {
    jobs.RunOne();
    service.DrainCompletions();
  }
  Expect(most_alive >= 1 && most_alive <= 2, "at most two snapshots alive at once, saw " + std::to_string(most_alive));
  Expect(source.Alive() == 0, "no snapshot outlives its job");
  const MarkdownLayout* layout = service.Layout(1);
  Expect(layout != nullptr && LaidOutText(*layout).find("revision 199") != std::string::npos,
         "the view ends on the latest text");
  Expect(service.JobsStarted() < 200, "edits that arrive while a job runs coalesce");
  Expect(!service.Busy(1), "nothing is left pending");
}

void TestStaleResultsAreNotShown() {
  FakeJobs jobs;
  int frames = 0;
  MarkdownViewService service(FakeHooks(jobs, &frames));
  service.Open(1, "/p/a.md", {});
  CountedSource source{.text = "first\n", .revision = 1};
  service.Show(1, source.Source(), ViewMetrics(400.0f), 300.0f);
  const MarkdownLayout* none = service.Layout(1);
  Expect(none == nullptr, "nothing is laid out until a job completes");
  jobs.RunOne();
  source.text = "second\n";
  source.revision = 2;
  service.Show(1, source.Source(), ViewMetrics(400.0f), 300.0f);
  service.DrainCompletions();
  Expect(service.Layout(1) != nullptr && LaidOutText(*service.Layout(1)) == "first",
         "a first result is shown while its successor runs");
  Expect(jobs.queued.size() == 1, "the successor starts when the first completes");
  service.Show(1, source.Source(), ViewMetrics(200.0f), 300.0f);
  jobs.RunOne();
  service.DrainCompletions();
  const MarkdownLayout* stale_width = service.Layout(1);
  Expect(stale_width != nullptr && stale_width->metrics.width == 400.0f,
         "a result laid out for an old width is dropped");
  Expect(source.taken == 2, "a width change takes no snapshot");
  Expect(jobs.queued.size() == 1, "the width change runs as its own job");
  jobs.RunOne();
  service.DrainCompletions();
  Expect(service.Layout(1)->metrics.width == 200.0f && LaidOutText(*service.Layout(1)) == "second",
         "the view ends on the latest text and width");
  Expect(frames == 2, "each shown result asks for one frame");
  service.Show(1, source.Source(), ViewMetrics(200.0f), 300.0f);
  Expect(jobs.queued.empty() && source.taken == 2, "an unchanged view starts no job");
}

void TestAWidthChangeLandsWhileTypingGoesOn() {
  FakeJobs jobs;
  int frames = 0;
  MarkdownViewService service(FakeHooks(jobs, &frames));
  service.Open(1, "/p/a.md", {});
  CountedSource source{.text = "first\n", .revision = 1};
  service.Show(1, source.Source(), ViewMetrics(400.0f), 300.0f);
  jobs.RunOne();
  service.DrainCompletions();
  service.Show(1, source.Source(), ViewMetrics(200.0f), 300.0f);
  source.text = "second\n";
  source.revision = 2;
  service.Show(1, source.Source(), ViewMetrics(200.0f), 300.0f);
  jobs.RunOne();
  service.DrainCompletions();
  Expect(service.Layout(1) != nullptr && service.Layout(1)->metrics.width == 200.0f,
         "a result at the wanted width replaces a layout at another width though the text has moved on");
  jobs.RunOne();
  service.DrainCompletions();
  Expect(service.Layout(1)->metrics.width == 200.0f && LaidOutText(*service.Layout(1)) == "second",
         "and the view still ends on the latest text");
}

void TestACompletionAfterCloseIsDropped() {
  FakeJobs jobs;
  {
    MarkdownViewService service(FakeHooks(jobs));
    service.Open(1, "/p/a.md", {});
    CountedSource source{.text = "text\n", .revision = 1};
    service.Show(1, source.Source(), ViewMetrics(400.0f), 300.0f);
    service.Close(1);
    jobs.RunOne();
    Expect(service.DrainCompletions() == 1 && service.Layout(1) == nullptr, "a closed view takes no result");
    service.Open(2, "/p/b.md", {});
    service.Show(2, source.Source(), ViewMetrics(400.0f), 300.0f);
  }
  jobs.RunOne();
  Expect(true, "a job that finishes after the service is gone touches nothing");
}

void TestADocumentOverTheCapIsNeverSnapshotted() {
  FakeJobs jobs;
  MarkdownViewService service(FakeHooks(jobs));
  service.Open(1, "/p/huge.md", {});
  CountedSource source{.text = "x\n", .revision = 1, .bytes_override = MarkdownViewService::kMaxDocumentBytes + 1};
  service.Show(1, source.Source(), ViewMetrics(400.0f), 300.0f);
  source.revision = 2;
  service.Show(1, source.Source(), ViewMetrics(300.0f), 300.0f);
  Expect(source.taken == 0 && jobs.queued.empty(), "a document over the cap is never snapshotted or parsed");
  const MarkdownLayout* layout = service.Layout(1);
  Expect(layout != nullptr && layout->rows.size() == 1 && layout->rows.front().kind == MarkdownRowKind::TooLarge,
         "the view shows the one-line too-large state");
  TextViewport viewport;
  viewport.LoadContent(MarkdownDocumentOfBytes(64), "/p/small.md");
  const MarkdownViewService::Source real = microide::workspace::MarkdownViewSourceOf(viewport);
  Expect(real.bytes == viewport.content_bytes() && real.revision == viewport.content_revision(),
         "the viewport's source carries its size and revision");
}

struct ViewFixture {
  TemporaryDirectory temp;
  std::filesystem::path root = temp.path() / "project";
  std::filesystem::path readme = root / "README.md";
  std::filesystem::path plan = root / "plan.md";
  std::filesystem::path code = root / "main.cpp";
  WorkspaceShell shell;

  ViewFixture() {
    WriteFile(readme, "# Readme\n\nSome text.\n");
    WriteFile(plan, "# Plan\n");
    WriteFile(code, "int main() {}\n");
    WorkspaceShellTestAccess::SetWindowSize(shell, 3840, 2160);
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  }

  microide::workspace::ProjectWorkspaceState& State() { return WorkspaceShellTestAccess::CurrentProjectState(shell); }
  bool Toggle() { return WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::ToggleMarkdownView, {}); }
  std::size_t ViewCount() {
    std::size_t views = 0;
    for (const auto& group : State().editor_groups) {
      views += static_cast<std::size_t>(std::count_if(group.open_tabs.begin(), group.open_tabs.end(), [](const TabEntry& tab) {
        return tab.kind == TabEntry::Kind::MarkdownView;
      }));
    }
    return views;
  }
};

void TestToggleOpensTheViewBesideItsSource() {
  ViewFixture f;
  WorkspaceShellTestAccess::OpenFile(f.shell, f.readme);
  Expect(f.Toggle(), "the toggle runs on a Markdown tab");
  const auto& groups = f.State().editor_groups;
  Expect(groups.size() == 2, "the only group gains a neighbour");
  Expect(groups[1].open_tabs.size() == 1 && groups[1].active_tab().kind == TabEntry::Kind::MarkdownView &&
             groups[1].active_tab().path == f.readme.lexically_normal() && groups[1].active_tab().title == "README.md",
         "the neighbour holds the reading view of the document, titled with its name");
  Expect(f.State().focused_group_index == 0 && groups[0].active_tab().kind == TabEntry::Kind::Editor &&
             f.State().surface.focus == microide::workspace::FocusTarget::Editor,
         "the keyboard stays in the source");
}

void TestToggleUsesTheNeighbouringGroup() {
  ViewFixture f;
  WorkspaceShellTestAccess::OpenFile(f.shell, f.code);
  Expect(WorkspaceShellTestAccess::ExecuteAction(f.shell, WorkspaceShell::ActionId::SplitEditorRight, {}),
         "a second group opens");
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(f.shell, f.readme), "the Markdown file opens in the second group");
  Expect(f.Toggle(), "the toggle runs");
  const auto& groups = f.State().editor_groups;
  Expect(groups.size() == 2, "no group is added when a neighbour exists");
  Expect(groups[0].active_tab().kind == TabEntry::Kind::MarkdownView && groups[0].open_tabs.size() == 2,
         "the last group's neighbour is the one before it");
  Expect(f.State().focused_group_index == 1, "the keyboard stays in the source");
}

void TestToggleAtTheGroupCapUsesANeighbour() {
  ViewFixture f;
  WorkspaceShellTestAccess::OpenFile(f.shell, f.readme);
  for (int split = 0; split < 12 && WorkspaceShellTestAccess::EditorGroupCount(f.shell) < microide::workspace::kMaxEditorGroups;
       ++split) {
    (void)WorkspaceShellTestAccess::ExecuteAction(
        f.shell, split % 2 == 0 ? WorkspaceShell::ActionId::SplitEditorRight : WorkspaceShell::ActionId::SplitEditorDown,
        {});
  }
  Expect(WorkspaceShellTestAccess::EditorGroupCount(f.shell) == microide::workspace::kMaxEditorGroups,
         "the fixture reaches the group cap");
  Expect(f.Toggle(), "the toggle runs at the cap");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(f.shell) == microide::workspace::kMaxEditorGroups && f.ViewCount() == 1,
         "the view opens in an existing group");
}

void TestASecondToggleClosesTheView() {
  ViewFixture f;
  WorkspaceShellTestAccess::OpenFile(f.shell, f.readme);
  Expect(f.Toggle() && f.ViewCount() == 1, "the first toggle opens the view");
  Expect(f.Toggle(), "the second toggle runs");
  Expect(f.ViewCount() == 0 && f.State().editor_groups.size() == 1 &&
             f.State().editor_groups[0].open_tabs.size() == 1 &&
             f.State().editor_groups[0].active_tab().path == f.readme.lexically_normal(),
         "the view closes and no other tab changes");
}

void TestToggleRefusesADocumentThatIsNotMarkdown() {
  ViewFixture f;
  WorkspaceShellTestAccess::OpenFile(f.shell, f.code);
  (void)WorkspaceShellTestAccess::ExecuteActionFromMenu(f.shell, WorkspaceShell::ActionId::ToggleMarkdownView);
  Expect(f.ViewCount() == 0 && f.State().editor_groups.size() == 1, "no tab opens");
  const auto& toasts = WorkspaceShellTestAccess::ActiveNotifications(f.shell);
  Expect(std::any_of(toasts.begin(), toasts.end(),
                     [](const auto& toast) { return toast.message.find("Markdown documents") != std::string::npos; }),
         "the refusal says the reading view is for Markdown documents");
}

void TestAltXTogglesTheTaskOnTheCaretsLine() {
  ViewFixture f;
  WriteFile(f.plan, "# Plan\n- [ ] ship it\n");
  WorkspaceShellTestAccess::OpenFile(f.shell, f.plan);
  editor::TextViewport& source = WorkspaceShellTestAccess::ActiveEditor(f.shell);
  source.MoveCursorTo(1, 9);
  Expect(SendKeyDown(f.shell, SDLK_X, SDL_KMOD_ALT), "Alt+X is handled in the editor");
  Expect(source.lines()[1] == "- [x] ship it" && source.cursor_line() == 1 && source.cursor_column() == 9,
         "the task is checked and the caret stays: " + std::string(source.lines()[1]));
  Expect(SendKeyDown(f.shell, SDLK_X, SDL_KMOD_ALT) && source.lines()[1] == "- [ ] ship it",
         "a second Alt+X unchecks it");
}

void TestToggleTaskRefusesALineThatIsNotATask() {
  ViewFixture f;
  WorkspaceShellTestAccess::OpenFile(f.shell, f.readme);
  editor::TextViewport& source = WorkspaceShellTestAccess::ActiveEditor(f.shell);
  source.MoveCursorTo(2, 0);
  Expect(!WorkspaceShellTestAccess::IsActionEnabled(f.shell, WorkspaceShell::ActionId::ToggleTask) &&
             WorkspaceShellTestAccess::ActionDisabledReason(f.shell, WorkspaceShell::ActionId::ToggleTask) ==
                 "no task item on the caret's line",
         "Toggle Task is unavailable off a task, and says why");
  (void)WorkspaceShellTestAccess::ExecuteActionFromMenu(f.shell, WorkspaceShell::ActionId::ToggleTask);
  Expect(source.lines()[2] == "Some text.", "running it anyway leaves the line untouched");
}

void TestClosingTheLastSourceClosesTheView() {
  ViewFixture f;
  WorkspaceShellTestAccess::OpenFile(f.shell, f.plan);
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(f.shell, f.readme), "a second document opens");
  Expect(f.Toggle() && f.ViewCount() == 1, "the view of README.md opens");
  Expect(WorkspaceShellTestAccess::ExecuteAction(f.shell, WorkspaceShell::ActionId::SplitEditorDown, {}),
         "a second source tab of README.md opens in a split");
  const std::size_t clone_group = f.State().focused_group_index;
  WorkspaceShellTestAccess::CloseTab(f.shell, f.State().editor_groups[clone_group].active_tab_index);
  Expect(f.ViewCount() == 1, "the view stays while another source tab is open");
  f.State().focused_group_index = 0;
  WorkspaceShellTestAccess::CloseTab(f.shell, f.State().editor_groups[0].active_tab_index);
  Expect(f.ViewCount() == 0, "closing the last source tab closes the view");
  Expect(f.State().editor_groups.size() == 1 && f.State().editor_groups[0].active_tab().path == f.plan.lexically_normal(),
         "the other document is untouched");
}

std::string ShownText(const microide::workspace::PreparedFrameState::MarkdownViewPaint& view) {
  return view.layout == nullptr ? std::string() : LaidOutText(*view.layout);
}

template <typename Done>
bool RenderUntil(WorkspaceShell& shell, SoftwareCanvas& canvas, Done&& done) {
  for (int attempt = 0; attempt < 5000; ++attempt) {
    WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer());
    if (done()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    (void)WorkspaceShellTestAccess::ReloadProjectIfFilesChanged(shell);
  }
  return false;
}

template <typename Done>
bool RenderUntil(ViewFixture& f, SoftwareCanvas& canvas, Done&& done) {
  return RenderUntil(f.shell, canvas, std::forward<Done>(done));
}

void TestTheViewFollowsItsSourceThroughSaveAs() {
  ViewFixture f;
  WorkspaceShellTestAccess::OpenFile(f.shell, f.readme);
  Expect(f.Toggle(), "the reading view opens");
  std::string error;
  const std::filesystem::path guide = f.root / "guide.md";
  Expect(WorkspaceShellTestAccess::SaveTabAs(f.shell, 0, guide, &error), "the source is saved under another name: " + error);
  const auto view = microide::workspace::FindMarkdownView(f.State(), guide.lexically_normal());
  Expect(f.ViewCount() == 1 && view.has_value() &&
             f.State().editor_groups[view->group].open_tabs[view->tab].title == "guide.md",
         "the reading view reads the document its source now is, under its new name");
  Expect(microide::workspace::CheckWorkspaceInvariants(f.State()).violations.empty(),
         "and the workspace's invariants hold: no reading view is left without a source");

  Expect(WorkspaceShellTestAccess::SaveTabAs(f.shell, 0, f.root / "guide.txt", &error),
         "the source is saved as a file that is not Markdown: " + error);
  Expect(f.ViewCount() == 0, "a document that stopped being Markdown has no reading view");
}

void TestTheViewFollowsItsSourceThroughARename() {
  ViewFixture f;
  SoftwareCanvas canvas(1600, 900);
  WorkspaceShellTestAccess::SetWindowSize(f.shell, 1600, 900);
  const std::filesystem::path docs = f.root / "docs";
  const std::filesystem::path guide = docs / "guide.md";
  WriteFile(guide, "# Guide\n\nBody.\n");
  WorkspaceShellTestAccess::OpenFile(f.shell, guide);
  Expect(f.Toggle() && f.ViewCount() == 1, "the view of guide.md opens");
  f.shell.Render(canvas.renderer(), 1600, 900);
  const auto bound = [&]() -> const std::filesystem::path* {
    const auto& view = WorkspaceShellTestAccess::MarkdownViewPaintOf(f.shell, 1);
    microide::workspace::MarkdownViewService* views = WorkspaceShellTestAccess::MarkdownViews(f.shell);
    return views == nullptr ? nullptr : views->Document(view.id);
  };
  Expect(bound() != nullptr && *bound() == guide.lexically_normal(), "the service reads the document's folder");

  const std::filesystem::path manual = (f.root / "manual" / "guide.md").lexically_normal();
  WorkspaceShellTestAccess::PrepareRenamePrompt(f.shell, docs, "manual");
  WorkspaceShellTestAccess::ConfirmPromptSurface(f.shell);
  const TabEntry& view_tab = f.State().editor_groups[1].active_tab();
  Expect(RenderUntil(f, canvas, [&] { return view_tab.path == manual && bound() != nullptr && *bound() == manual; }),
         "renaming the source's folder moves the view's tab and the folder its images and links resolve in: " +
             view_tab.path.generic_string());
  Expect(f.ViewCount() == 1 && view_tab.kind == TabEntry::Kind::MarkdownView && view_tab.title == "guide.md",
         "the view stays open, titled with its document");
  Expect(WorkspaceShellTestAccess::MarkdownViewPaintOf(f.shell, 1).shown, "the view still shows its source");
}

void TestTheViewsTabFitsItsTitleBesideItsGlyph() {
  ViewFixture f;
  SoftwareCanvas canvas(1600, 900);
  WorkspaceShellTestAccess::SetWindowSize(f.shell, 1600, 900);
  WorkspaceShellTestAccess::OpenFile(f.shell, f.readme);
  Expect(f.Toggle(), "the view opens");
  f.shell.Render(canvas.renderer(), 1600, 900);
  const SDL_FRect source_tab = WorkspaceShellTestAccess::GroupEditorTabRect(f.shell, 0, 0);
  const SDL_FRect view_tab = WorkspaceShellTestAccess::GroupEditorTabRect(f.shell, 1, 0);
  Expect(std::abs(view_tab.w - source_tab.w - microide::workspace::kStripTabLeadingGlyphAdvance) < 0.5f,
         "the view's tab is its title's width plus the glyph's, so README.md is not cut short: " +
             std::to_string(view_tab.w) + " beside " + std::to_string(source_tab.w));
}

void TestTheViewShowsUnsavedText() {
  ViewFixture f;
  SoftwareCanvas canvas(1600, 900);
  WorkspaceShellTestAccess::SetWindowSize(f.shell, 1600, 900);
  WorkspaceShellTestAccess::OpenFile(f.shell, f.readme);
  Expect(f.Toggle(), "the view opens");
  const auto& view = WorkspaceShellTestAccess::MarkdownViewPaintOf(f.shell, 1);
  Expect(RenderUntil(f, canvas, [&] { return ShownText(view).find("Some text.") != std::string::npos; }),
         "the view shows the document: " + ShownText(view));
  Expect(view.shown && view.rect.w > 0.0f, "the view is prepared in the neighbouring group");
  editor::TextViewport& source = WorkspaceShellTestAccess::FocusedGroupTabEditor(f.shell, 0);
  source.MoveCursorTo(0, 0);
  source.InsertText("## Next steps\n\n");
  Expect(RenderUntil(f, canvas, [&] { return ShownText(view).find("Next steps") != std::string::npos; }),
         "an unsaved edit appears without any action");
  const auto heading = std::find_if(view.layout->rows.begin(), view.layout->rows.end(), [](const auto& row) {
    return row.face == microide::workspace::MarkdownFace::Heading2;
  });
  Expect(heading != view.layout->rows.end(), "## is drawn as a level-two heading");
}

void TestAViewOffScreenStartsNoJobAndCatchesUp() {
  ViewFixture f;
  SoftwareCanvas canvas(1600, 900);
  WorkspaceShellTestAccess::SetWindowSize(f.shell, 1600, 900);
  WorkspaceShellTestAccess::OpenFile(f.shell, f.readme);
  Expect(f.Toggle(), "the view opens");
  const auto& view = WorkspaceShellTestAccess::MarkdownViewPaintOf(f.shell, 1);
  Expect(RenderUntil(f, canvas, [&] { return ShownText(view).find("Readme") != std::string::npos; }), "the view renders");
  f.State().focused_group_index = 1;
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(f.shell, f.plan), "another tab covers the view");
  f.State().focused_group_index = 0;
  MarkdownViewService& service = *WorkspaceShellTestAccess::MarkdownViews(f.shell);
  const std::uint64_t jobs = service.JobsStarted();
  editor::TextViewport& source = WorkspaceShellTestAccess::FocusedGroupTabEditor(f.shell, 0);
  source.MoveCursorTo(0, 0);
  source.InsertText("Hidden edit\n\n");
  for (int frame = 0; frame < 5; ++frame) {
    WorkspaceShellTestAccess::RenderFrameWithRenderer(f.shell, canvas.renderer());
  }
  Expect(service.JobsStarted() == jobs && !view.shown, "a view that is not on screen starts no job");
  f.State().focused_group_index = 1;
  WorkspaceShellTestAccess::ActivateTab(f.shell, 0);
  Expect(RenderUntil(f, canvas, [&] { return ShownText(view).find("Hidden edit") != std::string::npos; }),
         "the view catches up when it is shown again");
}

void TestHeadingFacesLiveOnlyWhileAViewIsOpen() {
  ViewFixture f;
  SoftwareCanvas canvas(1600, 900);
  WorkspaceShellTestAccess::SetWindowSize(f.shell, 1600, 900);
  WorkspaceShellTestAccess::OpenFile(f.shell, f.readme);
  WorkspaceShellTestAccess::RenderFrameWithRenderer(f.shell, canvas.renderer());
  Expect(WorkspaceShellTestAccess::MarkdownViews(f.shell) == nullptr, "no view service exists before a view opens");
  Expect(f.Toggle(), "the view opens");
  WorkspaceShellTestAccess::RenderFrameWithRenderer(f.shell, canvas.renderer());
  MarkdownViewService* service = WorkspaceShellTestAccess::MarkdownViews(f.shell);
  Expect(service != nullptr && service->HeadingFacesLoaded() && service->ViewCount() == 1,
         "the heading faces are made with the first view");
  Expect(f.Toggle(), "the view closes");
  WorkspaceShellTestAccess::RenderFrameWithRenderer(f.shell, canvas.renderer());
  Expect(!service->HeadingFacesLoaded() && service->ViewCount() == 0, "and destroyed with the last");
}

std::string RichDocument() {
  std::string text = "---\ntitle: rich\n---\n# Title\n\n## Section\n\n";
  for (int i = 0; i < 12; ++i) {
    const std::string n = std::to_string(i);
    text += "Paragraph " + n + " with **bold**, *italic*, `code` and a [link " + n + "](https://example.com/" + n + ") beside [another](#title).\n\n";
    text += "- item " + n + "\n  - nested\n- [ ] open task\n- [x] done task\n\n1. first\n2. second\n\n";
    text += "> quoted " + n + "\n> > deeper\n\n```cpp\nint value" + n + " = " + n + ";\n```\n\n";
    text += "| a | b |\n|:--|--:|\n| " + n + " | ~~gone~~ |\n\n---\n\n";
  }
  return text;
}

struct PaintFixture {
  static constexpr int kWidth = 1600;
  static constexpr int kHeight = 900;
  ViewFixture f;
  SoftwareCanvas canvas;

  explicit PaintFixture(float scale = 1.0f)
      : canvas(static_cast<int>(kWidth * scale), static_cast<int>(kHeight * scale)) {
    if (scale != 1.0f) {
      Expect(SDL_SetRenderLogicalPresentation(canvas.renderer(), kWidth, kHeight, SDL_LOGICAL_PRESENTATION_STRETCH),
             "the canvas takes a scaled presentation");
      f.shell.SetWindowPresentationState(WorkspaceShell::WindowPresentationState{
          .logical_width = kWidth, .logical_height = kHeight, .scale_x = scale, .scale_y = scale});
    }
    WriteFile(f.readme, RichDocument());
    WorkspaceShellTestAccess::SetWindowSize(f.shell, kWidth, kHeight);
    WorkspaceShellTestAccess::OpenFile(f.shell, f.readme);
    Expect(f.Toggle(), "the view opens");
    Settle();
  }

  MarkdownViewService& Service() { return *WorkspaceShellTestAccess::MarkdownViews(f.shell); }
  const PreparedFrameState::MarkdownViewPaint& View() { return WorkspaceShellTestAccess::MarkdownViewPaintOf(f.shell, 1); }
  editor::TextViewport& Source() { return f.State().editor_groups[0].active_tab().editor_state->viewport; }
  std::uint64_t ViewId() { return f.State().editor_groups[1].active_tab().stable_id; }

  void Settle() {
    for (int attempt = 0; attempt < 5000; ++attempt) {
      f.shell.Render(canvas.renderer(), kWidth, kHeight);
      (void)f.shell.ConsumePendingRenderInvalidation();
      if (WorkspaceShellTestAccess::MarkdownViews(f.shell) != nullptr && !Service().Busy(ViewId()) &&
          View().layout != nullptr) {
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      (void)WorkspaceShellTestAccess::ReloadProjectIfFilesChanged(f.shell);
    }
    Expect(false, "the view settles");
  }

  void ExpectFresh(const std::string& what) {
    workspace::RenderInvalidation damage;
    damage.rects.push_back(SDL_FRect{0.0f, 0.0f, 1.0f, 1.0f});
    for (int attempt = 0; attempt < 5000; ++attempt) {
      (void)f.shell.PrepareFrameOnce(canvas.renderer(), kWidth, kHeight);
      damage.Merge(f.shell.ConsumePendingRenderInvalidation());
      if (!Service().Busy(ViewId())) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      (void)WorkspaceShellTestAccess::ReloadProjectIfFilesChanged(f.shell);
      damage.Merge(f.shell.ConsumePendingRenderInvalidation());
    }
    const auto diff = PaintAndDiffWithFullRepaint(f.shell, canvas, kWidth, kHeight, damage, [this] {
      WorkspaceShellTestAccess::HoldCaretLit(f.shell);
    });
    Expect(diff.identical(), what + " should paint what a full repaint paints; " + DescribePixelDiff(diff));
  }
};

void TestAnotherViewOfEqualGenerationBroughtToThePaneIsPainted() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  PaintFixture p;
  std::string other = RichDocument();
  std::replace(other.begin(), other.end(), 'e', 'a');
  WriteFile(p.f.plan, other);
  p.f.State().focused_group_index = 0;
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(p.f.shell, p.f.plan), "a second document opens");
  Expect(p.f.Toggle(), "its view opens beside the first one's");
  auto& group = p.f.State().editor_groups[1];
  Expect(group.open_tabs.size() == 2, "fixture: both views share the group");
  for (const std::size_t tab : {std::size_t{0}, std::size_t{1}}) {
    group.active_tab_index = tab;
    p.Settle();
  }
  Expect(p.Service().LayoutGeneration(group.open_tabs[0].stable_id) ==
             p.Service().LayoutGeneration(group.open_tabs[1].stable_id),
         "fixture: the two views were laid out equally often");
  group.active_tab_index = 0;
  p.ExpectFresh("the first document's view brought back to the pane");
}

void TestMarkdownViewRowDamageFollowsEveryStateTransition() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  for (const auto [seed, scale] : {std::pair{5u, 1.0f}, std::pair{17u, 1.0f}, std::pair{23u, 1.5f}}) {
    PaintFixture p(scale);
    std::mt19937 rng(seed);
    for (int step = 0; step < 40; ++step) {
      std::string op;
      switch (rng() % 6) {
        case 0:
          p.Service().ScrollBy(p.ViewId(), static_cast<float>(static_cast<int>(rng() % 400) - 150));
          op = "scroll the view";
          break;
        case 1: {
          const std::size_t line = rng() % p.Source().line_count();
          p.Source().MoveCursorTo(line, 0);
          const char* inserts[] = {"**", "# ", "- ", "text ", "\n", "`", "> "};
          p.Source().InsertText(inserts[rng() % std::size(inserts)]);
          op = "edit line " + std::to_string(line);
          break;
        }
        case 2: {
          const std::uint32_t current = p.Service().HoveredLink(p.ViewId());
          const std::uint32_t link =
              current != 0 && rng() % 2 == 0 ? current + 1 : static_cast<std::uint32_t>(rng() % 26);
          p.Service().SetHoveredLink(p.ViewId(), link);
          op = "hover link " + std::to_string(link);
          break;
        }
        case 3:
          p.Source().SetScrollLine(rng() % p.Source().line_count());
          op = "scroll the source";
          break;
        case 4: {
          const std::vector<PreparedFrameState::MarkdownCodeActionsPaint>& shown = p.View().code_actions;
          const microide::workspace::MarkdownCodeAction action =
              shown.empty() || rng() % 3 == 0
                  ? microide::workspace::MarkdownCodeAction{}
                  : microide::workspace::MarkdownCodeAction{.block = shown[rng() % shown.size()].block,
                                       .kind = rng() % 2 == 0 ? microide::workspace::MarkdownCodeActionKind::Copy
                                                              : microide::workspace::MarkdownCodeActionKind::PasteToTerminal};
          p.Service().SetHoveredCodeAction(p.ViewId(), action);
          op = "hover code action " + std::to_string(static_cast<int>(action.kind)) + " of block " +
               std::to_string(action.block);
          break;
        }
        default:
          Expect(WorkspaceShellTestAccess::ExecuteCommandLine(p.f.shell, "toggle-theme"), "the theme toggles");
          op = "toggle the theme";
          break;
      }
      p.ExpectFresh("seed " + std::to_string(seed) + " step " + std::to_string(step) + " (" + op + ")");
    }
  }
}

std::vector<render::PaintOverrun> OverrunsOfARender(PaintFixture& p, int width, int height) {
  const bool was_recording = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  p.f.shell.Render(p.canvas.renderer(), width, height);
  (void)p.f.shell.ConsumePendingRenderInvalidation();
  render::SetPaintOverrunRecording(was_recording);
  return render::TakePaintOverruns();
}

void ExpectNoOverrun(const std::vector<render::PaintOverrun>& overruns, const std::string& what) {
  for (const render::PaintOverrun& overrun : overruns) {
    Expect(false, what + ": " + overrun.element + " drew " + std::to_string(overrun.draw_logical.w) + "x" +
                      std::to_string(overrun.draw_logical.h) + " at " + std::to_string(overrun.draw_logical.x) + "," +
                      std::to_string(overrun.draw_logical.y) + ", outside its " +
                      std::to_string(overrun.element_logical.w) + "x" + std::to_string(overrun.element_logical.h) +
                      " at " + std::to_string(overrun.element_logical.x) + "," +
                      std::to_string(overrun.element_logical.y));
  }
}

void TestANarrowedViewPaintsInsideItsRowsBeforeItsReflow() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  PaintFixture p;
  constexpr int kNarrow = 900;
  WorkspaceShellTestAccess::SetWindowSize(p.f.shell, kNarrow, PaintFixture::kHeight);
  const std::vector<render::PaintOverrun> overruns = OverrunsOfARender(p, kNarrow, PaintFixture::kHeight);
  Expect(p.View().layout != nullptr && p.View().layout->metrics.width > p.View().content.w,
         "the frame after the pane narrows still shows the layout made for the wider pane");
  ExpectNoOverrun(overruns, "a view narrowed before its reflow lands");
  p.Settle();
  Expect(p.View().layout->metrics.width == std::floor(p.View().content.w), "the reflow for the new width lands");
}

void TestAViewPaintsInsideItsRowsWhenItsFacesChangeBeforeItsReflow() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  PaintFixture p(1.5f);
  const float line_before = p.View().layout->metrics.ui.line;
  Expect(line_before != std::floor(line_before), "at 1.5 a line is a fractional number of logical pixels");
  p.f.shell.SetWindowPresentationState(WorkspaceShell::WindowPresentationState{
      .logical_width = PaintFixture::kWidth, .logical_height = PaintFixture::kHeight, .scale_x = 1.0f, .scale_y = 1.0f});
  const std::vector<render::PaintOverrun> overruns = OverrunsOfARender(p, PaintFixture::kWidth, PaintFixture::kHeight);
  Expect(p.View().layout == nullptr || p.View().layout->metrics.ui.line != line_before,
         "the frame after the faces change shows no rows laid out for the old faces");
  ExpectNoOverrun(overruns, "a view whose faces changed before its reflow lands");
  p.Settle();
  Expect(p.View().layout != nullptr && p.View().layout->metrics.ui.line != line_before,
         "the reflow for the new faces lands");
  ExpectNoOverrun(OverrunsOfARender(p, PaintFixture::kWidth, PaintFixture::kHeight), "the reflowed view");
}

void TestATableWiderThanTheViewStaysInsideItsRows() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  PaintFixture p;
  std::string header = "|";
  std::string delimiter = "|";
  std::string cells = "|";
  for (int c = 0; c < 60; ++c) {
    header += " h" + std::to_string(c) + " |";
    delimiter += "---|";
    cells += " " + std::to_string(c) + " |";
  }
  p.Source().MoveCursorTo(0, 0);
  p.Source().InsertText(header + "\n" + delimiter + "\n" + cells + "\n\n");
  p.Settle();
  const MarkdownLayout& layout = *p.View().layout;
  Expect(!layout.edges.empty() && *std::max_element(layout.edges.begin(), layout.edges.end()) > p.View().content.w,
         "sixty columns at their least width are wider than the view");
  ExpectNoOverrun(OverrunsOfARender(p, PaintFixture::kWidth, PaintFixture::kHeight),
                  "a table wider than the view");
}

workspace::RenderInvalidation DamageOfAPrepare(PaintFixture& p) {
  (void)p.f.shell.PrepareFrameOnce(p.canvas.renderer(), PaintFixture::kWidth, PaintFixture::kHeight);
  return p.f.shell.ConsumePendingRenderInvalidation();
}

void TestASettledViewDerivesNoDamage() {
  PaintFixture p;
  WorkspaceShellTestAccess::HoldCaretLit(p.f.shell);
  (void)DamageOfAPrepare(p);
  WorkspaceShellTestAccess::HoldCaretLit(p.f.shell);
  const workspace::RenderInvalidation again = DamageOfAPrepare(p);
  Expect(!again.full && again.rects.empty(),
         "preparing a settled reading view again derives no damage; damaged " +
             std::string(again.full ? "everything" : DescribeRects(again.rects)));
}

void TestTheSourcesCaretBlinkingBesideASettledViewDamagesOnlyTheCaret() {
  PaintFixture p;
  WorkspaceShellTestAccess::HoldCaretLit(p.f.shell);
  (void)DamageOfAPrepare(p);
  WorkspaceShellTestAccess::HoldCaretHidden(p.f.shell);
  const workspace::RenderInvalidation blink = DamageOfAPrepare(p);
  Expect(!blink.full && blink.rects.size() == 1,
         "the caret going dark in the source is one damaged rect; damaged " +
             std::string(blink.full ? "everything" : DescribeRects(blink.rects)));
  if (blink.full || blink.rects.size() != 1) {
    return;
  }
  const SDL_FRect row = blink.rects.front();
  const SDL_FRect view = p.View().rect;
  Expect(row.x + row.w <= view.x, "the damage is in the source's pane, left of the view");
  Expect(row.h <= WorkspaceShellTestAccess::TextLineHeight(p.f.shell) + 2.0f,
         "and is the caret's one row: " + DescribeRects(blink.rects));
}

void TestTheWheelAndKeysScrollTheView() {
  PaintFixture p;
  const SDL_FRect rect = p.View().rect;
  const float cx = rect.x + rect.w * 0.5f;
  const float cy = rect.y + rect.h * 0.5f;
  Expect(p.Service().MaxScroll(p.ViewId()) > 0.0f, "the rich document is taller than its pane");
  (void)DispatchEvents(p.f.shell, {MouseWheelEvent(cx, cy, -1.0f)});
  const float wheeled = p.Service().Scroll(p.ViewId());
  Expect(wheeled > 0.0f, "the wheel over the view scrolls it");
  Expect(p.f.State().focused_group_index == 0, "the wheel does not take the keyboard");
  (void)DispatchEvents(p.f.shell, {MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, cx, cy),
                                   MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, cx, cy)});
  Expect(p.f.State().focused_group_index == 1, "a click in the view gives it the keyboard");
  (void)DispatchEvents(p.f.shell, {KeyDownEvent(SDLK_DOWN)});
  const float down = p.Service().Scroll(p.ViewId());
  Expect(down > wheeled, "Down scrolls a line");
  (void)DispatchEvents(p.f.shell, {KeyDownEvent(SDLK_PAGEDOWN)});
  Expect(p.Service().Scroll(p.ViewId()) > down + rect.h * 0.5f, "Page Down scrolls about a pane");
  (void)DispatchEvents(p.f.shell, {KeyDownEvent(SDLK_END)});
  Expect(p.Service().Scroll(p.ViewId()) == p.Service().MaxScroll(p.ViewId()), "End goes to the bottom");
  (void)DispatchEvents(p.f.shell, {KeyDownEvent(SDLK_HOME)});
  Expect(p.Service().Scroll(p.ViewId()) == 0.0f, "Home goes to the top");
  (void)DispatchEvents(p.f.shell, {KeyDownEvent(SDLK_SPACE), TextInputEvent(" "), TextInputEvent("x")});
  Expect(p.Service().Scroll(p.ViewId()) > 0.0f, "Space pages down");
  Expect(p.Source().line_count() > 0 && !p.Source().dirty(), "keys in the view never edit the source");
  p.ExpectFresh("after scrolling with the wheel and keys");
}

void TestTheViewFollowsTheSourceOneWay() {
  PaintFixture p;
  const auto& view = p.View();
  Expect(view.scroll == 0.0f, "the view starts at the top with its source");
  const std::size_t target = p.Source().line_count() / 2;
  p.Source().SetScrollLine(p.Source().VisualRowForLine(target));
  p.ExpectFresh("after the source scrolls");
  const MarkdownLayout& layout = *view.layout;
  std::optional<float> top;
  for (std::size_t line = target; !top.has_value() && line < p.Source().line_count(); ++line) {
    top = layout.TopOfSourceLine(static_cast<std::uint32_t>(line));
  }
  Expect(top.has_value() && view.scroll > 0.0f &&
             std::abs(view.scroll - std::min(*top, p.Service().MaxScroll(p.ViewId()))) <= layout.metrics.ui.line,
         "scrolling the source brings the rows of its first visible line to the top of the view");
  const std::size_t source_scroll = p.Source().scroll_line();
  const std::pair caret{p.Source().cursor_line(), p.Source().cursor_column()};
  const SDL_FRect rect = view.rect;
  (void)DispatchEvents(p.f.shell, {MouseWheelEvent(rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f, 3.0f)});
  p.ExpectFresh("after the view scrolls");
  Expect(p.Source().scroll_line() == source_scroll && std::pair{p.Source().cursor_line(), p.Source().cursor_column()} == caret,
         "scrolling the view leaves the source's scroll and caret where they were");
  Expect(view.scroll < *top, "and the view keeps the scroll the user gave it");
}

struct SessionFixture {
  TemporaryDirectory temp;
  std::filesystem::path root = temp.path() / "project";
  std::filesystem::path home = temp.path() / "home";
  ScopedEnvVar scoped_home{"HOME", home.string()};
  ScopedAppHomes scoped_app_homes{temp.path() / "xdg-state-home", temp.path() / "xdg-config-home"};

  SessionFixture() {
    WriteFile(root / "README.md", "# Readme\n");
    WriteFile(root / "plan.md", "# Plan\n");
    std::filesystem::create_directories(home);
  }

  void SaveWithViews() {
    WorkspaceShell shell;
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, true, false), "the project opens");
    WorkspaceShellTestAccess::SetWindowSize(shell, 3840, 2160);
    WorkspaceShellTestAccess::OpenSingleEditorTab(shell, root / "README.md");
    Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::ToggleMarkdownView, {}),
           "the README's view opens");
    WorkspaceShellTestAccess::OpenFileInNewTab(shell, root / "plan.md");
    Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::ToggleMarkdownView, {}),
           "the plan's view opens");
    WorkspaceShellTestAccess::SaveSessionState(shell);
  }
};

void TestTheViewComesBackBesideItsSource() {
  SessionFixture f;
  f.SaveWithViews();
  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(restored, f.root, true, false), "the project reopens");
  const auto& groups = WorkspaceShellTestAccess::CurrentProjectState(restored).editor_groups;
  std::string seen;
  for (std::size_t g = 0; g < groups.size(); ++g) {
    for (const TabEntry& tab : groups[g].open_tabs) {
      seen += " " + std::to_string(g) + ":" + microide::workspace::TabKindName(tab.kind) + ":" + tab.path.string();
    }
  }
  const auto holds = [&](std::size_t g, const std::filesystem::path& path) {
    return g < groups.size() && std::any_of(groups[g].open_tabs.begin(), groups[g].open_tabs.end(), [&](const TabEntry& tab) {
             return tab.kind == TabEntry::Kind::Editor && tab.path == path;
           });
  };
  Expect(groups.size() == 2 && holds(0, f.root / "README.md") && holds(0, f.root / "plan.md"),
         "the first group holds both sources:" + seen);
  Expect(groups[1].open_tabs.size() == 2 &&
             std::all_of(groups[1].open_tabs.begin(), groups[1].open_tabs.end(),
                         [](const TabEntry& tab) { return tab.kind == TabEntry::Kind::MarkdownView; }) &&
             groups[1].open_tabs[0].path == (f.root / "README.md").lexically_normal() &&
             groups[1].open_tabs[1].path == (f.root / "plan.md").lexically_normal() &&
             groups[1].open_tabs[0].title == "README.md",
         "the second group holds their reading views, in order");
}

void TestAViewWithoutItsSourceIsDropped() {
  SessionFixture f;
  f.SaveWithViews();
  std::filesystem::remove(f.root / "plan.md");
  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(restored, f.root, true, false), "the project reopens");
  const auto& groups = WorkspaceShellTestAccess::CurrentProjectState(restored).editor_groups;
  std::vector<std::filesystem::path> views;
  for (const auto& group : groups) {
    for (const TabEntry& tab : group.open_tabs) {
      if (tab.kind == TabEntry::Kind::MarkdownView) {
        views.push_back(tab.path);
      }
    }
  }
  Expect(views.size() == 1 && views[0] == (f.root / "README.md").lexically_normal(),
         "the plan's view, whose source did not come back, is dropped and the README's is kept");
  Expect(groups.size() == 2 && groups[1].active_tab_index < groups[1].open_tabs.size(),
         "the view's group keeps a valid active tab");
}

void TestARestoredViewShowsASourceStillInTheBackground() {
  SessionFixture f;
  {
    WorkspaceShell shell;
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, f.root, true, false), "the project opens");
    WorkspaceShellTestAccess::SetWindowSize(shell, 1600, 900);
    WorkspaceShellTestAccess::OpenSingleEditorTab(shell, f.root / "README.md");
    Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::ToggleMarkdownView, {}),
           "the README's view opens");
    WorkspaceShellTestAccess::OpenFileInNewTab(shell, f.root / "plan.md");
    WorkspaceShellTestAccess::CurrentProjectState(shell).focused_group_index = 1;
    WorkspaceShellTestAccess::ActivateTab(shell, 0);
    WorkspaceShellTestAccess::CurrentProjectState(shell).focused_group_index = 0;
    WorkspaceShellTestAccess::SaveSessionState(shell);
  }
  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(restored, f.root, true, false), "the project reopens");
  WorkspaceShellTestAccess::SetWindowSize(restored, 1600, 900);
  const auto& groups = WorkspaceShellTestAccess::CurrentProjectState(restored).editor_groups;
  Expect(groups.size() == 2 && groups[1].has_active_tab() &&
             groups[1].active_tab().kind == TabEntry::Kind::MarkdownView &&
             groups[0].active_tab().path == (f.root / "plan.md").lexically_normal() &&
             groups[0].active_tab().path != (f.root / "README.md").lexically_normal(),
         "the session comes back with the README's view in front and its source in the background:" + [&] {
           std::string seen;
           for (std::size_t g = 0; g < groups.size(); ++g) {
             seen += " [" + std::to_string(g) + " active " + std::to_string(groups[g].active_tab_index) + "]";
             for (const TabEntry& tab : groups[g].open_tabs) {
               seen += std::string(" ") + microide::workspace::TabKindName(tab.kind) + ":" + tab.path.filename().string() +
                       (tab.editor_state.has_value() ? "(loaded)" : "");
             }
           }
           return seen;
         }());
  SoftwareCanvas canvas(1600, 900);
  const auto& view = WorkspaceShellTestAccess::MarkdownViewPaintOf(restored, 1);
  const bool shown =
      RenderUntil(restored, canvas, [&] { return ShownText(view).find("Readme") != std::string::npos; });
  Expect(shown, "the view shows its document without its source being clicked: " + ShownText(view));
}

void TestFrontingAViewLoadsItsBackgroundSource() {
  SessionFixture f;
  f.SaveWithViews();
  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(restored, f.root, true, false), "the project reopens");
  WorkspaceShellTestAccess::SetWindowSize(restored, 1600, 900);
  auto& state = WorkspaceShellTestAccess::CurrentProjectState(restored);
  Expect(state.editor_groups.size() == 2 && state.editor_groups[1].open_tabs.size() == 2 &&
             state.editor_groups[1].active_tab_index == 1,
         "the plan's view is in front and the README's behind it");
  state.focused_group_index = 1;
  WorkspaceShellTestAccess::ActivateTab(restored, 0);
  SoftwareCanvas canvas(1600, 900);
  const auto& view = WorkspaceShellTestAccess::MarkdownViewPaintOf(restored, 1);
  const bool shown =
      RenderUntil(restored, canvas, [&] { return ShownText(view).find("Readme") != std::string::npos; });
  Expect(shown, "clicking the README's view shows it although its source tab was never opened: " + ShownText(view));
}

std::string RowText(const MarkdownLayout& layout, const microide::workspace::MarkdownRow& row) {
  std::string text;
  for (std::uint32_t s = 0; s < row.span_count; ++s) {
    text += layout.spans[row.first_span + s].text;
  }
  return text;
}

void WritePng(const std::filesystem::path& path, const std::vector<std::byte>& png) {
  WriteFile(path, std::string(reinterpret_cast<const char*>(png.data()), png.size()));
}

std::shared_ptr<const microide::workspace::MarkdownDocument> ParseDocument(std::string_view text) {
  auto doc = std::make_shared<microide::workspace::MarkdownDocument>();
  microide::workspace::MarkdownBlockParser().Parse(text, *doc);
  return doc;
}

void TestImagesAreClassified() {
  using microide::workspace::MarkdownImageState;
  TemporaryDirectory temp;
  const std::filesystem::path notes = temp.path() / "notes";
  WritePng(notes / "attachments/a.png", SolidPng(1600, 100, {255, 0, 0, 255}));
  WritePng(notes / "my shot.png", SolidPng(8, 6, {0, 0, 255, 255}));
  WriteFile(notes / "b.jpg", "\xff\xd8\xff\xe0 not a png");
  WritePng(temp.path() / "secret.png", SolidPng(4, 4, {0, 0, 0, 255}));
  std::vector<std::byte> huge = SolidPng(2, 2, {0, 0, 0, 255});
  huge[16] = std::byte{0};
  huge[17] = std::byte{0};
  huge[18] = std::byte{0x23};
  huge[19] = std::byte{0x28};
  WritePng(notes / "huge.png", huge);
  const auto doc = ParseDocument(
      "![a](attachments/a.png)\n\n![web](https://example.com/badge.svg)\n\n![missing](nope.png)\n\n"
      "![jpg](b.jpg)\n\n![out](../secret.png)\n\n![huge](huge.png)\n\n![again](./attachments/a.png?x=1)\n\n"
      "![spaced](my%20shot.png)\n");
  const microide::workspace::MarkdownScope scope{.local = true, .tree = notes};
  const auto scan = microide::workspace::ScanMarkdownImages(*doc, notes / "doc.md", scope, {});
  Expect(scan.slots.size() == 8, "every image block has a slot");
  Expect(scan.slots[0].state == MarkdownImageState::Ready && scan.slots[0].width == 1600 && scan.slots[0].height == 100,
         "a local PNG in the tree is drawn at its header's size");
  for (const std::size_t link : {1u, 2u, 3u, 4u, 5u}) {
    Expect(scan.slots[link].state == MarkdownImageState::Link,
           "a web image, a missing file, a non-PNG, a file outside the tree and an over-size PNG are links (slot " +
               std::to_string(link) + ")");
  }
  Expect(scan.slots[6].state == MarkdownImageState::Ready && scan.slots[6].key == scan.slots[0].key,
         "the same file under another spelling is the same image");
  Expect(scan.slots[7].state == MarkdownImageState::Ready && scan.slots[7].width == 8,
         "a space written as %20 names the file with the space");
  Expect(scan.loads.size() == 2 && scan.loads[0].key == scan.slots[0].key, "the file is read once for both");
  microide::workspace::MarkdownKnownImages known{{scan.loads[0].key, scan.loads[0].size},
                                                 {scan.loads[1].key, scan.loads[1].size}};
  const auto again = microide::workspace::ScanMarkdownImages(*doc, notes / "doc.md", scope, known);
  Expect(again.loads.empty() && again.slots[0].state == MarkdownImageState::Ready,
         "a known image is not read again on the next layout");
  const auto remote =
      microide::workspace::ScanMarkdownImages(*doc, notes / "doc.md", {.local = false, .tree = notes}, {});
  Expect(remote.loads.empty() && std::all_of(remote.slots.begin(), remote.slots.end(),
                                             [](const auto& slot) { return slot.state == MarkdownImageState::Link; }),
         "a remote project's images are links and nothing is read for them");
}

workspace::RenderInvalidation PrepareShellUntil(WorkspaceShell& shell, SoftwareCanvas& canvas, int width, int height,
                                                const std::function<bool()>& done) {
  workspace::RenderInvalidation damage;
  for (int attempt = 0; attempt < 5000; ++attempt) {
    (void)shell.PrepareFrameOnce(canvas.renderer(), width, height);
    damage.Merge(shell.ConsumePendingRenderInvalidation());
    if (done()) {
      return damage;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    (void)WorkspaceShellTestAccess::ReloadProjectIfFilesChanged(shell);
    damage.Merge(shell.ConsumePendingRenderInvalidation());
  }
  Expect(false, "the shell settles");
  return damage;
}

struct ImageFixture {
  static constexpr int kWidth = 1600;
  static constexpr int kHeight = 900;
  ViewFixture f;
  SoftwareCanvas canvas{kWidth, kHeight};
  std::filesystem::path doc = f.root / "images.md";

  explicit ImageFixture(const std::string& text = "# Images\n\n![wide shot](wide.png)\n\n![small](small.png)\n") {
    WritePng(f.root / "wide.png", SolidPng(1600, 200, {220, 30, 30, 255}));
    WritePng(f.root / "small.png", SolidPng(64, 32, {30, 200, 30, 255}));
    WritePng(f.root / "flat.png", SolidPng(64, 3, {30, 30, 220, 255}));
    WriteFile(doc, text);
    WorkspaceShellTestAccess::SetWindowSize(f.shell, kWidth, kHeight);
    WorkspaceShellTestAccess::OpenFile(f.shell, doc);
    Expect(f.Toggle(), "the view opens");
  }

  const PreparedFrameState::MarkdownViewPaint& View() { return WorkspaceShellTestAccess::MarkdownViewPaintOf(f.shell, 1); }

  std::vector<std::size_t> ImageRows() {
    std::vector<std::size_t> rows;
    for (std::size_t r = View().first_row; View().layout != nullptr && r < View().end_row; ++r) {
      if (View().layout->rows[r].kind == MarkdownRowKind::Image) {
        rows.push_back(r);
      }
    }
    return rows;
  }

  bool TexturesResident() {
    const std::vector<std::size_t> rows = ImageRows();
    return rows.size() == 2 && std::all_of(rows.begin(), rows.end(), [&](std::size_t r) {
             return View().textures[r - View().first_row] != nullptr;
           });
  }

  workspace::RenderInvalidation PrepareUntil(const std::function<bool()>& done) {
    return PrepareShellUntil(f.shell, canvas, kWidth, kHeight, done);
  }

  SDL_Color PixelAt(float x, float y) {
    SDL_Color color{};
    SDL_ReadSurfacePixel(canvas.surface(), static_cast<int>(x), static_cast<int>(y), &color.r, &color.g, &color.b,
                         &color.a);
    return color;
  }
};

void TestImagesAreDrawnAtTheirWidthAfterAPlaceholder() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  ImageFixture p;
  p.f.shell.Render(p.canvas.renderer(), ImageFixture::kWidth, ImageFixture::kHeight);
  (void)p.f.shell.ConsumePendingRenderInvalidation();
  workspace::RenderInvalidation damage = p.PrepareUntil([&] { return p.ImageRows().size() == 2; });
  const MarkdownLayout& layout = *p.View().layout;
  const auto& wide = layout.rows[p.ImageRows()[0]];
  const auto& small = layout.rows[p.ImageRows()[1]];
  Expect(wide.image_width == std::floor(p.View().content.w) && wide.image_width < 1600.0f &&
             std::abs(wide.image_height - std::round(wide.image_width / 8.0f)) < 0.5f,
         "a 1600 px image is drawn at the content width with its aspect kept");
  Expect(small.image_width == 64.0f && small.image_height == 32.0f, "a 64 px image is drawn at its own size");
  Expect(RowText(layout, wide) == "wide shot", "the image row carries its alternative text as its placeholder");
  const auto pin_caret = [&] { WorkspaceShellTestAccess::HoldCaretLit(p.f.shell); };
  (void)p.PrepareUntil([&] { return p.TexturesResident(); });
  p.f.shell.Render(p.canvas.renderer(), ImageFixture::kWidth, ImageFixture::kHeight);
  (void)p.f.shell.ConsumePendingRenderInvalidation();
  WorkspaceShellTestAccess::RasterCache(p.f.shell).Clear();
  damage = p.PrepareUntil([] { return true; });
  Expect(!p.TexturesResident(), "an evicted image is drawn as its placeholder");
  const auto evicted =
      PaintAndDiffWithFullRepaint(p.f.shell, p.canvas, ImageFixture::kWidth, ImageFixture::kHeight, damage, pin_caret);
  Expect(evicted.identical(), "the placeholder replacing an evicted texture is damaged; " + DescribePixelDiff(evicted));
  damage = p.PrepareUntil([&] { return p.TexturesResident(); });
  const auto diff =
      PaintAndDiffWithFullRepaint(p.f.shell, p.canvas, ImageFixture::kWidth, ImageFixture::kHeight, damage, pin_caret);
  Expect(diff.identical(), "an evicted image is read again and its texture is damaged; " + DescribePixelDiff(diff));
  const MarkdownLayout& final_layout = *p.View().layout;
  const auto& wide_row = final_layout.rows[p.ImageRows()[0]];
  const auto& small_row = final_layout.rows[p.ImageRows()[1]];
  const float wide_top = p.View().content.y + wide_row.y - p.View().scroll;
  const SDL_Color red = p.PixelAt(p.View().content.x + wide_row.left + wide_row.image_width - 2.0f, wide_top + 2.0f);
  const float small_top = p.View().content.y + small_row.y - p.View().scroll;
  const SDL_Color green = p.PixelAt(p.View().content.x + small_row.left + 60.0f, small_top + 30.0f);
  const SDL_Color past = p.PixelAt(p.View().content.x + small_row.left + 70.0f, small_top + 16.0f);
  const SDL_Color red_left = p.PixelAt(p.View().content.x + wide_row.left + 2.0f, wide_top + wide_row.image_height - 2.0f);
  Expect(red.r > 200 && red.g < 60 && red_left.r > 200 && red_left.g < 60,
         "the wide image fills its box: right " + std::to_string(red.r) + "," + std::to_string(red.g) + " left " +
             std::to_string(red_left.r) + "," + std::to_string(red_left.g) + " box x " +
             std::to_string(p.View().content.x + wide_row.left) + " w " + std::to_string(wide_row.image_width));
  Expect(green.g > 180 && green.r < 60, "the small image fills its 64 px box");
  Expect(!(past.g > 180 && past.r < 60), "and stops there");
}

void TestAnImageShorterThanALineHasNoTextPlaceholder() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  ImageFixture p("# Images\n\n![flat strip](flat.png)\n");
  const auto resident = [&] {
    const std::vector<std::size_t> rows = p.ImageRows();
    return rows.size() == 1 && p.View().textures[rows[0] - p.View().first_row] != nullptr;
  };
  (void)p.PrepareUntil(resident);
  const MarkdownLayout& layout = *p.View().layout;
  const auto& flat = layout.rows[p.ImageRows()[0]];
  Expect(flat.height == 3.0f && flat.height < layout.metrics.ui.line, "a 3 px image has a 3 px row");
  WorkspaceShellTestAccess::RasterCache(p.f.shell).Clear();
  (void)p.PrepareUntil([] { return true; });
  Expect(!resident(), "the evicted image is drawn as its placeholder");
  const bool was_recording = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  p.f.shell.Render(p.canvas.renderer(), ImageFixture::kWidth, ImageFixture::kHeight);
  (void)p.f.shell.ConsumePendingRenderInvalidation();
  render::SetPaintOverrunRecording(was_recording);
  ExpectNoOverrun(render::TakePaintOverruns(), "the placeholder of an image shorter than a line");
  const MarkdownLayout& shown = *p.View().layout;
  Expect(RowText(shown, shown.rows[p.ImageRows()[0]]).empty(),
         "a row shorter than a line of text carries no alternative text");
}

void TestAnEditedImageIsPickedUp() {
  ImageFixture p;
  (void)p.PrepareUntil([&] { return p.TexturesResident(); });
  WritePng(p.f.root / "small.png", SolidPng(32, 16, {30, 30, 220, 255}));
  const std::filesystem::path changed[] = {(p.f.root / "small.png").lexically_normal()};
  WorkspaceShellTestAccess::MarkdownViews(p.f.shell)->RefreshImagesOf(changed);
  (void)p.PrepareUntil([&] {
    const std::vector<std::size_t> rows = p.ImageRows();
    return p.TexturesResident() && rows.size() == 2 && p.View().layout->rows[rows[1]].image_width == 32.0f;
  });
  Expect(p.View().layout->rows[p.ImageRows()[1]].image_width == 32.0f,
         "a changed image file is read again and laid out at its new size");
}

void TestAnImageThatAppearsIsDrawn() {
  ImageFixture p;
  (void)p.PrepareUntil([&] { return p.TexturesResident(); });
  const std::size_t drawn = p.ImageRows().size();
  std::filesystem::remove(p.f.root / "small.png");
  const std::filesystem::path changed[] = {(p.f.root / "small.png").lexically_normal()};
  WorkspaceShellTestAccess::MarkdownViews(p.f.shell)->RefreshImagesOf(changed);
  (void)p.PrepareUntil([&] { return p.ImageRows().size() == drawn - 1; });
  WritePng(p.f.root / "small.png", SolidPng(32, 16, {30, 30, 220, 255}));
  WorkspaceShellTestAccess::MarkdownViews(p.f.shell)->RefreshImagesOf(changed);
  (void)p.PrepareUntil([&] { return p.ImageRows().size() == drawn; });
}

struct LinkFixture {
  static constexpr int kWidth = 1600;
  static constexpr int kHeight = 900;
  ViewFixture f;
  SoftwareCanvas canvas{kWidth, kHeight};
  std::filesystem::path doc = f.root / "links.md";
  std::vector<std::string> urls;
  std::vector<std::filesystem::path> desktop;

  LinkFixture() {
    WriteFile(f.root / "docs/guide.md", "# Guide\n");
    WriteFile(f.root / "src/Parse.cpp", "int a;\nint b;\nint Parse();\nint c;\n");
    WriteFile(f.root / "attachments/spec.pdf", "%PDF-1.7\n\0\x01"s);
    WriteFile(f.temp.path() / "secret.txt", "secret\n");
    std::string text =
        "# Links\n\n[web](https://example.com) [jump](#tables) [guide](docs/guide.md) [code](src/Parse.cpp:3) "
        "[spec](attachments/spec.pdf) [out](../secret.txt) [missing](nope.md) plain\n\n";
    for (int i = 0; i < 60; ++i) {
      text += "Filler paragraph " + std::to_string(i) + ".\n\n";
    }
    text += "## Tables\n\n";
    for (int i = 0; i < 60; ++i) {
      text += "After " + std::to_string(i) + ".\n\n";
    }
    WriteFile(doc, text);
    WorkspaceShellTestAccess::SetExternalUrlOpener(f.shell, [this](std::string_view url) {
      urls.emplace_back(url);
      return true;
    });
    WorkspaceShellTestAccess::SetDesktopOpener(f.shell, [this](const std::filesystem::path& path) {
      desktop.push_back(path);
      return true;
    });
    WorkspaceShellTestAccess::SetWindowSize(f.shell, kWidth, kHeight);
    WorkspaceShellTestAccess::OpenFile(f.shell, doc);
    Expect(f.Toggle(), "the view opens");
    Settle([&] { return View().layout != nullptr; });
  }

  const PreparedFrameState::MarkdownViewPaint& View() { return WorkspaceShellTestAccess::MarkdownViewPaintOf(f.shell, 1); }
  MarkdownViewService& Service() { return *WorkspaceShellTestAccess::MarkdownViews(f.shell); }

  workspace::RenderInvalidation Settle(const std::function<bool()>& done) {
    return PrepareShellUntil(f.shell, canvas, kWidth, kHeight, done);
  }

  SDL_FPoint PointOf(std::string_view label) {
    const MarkdownLayout& layout = *View().layout;
    for (std::size_t r = View().first_row; r < View().end_row; ++r) {
      const auto& row = layout.rows[r];
      for (std::uint32_t s = 0; s < row.span_count; ++s) {
        const auto& span = layout.spans[row.first_span + s];
        if (span.link != 0 && span.text == label) {
          return SDL_FPoint{View().content.x + span.x + span.width * 0.5f,
                            View().content.y + row.y - View().scroll + row.height * 0.5f};
        }
      }
    }
    Expect(false, "the link '" + std::string(label) + "' is on screen");
    return {};
  }

  void Click(std::string_view label) {
    Settle([] { return true; });
    const SDL_FPoint at = PointOf(label);
    (void)DispatchEvents(f.shell, {MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, at.x, at.y),
                                   MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, at.x, at.y)});
  }

  std::string Message() {
    return WorkspaceShellTestAccess::StatusBarSegmentText(f.shell, microide::workspace::StatusBarSegmentId::Message);
  }

  const TabEntry& SourceGroupTab() { return f.State().editor_groups[0].active_tab(); }
};

void TestTheHoveredLinkIsTheOneUnderAStillPointer() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  LinkFixture p;
  p.f.shell.Render(p.canvas.renderer(), LinkFixture::kWidth, LinkFixture::kHeight);
  const SDL_FPoint guide = p.PointOf("guide");
  (void)DispatchEvents(p.f.shell, {MouseMotionEvent(guide.x, guide.y)});
  Expect(p.Service().HoveredLink(p.View().id) != 0, "the pointer over a link hovers it");
  Expect(p.Service().MaxScroll(p.View().id) >= p.View().layout->metrics.ui.line, "fixture: the view scrolls");
  p.Service().ScrollLines(p.View().id, 1);
  p.f.shell.Render(p.canvas.renderer(), LinkFixture::kWidth, LinkFixture::kHeight);
  Expect(p.View().hovered_link == p.View().layout->LinkAt(guide.x - p.View().content.x,
                                                          guide.y - p.View().content.y + p.View().scroll),
         "the link is let go in the frame that scrolls it away from the pointer");
  p.Service().ScrollLines(p.View().id, -1);
  p.f.shell.Render(p.canvas.renderer(), LinkFixture::kWidth, LinkFixture::kHeight);
  Expect(p.View().hovered_link != 0, "and hovered again in the one that brings it back");
}

void TestHoveringALinkShowsWhereItGoes() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  LinkFixture p;
  p.f.shell.Render(p.canvas.renderer(), LinkFixture::kWidth, LinkFixture::kHeight);
  (void)p.f.shell.ConsumePendingRenderInvalidation();
  const SDL_FPoint guide = p.PointOf("guide");
  workspace::RenderInvalidation damage = DispatchEvents(p.f.shell, {MouseMotionEvent(guide.x, guide.y)});
  Expect(p.Service().HoveredLink(p.View().id) != 0, "the pointer over a link hovers it");
  Expect(WorkspaceShellTestAccess::CursorKindAtIsPointer(p.f.shell, guide.x, guide.y), "the pointer is a hand");
  damage.Merge(p.Settle([] { return true; }));
  Expect(p.Message() == "docs/guide.md", "the status bar shows where it goes: " + p.Message());
  const auto pin_caret = [&] { WorkspaceShellTestAccess::HoldCaretLit(p.f.shell); };
  const auto hovered = PaintAndDiffWithFullRepaint(p.f.shell, p.canvas, LinkFixture::kWidth, LinkFixture::kHeight,
                                                   damage, pin_caret);
  Expect(hovered.identical(), "the hover underline is damaged; " + DescribePixelDiff(hovered));
  const SDL_FPoint plain = p.PointOf("guide");
  const float blank_y = plain.y + 4.0f * p.View().layout->metrics.ui.line;
  damage = DispatchEvents(p.f.shell, {MouseMotionEvent(plain.x, blank_y)});
  damage.Merge(p.Settle([] { return true; }));
  Expect(p.Service().HoveredLink(p.View().id) == 0 && p.Message().empty(),
         "leaving the link clears the hover and the status");
  Expect(WorkspaceShellTestAccess::CursorKindAtIsDefault(p.f.shell, plain.x, blank_y), "and the hand");
  const auto left = PaintAndDiffWithFullRepaint(p.f.shell, p.canvas, LinkFixture::kWidth, LinkFixture::kHeight,
                                                damage, pin_caret);
  Expect(left.identical(), "the underline going away is damaged; " + DescribePixelDiff(left));
  Expect(p.urls.empty() && p.desktop.empty(), "hovering and rendering a link start nothing");
}

void TestClickingALinkOpensWhatItPointsAt() {
  LinkFixture p;
  p.Click("web");
  Expect(p.urls == std::vector<std::string>{"https://example.com"}, "a web link goes to the desktop's browser");

  p.Click("jump");
  const MarkdownLayout& layout = *p.View().layout;
  const std::optional<std::uint32_t> heading = microide::workspace::FindMarkdownHeading(*layout.document, "tables");
  const float expected = std::min(*layout.TopOfBlock(*heading), p.Service().MaxScroll(p.View().id));
  Expect(heading.has_value() && p.Service().Scroll(p.View().id) == expected && expected > 0.0f,
         "a heading link scrolls the view to the heading");
  p.Service().ScrollTo(p.View().id, 0.0f);

  p.Click("guide");
  p.Settle([&] { return p.SourceGroupTab().path == (p.f.root / "docs/guide.md").lexically_normal(); });
  Expect(p.f.State().focused_group_index == 0, "a document link opens in the source's group");

  p.Click("code");
  p.Settle([&] {
    const TabEntry& tab = p.SourceGroupTab();
    return tab.path == (p.f.root / "src/Parse.cpp").lexically_normal() && tab.editor_state.has_value() &&
           tab.editor_state->viewport.cursor_line() == 2;
  });

  p.Click("spec");
  p.Settle([&] { return !p.desktop.empty(); });
  Expect(p.desktop.size() == 1 && p.desktop[0] == (p.f.root / "attachments/spec.pdf").lexically_normal(),
         "a binary file goes to the desktop's default program");

  p.Click("out");
  p.Settle([&] { return p.Message().find("outside the project") != std::string::npos; });
  p.Click("missing");
  p.Settle([&] { return p.Message().find("not found") != std::string::npos; });
  Expect(p.urls.size() == 1 && p.desktop.size() == 1, "refused links open nothing");
}

void TestMovingToAnotherLinkAndClickingIt() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  LinkFixture p;
  p.f.shell.Render(p.canvas.renderer(), LinkFixture::kWidth, LinkFixture::kHeight);
  (void)p.f.shell.ConsumePendingRenderInvalidation();
  const SDL_FPoint guide = p.PointOf("guide");
  workspace::RenderInvalidation damage = DispatchEvents(p.f.shell, {MouseMotionEvent(guide.x, guide.y)});
  damage.Merge(p.Settle([] { return true; }));
  const auto pin_caret = [&] { WorkspaceShellTestAccess::HoldCaretLit(p.f.shell); };
  (void)PaintAndDiffWithFullRepaint(p.f.shell, p.canvas, LinkFixture::kWidth, LinkFixture::kHeight, damage, pin_caret);
  const SDL_FPoint web = p.PointOf("web");
  damage = DispatchEvents(p.f.shell, {MouseMotionEvent(web.x, web.y),
                                      MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, web.x, web.y),
                                      MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, web.x, web.y)});
  damage.Merge(p.Settle([] { return true; }));
  Expect(p.urls == std::vector<std::string>{"https://example.com"}, "the link under the pointer opens");
  Expect(p.Message() == "https://example.com", "the status shows the link now hovered: " + p.Message());
  const auto clicked = PaintAndDiffWithFullRepaint(p.f.shell, p.canvas, LinkFixture::kWidth, LinkFixture::kHeight,
                                                   damage, pin_caret);
  Expect(clicked.identical(), "the hover moving and the click focusing the view are damaged; " +
                                  DescribePixelDiff(clicked));
}

void TestCtrlClickInTheSourceFollowsTheLinkLikeTheReadingView() {
  ViewFixture f;
  std::vector<std::string> urls;
  WorkspaceShellTestAccess::SetExternalUrlOpener(f.shell, [&urls](std::string_view url) {
    urls.emplace_back(url);
    return true;
  });
  WriteFile(f.readme,
            "# Readme\n\n[web](https://example.com) [plan](plan.md) [top](#readme) [run](tool.AppImage)\nplain words\n");
  WriteFile(f.root / "tool.AppImage", "\x7f" "ELF\0\x01\x02"s);
  constexpr int kWidth = 1280;
  constexpr int kHeight = 720;
  SoftwareCanvas canvas{kWidth, kHeight};
  WorkspaceShellTestAccess::SetWindowSize(f.shell, kWidth, kHeight);
  WorkspaceShellTestAccess::OpenFile(f.shell, f.readme);
  (void)PrepareShellUntil(f.shell, canvas, kWidth, kHeight, [] { return true; });
  const auto ctrl_click = [&](std::size_t line, std::size_t column) {
    const auto metrics = WorkspaceShellTestAccess::ActiveEditorMetrics(f.shell);
    const float char_width = WorkspaceShellTestAccess::TextCharWidth(f.shell);
    const float y = metrics.first_line_y + metrics.line_height * (static_cast<float>(line) + 0.5f);
    const float x = metrics.text_x + char_width * (static_cast<float>(column) + 0.5f);
    const ScopedHeldModifiers ctrl(f.shell, SDL_KMOD_CTRL);
    Expect(SendMouseDown(f.shell, x, y, SDL_BUTTON_LEFT), "Ctrl+click is handled by the editor");
    (void)SendMouseUp(f.shell, x, y, SDL_BUTTON_LEFT);
  };
  const auto settle = [&](const std::function<bool()>& done) {
    (void)PrepareShellUntil(f.shell, canvas, kWidth, kHeight, done);
    return done();
  };
  const auto message = [&] {
    return WorkspaceShellTestAccess::StatusBarSegmentText(f.shell, microide::workspace::StatusBarSegmentId::Message);
  };

  ctrl_click(3, 0);
  Expect(urls.empty(), "Ctrl+click on plain words opens nothing");
  ctrl_click(2, 2);
  Expect(urls == std::vector<std::string>{"https://example.com"}, "a web link goes to the desktop's browser");
  ctrl_click(2, 70);
  Expect(settle([&] { return message().find("does not start programs") != std::string::npos; }),
         "a link to a program is refused: " + message());
  ctrl_click(2, 45);
  editor::TextViewport& source = WorkspaceShellTestAccess::ActiveEditor(f.shell);
  Expect(settle([&] { return source.cursor_line() == 0; }), "a heading link moves the caret to the heading");
  ctrl_click(2, 30);
  Expect(settle([&] { return WorkspaceShellTestAccess::ActiveEditor(f.shell).path() == f.plan.lexically_normal(); }),
         "a document link opens the document");
  Expect(urls.size() == 1, "and nothing else was opened");
}

void TestTheUiQueryListsOnlyWhatThePaneShows() {
  LinkFixture p;
  const auto links_of = [](const PreparedFrameState::MarkdownViewPaint& view) {
    microide::workspace::ControlUiElements elements;
    microide::workspace::AddMarkdownViewControlUiElements(elements, 1, view);
    std::erase_if(elements, [](const auto& element) { return element.kind != microide::workspace::control_ui_kind::kLink; });
    return elements;
  };
  PreparedFrameState::MarkdownViewPaint view = p.View();
  const auto links = links_of(view);
  Expect(links.size() >= 3, "the line of links is shown");
  view.rect.w = links[1].rect.x + links[1].rect.w * 0.5f - view.rect.x;
  const auto cut = links_of(view);
  Expect(cut.size() == 2, "a pane narrowed before its text is wrapped again lists no link beyond its edge: " +
                              std::to_string(cut.size()));
  Expect(cut[1].rect.x + cut[1].rect.w <= view.rect.x + view.rect.w,
         "and of the link the edge cuts, the part that is shown");
}

void TestTheUiQueryReadsTheViewsRows() {
  LinkFixture p;
  const auto label_of = [&](std::string_view name) -> std::optional<std::string> {
    const util::JsonValue ui = WorkspaceShellTestAccess::ControlUi(p.f.shell);
    for (const util::JsonValue& element : ui["elements"].AsArray()) {
      if (element["name"].AsString() == name) {
        return element["label"].AsString();
      }
    }
    return std::nullopt;
  };
  Expect(label_of("row:markdown/1/0") == "Links", "the heading is the view's first row, as text");
  Expect(label_of("link:markdown/1/guide") == "docs/guide.md", "a link is listed with its destination");
  editor::TextViewport& source = p.f.State().editor_groups[0].active_tab().editor_state->viewport;
  source.MoveCursorTo(0, source.lines()[0].size());
  (void)DispatchEvents(p.f.shell, {TextInputEvent(" seen")});
  p.Settle([&] { return label_of("row:markdown/1/0") == "Links seen"; });
}


struct CodeFixture {
  static constexpr int kWidth = 1600;
  static constexpr int kHeight = 900;
  ViewFixture f;
  SoftwareCanvas canvas{kWidth, kHeight};
  std::filesystem::path doc = f.root / "run.md";
  std::vector<std::string> copied;

  CodeFixture() {
    WriteFile(doc, "# Run\n\n```sh\necho one\necho two\n\n```\n\nAfter.\n");
    WorkspaceShellTestAccess::SetClipboardTextWriter(f.shell, [this](std::string_view text) {
      copied.emplace_back(text);
      return true;
    });
    WorkspaceShellTestAccess::SetWindowSize(f.shell, kWidth, kHeight);
    WorkspaceShellTestAccess::OpenFile(f.shell, doc);
    Expect(f.Toggle(), "the view opens");
    Settle([&] { return View().layout != nullptr && View().code_actions.size() == 1; });
  }

  const PreparedFrameState::MarkdownViewPaint& View() { return WorkspaceShellTestAccess::MarkdownViewPaintOf(f.shell, 1); }
  MarkdownViewService& Service() { return *WorkspaceShellTestAccess::MarkdownViews(f.shell); }

  workspace::RenderInvalidation Settle(const std::function<bool()>& done) {
    return PrepareShellUntil(f.shell, canvas, kWidth, kHeight, done);
  }

  static SDL_FPoint Middle(const SDL_FRect& rect) { return SDL_FPoint{rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f}; }

  void Click(const SDL_FPoint& at) {
    (void)DispatchEvents(f.shell, {MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, at.x, at.y),
                                   MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, at.x, at.y)});
    Settle([] { return true; });
  }

  std::string Message() {
    return WorkspaceShellTestAccess::StatusBarSegmentText(f.shell, microide::workspace::StatusBarSegmentId::Message);
  }
};

void TestACodeBlockIsCopiedWithoutAFinalNewline() {
  CodeFixture p;
  const SDL_FPoint copy = CodeFixture::Middle(p.View().code_actions.front().copy);
  Expect(WorkspaceShellTestAccess::CursorKindAtIsPointer(p.f.shell, copy.x, copy.y), "the pointer over Copy is a hand");
  p.Click(copy);
  Expect(p.copied == std::vector<std::string>{"echo one\necho two"},
         "Copy takes the block's lines and no final newline: " + (p.copied.empty() ? std::string() : p.copied.back()));
  Expect(p.Message() == "Copied the code block", "and says so: " + p.Message());
  bool listed = false;
  const util::JsonValue ui = WorkspaceShellTestAccess::ControlUi(p.f.shell);
  for (const util::JsonValue& element : ui["elements"].AsArray()) {
    listed = listed || (element["name"].AsString().starts_with("button:markdown/1/code/") &&
                        element["name"].AsString().ends_with("/paste") && element["label"].AsString() == "Paste to terminal" &&
                        !element["enabled"].AsBool(true));
  }
  Expect(listed, "the ui query lists the block's actions, the paste one unavailable with no terminal");
}

void TestACodeBlockIsPastedIntoTheRunningTerminal() {
  CodeFixture p;
  Expect(!p.View().terminal_ready, "with no terminal the paste action is shown unavailable");
  p.Click(CodeFixture::Middle(p.View().code_actions.front().paste));
  Expect(p.Message() == "No terminal is running to take the code", "and a click says why: " + p.Message());

  WorkspaceShellTestAccess::EnsureTerminalTab(p.f.shell);
  auto& session = WorkspaceShellTestAccess::ActiveTerminalSession(p.f.shell);
  TerminalSessionTestAccess::Reset(session, 24, 80);
  TerminalSessionTestAccess::SetRunning(session, true);
  p.Settle([&] { return p.View().terminal_ready && p.View().code_actions.size() == 1; });
  p.Click(CodeFixture::Middle(p.View().code_actions.front().paste));
  const std::string sent = TerminalSessionTestAccess::SentBytes(session);
  Expect(sent.find("echo one") != std::string::npos && sent.find("echo two") != std::string::npos,
         "the block goes to the terminal through its paste: " + sent);
  const std::size_t after_last_line = sent.rfind("echo two") + std::string_view("echo two").size();
  Expect(sent.find_first_of("\r\n", after_last_line) == std::string::npos,
         "with no final newline, so nothing runs before the user says so: " + sent);
  Expect(p.copied.empty(), "pasting into the terminal leaves the clipboard alone");
}

}

void RegisterMarkdownViewTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MarkdownView/SnapshotCostDoesNotGrowWithTheDocument", TestSnapshotCostDoesNotGrowWithTheDocument);
  AddTest(tests, "MarkdownView/ManyEditsKeepTwoSnapshotsAndEndOnTheLatest",
          TestManyEditsKeepTwoSnapshotsAndEndOnTheLatest);
  AddTest(tests, "MarkdownView/StaleResultsAreNotShown", TestStaleResultsAreNotShown);
  AddTest(tests, "MarkdownView/AWidthChangeLandsWhileTypingGoesOn", TestAWidthChangeLandsWhileTypingGoesOn);
  AddTest(tests, "MarkdownView/ACompletionAfterCloseIsDropped", TestACompletionAfterCloseIsDropped);
  AddTest(tests, "MarkdownView/ADocumentOverTheCapIsNeverSnapshotted", TestADocumentOverTheCapIsNeverSnapshotted);
  AddTest(tests, "MarkdownView/ToggleOpensTheViewBesideItsSource", TestToggleOpensTheViewBesideItsSource);
  AddTest(tests, "MarkdownView/ToggleUsesTheNeighbouringGroup", TestToggleUsesTheNeighbouringGroup);
  AddTest(tests, "MarkdownView/ToggleAtTheGroupCapUsesANeighbour", TestToggleAtTheGroupCapUsesANeighbour);
  AddTest(tests, "MarkdownView/ASecondToggleClosesTheView", TestASecondToggleClosesTheView);
  AddTest(tests, "MarkdownView/ToggleRefusesADocumentThatIsNotMarkdown", TestToggleRefusesADocumentThatIsNotMarkdown);
  AddTest(tests, "MarkdownView/AltXTogglesTheTaskOnTheCaretsLine", TestAltXTogglesTheTaskOnTheCaretsLine);
  AddTest(tests, "MarkdownView/ToggleTaskRefusesALineThatIsNotATask", TestToggleTaskRefusesALineThatIsNotATask);
  AddTest(tests, "MarkdownView/CtrlClickInTheSourceFollowsTheLinkLikeTheReadingView",
          TestCtrlClickInTheSourceFollowsTheLinkLikeTheReadingView);
  AddTest(tests, "MarkdownView/ClosingTheLastSourceClosesTheView", TestClosingTheLastSourceClosesTheView);
  AddTest(tests, "MarkdownView/TheViewFollowsItsSourceThroughSaveAs", TestTheViewFollowsItsSourceThroughSaveAs);
  AddTest(tests, "MarkdownView/TheViewFollowsItsSourceThroughARename", TestTheViewFollowsItsSourceThroughARename);
  AddTest(tests, "MarkdownView/ARestoredViewShowsASourceStillInTheBackground",
          TestARestoredViewShowsASourceStillInTheBackground);
  AddTest(tests, "MarkdownView/FrontingAViewLoadsItsBackgroundSource", TestFrontingAViewLoadsItsBackgroundSource);
  AddTest(tests, "MarkdownView/TheViewsTabFitsItsTitleBesideItsGlyph", TestTheViewsTabFitsItsTitleBesideItsGlyph);
  AddTest(tests, "MarkdownView/TheViewShowsUnsavedText", TestTheViewShowsUnsavedText);
  AddTest(tests, "MarkdownView/AViewOffScreenStartsNoJobAndCatchesUp", TestAViewOffScreenStartsNoJobAndCatchesUp);
  AddTest(tests, "MarkdownView/HeadingFacesLiveOnlyWhileAViewIsOpen", TestHeadingFacesLiveOnlyWhileAViewIsOpen);
  AddTest(tests, "MarkdownView/AnotherViewOfEqualGenerationBroughtToThePaneIsPainted",
          TestAnotherViewOfEqualGenerationBroughtToThePaneIsPainted);
  AddTest(tests, "MarkdownView/RowDamageFollowsEveryStateTransition", TestMarkdownViewRowDamageFollowsEveryStateTransition);
  AddTest(tests, "MarkdownView/ASettledViewDerivesNoDamage", TestASettledViewDerivesNoDamage);
  AddTest(tests, "MarkdownView/TheSourcesCaretBlinkingBesideASettledViewDamagesOnlyTheCaret",
          TestTheSourcesCaretBlinkingBesideASettledViewDamagesOnlyTheCaret);
  AddTest(tests, "MarkdownView/ANarrowedViewPaintsInsideItsRowsBeforeItsReflow",
          TestANarrowedViewPaintsInsideItsRowsBeforeItsReflow);
  AddTest(tests, "MarkdownView/AViewPaintsInsideItsRowsWhenItsFacesChangeBeforeItsReflow",
          TestAViewPaintsInsideItsRowsWhenItsFacesChangeBeforeItsReflow);
  AddTest(tests, "MarkdownView/ATableWiderThanTheViewStaysInsideItsRows", TestATableWiderThanTheViewStaysInsideItsRows);
  AddTest(tests, "MarkdownView/TheWheelAndKeysScrollTheView", TestTheWheelAndKeysScrollTheView);
  AddTest(tests, "MarkdownView/TheViewFollowsTheSourceOneWay", TestTheViewFollowsTheSourceOneWay);
  AddTest(tests, "MarkdownView/TheViewComesBackBesideItsSource", TestTheViewComesBackBesideItsSource);
  AddTest(tests, "MarkdownView/AViewWithoutItsSourceIsDropped", TestAViewWithoutItsSourceIsDropped);
  AddTest(tests, "MarkdownView/ImagesAreClassified", TestImagesAreClassified);
  AddTest(tests, "MarkdownView/ImagesAreDrawnAtTheirWidthAfterAPlaceholder", TestImagesAreDrawnAtTheirWidthAfterAPlaceholder);
  AddTest(tests, "MarkdownView/AnImageShorterThanALineHasNoTextPlaceholder",
          TestAnImageShorterThanALineHasNoTextPlaceholder);
  AddTest(tests, "MarkdownView/AnEditedImageIsPickedUp", TestAnEditedImageIsPickedUp);
  AddTest(tests, "MarkdownView/AnImageThatAppearsIsDrawn", TestAnImageThatAppearsIsDrawn);
  AddTest(tests, "MarkdownView/TheHoveredLinkIsTheOneUnderAStillPointer",
          TestTheHoveredLinkIsTheOneUnderAStillPointer);
  AddTest(tests, "MarkdownView/HoveringALinkShowsWhereItGoes", TestHoveringALinkShowsWhereItGoes);
  AddTest(tests, "MarkdownView/ClickingALinkOpensWhatItPointsAt", TestClickingALinkOpensWhatItPointsAt);
  AddTest(tests, "MarkdownView/TheUiQueryListsOnlyWhatThePaneShows", TestTheUiQueryListsOnlyWhatThePaneShows);
  AddTest(tests, "MarkdownView/TheUiQueryReadsTheViewsRows", TestTheUiQueryReadsTheViewsRows);
  AddTest(tests, "MarkdownView/MovingToAnotherLinkAndClickingIt", TestMovingToAnotherLinkAndClickingIt);
  AddTest(tests, "MarkdownView/ACodeBlockIsCopiedWithoutAFinalNewline", TestACodeBlockIsCopiedWithoutAFinalNewline);
  AddTest(tests, "MarkdownView/ACodeBlockIsPastedIntoTheRunningTerminal",
          TestACodeBlockIsPastedIntoTheRunningTerminal);
}

}

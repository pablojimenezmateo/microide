#include "TestSupport.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/RetainedRedraw.h"
#include "support/SoftwareCanvas.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"
#include "workspace/state/ToolTab.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <random>
#include <thread>
#include <vector>

#include "editor/TextViewport.h"
#include "workspace/markdown/MarkdownViewService.h"

#if MICROIDE_PERF_HARNESS_BUILD
#include "perf/AllocationCounter.h"
#endif

namespace microide::tests {
namespace {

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
  service.Open(1, "/p/notes.md");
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
  service.Open(1, "/p/a.md");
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

void TestACompletionAfterCloseIsDropped() {
  FakeJobs jobs;
  {
    MarkdownViewService service(FakeHooks(jobs));
    service.Open(1, "/p/a.md");
    CountedSource source{.text = "text\n", .revision = 1};
    service.Show(1, source.Source(), ViewMetrics(400.0f), 300.0f);
    service.Close(1);
    jobs.RunOne();
    Expect(service.DrainCompletions() == 1 && service.Layout(1) == nullptr, "a closed view takes no result");
    service.Open(2, "/p/b.md");
    service.Show(2, source.Source(), ViewMetrics(400.0f), 300.0f);
  }
  jobs.RunOne();
  Expect(true, "a job that finishes after the service is gone touches nothing");
}

void TestADocumentOverTheCapIsNeverSnapshotted() {
  FakeJobs jobs;
  MarkdownViewService service(FakeHooks(jobs));
  service.Open(1, "/p/huge.md");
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
bool RenderUntil(ViewFixture& f, SoftwareCanvas& canvas, Done&& done) {
  for (int attempt = 0; attempt < 5000; ++attempt) {
    WorkspaceShellTestAccess::RenderFrameWithRenderer(f.shell, canvas.renderer());
    if (done()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    (void)WorkspaceShellTestAccess::ReloadProjectIfFilesChanged(f.shell);
  }
  return false;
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
    text += "Paragraph " + n + " with **bold**, *italic*, `code` and a [link " + n + "](https://example.com/" + n + ").\n\n";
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
      WorkspaceShellTestAccess::SetCaretBlinkEpochMs(f.shell, SDL_GetTicks());
    });
    Expect(diff.identical(), what + " should paint what a full repaint paints; " + DescribePixelDiff(diff));
  }
};

void TestMarkdownViewRowDamageFollowsEveryStateTransition() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  for (const auto [seed, scale] : {std::pair{5u, 1.0f}, std::pair{17u, 1.0f}, std::pair{23u, 1.5f}}) {
    PaintFixture p(scale);
    std::mt19937 rng(seed);
    for (int step = 0; step < 40; ++step) {
      std::string op;
      switch (rng() % 5) {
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
        case 2:
          p.Service().SetHoveredLink(p.ViewId(), rng() % 14);
          op = "hover a link";
          break;
        case 3:
          p.Source().SetScrollLine(rng() % p.Source().line_count());
          op = "scroll the source";
          break;
        default:
          Expect(WorkspaceShellTestAccess::ExecuteCommandLine(p.f.shell, "toggle-theme"), "the theme toggles");
          op = "toggle the theme";
          break;
      }
      p.ExpectFresh("seed " + std::to_string(seed) + " step " + std::to_string(step) + " (" + op + ")");
    }
  }
}

void TestASettledViewDerivesNoDamage() {
  PaintFixture p;
  (void)p.f.shell.PrepareFrameOnce(p.canvas.renderer(), PaintFixture::kWidth, PaintFixture::kHeight);
  const workspace::RenderInvalidation again = p.f.shell.ConsumePendingRenderInvalidation();
  Expect(!again.full && again.rects.empty(), "preparing a settled reading view again derives no damage");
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

}

void RegisterMarkdownViewTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MarkdownView/SnapshotCostDoesNotGrowWithTheDocument", TestSnapshotCostDoesNotGrowWithTheDocument);
  AddTest(tests, "MarkdownView/ManyEditsKeepTwoSnapshotsAndEndOnTheLatest",
          TestManyEditsKeepTwoSnapshotsAndEndOnTheLatest);
  AddTest(tests, "MarkdownView/StaleResultsAreNotShown", TestStaleResultsAreNotShown);
  AddTest(tests, "MarkdownView/ACompletionAfterCloseIsDropped", TestACompletionAfterCloseIsDropped);
  AddTest(tests, "MarkdownView/ADocumentOverTheCapIsNeverSnapshotted", TestADocumentOverTheCapIsNeverSnapshotted);
  AddTest(tests, "MarkdownView/ToggleOpensTheViewBesideItsSource", TestToggleOpensTheViewBesideItsSource);
  AddTest(tests, "MarkdownView/ToggleUsesTheNeighbouringGroup", TestToggleUsesTheNeighbouringGroup);
  AddTest(tests, "MarkdownView/ToggleAtTheGroupCapUsesANeighbour", TestToggleAtTheGroupCapUsesANeighbour);
  AddTest(tests, "MarkdownView/ASecondToggleClosesTheView", TestASecondToggleClosesTheView);
  AddTest(tests, "MarkdownView/ToggleRefusesADocumentThatIsNotMarkdown", TestToggleRefusesADocumentThatIsNotMarkdown);
  AddTest(tests, "MarkdownView/ClosingTheLastSourceClosesTheView", TestClosingTheLastSourceClosesTheView);
  AddTest(tests, "MarkdownView/TheViewShowsUnsavedText", TestTheViewShowsUnsavedText);
  AddTest(tests, "MarkdownView/AViewOffScreenStartsNoJobAndCatchesUp", TestAViewOffScreenStartsNoJobAndCatchesUp);
  AddTest(tests, "MarkdownView/HeadingFacesLiveOnlyWhileAViewIsOpen", TestHeadingFacesLiveOnlyWhileAViewIsOpen);
  AddTest(tests, "MarkdownView/RowDamageFollowsEveryStateTransition", TestMarkdownViewRowDamageFollowsEveryStateTransition);
  AddTest(tests, "MarkdownView/ASettledViewDerivesNoDamage", TestASettledViewDerivesNoDamage);
  AddTest(tests, "MarkdownView/TheWheelAndKeysScrollTheView", TestTheWheelAndKeysScrollTheView);
  AddTest(tests, "MarkdownView/TheViewFollowsTheSourceOneWay", TestTheViewFollowsTheSourceOneWay);
  AddTest(tests, "MarkdownView/TheViewComesBackBesideItsSource", TestTheViewComesBackBesideItsSource);
  AddTest(tests, "MarkdownView/AViewWithoutItsSourceIsDropped", TestAViewWithoutItsSourceIsDropped);
}

}

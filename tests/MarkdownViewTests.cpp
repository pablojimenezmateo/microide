#include "TestSupport.h"

#include <chrono>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "editor/TextViewport.h"
#include "workspace/markdown/MarkdownViewService.h"

#if MICROIDE_PERF_HARNESS_BUILD
#include "perf/AllocationCounter.h"
#endif

namespace microide::tests {
namespace {

using microide::editor::TextViewport;
using microide::workspace::MarkdownLayout;
using microide::workspace::MarkdownLayoutMetrics;
using microide::workspace::MarkdownRowKind;
using microide::workspace::MarkdownViewService;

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

}

void RegisterMarkdownViewTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MarkdownView/SnapshotCostDoesNotGrowWithTheDocument", TestSnapshotCostDoesNotGrowWithTheDocument);
  AddTest(tests, "MarkdownView/ManyEditsKeepTwoSnapshotsAndEndOnTheLatest",
          TestManyEditsKeepTwoSnapshotsAndEndOnTheLatest);
  AddTest(tests, "MarkdownView/StaleResultsAreNotShown", TestStaleResultsAreNotShown);
  AddTest(tests, "MarkdownView/ACompletionAfterCloseIsDropped", TestACompletionAfterCloseIsDropped);
  AddTest(tests, "MarkdownView/ADocumentOverTheCapIsNeverSnapshotted", TestADocumentOverTheCapIsNeverSnapshotted);
}

}

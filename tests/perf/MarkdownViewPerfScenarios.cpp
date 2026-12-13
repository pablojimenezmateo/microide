#include "perf/PerfHarness.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "WorkspaceShellEventHelpers.h"
#include "perf/AllocationCounter.h"
#include "support/TinyPng.h"
#include "workspace/markdown/MarkdownViewService.h"
#include "workspace/shell/WorkspaceShell.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

namespace microide::tests::perf {
namespace {

using TA = workspace::WorkspaceShell::TestAccess;

constexpr std::size_t kSourceBytes = 1024 * 1024;
constexpr int kKeystrokes = 16;
constexpr std::int64_t kViewAllocationsPerKeystroke = 10;
constexpr std::chrono::milliseconds kSettleStep{2};
constexpr int kSettleSteps = 5000;
constexpr int kQuietFrames = 8;
constexpr std::chrono::milliseconds kSettlingTime{1000};

std::filesystem::path MarkdownProject() {
  const char* data_home = std::getenv("XDG_DATA_HOME");
  if (data_home == nullptr || data_home[0] == '\0') {
    throw std::runtime_error("markdown view perf: no isolated root; the harness sets XDG_DATA_HOME");
  }
  const std::filesystem::path project = std::filesystem::path(data_home).parent_path() / "markdown-view-project";
  if (PathExistsNoThrow(project / "big.md")) {
    return project;
  }
  std::filesystem::create_directories(project);
  const std::vector<std::byte> png = SolidPng(640, 200, {40, 120, 200, 255});
  std::ofstream(project / "diagram.png", std::ios::binary)
      .write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
  std::string text = "# Design\n\n![diagram](diagram.png)\n\n";
  for (int section = 0; text.size() < kSourceBytes; ++section) {
    text += "## Section " + std::to_string(section) + "\n\n";
    text += "Some *prose* with a [link](docs/guide.md), `code`, and **weight** that wraps across the pane.\n\n";
    text += "- item one\n- [ ] a task\n- item three\n\n";
    text += "> a quote\n\n| a | b |\n| - | - |\n| 1 | 2 |\n\n```cpp\nint main() { return 0; }\n```\n\n";
  }
  std::ofstream(project / "big.md", std::ios::binary) << text;
  return project;
}

workspace::MarkdownViewService& Views(ScenarioContext& context) {
  workspace::MarkdownViewService* views = TA::MarkdownViews(context.Shell());
  if (views == nullptr) {
    throw std::runtime_error("markdown view perf: no reading view is open");
  }
  return *views;
}

std::optional<std::uint64_t> ShownViewId(ScenarioContext& context) {
  for (std::size_t group = 0; group < workspace::kMaxEditorGroups; ++group) {
    if (const auto& view = TA::MarkdownViewPaintOf(context.Shell(), group); view.shown) {
      return view.id;
    }
  }
  return std::nullopt;
}

std::uint64_t ViewId(ScenarioContext& context) {
  if (const std::optional<std::uint64_t> id = ShownViewId(context)) {
    return *id;
  }
  throw std::runtime_error("markdown view perf: the reading view is not on screen");
}

void SettleView(ScenarioContext& context) {
  for (int step = 0; step < kSettleSteps; ++step) {
    context.PumpFrames(1);
    workspace::MarkdownViewService& views = Views(context);
    const std::uint64_t id = ViewId(context);
    if (!views.Busy(id) && views.Layout(id) != nullptr) {
      return;
    }
    (void)context.Wait(kSettleStep);
  }
  throw std::runtime_error("markdown view perf: the view did not settle");
}

void OpenSource(ScenarioContext& context) {
  const std::filesystem::path project = MarkdownProject();
  (void)context.Open(project);
  context.OpenTab(project / "big.md");
  context.ActiveViewport().MoveCursorTo(40, 0, false);
  context.PumpFrames(2);
}

void OpenView(ScenarioContext& context) {
  if (!ShownViewId(context) && !context.ExecuteCommand("markdown-view-toggle")) {
    throw std::runtime_error("markdown view perf: the toggle did not open the view");
  }
  SettleView(context);
}

void Quiesce(ScenarioContext& context) {
  for (int step = 0; step < kQuietFrames; ++step) {
    (void)context.Wait(kSettleStep);
    context.PumpFrames(1);
  }
}

std::int64_t MedianAllocationsPerKeystroke(ScenarioContext& context, std::string_view phase, bool settle_view) {
  std::vector<std::int64_t> allocations;
  allocations.reserve(kKeystrokes);
  for (int key = 0; key < kKeystrokes; ++key) {
    context.Measure(phase, [&] {
      const AllocationSnapshot before = Allocations::Snapshot();
      (void)context.PumpPartialFrame(context.Type(key % 2 == 0 ? "x" : "y"));
      allocations.push_back(Allocations::DeltaSince(before).allocations);
    });
    if (settle_view) {
      SettleView(context);
    }
    Quiesce(context);
  }
  std::nth_element(allocations.begin(), allocations.begin() + kKeystrokes / 2, allocations.end());
  return allocations[kKeystrokes / 2];
}

void RunMarkdownViewTyping(ScenarioContext& context) {
  OpenSource(context);
  if (ShownViewId(context)) {
    throw std::runtime_error("markdown_view_typing: a reading view is on screen before the typing without one");
  }
  const std::int64_t without =
      MedianAllocationsPerKeystroke(context, "markdown_view_typing.keystroke_without_view", false);
  OpenView(context);
  const std::int64_t with = MedianAllocationsPerKeystroke(context, "markdown_view_typing.keystroke_with_view", true);
  if (with - without > kViewAllocationsPerKeystroke) {
    throw std::runtime_error("markdown_view_typing: a keystroke took " + std::to_string(with) +
                             " shell-thread allocations with the view on screen and " + std::to_string(without) +
                             " without it");
  }
  (void)context.ExecuteCommand("markdown-view-toggle");
}

void RunMarkdownViewScroll(ScenarioContext& context) {
  OpenSource(context);
  OpenView(context);
  const SDL_FRect rect = TA::MarkdownViewPaintOf(context.Shell(), 1).rect;
  const float x = rect.x + rect.w / 2;
  const float y = rect.y + rect.h / 2;
  context.Measure("markdown_view_scroll.wheel_frames", [&] {
    for (int tick = 0; tick < 24; ++tick) {
      (void)SendMouseWheel(context.Shell(), x, y, tick < 12 ? -3 : 3);
      context.PumpFrames(1);
    }
  });
  if (Views(context).Busy(ViewId(context))) {
    throw std::runtime_error("markdown_view_scroll: scrolling the view started a parse or a layout");
  }
}

void RunMarkdownViewIdle(ScenarioContext& context) {
  OpenSource(context);
  context.SetSetting("editor.caret_blink.enabled", "false");
  OpenView(context);
  for (int frame = 0; frame < 10; ++frame) {
    (void)context.Wait(std::chrono::milliseconds(20));
    context.PumpFrames(1);
  }
  workspace::WorkspaceShell::RenderInvalidation frame_only;
  frame_only.frame = true;
  (void)context.Wait(kSettlingTime);
  for (int frame = 0; frame < 2; ++frame) {
    (void)context.PumpPartialFrame(frame_only);
  }
  bool damaged = false;
  context.Measure("markdown_view_idle.settled_frames", [&] {
    for (int frame = 0; frame < 20; ++frame) {
      const ScenarioContext::PumpedFrameDamage damage = context.PumpPartialFrame(frame_only);
      damaged = damaged || damage.full || damage.area > 0.0;
    }
  });
  const std::uint64_t wakes = context.Wait(std::chrono::milliseconds(300));
  if (damaged) {
    throw std::runtime_error("markdown_view_idle: a settled frame with a reading view on screen derived damage");
  }
  if (wakes != 0) {
    throw std::runtime_error("markdown_view_idle: " + std::to_string(wakes) + " wakes while the view sat idle");
  }
  if (Views(context).Busy(ViewId(context))) {
    throw std::runtime_error("markdown_view_idle: an idle view started a job");
  }
}

void RunMarkdownViewUnused(ScenarioContext& context) {
  OpenSource(context);
  context.Measure("markdown_view_unused.typing_and_scrolling", [&] {
    for (int key = 0; key < kKeystrokes; ++key) {
      (void)context.PumpPartialFrame(context.Type("z"));
    }
    context.Scroll(-3);
    context.PumpFrames(1);
  });
  if (TA::MarkdownViews(context.Shell()) != nullptr) {
    throw std::runtime_error("markdown_view_unused: the reading view's service exists with no view ever opened");
  }
}

const ScenarioRegistration g_markdown_view_typing({Scenario{
    .name = "markdown_view_typing",
    .smoke = true,
    .warmup_iterations = 1,
    .tolerance_p95_percent = tolerance::kJitterWallP95,
    .tolerance_max_percent = tolerance::kJitterWallMax,
    .run = RunMarkdownViewTyping,
}});

const ScenarioRegistration g_markdown_view_scroll({Scenario{
    .name = "markdown_view_scroll",
    .smoke = true,
    .warmup_iterations = 1,
    .tolerance_p95_percent = tolerance::kJitterWallP95,
    .tolerance_max_percent = tolerance::kJitterWallMax,
    .run = RunMarkdownViewScroll,
}});

const ScenarioRegistration g_markdown_view_idle({Scenario{
    .name = "markdown_view_idle",
    .smoke = true,
    .warmup_iterations = 1,
    .tolerance_p95_percent = tolerance::kJitterWallP95,
    .tolerance_max_percent = tolerance::kJitterWallMax,
    .run = RunMarkdownViewIdle,
}});

const ScenarioRegistration g_markdown_view_unused({Scenario{
    .name = "markdown_view_unused",
    .smoke = true,
    .warmup_iterations = 1,
    .tolerance_p95_percent = tolerance::kJitterWallP95,
    .tolerance_max_percent = tolerance::kJitterWallMax,
    .run = RunMarkdownViewUnused,
}});

}
}

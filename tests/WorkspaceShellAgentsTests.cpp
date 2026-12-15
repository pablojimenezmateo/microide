#include "TestSupport.h"
#include "TestSupportSdl.h"

#include "support/RetainedRedraw.h"
#include "support/SoftwareCanvas.h"

#include "TerminalSessionTestAccess.h"
#include "WorkspaceShellEventHelpers.h"
#include "util/JsonValue.h"
#include "workspace/SidebarMetrics.h"
#include "workspace/TerminalAttention.h"
#include "workspace/UiMetrics.h"
#include "workspace/services/AgentStatusService.h"
#include "workspace/render/SidebarDockPaint.h"
#include "workspace/services/LiveDockService.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#if MICROIDE_PERF_HARNESS_BUILD
#include "perf/AllocationCounter.h"
#endif

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using workspace::WorkspaceShell;
using WorkspaceShellTestAccess = WorkspaceShell::TestAccess;
using SidebarItem = plugin::PluginHost::SidebarItem;

constexpr int kWidth = 1280;
constexpr int kHeight = 720;

struct AgentsFixture {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  SoftwareCanvas canvas{kWidth, kHeight};

  AgentsFixture() {
    EnsureDummySdlVideoInitialized();
    for (const char* name : {"alpha", "beta"}) {
      WriteFile(temp_dir.path() / name / "a.txt", "a\n");
    }
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, temp_dir.path() / "alpha"), "alpha opens");
    WorkspaceShellTestAccess::SetWindowSize(shell, kWidth, kHeight);
    WorkspaceShellTestAccess::EnsureTerminalTab(shell);
    WorkspaceShellTestAccess::AddTerminalTab(shell);
    for (std::size_t tab = 0; tab < 2; ++tab) {
      TerminalSessionTestAccess::Reset(Session(tab), 24, 80);
    }
  }

  terminal::TerminalSession& Session(std::size_t tab) {
    return WorkspaceShellTestAccess::TerminalTabSession(shell, tab);
  }
  void Report(terminal::TerminalSession& session, std::string_view payload) {
    TerminalSessionTestAccess::AppendOutput(session, "\x1b]7501;" + std::string(payload) + "\x07");
    WorkspaceShellTestAccess::ConsumeTerminalSessionUpdates(shell);
  }
  void PinCaret() { WorkspaceShellTestAccess::SetCaretBlinkEpochMs(shell, SDL_GetTicks()); }
  void Paint() {
    PinCaret();
    WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer());
  }
  render::PixelDiffResult DiffWithFullRepaint(SoftwareCanvas& target, int width, int height,
                                              const workspace::RenderInvalidation& redraw) {
    PinCaret();
    return PaintAndDiffWithFullRepaint(shell, target, width, height, redraw);
  }
  const std::vector<SidebarItem>& Rows() {
    static const std::vector<SidebarItem> kNone;
    const auto& rows = WorkspaceShellTestAccess::LiveDock(shell).rows;
    return rows != nullptr ? *rows : kNone;
  }
  std::string Selected() {
    Paint();
    const std::size_t index = WorkspaceShellTestAccess::LiveDock(shell).selected_index;
    return index < Rows().size() ? Rows()[index].label : std::string("<none>");
  }
  SDL_FRect RowRect(std::size_t index) {
    Paint();
    const workspace::LiveDockState& dock = WorkspaceShellTestAccess::LiveDock(shell);
    const workspace::ScrollableListLayout list = workspace::SidebarDockList(
        WorkspaceShellTestAccess::CurrentLayout(shell).sidebar_dock, dock.wrap, dock.scroll_row);
    return workspace::ScrollableListItemRect(list, index);
  }
  bool ClickRow(std::size_t index) {
    const SDL_FRect row = RowRect(index);
    return row.w > 0.0f && SendMouseDown(shell, row.x + 4.0f, row.y + row.h * 0.5f, SDL_BUTTON_LEFT);
  }
  std::string Outline() {
    std::string out;
    for (const SidebarItem& row : Rows()) {
      out.append(static_cast<std::size_t>(row.depth) * 2, ' ').append(row.label);
      if (!row.detail.empty()) {
        out.append(" [").append(row.detail).append("]");
      }
      out.append(row.dimmed ? " (dim)" : "").append("\n");
    }
    return out;
  }
};

void TestAgentsViewListsReportsGroupedByUrgency() {
  AgentsFixture f;
  f.Paint();
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-show agents") && f.Rows().empty(),
         "with no report there is no roster to show");

  f.Report(f.Session(0), "state=working:app=builder:progress=40");
  f.Report(f.Session(1), "state=blocked:kind=permission:app=agent:msg=" + std::string("UnVuIG1ha2U/"));
  f.Report(f.Session(1), "state=working:id=sub:title=" + std::string("U3RlcA"));
  f.Paint();
  const std::string outline = f.Outline();
  Expect(outline == "alpha [1 needs you]\n"
                    "  agent [needs permission \xe2\x80\x94 Run make?]\n"
                    "    Step [working]\n"
                    "  builder [working 40%]\n",
         "one group, the blocked agent first with its child under it, then the working one:\n" + outline);
  Expect(f.Rows()[1].status == SidebarItem::Status::Blocked && f.Rows()[3].status == SidebarItem::Status::Working,
         "rows carry their state for the mark");
  const std::vector<bool> marks = WorkspaceShellTestAccess::BottomPanelTerminalMarks(f.shell);
  Expect(marks == std::vector<bool>{false, true},
         "the blocked agent's terminal tab carries the needs-you mark: " + std::to_string(marks.size()) +
             (marks.size() == 2 ? std::string(marks[0] ? " 1" : " 0") + (marks[1] ? "1" : "0") : ""));

  f.Report(f.Session(1), "state=clear");
  f.Paint();
  Expect(f.Outline() == "alpha\n  builder [working 40%]\n", "a clear removes the pane's rows:\n" + f.Outline());
}

void TestTheLiveDockIsAbsentWithNothingToReport() {
  AgentsFixture f;
  f.Paint();
  const workspace::WorkspaceLayout layout = WorkspaceShellTestAccess::CurrentLayout(f.shell);
  Expect(!WorkspaceShellTestAccess::LiveDock(f.shell).present && layout.sidebar_dock.h == 0.0f &&
             layout.sidebar.h == layout.sidebar_rail.h,
         "with no status record and a local project there is no dock and the panel keeps the full height");
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "dock-toggle"), "there is no dock to toggle");
}

void TestTheLiveDockFoldsToOneLineThatCountsWhoNeedsYou() {
  AgentsFixture f;
  f.Report(f.Session(0), "state=working:app=builder");
  f.Paint();
  const workspace::LiveDockState& dock = WorkspaceShellTestAccess::LiveDock(f.shell);
  workspace::WorkspaceLayout layout = WorkspaceShellTestAccess::CurrentLayout(f.shell);
  Expect(dock.present && !WorkspaceShellTestAccess::LiveDockExpanded(f.shell) &&
             layout.sidebar_dock.h == microide::workspace::ui::kHeaderHeight &&
             layout.sidebar.y + layout.sidebar.h == layout.sidebar_dock.y,
         "one working agent shows a folded one-line dock under the panel");
  Expect(dock.folded_text == "1 working" && !dock.attention, "the folded line counts the working agent: " +
                                                                 dock.folded_text);
  f.Report(f.Session(1), "state=blocked:kind=permission:app=agent");
  f.Paint();
  Expect(dock.folded_text == "1 needs you" && dock.attention && !WorkspaceShellTestAccess::LiveDockExpanded(f.shell),
         "a blocked agent turns the line to the attention tone without expanding it: " + dock.folded_text);
  f.Report(f.Session(0), "state=clear");
  f.Report(f.Session(1), "state=clear");
  f.Paint();
  layout = WorkspaceShellTestAccess::CurrentLayout(f.shell);
  Expect(!dock.present && layout.sidebar_dock.h == 0.0f, "clearing every record removes the dock");
}

void TestEveryNeedsYouCountCountsTheRecordsTheRosterShows() {
  AgentsFixture f;
  f.Report(f.Session(0), "state=blocked:kind=permission:app=agent");
  f.Report(f.Session(0), "state=error:id=lint");
  f.Report(f.Session(0), "state=working:id=build");
  f.Paint();
  const workspace::LiveDockState& dock = WorkspaceShellTestAccess::LiveDock(f.shell);
  Expect(dock.folded_text == "2 need you", "the folded line counts the blocked and the failed record: " +
                                               dock.folded_text);
  Expect(f.Outline().starts_with("alpha [2 need you]\n"),
         "the group header counts the same two records, not the one terminal they share:\n" + f.Outline());
}

void TestATerminalsRosterLabelIsItsTabTitleToldApartByPosition() {
  AgentsFixture f;
  auto& tabs = WorkspaceShellTestAccess::CurrentProjectState(f.shell).terminal_tabs;
  tabs[0]->name = "taskflow";
  tabs[1]->name = "taskflow";
  f.Report(f.Session(0), "state=working");
  f.Report(f.Session(1), "state=working");
  f.Paint();
  Expect(f.Outline() == "alpha\n  taskflow \xc2\xb7 1 of 2 [working]\n  taskflow \xc2\xb7 2 of 2 [working]\n",
         "two terminals with one title are told apart by their place among the tabs:\n" + f.Outline());

  tabs[1]->name = "server";
  f.Paint();
  Expect(f.Outline() == "alpha\n  taskflow [working]\n  server [working]\n",
         "a renamed tab renames its row, and a title no other tab has stays bare:\n" + f.Outline());

  f.Report(f.Session(1), "state=working:app=builder");
  f.Paint();
  Expect(f.Outline() == "alpha\n  taskflow [working]\n  server [working]\n",
         "a tab the user renamed keeps its name over the program's app name:\n" + f.Outline());

  f.Report(f.Session(1), "state=working:app=builder:title=" + std::string("UmVsZWFzZQ"));
  f.Paint();
  Expect(f.Outline() == "alpha\n  taskflow [working]\n  Release [working]\n",
         "a title the record gives wins over everything:\n" + f.Outline());
}

void SetProgramTitle(AgentsFixture& f, std::size_t tab, std::string_view title) {
  TerminalSessionTestAccess::AppendOutput(f.Session(tab), "\x1b]2;" + std::string(title) + "\x07");
  WorkspaceShellTestAccess::ConsumeTerminalSessionUpdates(f.shell);
}

void TestAnAgentThatReportsAnAppNameInATabItTitledReadsAsTheTitle() {
  AgentsFixture f;
  SetProgramTitle(f, 0, "\xe2\x9c\xb3 Fix the parser");
  f.Report(f.Session(0), "state=working:app=claude-code");
  f.Report(f.Session(1), "state=working:app=claude-code");
  f.Paint();
  const std::string tab_title = WorkspaceShellTestAccess::CurrentProjectState(f.shell).terminal_tabs[0]->Title();
  Expect(f.Outline() == "alpha\n  \xe2\x9c\xb3 Fix the parser [working]\n  claude-code [working]\n",
         "the tab the program titled reads as that title, exactly as the tab shows it (" + tab_title +
             "); the tab it did not title reads as its app:\n" + f.Outline());

  SetProgramTitle(f, 0, "\xe2\x9c\xbb Fix the parser");
  f.Paint();
  Expect(f.Outline() == "alpha\n  \xe2\x9c\xbb Fix the parser [working]\n  claude-code [working]\n",
         "a new title reaches the row without a new report, and the rows keep their order:\n" + f.Outline());
}

void TestATitleThatChangesTenTimesASecondRepaintsOnlyItsRow() {
  AgentsFixture f;
  SetProgramTitle(f, 0, "\xe2\xa0\x8b Fix the parser");
  f.Report(f.Session(0), "state=working:app=claude-code");
  f.Report(f.Session(1), "state=blocked:app=builder");
  f.Paint();
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-show agents"), "the dock expands");
  f.Paint();
  (void)f.shell.ConsumePendingRenderInvalidation();
  const SDL_FRect dock = WorkspaceShellTestAccess::CurrentLayout(f.shell).sidebar_dock;
  const SDL_FRect row = f.RowRect(2);
  (void)f.shell.ConsumePendingRenderInvalidation();
  const std::string order = f.Outline();
  const char* const spinner[] = {"\xe2\xa0\x99", "\xe2\xa0\xb9", "\xe2\xa0\xb8", "\xe2\xa0\xbc",
                                 "\xe2\xa0\xb4", "\xe2\xa0\xa6", "\xe2\xa0\xa7", "\xe2\xa0\x87",
                                 "\xe2\xa0\x8f", "\xe2\xa0\x8b"};
  const auto overlaps = [](const SDL_FRect& a, const SDL_FRect& b) {
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
  };
  const auto inside = [](const SDL_FRect& outer, const SDL_FRect& inner) {
    return inner.x >= outer.x && inner.y >= outer.y && inner.x + inner.w <= outer.x + outer.w &&
           inner.y + inner.h <= outer.y + outer.h;
  };
  const auto change = [&](std::size_t tab, const char* glyph) {
    const std::string osc = "\x1b]2;" + std::string(glyph) + " Fix the parser\x07";
    TerminalSessionTestAccess::AppendOutput(f.Session(tab), osc);
    WorkspaceShellTestAccess::ConsumeTerminalSessionUpdates(f.shell);
    const workspace::RenderInvalidation redraw = f.shell.ConsumePendingRenderInvalidation();
    std::vector<SDL_FRect> painted;
    f.PinCaret();
    PaintInvalidation(f.shell, f.canvas, kWidth, kHeight, redraw, &painted);
    return painted;
  };
  std::string strays;
  for (const char* glyph : spinner) {
    for (const SDL_FRect& rect : change(0, glyph)) {
      if (overlaps(rect, dock) && !inside(row, rect) && !inside(rect, row) && strays.size() < 300) {
        strays += " " + std::to_string(static_cast<int>(rect.x)) + "," + std::to_string(static_cast<int>(rect.y)) +
                  " " + std::to_string(static_cast<int>(rect.w)) + "x" + std::to_string(static_cast<int>(rect.h));
      }
    }
  }
  Expect(strays.empty(), "a changing title repaints its row and nothing else in the dock:" + strays);
  Expect(f.Outline() == "alpha [1 needs you]\n  builder [needs you]\n  \xe2\xa0\x8b Fix the parser [working]\n",
         "the rows keep their order and the row reads the newest title:\n" + f.Outline() + "was\n" + order);
  const SDL_FRect dock_after = WorkspaceShellTestAccess::CurrentLayout(f.shell).sidebar_dock;
  Expect(dock_after.y == dock.y && dock_after.h == dock.h, "the dock keeps its layout");
  const render::PixelDiffResult diff =
      f.DiffWithFullRepaint(f.canvas, kWidth, kHeight, f.shell.ConsumePendingRenderInvalidation());
  Expect(diff.count == 0, "the partial frames match a full repaint: " + DescribePixelDiff(diff));
#if MICROIDE_PERF_HARNESS_BUILD
  const auto allocations_per_change = [&](std::size_t tab) {
    const perf::AllocationSnapshot before = perf::Allocations::Snapshot();
    for (const char* glyph : spinner) {
      (void)change(tab, glyph);
    }
    return static_cast<double>(perf::Allocations::DeltaSince(before).allocations) / 10.0;
  };
  WorkspaceShellTestAccess::AddTerminalTab(f.shell);
  TerminalSessionTestAccess::Reset(f.Session(2), 24, 80);
  const double plain = allocations_per_change(2);
  const double agent = allocations_per_change(0);
  std::fprintf(stderr, "CHURN allocations per title change: agent tab %.1f, plain tab %.1f\n", agent, plain);
#endif
}

void TestAgentsThatReadTheSameAreToldApartWhateverNamedThem() {
  AgentsFixture f;
  SetProgramTitle(f, 0, "claude-code");
  f.Report(f.Session(0), "state=working:app=claude-code");
  f.Report(f.Session(1), "state=blocked:app=claude-code");
  f.Paint();
  Expect(f.Outline() ==
             "alpha [1 needs you]\n  claude-code \xc2\xb7 2 of 2 [needs you]\n  claude-code \xc2\xb7 1 of 2 [working]\n",
         "a title and an app name that read the same are numbered in tab order, whatever the urgency order:\n" +
             f.Outline());
}

void TestAnAgentsAlertNamesItAsItsRowDoes() {
  AgentsFixture f;
  workspace::ProjectWorkspaceState& state = WorkspaceShellTestAccess::CurrentProjectState(f.shell);
  SetProgramTitle(f, 0, "Fix the parser");
  const auto alert_of = [&](std::size_t tab, std::string_view payload) {
    TerminalSessionTestAccess::AppendOutput(f.Session(tab), "\x1b]7501;" + std::string(payload) + "\x07");
    const std::optional<workspace::AgentStatusAlert> alert =
        workspace::AgentStatusService::CacheProgramStatus(state, tab, *state.terminal_tabs[tab]->active());
    return alert.has_value() ? alert->title : std::string("<none>");
  };
  std::string title = alert_of(0, "state=blocked:app=claude-code");
  Expect(title == "Fix the parser needs you", "a titled tab's agent is named by its title: " + title);
  title = alert_of(1, "state=done:app=claude-code");
  Expect(title == "claude-code finished", "an untitled tab's agent is named by its app: " + title);
  SetProgramTitle(f, 1, "Fix the parser");
  title = alert_of(1, "state=error:app=claude-code");
  Expect(title == "Fix the parser \xc2\xb7 2 of 2 failed", "a name two agents share carries its place: " + title);
  title = alert_of(1, "state=blocked:id=sub:title=" + std::string("U3RlcA"));
  Expect(title == "Step needs you", "a child record keeps its own title: " + title);
}

void TestAnAgentsToastNamesItsTabOnce() {
  AgentsFixture f;
  const auto toasts = [&] {
    std::string all;
    for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(f.shell)) {
      all.append(row.message).append("\n");
    }
    return all;
  };
  SetProgramTitle(f, 0, "\xe2\x9c\xb3 Theme revamp");
  f.Report(f.Session(0), "state=blocked:kind=permission:app=claude-code:msg=QWxsb3cgRWRpdChzcmMvYS5jcHApPw");
  std::string shown = toasts();
  Expect(shown.find("\xe2\x9c\xb3 Theme revamp needs you \xe2\x80\x94 Allow Edit(src/a.cpp)?\n") != std::string::npos &&
             shown.find("Theme revamp: ") == std::string::npos,
         "an agent named by its tab is named once: " + shown);
  f.Report(f.Session(0), "state=working:app=claude-code");
  f.Report(f.Session(0),
           "state=blocked:kind=permission:app=claude-code:title=UmV2aWV3ZXI:msg=QWxsb3cgRWRpdChzcmMvYS5jcHApPw");
  shown = toasts();
  Expect(shown.find("\xe2\x9c\xb3 Theme revamp: Reviewer needs you \xe2\x80\x94 Allow Edit(src/a.cpp)?\n") !=
             std::string::npos,
         "an agent with a title of its own keeps its tab before it: " + shown);
}

void TestTheExpandedLiveDockListsTheRosterUpToFortyPercent() {
  AgentsFixture f;
  f.Report(f.Session(0), "state=working:app=builder");
  f.Report(f.Session(1), "state=working:app=agent");
  f.Paint();
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "dock-toggle"), "dock-toggle expands the dock");
  f.Paint();
  const workspace::LiveDockState& dock = WorkspaceShellTestAccess::LiveDock(f.shell);
  const workspace::WorkspaceLayout layout = WorkspaceShellTestAccess::CurrentLayout(f.shell);
  Expect(WorkspaceShellTestAccess::LiveDockExpanded(f.shell) && dock.rows != nullptr && dock.rows->size() == 3,
         "the expanded dock holds the roster: the project and its two agents");
  Expect(dock.line_count >= 3 && layout.sidebar_dock.h == microide::workspace::ui::kHeaderHeight +
                                                             static_cast<float>(dock.line_count) *
                                                                 microide::workspace::ui::kRowHeight,
         "the dock is as tall as its line and its wrapped rows: " + std::to_string(layout.sidebar_dock.h));

  WorkspaceShellTestAccess::SetWindowSize(f.shell, kWidth, 200);
  f.Paint();
  const workspace::WorkspaceLayout short_layout = WorkspaceShellTestAccess::CurrentLayout(f.shell);
  const float side = short_layout.sidebar_rail.h;
  Expect(short_layout.sidebar_dock.h <= workspace::SidebarDockCap(side, workspace::kSidebarDockDefaultShare) + 0.01f &&
             short_layout.sidebar.h + short_layout.sidebar_dock.h == side,
         "a short window caps the dock at 40% of the side column");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "dock-toggle") &&
             !WorkspaceShellTestAccess::LiveDockExpanded(f.shell),
         "dock-toggle folds it again");
}

void TestTheLiveDocksTopEdgeSetsItsShareOfTheSidebar() {
  namespace ui = microide::workspace::ui;
  AgentsFixture f;
  f.Report(f.Session(0), "state=working:app=builder");
  f.Report(f.Session(1), "state=working:app=agent");
  constexpr int kShort = 260;
  WorkspaceShellTestAccess::SetWindowSize(f.shell, kWidth, kShort);
  SoftwareCanvas canvas(kWidth, kShort);
  Expect(WorkspaceShellTestAccess::ActivateTerminalTab(f.shell, 0), "the builder's terminal is shown");
  WorkspaceShellTestAccess::RenderFrameWithRenderer(f.shell, canvas.renderer());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "dock-toggle"), "dock-toggle expands the dock");
  WorkspaceShellTestAccess::RenderFrameWithRenderer(f.shell, canvas.renderer());
  const workspace::LiveDockState& dock = WorkspaceShellTestAccess::LiveDock(f.shell);
  const auto layout = [&]() { return WorkspaceShellTestAccess::CurrentLayout(f.shell); };
  const float side = layout().sidebar_rail.h;
  const float needed = ui::kHeaderHeight + static_cast<float>(dock.line_count) * ui::kRowHeight;
  const float above_least = (workspace::SidebarListTop(layout().sidebar) - layout().sidebar.y) + 3.0f * ui::kRowHeight;
  const float at_default = layout().sidebar_dock.h;
  Expect(at_default < needed && at_default < std::min(needed, side - above_least),
         "the window leaves the default share less than the roster needs and room to grow: dock " +
             std::to_string(at_default) + ", needs " + std::to_string(needed) + ", side " + std::to_string(side));

  bool named = false;
  {
    const util::JsonValue ui_query = WorkspaceShellTestAccess::ControlUi(f.shell);
    for (const util::JsonValue& element : ui_query["elements"].AsArray()) {
      named = named || element["name"].AsString() == "divider:dock";
    }
  }
  Expect(named, "the ui query names the dock's top edge divider:dock");
  const std::optional<SDL_FRect> handle = workspace::SidebarDockResizeHitRect(layout());
  Expect(handle->h > 1.0f, "the expanded dock has a handle");
  Expect(handle->y < layout().sidebar_dock.y && handle->y + handle->h > layout().sidebar_dock.y,
         "the handle's pad straddles the dock's top edge");
  const float grab_x = handle->x + handle->w * 0.5f;
  const float grab_y = handle->y + handle->h * 0.5f;
  Expect(WorkspaceShellTestAccess::CursorKindAtIs(f.shell, grab_x, grab_y, microide::workspace::CursorKind::NsResize),
         "the pointer over the edge shows the vertical resize cursor");
  const auto settled = [&](const char* what, const workspace::RenderInvalidation& redraw) {
    const auto diff = f.DiffWithFullRepaint(canvas, kWidth, kShort, redraw);
    Expect(diff.identical(), std::string(what) + " paints what a full repaint paints; " + DescribePixelDiff(diff));
  };
  const auto drag_to = [&](float y) {
    SDL_Event motion = MouseMotionEvent(grab_x, y);
    motion.motion.state = SDL_BUTTON_LMASK;
    return DispatchEvents(f.shell, {MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, grab_x,
                                                     layout().sidebar_dock.y),
                                    motion, MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, grab_x, y)});
  };

  (void)f.shell.ConsumePendingRenderInvalidation();
  settled("dragging the edge up", drag_to(layout().sidebar_dock.y - 6.0f));
  Expect(layout().sidebar_dock.h > at_default, "dragging the edge up gives the dock more room: " +
                                                   std::to_string(layout().sidebar_dock.h));
  Expect(WorkspaceShellTestAccess::LiveDockExpanded(f.shell), "a press on the edge does not fold the dock");

  settled("dragging the edge to the top", drag_to(0.0f));
  Expect(layout().sidebar.h >= above_least - 0.01f,
         "the place above keeps its header and three whole rows of its list: " + std::to_string(layout().sidebar.h) +
             " for " + std::to_string(above_least));
  Expect(layout().sidebar_dock.h <= needed + 0.01f, "the dock grows no taller than its rows need");

  settled("dragging the edge to the bottom", drag_to(static_cast<float>(kShort)));
  Expect(layout().sidebar_dock.h == ui::kHeaderHeight + ui::kRowHeight,
         "the dock keeps its header and one row: " + std::to_string(layout().sidebar_dock.h));
  Expect(dock.scroll_row <= workspace::SidebarDockList(layout().sidebar_dock, dock.wrap, dock.scroll_row).max_scroll,
         "the roster's scroll is clamped to the smaller dock");

  const float handle_y = layout().sidebar_dock.y;
  SDL_Event double_down = MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, grab_x, handle_y);
  double_down.button.clicks = 2;
  settled("a double click on the edge",
          DispatchEvents(f.shell, {double_down, MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, grab_x, handle_y)}));
  Expect(WorkspaceShellTestAccess::CurrentProjectState(f.shell).sidebar.dock_share == workspace::kSidebarDockDefaultShare &&
             layout().sidebar_dock.h == at_default,
         "a double click restores the default share");
}

void TestTheExpandedLiveDockScrollsByWheelAndScrollbar() {
  AgentsFixture f;
  f.Report(f.Session(0), "state=working:app=builder");
  f.Report(f.Session(1), "state=working:app=agent");
  constexpr int kShort = 220;
  WorkspaceShellTestAccess::SetWindowSize(f.shell, kWidth, kShort);
  SoftwareCanvas canvas(kWidth, kShort);
  Expect(WorkspaceShellTestAccess::ActivateTerminalTab(f.shell, 0), "the builder's terminal is shown");
  WorkspaceShellTestAccess::RenderFrameWithRenderer(f.shell, canvas.renderer());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "dock-toggle"), "dock-toggle expands the dock");
  WorkspaceShellTestAccess::RenderFrameWithRenderer(f.shell, canvas.renderer());
  const workspace::LiveDockState& dock = WorkspaceShellTestAccess::LiveDock(f.shell);
  const auto list = [&]() {
    return workspace::SidebarDockList(WorkspaceShellTestAccess::CurrentLayout(f.shell).sidebar_dock, dock.wrap,
                                      dock.scroll_row);
  };
  const int max_scroll = list().max_scroll;
  Expect(max_scroll > 0 && list().scrollbar.has_value(),
         "a short window leaves the roster more lines than the dock shows: max scroll " +
             std::to_string(max_scroll));
  if (max_scroll <= 0 || !list().scrollbar.has_value()) {
    return;
  }
  const int panel_scroll = WorkspaceShellTestAccess::SidebarScrollRow(f.shell);
  const SDL_FRect rows = list().list_rect;
  const auto settled = [&](const char* what, const workspace::RenderInvalidation& redraw) {
    const auto diff = f.DiffWithFullRepaint(canvas, kWidth, kShort, redraw);
    Expect(diff.identical(), std::string(what) + " paints what a full repaint paints; " + DescribePixelDiff(diff));
  };

  (void)f.shell.ConsumePendingRenderInvalidation();
  settled("the wheel",
          DispatchEvents(f.shell, {MouseWheelEvent(rows.x + rows.w * 0.5f, rows.y + rows.h * 0.5f, -1.0f)}));
  Expect(dock.scroll_row == max_scroll, "a wheel over the dock scrolls its roster to its end and no further: " +
                                            std::to_string(dock.scroll_row) + " of " + std::to_string(max_scroll));
  Expect(WorkspaceShellTestAccess::SidebarScrollRow(f.shell) == panel_scroll, "the panel above does not scroll");
  settled("the wheel back",
          DispatchEvents(f.shell, {MouseWheelEvent(rows.x + rows.w * 0.5f, rows.y + rows.h * 0.5f, 5.0f)}));
  Expect(dock.scroll_row == 0, "a wheel back up returns it to the top: " + std::to_string(dock.scroll_row));

  const util::JsonValue ui = WorkspaceShellTestAccess::ControlUi(f.shell);
  bool reported = false;
  for (const util::JsonValue& element : ui["elements"].AsArray()) {
    reported = reported || element["name"].AsString() == "scrollbar:dock";
  }
  Expect(reported, "the ui query reports the dock's scrollbar, so the monkey reaches it");
  const workspace::ScrollbarGeometry bar = *list().scrollbar;
  const float grab_x = bar.thumb.x + bar.thumb.w * 0.5f;
  const float grab_y = bar.thumb.y + bar.thumb.h * 0.5f;
  SDL_Event drag = MouseMotionEvent(grab_x, bar.track.y + bar.track.h + 40.0f);
  drag.motion.state = SDL_BUTTON_LMASK;
  settled("the thumb drag",
          DispatchEvents(f.shell, {MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, grab_x, grab_y), drag,
                                   MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, grab_x, bar.track.y + bar.track.h + 40.0f)}));
  Expect(dock.scroll_row == max_scroll, "dragging the thumb down scrolls the roster to its end: " +
                                            std::to_string(dock.scroll_row));
  Expect(f.Selected() == "builder", "a drag on the scrollbar picks no row: " + f.Selected());

  settled("the wheel to the top",
          DispatchEvents(f.shell, {MouseWheelEvent(rows.x + rows.w * 0.5f, rows.y + rows.h * 0.5f, 5.0f)}));
  Expect(WorkspaceShellTestAccess::ActivateTerminalTab(f.shell, 1), "the agent's terminal is shown");
  WorkspaceShellTestAccess::RenderFrameWithRenderer(f.shell, canvas.renderer());
  const SDL_FRect agent_row = workspace::ScrollableListItemRect(list(), dock.selected_index);
  Expect(dock.selected_index < f.Rows().size() && f.Rows()[dock.selected_index].label == "agent" &&
             agent_row.h > 0.0f && agent_row.y >= rows.y && agent_row.y + agent_row.h <= rows.y + rows.h + 0.5f,
         "a selection that moves on its own scrolls into view: row at " + std::to_string(agent_row.y) +
             ", the dock's rows are " + std::to_string(rows.y) + "+" + std::to_string(rows.h));

  WorkspaceShellTestAccess::SetWindowSize(f.shell, kWidth, kHeight);
  f.Paint();
  Expect(list().max_scroll == 0 && dock.scroll_row == 0,
         "a dock tall enough for its roster is scrolled back to the top: " + std::to_string(dock.scroll_row));
}

void TestTheLiveDockRepaintsWhatChangesAndAClickActs() {
  AgentsFixture f;
  f.Report(f.Session(0), "state=working:app=builder");
  f.Paint();
  const SDL_FRect line = workspace::SidebarDockLineRect(WorkspaceShellTestAccess::CurrentLayout(f.shell).sidebar_dock);
  (void)f.shell.ConsumePendingRenderInvalidation();
  workspace::RenderInvalidation redraw = DispatchEvents(
      f.shell, {MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, line.x + line.w * 0.5f, line.y + line.h * 0.5f)});
  Expect(WorkspaceShellTestAccess::LiveDockExpanded(f.shell), "clicking the dock's line expands it");
  render::PixelDiffResult diff = f.DiffWithFullRepaint(f.canvas, kWidth, kHeight, redraw);
  Expect(diff.count == 0, "expanding the dock repaints what moved: " + DescribePixelDiff(diff));

  f.Report(f.Session(0), "state=blocked:kind=permission:app=builder");
  redraw = f.shell.ConsumePendingRenderInvalidation();
  diff = f.DiffWithFullRepaint(f.canvas, kWidth, kHeight, redraw);
  Expect(diff.count == 0, "a blocked agent repaints the line and its row: " + DescribePixelDiff(diff));
  Expect(WorkspaceShellTestAccess::LiveDock(f.shell).folded_text == "1 needs you", "the line counts it");

  WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-show tree");
  Expect(f.ClickRow(1), "clicking the agent's row is handled");
  Expect(WorkspaceShellTestAccess::SidebarViewId(f.shell) == "tree" &&
             WorkspaceShellTestAccess::ActiveTerminalTabIndex(f.shell) == 0,
         "it brings the agent's terminal forward and leaves the panel on its place");
  Expect(f.ClickRow(0), "clicking the group");
  f.Paint();
  Expect(WorkspaceShellTestAccess::LiveDock(f.shell).rows->size() == 1, "folds its agents away");
}

void TestCompactModeShowsTheDockAsARailBadge() {
  constexpr int kCompactWidth = 600;
  AgentsFixture f;
  SoftwareCanvas canvas{kCompactWidth, kHeight};
  const auto paint = [&]() { WorkspaceShellTestAccess::RenderFrameWithRenderer(f.shell, canvas.renderer()); };
  f.Report(f.Session(0), "state=working:app=builder");
  f.Paint();
  Expect(WorkspaceShellTestAccess::SidebarRailItemRect(f.shell, workspace::RailItemKind::Dock).w == 0.0f,
         "a Regular window shows the dock itself, not a rail item for it");

  WorkspaceShellTestAccess::SetWindowSize(f.shell, kCompactWidth, kHeight);
  WorkspaceShellTestAccess::SetFocusEditor(f.shell);
  paint();
  workspace::WorkspaceLayout layout = WorkspaceShellTestAccess::CurrentLayout(f.shell);
  const SDL_FRect item = WorkspaceShellTestAccess::SidebarRailItemRect(f.shell, workspace::RailItemKind::Dock);
  const SDL_FRect settings = WorkspaceShellTestAccess::SidebarRailItemRect(f.shell, workspace::RailItemKind::Settings);
  Expect(layout.sidebar_floats && layout.sidebar_dock.h == 0.0f && item.w > 0.0f &&
             item.y + item.h == settings.y,
         "a Compact window folds the dock into a rail item above Settings");
  std::optional<workspace::SidebarRailItemPaint> painted =
      WorkspaceShellTestAccess::PreparedRailItem(f.shell, workspace::SidebarMode::Agents);
  Expect(painted.has_value() && painted->badge == 0, "a working agent needs nobody, so the item carries no badge");

  (void)f.shell.ConsumePendingRenderInvalidation();
  f.Report(f.Session(1), "state=blocked:kind=permission:app=agent");
  render::PixelDiffResult diff = f.DiffWithFullRepaint(canvas, kCompactWidth, kHeight,
                                                             f.shell.ConsumePendingRenderInvalidation());
  Expect(diff.count == 0, "a blocked agent repaints the rail item's badge: " + DescribePixelDiff(diff));
  painted = WorkspaceShellTestAccess::PreparedRailItem(f.shell, workspace::SidebarMode::Agents);
  Expect(painted.has_value() && painted->badge == 1 && painted->badge_tone == workspace::StatusTone::Warning,
         "the badge counts the agent that needs the user, in the attention tone");

  const workspace::RenderInvalidation redraw = DispatchEvents(
      f.shell, {MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, item.x + item.w * 0.5f, item.y + item.h * 0.5f)});
  diff = f.DiffWithFullRepaint(canvas, kCompactWidth, kHeight, redraw);
  Expect(diff.count == 0, "opening the dock from the rail repaints the panel: " + DescribePixelDiff(diff));
  layout = WorkspaceShellTestAccess::CurrentLayout(f.shell);
  Expect(layout.sidebar.w > 0.0f && layout.sidebar_dock.h > microide::workspace::ui::kHeaderHeight &&
             WorkspaceShellTestAccess::LiveDockExpanded(f.shell) && WorkspaceShellTestAccess::FocusIsSidebar(f.shell),
         "clicking the item opens the floating panel with the dock expanded");
}

std::string JoinedLines(const workspace::PreparedFrameState::SidebarListPaint& list,
                        const workspace::PreparedFrameState::SidebarListRowPaint& row, bool secondary) {
  std::string out;
  for (std::size_t i = row.first_line; i < row.first_line + row.line_count; ++i) {
    if (list.lines[i].secondary == secondary) {
      out.append(out.empty() ? "" : " ").append(list.text, list.lines[i].at, list.lines[i].length);
    }
  }
  return out;
}

void TestALongAgentRowWrapsItsTitleAndDetail() {
  AgentsFixture f;
  const std::string message = "Run the full test suite and then push the branch once every check passes";
  const std::string title = "Rebuild the incremental highlighter cache for every open tab";
  f.Report(f.Session(1), "state=blocked:kind=question:app=agent:msg="
                         "UnVuIHRoZSBmdWxsIHRlc3Qgc3VpdGUgYW5kIHRoZW4gcHVzaCB0aGUgYnJhbmNoIG9uY2UgZXZlcnkgY2hlY2sgcGFzc2Vz");
  f.Report(f.Session(1), "state=working:id=sub:title=UmVidWlsZCB0aGUgaW5jcmVtZW50YWwgaGlnaGxpZ2h0ZXIgY2FjaGUgZm9yIGV2ZXJ5IG9wZW4gdGFi");
  WorkspaceShellTestAccess::SetSidebarWidth(f.shell, 300.0f);
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(f.shell);
  f.Paint();
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-show agents"), "the dock expands");
  f.shell.Render(f.canvas.renderer(), kWidth, kHeight);
  (void)f.shell.ConsumePendingRenderInvalidation();
  Expect(f.Rows().size() == 3 && f.Rows()[1].detail.ends_with(message) && f.Rows()[2].label == title,
         "the roster holds the long report:\n" + f.Outline());

  const auto& list = WorkspaceShellTestAccess::PreparedSidebarDockRoster(f.shell);
  Expect(list.rows.size() == 3, "every row is on screen: " + std::to_string(list.rows.size()));
  if (list.rows.size() != 3) {
    return;
  }
  const auto& agent = list.rows[1];
  const auto& child = list.rows[2];
  Expect(agent.line_count >= 3 && JoinedLines(list, agent, false) == "agent" &&
             JoinedLines(list, agent, true) == f.Rows()[1].detail,
         "the agent's description wraps below its title and keeps every word: " + JoinedLines(list, agent, true));
  Expect(JoinedLines(list, child, false) == title && JoinedLines(list, child, true) == "working" &&
             child.line_count >= 3,
         "a long title wraps too, its description below it: " + JoinedLines(list, child, false) + " (" +
             std::to_string(child.line_count) + " lines)");
  Expect(list.lines[agent.first_line].leads && !list.lines[agent.first_line + 1].leads,
         "only an item's first line carries its status mark");
  Expect(child.rect.y >= agent.rect.y + agent.rect.h, "a wrapped row pushes the next one down");

  const SDL_FRect tail = list.lines[agent.first_line + agent.line_count - 1].slot;
  const float x = tail.x + 30.0f;
  const float y = tail.y + tail.h * 0.5f;
  const auto diff = f.DiffWithFullRepaint(f.canvas, kWidth, kHeight,
                                                DispatchEvents(f.shell, {MouseMotionEvent(x, y)}));
  Expect(diff.identical(), "hovering a wrapped row paints what a full repaint paints; " + DescribePixelDiff(diff));
  Expect(WorkspaceShellTestAccess::PreparedSidebarDockRoster(f.shell).rows[1].emphasized,
         "hovering a continuation line lights the whole row");
  (void)DispatchEvents(f.shell, {MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y),
                                 MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, x, y)});
  Expect(f.Selected() == "agent", "a click on a continuation line picks its row: " + f.Selected());
}

void TestShowingAnAgentsTerminalHighlightsItsRow() {
  AgentsFixture f;
  f.Report(f.Session(0), "state=working:app=builder");
  f.Report(f.Session(1), "state=blocked:kind=question:app=agent");
  f.Report(f.Session(1), "state=working:id=sub:title=" + std::string("U3RlcA"));
  f.Paint();
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-show agents"), "the dock expands");
  const auto selected_label = [&]() { return f.Selected(); };
  Expect(WorkspaceShellTestAccess::ActivateTerminalTab(f.shell, 0), "the builder's terminal is shown");
  f.Paint();
  Expect(selected_label() == "builder", "showing a terminal highlights its agent: " + selected_label());
  Expect(WorkspaceShellTestAccess::ActivateTerminalTab(f.shell, 1), "the agent's terminal is shown");
  f.Paint();
  Expect(selected_label() == "agent", "and switching tabs moves the highlight with it: " + selected_label());

  Expect(f.ClickRow(2), "the sub-task's row is clicked");
  f.Paint();
  Expect(selected_label() == "Step", "a row picked in the roster stays picked while its terminal stays shown: " +
                                         selected_label());
  Expect(WorkspaceShellTestAccess::ActivateTerminalTab(f.shell, 0), "back to the builder");
  f.Paint();
  Expect(selected_label() == "builder", "the builder's row follows: " + selected_label());
  Expect(f.ClickRow(2), "the sub-task's row is clicked again");
  Expect(WorkspaceShellTestAccess::ActivateTerminalTab(f.shell, 1), "then the agent's terminal is shown");
  f.Paint();
  Expect(selected_label() == "Step", "a sub-task of the terminal coming forward keeps the highlight: " +
                                         selected_label());
}

void TestAFinishedAgentDimsOnceSeenAndStays() {
  AgentsFixture f;
  Expect(WorkspaceShellTestAccess::ActivateTerminalTab(f.shell, 0), "the first terminal is shown");
  WorkspaceShellTestAccess::InteractionState_(f.shell).window_has_input_focus = false;
  f.Report(f.Session(1), "state=done:app=agent");
  f.Paint();
  Expect(f.Outline() == "alpha [1 needs you]\n  agent [done]\n", "an unseen result needs you:\n" + f.Outline());
  Expect(WorkspaceShellTestAccess::ActivateTerminalTab(f.shell, 1), "its terminal is shown");
  f.Paint();
  Expect(f.Outline() == "alpha [1 needs you]\n  agent [done]\n",
         "shown while the window is unfocused it is not seen yet:\n" + f.Outline());
  WorkspaceShellTestAccess::InteractionState_(f.shell).window_has_input_focus = true;
  f.Paint();
  Expect(f.Outline() == "alpha\n  agent [done] (dim)\n", "seen with the focus, it dims and stays:\n" + f.Outline());
  Expect(!WorkspaceShellTestAccess::IsActionEnabled(f.shell, WorkspaceShell::ActionId::AgentsFocus),
         "and nothing needs you any more");
  f.Report(f.Session(1), "state=done:app=agent:msg=YWdhaW4");
  Expect(WorkspaceShellTestAccess::ActivateTerminalTab(f.shell, 0), "back to the other terminal");
  f.Paint();
  Expect(f.Outline() == "alpha [1 needs you]\n  agent [done \xe2\x80\x94 again]\n",
         "a new result while away needs you again:\n" + f.Outline());
}

void TestClickingAnAgentBringsItsProjectAndPaneForward() {
  AgentsFixture f;
  terminal::TerminalSession& agent = f.Session(1);
  Expect(WorkspaceShellTestAccess::OpenProjectTab(f.shell, f.temp_dir.path() / "beta"), "beta opens in front");
  f.Report(agent, "state=blocked:kind=question:app=agent");
  f.Paint();
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-show agents"), "beta expands its dock");
  f.Paint();
  Expect(f.Outline() == "alpha [1 needs you]\n  agent [has a question]\n",
         "beta's dock lists alpha's waiting agent:\n" + f.Outline());
  const std::optional<WorkspaceShell::VisibleStripTab> alpha_tab = WorkspaceShellTestAccess::VisibleProjectTab(f.shell, 0);
  Expect(alpha_tab.has_value() && alpha_tab->attention, "alpha's project tab carries the attention dot");
  Expect(WorkspaceShellTestAccess::ProjectTabTooltipLabel(f.shell, 0).find("needs you") != std::string::npos,
         "and its tooltip says why");

  Expect(f.ClickRow(1), "the row is clicked");
  Expect(WorkspaceShellTestAccess::ActiveProjectIndex(f.shell) == 0 &&
             WorkspaceShellTestAccess::ActiveTerminalTabIndex(f.shell) == 1 &&
             WorkspaceShellTestAccess::PanelContent(f.shell) == WorkspaceShell::PanelContentKind::Terminal,
         "alpha comes forward with the agent's terminal shown");
  Expect(WorkspaceShellTestAccess::LiveDockExpanded(f.shell) && WorkspaceShellTestAccess::SidebarViewId(f.shell) == "tree",
         "and the expanded dock comes with it, beside alpha's own place");
  f.Paint();
  Expect(f.Outline() == "alpha [1 needs you]\n  agent [has a question]\n",
         "a blocked agent still needs you after being seen:\n" + f.Outline());

  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "agents-focus 999999"),
         "a terminal that is gone is refused");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "agents-focus"),
         "with no argument the command goes to the agent that needs you");
}

void TestTheRosterFollowsIntoAProjectWithAHiddenSidebarAndAMaximizedPanel() {
  AgentsFixture f;
  terminal::TerminalSession& agent = f.Session(1);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "panel-maximize"), "alpha's panel maximizes");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-hide"), "alpha's sidebar hides");
  f.Paint();
  Expect(WorkspaceShellTestAccess::OpenProjectTab(f.shell, f.temp_dir.path() / "beta"), "beta opens in front");
  f.Report(agent, "state=blocked:kind=question:app=agent");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-hide"), "beta's sidebar hides");
  f.Paint();

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "agents-focus"), "the command reaches alpha's agent");
  f.Paint();
  Expect(WorkspaceShellTestAccess::ActiveProjectIndex(f.shell) == 0 && !WorkspaceShellTestAccess::SidebarVisible(f.shell),
         "without the roster showing, alpha comes forward with its sidebar still hidden");
  Expect(WorkspaceShellTestAccess::PanelMaximized(f.shell), "and its panel still maximized");

  Expect(WorkspaceShellTestAccess::SwitchProject(f.shell, 1), "back to beta");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-show agents"),
         "beta shows its sidebar with the dock expanded");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-width 412"), "the roster is given a width");
  f.Paint();
  const workspace::WorkspaceLayout beta_layout = WorkspaceShellTestAccess::CurrentLayout(f.shell);
  const float roster_width = beta_layout.sidebar_rail.w + beta_layout.sidebar.w;
  Expect(roster_width == 412.0f, "the roster is as wide as asked: " + std::to_string(roster_width));
  Expect(!WorkspaceShellTestAccess::PanelMaximized(f.shell), "beta's panel is not maximized");

  Expect(f.ClickRow(1), "the agent's row is clicked");
  f.Paint();
  Expect(WorkspaceShellTestAccess::ActiveProjectIndex(f.shell) == 0 &&
             WorkspaceShellTestAccess::ActiveTerminalTabIndex(f.shell) == 1 &&
             WorkspaceShellTestAccess::FocusIsPanel(f.shell),
         "alpha comes forward with the agent's terminal holding the keyboard");
  Expect(WorkspaceShellTestAccess::SidebarVisible(f.shell) && WorkspaceShellTestAccess::LiveDockExpanded(f.shell),
         "the expanded dock follows into a project whose sidebar was hidden");
  const workspace::WorkspaceLayout layout = WorkspaceShellTestAccess::CurrentLayout(f.shell);
  Expect(layout.panel_maximized, "alpha's panel is still maximized");
  Expect(layout.sidebar_rail.w + layout.sidebar.w == roster_width && layout.sidebar.h > 0.0f,
         "the roster keeps the width it had in beta: " + std::to_string(layout.sidebar.w));
  Expect(layout.bottom_panel.x >= layout.sidebar.x + layout.sidebar.w, "and sits beside the maximized panel");
  f.Paint();
  Expect(WorkspaceShellTestAccess::PanelMaximized(f.shell) && WorkspaceShellTestAccess::SidebarVisible(f.shell),
         "a settled frame keeps both");

  Expect(WorkspaceShellTestAccess::SwitchProject(f.shell, 1), "back to beta");
  Expect(!WorkspaceShellTestAccess::PanelMaximized(f.shell), "the maximized state did not follow into beta");
}

void TestTheRosterHighlightsTheAgentItBroughtForward() {
  AgentsFixture f;
  terminal::TerminalSession& builder = f.Session(0);
  terminal::TerminalSession& agent = f.Session(1);
  f.Report(builder, "state=working:app=builder");
  f.Report(agent, "state=blocked:kind=question:app=agent");
  f.Report(agent, "state=working:id=sub:title=" + std::string("U3RlcA"));
  f.Paint();
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-show agents"), "alpha expands its dock");
  Expect(f.ClickRow(1), "alpha's agent row is clicked");
  const auto selected_label = [&]() { return f.Selected(); };
  Expect(selected_label() == "agent", "alpha's roster is left on the agent: " + selected_label());

  Expect(WorkspaceShellTestAccess::OpenProjectTab(f.shell, f.temp_dir.path() / "beta"), "beta opens in front");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-show agents"), "beta expands its dock");
  f.Paint();
  Expect(f.Outline() == "alpha [1 needs you]\n  agent [has a question]\n    Step [working]\n  builder [working]\n",
         "beta's dock lists alpha's agents:\n" + f.Outline());
  Expect(f.ClickRow(3), "the builder's row is clicked");
  Expect(WorkspaceShellTestAccess::ActiveProjectIndex(f.shell) == 0 &&
             WorkspaceShellTestAccess::ActiveTerminalTabIndex(f.shell) == 0,
         "alpha comes forward with the builder's terminal shown");
  Expect(selected_label() == "builder",
         "the roster that followed highlights the row that was opened, not the one alpha was left on: " +
             selected_label());
  f.Paint();
  Expect(selected_label() == "builder", "and a painted frame keeps it: " + selected_label());

  Expect(WorkspaceShellTestAccess::SwitchProject(f.shell, 1), "back to beta");
  Expect(f.ClickRow(2), "the agent's child row is clicked");
  Expect(WorkspaceShellTestAccess::ActiveProjectIndex(f.shell) == 0 &&
             WorkspaceShellTestAccess::ActiveTerminalTabIndex(f.shell) == 1 && selected_label() == "Step",
         "a child row brings its pane forward and stays the highlighted row: " + selected_label());

  Expect(WorkspaceShellTestAccess::SwitchProject(f.shell, 1), "back to beta");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "agents-focus"), "the command goes to the agent that needs you");
  Expect(WorkspaceShellTestAccess::ActiveProjectIndex(f.shell) == 0 && selected_label() == "agent",
         "and the roster highlights the agent the command chose: " + selected_label());
}

void TestARosterLeftBehindIsCurrentWhenItsProjectComesBack() {
  AgentsFixture f;
  terminal::TerminalSession& builder = f.Session(0);
  f.Report(builder, "state=working:app=builder");
  f.Paint();
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-show agents"), "alpha expands its dock");
  f.Paint();
  Expect(f.Outline() == "alpha\n  builder [working]\n", "alpha's roster lists the builder:\n" + f.Outline());

  Expect(WorkspaceShellTestAccess::OpenProjectTab(f.shell, f.temp_dir.path() / "beta"), "beta opens in front");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-show agents"), "beta expands its dock");
  f.Report(builder, "state=blocked:kind=question:app=builder");
  f.Paint();
  Expect(f.Outline() == "alpha [1 needs you]\n  builder [has a question]\n",
         "beta's roster follows the report:\n" + f.Outline());

  Expect(WorkspaceShellTestAccess::SwitchProject(f.shell, 0), "back to alpha");
  f.Paint();
  Expect(f.Outline() == "alpha [1 needs you]\n  builder [has a question]\n",
         "alpha's roster shows what happened while beta was in front:\n" + f.Outline());
}

void TestAgentAlertsAnnounceWithoutStickingABell() {
  const workspace::TerminalAlertOutcome outcome = workspace::DecideTerminalAlert(workspace::TerminalAlert{
      .program_status = true,
      .title = "agent needs you",
      .terminal_label = "sh",
      .tab_on_screen = false,
      .window_focused = false,
  });
  Expect(!outcome.mark_tab, "the needs-you mark is derived, so no bell is latched");
  Expect(!outcome.toast.empty() && outcome.desktop.has_value(),
         "but it toasts and posts to the desktop like a notification");
}

void TestASettledRosterRebuildsNothingAndRepaintsItsRows() {
  AgentsFixture f;
  f.Report(f.Session(0), "state=working:app=a");
  f.Paint();
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-show agents"), "the dock expands");
  f.Paint();
  const std::uint64_t revision = WorkspaceShellTestAccess::AgentStatus(f.shell).revision;
  f.Paint();
  TerminalSessionTestAccess::AppendOutput(f.Session(0), "plain output\r\n");
  WorkspaceShellTestAccess::ConsumeTerminalSessionUpdates(f.shell);
  f.Paint();
  Expect(WorkspaceShellTestAccess::AgentStatus(f.shell).revision == revision, "output without a report does not rebuild the roster");

  f.Report(f.Session(0), "state=error:app=a");
  const workspace::RenderInvalidation redraw = f.shell.ConsumePendingRenderInvalidation();
  const render::PixelDiffResult diff = f.DiffWithFullRepaint(f.canvas, kWidth, kHeight, redraw);
  Expect(diff.count == 0, "a row's new state is painted by the next partial frame: " + DescribePixelDiff(diff));
  Expect(WorkspaceShellTestAccess::AgentStatus(f.shell).revision == revision + 1, "one report, one rebuild");
}

void TestTheControlChannelReportsAgentsAndTheirInvariant() {
  AgentsFixture f;
  f.Report(f.Session(1), "state=blocked:app=agent");
  f.Report(f.Session(1), "state=done:id=sub");
  f.Paint();
  const util::JsonValue ui = WorkspaceShellTestAccess::ControlQuery(f.shell, "ui");
  const util::JsonArray& agents = ui["agents"].AsArray();
  Expect(agents.size() == 1 && agents[0]["terminal"].AsInt() == 1 && agents[0]["needsYou"].AsBool() &&
             !agents[0]["remote"].AsBool() && agents[0]["records"].AsArray().size() == 2 &&
             agents[0]["records"].AsArray()[0]["state"].AsString() == "blocked",
         "ui lists the agent pane with its records: " + util::SerializeJson(ui["agents"]));
  Expect(WorkspaceShellTestAccess::ControlQuery(f.shell, "invariants")["ok"].AsBool(), "a real roster holds");

  auto& records = WorkspaceShellTestAccess::CurrentProjectState(f.shell).terminal_tabs[1]->active()->program_status;
  std::swap(records[0], records[1]);
  const util::JsonValue broken = WorkspaceShellTestAccess::ControlQuery(f.shell, "invariants");
  Expect(!broken["ok"].AsBool() && util::SerializeJson(broken).find("\"agents\"") != std::string::npos,
         "a cached table out of id order is reported: " + util::SerializeJson(broken));
}

}

void RegisterWorkspaceShellAgentsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WorkspaceShell/Agents/ViewListsReportsGroupedByUrgency", TestAgentsViewListsReportsGroupedByUrgency);
  AddTest(tests, "WorkspaceShell/LiveDock/IsAbsentWithNothingToReport", TestTheLiveDockIsAbsentWithNothingToReport);
  AddTest(tests, "WorkspaceShell/LiveDock/RepaintsWhatChangesAndAClickActs",
          TestTheLiveDockRepaintsWhatChangesAndAClickActs);
  AddTest(tests, "WorkspaceShell/LiveDock/CompactModeShowsTheDockAsARailBadge", TestCompactModeShowsTheDockAsARailBadge);
  AddTest(tests, "WorkspaceShell/LiveDock/FoldsToOneLineThatCountsWhoNeedsYou",
          TestTheLiveDockFoldsToOneLineThatCountsWhoNeedsYou);
  AddTest(tests, "WorkspaceShell/Agents/ATerminalsRosterLabelIsItsTabTitleToldApartByPosition",
          TestATerminalsRosterLabelIsItsTabTitleToldApartByPosition);
  AddTest(tests, "WorkspaceShell/LiveDock/EveryNeedsYouCountCountsTheRecordsTheRosterShows",
          TestEveryNeedsYouCountCountsTheRecordsTheRosterShows);
  AddTest(tests, "WorkspaceShell/LiveDock/ExpandedListsTheRosterUpToFortyPercent",
          TestTheExpandedLiveDockListsTheRosterUpToFortyPercent);
  AddTest(tests, "WorkspaceShell/LiveDock/TopEdgeSetsItsShareOfTheSidebar",
          TestTheLiveDocksTopEdgeSetsItsShareOfTheSidebar);
  AddTest(tests, "WorkspaceShell/LiveDock/ScrollsByWheelAndScrollbar",
          TestTheExpandedLiveDockScrollsByWheelAndScrollbar);
  AddTest(tests, "WorkspaceShell/Agents/AFinishedAgentDimsOnceSeenAndStays", TestAFinishedAgentDimsOnceSeenAndStays);
  AddTest(tests, "WorkspaceShell/Agents/ShowingAnAgentsTerminalHighlightsItsRow",
          TestShowingAnAgentsTerminalHighlightsItsRow);
  AddTest(tests, "WorkspaceShell/Agents/ALongAgentRowWrapsItsTitleAndDetail", TestALongAgentRowWrapsItsTitleAndDetail);
  AddTest(tests, "WorkspaceShell/Agents/ClickingAnAgentBringsItsProjectAndPaneForward",
          TestClickingAnAgentBringsItsProjectAndPaneForward);
  AddTest(tests, "WorkspaceShell/Agents/TheRosterFollowsIntoAProjectWithAHiddenSidebarAndAMaximizedPanel",
          TestTheRosterFollowsIntoAProjectWithAHiddenSidebarAndAMaximizedPanel);
  AddTest(tests, "WorkspaceShell/Agents/TheRosterHighlightsTheAgentItBroughtForward",
          TestTheRosterHighlightsTheAgentItBroughtForward);
  AddTest(tests, "WorkspaceShell/Agents/ARosterLeftBehindIsCurrentWhenItsProjectComesBack",
          TestARosterLeftBehindIsCurrentWhenItsProjectComesBack);
  AddTest(tests, "WorkspaceShell/Agents/AlertsAnnounceWithoutStickingABell", TestAgentAlertsAnnounceWithoutStickingABell);
  AddTest(tests, "WorkspaceShell/Agents/AnAgentThatReportsAnAppNameInATabItTitledReadsAsTheTitle",
          TestAnAgentThatReportsAnAppNameInATabItTitledReadsAsTheTitle);
  AddTest(tests, "WorkspaceShell/Agents/AgentsThatReadTheSameAreToldApartWhateverNamedThem",
          TestAgentsThatReadTheSameAreToldApartWhateverNamedThem);
  AddTest(tests, "WorkspaceShell/Agents/AnAgentsAlertNamesItAsItsRowDoes", TestAnAgentsAlertNamesItAsItsRowDoes);
  AddTest(tests, "WorkspaceShell/Agents/AnAgentsToastNamesItsTabOnce", TestAnAgentsToastNamesItsTabOnce);
  AddTest(tests, "WorkspaceShell/Agents/ATitleThatChangesTenTimesASecondRepaintsOnlyItsRow",
          TestATitleThatChangesTenTimesASecondRepaintsOnlyItsRow);
  AddTest(tests, "WorkspaceShell/Agents/ASettledRosterRebuildsNothingAndRepaintsItsRows",
          TestASettledRosterRebuildsNothingAndRepaintsItsRows);
  AddTest(tests, "WorkspaceShell/Agents/TheControlChannelReportsAgentsAndTheirInvariant",
          TestTheControlChannelReportsAgentsAndTheirInvariant);
}

}

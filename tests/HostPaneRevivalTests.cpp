#include "TestSupport.h"

#include "platform/ProcessLauncher.h"
#include "terminal/TerminalHostChannel.h"
#include "terminal/TerminalSession.h"
#include "workspace/services/HostPaneRevival.h"
#include "workspace/services/TerminalPanelService.h"
#include "workspace/state/WorkspaceProjectState.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using workspace::FocusTarget;
using workspace::HostPaneFate;
using workspace::HostRootListing;
using workspace::HostTerminalClaims;
using workspace::PanelContentKind;
using workspace::PlanHostPaneRevival;
using workspace::ProjectWorkspaceState;
using workspace::TerminalPaneState;
using workspace::TerminalPanelService;

class FakeHostChannel final : public terminal::TerminalHostChannel {
 public:
  explicit FakeHostChannel(terminal::HostIdentity identity) : identity_(std::move(identity)) {}
  void Send(const terminal::TerminalInputEvent&) override {}
  void Resize(std::size_t, std::size_t) override {}
  void Close() override {}
  void Detach() override {}
  terminal::HostIdentity identity() const override { return identity_; }

 private:
  terminal::HostIdentity identity_;
};

class FakeHost final : public platform::ProcessLauncher, public terminal::HostTerminalSource {
 public:
  std::vector<std::string> ResolveArgv(std::vector<std::string> argv) const override { return argv; }
  std::filesystem::path ResolveWorkingDirectory(std::filesystem::path cwd) const override { return cwd; }
  std::filesystem::path LocalPathFromHost(std::filesystem::path host_path) const override { return host_path; }
  platform::SubprocessResult Run(std::vector<std::string>, platform::SubprocessOptions) const override { return {}; }
  bool is_local() const override { return false; }
  std::string_view description() const override { return "fake host"; }
  bool Ready() const override { return ready; }
  std::shared_ptr<terminal::TerminalHostChannel> OpenTerminal(const OpenRequest& request, terminal::TerminalSession&,
                                                              std::string*) const override {
    if (!request.attach.empty() && request.attach.epoch == epoch) {
      attached.push_back(request.attach.handle);
      return std::make_shared<FakeHostChannel>(request.attach);
    }
    fresh.push_back(next_handle);
    return std::make_shared<FakeHostChannel>(terminal::HostIdentity{.epoch = epoch, .handle = next_handle++});
  }

  bool ready = false;
  std::string epoch = "e2";
  mutable std::uint64_t next_handle = 100;
  mutable std::vector<std::uint64_t> attached;
  mutable std::vector<std::uint64_t> fresh;
};

struct Calls {
  int clear_selection = 0;
  int layout = 0;
  int frame = 0;
  std::vector<std::filesystem::path> listings;
};

struct Fixture {
  std::shared_ptr<FakeHost> host = std::make_shared<FakeHost>();
  ProjectWorkspaceState current;
  ProjectWorkspaceState background;
  Calls calls;
  TerminalPanelService service{current, Operations()};

  Fixture() {
    for (ProjectWorkspaceState* state : {&current, &background}) {
      state->root = "/r";
      state->locality.launcher = host;
    }
  }

  TerminalPanelService::Operations Operations() {
    return TerminalPanelService::Operations{
        .clear_terminal_selection = [this] { ++calls.clear_selection; },
        .make_started_pane = [this](std::string, std::shared_ptr<const platform::ProcessLauncher>, std::string,
                                    std::filesystem::path, terminal::HostAttach attach) {
          return workspace::StartedTerminalPane{.pane = Pane(std::move(attach)), .failure = {}};
        },
        .make_host_pane = [this](const ProjectWorkspaceState&, terminal::HostAttach attach) {
          return Pane(std::move(attach));
        },
        .list_host_terminals = [this](const std::filesystem::path& root) { calls.listings.push_back(root); },
        .note_layout_inputs_changed = [this] { ++calls.layout; },
        .request_frame = [this] { ++calls.frame; },
    };
  }

  std::unique_ptr<TerminalPaneState> Pane(terminal::HostAttach attach) {
    auto pane = std::make_unique<TerminalPaneState>();
    Expect(pane->session.Start(*host, "/r", {}, {}, std::move(attach)), "a host pane starts or waits");
    return pane;
  }

  void Tab(ProjectWorkspaceState& state, std::vector<terminal::HostIdentity> panes) {
    std::unique_ptr<workspace::TerminalTabState> tab;
    for (terminal::HostIdentity& identity : panes) {
      if (tab == nullptr) {
        tab = workspace::MakeTerminalTab(Pane(terminal::RecordedTerminal{std::move(identity)}));
      } else {
        (void)tab->InsertPane(tab->pane_count(), Pane(terminal::RecordedTerminal{std::move(identity)}));
      }
    }
    state.terminal_tabs.push_back(std::move(tab));
  }

  static std::vector<std::uint64_t> Handles(const ProjectWorkspaceState& state) {
    std::vector<std::uint64_t> handles;
    for (const auto& tab : state.terminal_tabs) {
      for (const auto& pane : tab->panes) {
        handles.push_back(pane->session.host_identity().handle);
      }
    }
    return handles;
  }
};

terminal::HostIdentity Old(std::uint64_t handle) { return {.epoch = "e1", .handle = handle}; }
terminal::HostIdentity Now(std::uint64_t handle) { return {.epoch = "e2", .handle = handle}; }

std::string List(const std::vector<std::uint64_t>& handles) {
  std::string text;
  for (const std::uint64_t handle : handles) {
    text += (text.empty() ? "" : ",") + std::to_string(handle);
  }
  return "[" + text + "]";
}

void TestHostPaneRevivalFollowsTheServersListing() {
  const std::vector<terminal::HostIdentity> four = {
      {.epoch = "e1", .handle = 1}, {.epoch = "e1", .handle = 2}, {.epoch = "e1", .handle = 3},
      {.epoch = "e1", .handle = 4}};
  const auto fates = [](std::size_t n, HostPaneFate fate) { return std::vector<HostPaneFate>(n, fate); };

  const auto closed = PlanHostPaneRevival(four, "e1", HostRootListing{.handles = {7, 8}}, {});
  Expect(closed.fates == fates(4, HostPaneFate::ClosedElsewhere) &&
             closed.claims == HostTerminalClaims{.closed_elsewhere = 4},
         "same server, none listed, the project has other terminals: closed since this session");
  Expect(PlanHostPaneRevival(four, "e1", HostRootListing{}, {}).fates == fates(4, HostPaneFate::ClosedElsewhere),
         "same server, none listed and nothing else: still closed, nothing restarted them");

  const auto mixed = PlanHostPaneRevival(four, "e1", HostRootListing{.handles = {2, 4, 9}}, {});
  Expect(mixed.fates == std::vector<HostPaneFate>{HostPaneFate::ClosedElsewhere, HostPaneFate::Reattach,
                                                  HostPaneFate::ClosedElsewhere, HostPaneFate::Reattach} &&
             mixed.claims == HostTerminalClaims{.reattached = 2, .closed_elsewhere = 2},
         "a listed terminal is reattached, an unlisted one is not reopened");

  const auto truncated = PlanHostPaneRevival(four, "e1", HostRootListing{.handles = {2}, .complete = false}, {});
  Expect(truncated.fates == fates(4, HostPaneFate::Reattach) && truncated.claims.reattached == 4,
         "a listing that dropped rows proves nothing missing: every recorded pane is attached");

  const auto rebuilt = PlanHostPaneRevival(four, "e2", HostRootListing{.handles = {1, 2}}, {});
  Expect(rebuilt.fates == fates(4, HostPaneFate::Rebuilt) && rebuilt.claims == HostTerminalClaims{.rebuilt = 4},
         "the server restarted and the project has newer terminals, a reused handle included: none reopened");
  Expect(PlanHostPaneRevival(four, "e2", HostRootListing{.handles = {5}, .complete = false}, {}).fates ==
             fates(4, HostPaneFate::Rebuilt),
         "an incomplete listing that still shows a newer terminal is enough to know");

  const auto fresh = PlanHostPaneRevival(four, "e2", HostRootListing{}, {});
  Expect(fresh.fates == fates(4, HostPaneFate::StartFresh) &&
             fresh.claims == HostTerminalClaims{.started_fresh = 4},
         "the server restarted and the project has no terminal: each starts fresh");

  Expect(PlanHostPaneRevival(four, "e1", std::nullopt, {}).fates == fates(4, HostPaneFate::Reattach),
         "no listing (an older server, a failed status): the same server attaches, as before");
  const auto older = PlanHostPaneRevival(four, "e2", std::nullopt, {});
  Expect(older.fates == fates(4, HostPaneFate::StartFresh) && older.claims.started_fresh == 4,
         "no listing and another server: fresh, counted as the server restarting");
  Expect(PlanHostPaneRevival(four, "", std::nullopt, {}).fates == fates(4, HostPaneFate::StartFresh),
         "an unknown epoch is never the recorded one");
  Expect(PlanHostPaneRevival({}, "e1", HostRootListing{.handles = {1}}, {}).fates.empty(), "nothing recorded, nothing planned");

  const std::vector<std::uint64_t> mine = {100};
  Expect(PlanHostPaneRevival(four, "e2", HostRootListing{.handles = {100}}, mine).fates ==
             fates(4, HostPaneFate::StartFresh),
         "a terminal the project's own pane already holds is not a newer one: still fresh");
  Expect(PlanHostPaneRevival(four, "e2", HostRootListing{.handles = {100, 7}}, mine).fates ==
             fates(4, HostPaneFate::Rebuilt),
         "one terminal of someone else's beside it is");
}

void TestARecordedPaneWaitsForTheListingOnAConnectedHost() {
  Fixture fixture;
  fixture.host->ready = true;
  fixture.Tab(fixture.current, {Now(1), Now(2)});
  fixture.Tab(fixture.current, {Old(3)});
  Expect(fixture.host->attached.empty() && fixture.host->fresh.empty(),
         "connected or not, a recorded pane asks the host for nothing before the listing: attached " +
             List(fixture.host->attached) + " fresh " + List(fixture.host->fresh));
  Expect(TerminalPanelService::StartPendingHostPanes(fixture.current) == 0, "and the connection alone starts none");

  const HostTerminalClaims claims =
      fixture.service.ReviveRecordedHostPanes(fixture.current, "e2", HostRootListing{.handles = {2, 9}});
  Expect(claims.reattached == 1 && claims.closed_elsewhere == 1 && claims.rebuilt == 1 && claims.started_fresh == 0,
         "the listing decides each: one reattached, one closed elsewhere, one from before the restart");
  Expect(fixture.host->attached == std::vector<std::uint64_t>{2} && fixture.host->fresh.empty(),
         "only the listed terminal is attached and no shell is started: attached " + List(fixture.host->attached) +
             " fresh " + List(fixture.host->fresh));
  Expect(Fixture::Handles(fixture.current) == std::vector<std::uint64_t>{2}, "the panes of the others are gone");
}

void TestARevivedLayoutWithRecordedPanesAsksForTheListing() {
  Fixture recorded;
  recorded.host->ready = true;
  recorded.current.terminal_layout_to_revive.tabs = {
      workspace::TerminalTabRecord{.panes = {workspace::TerminalPaneRecord{.host = Old(1)}}},
      workspace::TerminalTabRecord{.panes = {workspace::TerminalPaneRecord{.host = Now(2)}}}};
  recorded.service.OpenTerminalsForProjectInit();
  Expect(recorded.calls.listings == std::vector<std::filesystem::path>{"/r"},
         "a revived layout that names host terminals asks once for the host's listing");
  Expect(recorded.host->attached.empty() && recorded.host->fresh.empty(), "and starts nothing until it comes");

  Fixture plain;
  plain.host->ready = true;
  plain.current.terminal_layout_to_revive.tabs = {
      workspace::TerminalTabRecord{.panes = {workspace::TerminalPaneRecord{}}}};
  plain.service.OpenTerminalsForProjectInit();
  Expect(plain.calls.listings.empty() && plain.host->fresh.size() == 1,
         "a revived layout that names none starts its shell and asks for no listing");
}

void TestAnAdoptedTerminalIsAttachedAtOnce() {
  Fixture fixture;
  fixture.host->ready = true;
  Expect(fixture.service.AdoptHostTerminal(fixture.background, Now(5)), "a terminal the listing named is adopted");
  Expect(fixture.host->attached == std::vector<std::uint64_t>{5} && fixture.host->fresh.empty(),
         "and attached without waiting for another listing: attached " + List(fixture.host->attached));
}

void TestRecordedPanesHoldBackTheUnrecordedUntilTheReply() {
  Fixture f;
  f.Tab(f.current, {Old(1)});
  f.Tab(f.current, {Old(2)});
  f.Tab(f.current, {Old(3)});
  f.Tab(f.current, {{}});
  f.host->ready = true;
  Expect(TerminalPanelService::StartPendingHostPanes(f.current) == 0 && f.host->fresh.empty(),
         "at Ready a pane with no recorded terminal waits with the recorded ones: its open would race the listing");
  const HostTerminalClaims claims = f.service.ReviveRecordedHostPanes(f.current, "e2", HostRootListing{});
  Expect(f.host->fresh.size() == 4 && f.host->attached.empty(),
         "the server restarted and nobody else did anything: four fresh shells, got " + List(f.host->fresh));
  Expect(claims.started_fresh == 3 && claims.rebuilt == 0 && f.current.terminal_tabs.size() == 4,
         "the three recorded ones counted as started fresh, every tab kept");

  Fixture alone;
  alone.Tab(alone.current, {{}});
  alone.host->ready = true;
  Expect(TerminalPanelService::StartPendingHostPanes(alone.current) == 1,
         "a project with no recorded pane starts at Ready, waiting on nothing");
}

void TestTheProjectsOwnTerminalIsNotANewerOne() {
  Fixture f;
  f.Tab(f.current, {Old(1)});
  f.Tab(f.current, {Old(2)});
  f.Tab(f.current, {Old(3)});
  f.Tab(f.current, {{}});
  f.host->ready = true;
  f.Tab(f.current, {{}});
  const std::uint64_t opened_in_the_round_trip = f.current.terminal_tabs.back()->panes[0]->session.host_identity().handle;
  Expect(opened_in_the_round_trip == 100, "a terminal opened after Ready opens at once");
  const HostTerminalClaims claims =
      f.service.ReviveRecordedHostPanes(f.current, "e2", HostRootListing{.handles = {opened_in_the_round_trip}});
  Expect(claims.started_fresh == 3 && claims.rebuilt == 0 && f.current.terminal_tabs.size() == 5,
         "the listing shows only the project's own terminal: the recorded ones still start fresh");
  Expect(f.host->fresh.size() == 5, "five fresh shells in all, got " + List(f.host->fresh));
  std::vector<std::uint64_t> claimed = claims.handles;
  std::ranges::sort(claimed);
  Expect(claimed == std::vector<std::uint64_t>({100, 101, 102, 103, 104}),
         "and every one is claimed: " + List(claims.handles));

  Fixture rebuilt;
  rebuilt.Tab(rebuilt.current, {Old(1)});
  rebuilt.Tab(rebuilt.current, {Old(2)});
  rebuilt.Tab(rebuilt.current, {Old(3)});
  const HostTerminalClaims removed = rebuilt.service.ReviveRecordedHostPanes(rebuilt.current, "e2",
                                                                             HostRootListing{.handles = {7}});
  Expect(removed.rebuilt == 3 && rebuilt.current.terminal_tabs.empty() && rebuilt.host->fresh.empty(),
         "a terminal of someone else's still makes the recorded ones stale: removed, no shell");
}

void TestTheReplyKeepsThePanelWhenATerminalRemains() {
  {
    Fixture f;
    f.Tab(f.current, {Now(1)});
    f.Tab(f.current, {Now(2)});
    f.current.panel.content = PanelContentKind::Terminal;
    f.current.surface.focus = FocusTarget::Panel;
    f.host->ready = true;
    const HostTerminalClaims claims = f.service.ReviveRecordedHostPanes(f.current, "e2", HostRootListing{.handles = {7, 8}});
    Expect(claims.closed_elsewhere == 2 && f.current.terminal_tabs.empty(), "every recorded tab is stale");
    Expect(f.current.panel.content == PanelContentKind::Terminal && f.current.surface.focus == FocusTarget::Panel,
           "the panel is not hidden while terminals are about to be adopted");
    Expect(f.service.AdoptHostTerminal(f.current, Now(7)) && f.service.AdoptHostTerminal(f.current, Now(8)),
           "the two live ones are adopted");
    f.service.HideEmptyTerminalPanel(f.current);
    Expect(f.current.panel.content == PanelContentKind::Terminal && f.current.surface.focus == FocusTarget::Panel &&
               f.current.terminal_tabs.size() == 2 && f.current.active_terminal_tab_index == 0,
           "the panel still shows the terminals, the first adopted one active, focus unchanged");
  }
  {
    Fixture f;
    f.Tab(f.current, {Now(1)});
    f.current.panel.content = PanelContentKind::None;
    f.current.panel.restore_content = PanelContentKind::Terminal;
    f.current.surface.focus = FocusTarget::Editor;
    f.host->ready = true;
    (void)f.service.ReviveRecordedHostPanes(f.current, "e2", HostRootListing{.handles = {7}});
    Expect(f.service.AdoptHostTerminal(f.current, Now(7)), "adopted");
    f.service.HideEmptyTerminalPanel(f.current);
    Expect(f.current.panel.content == PanelContentKind::None && f.current.surface.focus == FocusTarget::Editor,
           "a hidden panel stays hidden");
  }
  {
    Fixture f;
    f.Tab(f.current, {Now(1)});
    f.Tab(f.current, {Now(2)});
    f.current.panel.content = PanelContentKind::Terminal;
    f.current.surface.focus = FocusTarget::Panel;
    f.current.active_terminal_tab_index = 1;
    f.host->ready = true;
    (void)f.service.ReviveRecordedHostPanes(f.current, "e2", HostRootListing{});
    f.service.HideEmptyTerminalPanel(f.current);
    Fixture by_hand;
    by_hand.Tab(by_hand.current, {Now(1)});
    by_hand.current.panel.content = PanelContentKind::Terminal;
    by_hand.current.surface.focus = FocusTarget::Panel;
    by_hand.service.CloseTerminalTab(0);
    Expect(f.current.panel.content == by_hand.current.panel.content &&
               f.current.panel.restore_content == by_hand.current.panel.restore_content &&
               f.current.surface.focus == by_hand.current.surface.focus &&
               f.current.active_terminal_tab_index == by_hand.current.active_terminal_tab_index &&
               f.current.panel.content == PanelContentKind::None && f.current.surface.focus == FocusTarget::Editor,
           "nothing to adopt: the panel ends as closing the last tab by hand leaves it");
    Expect(f.calls.clear_selection > 0 && f.calls.layout > 0, "with the selection cleared and the layout redone");
  }
}

void TestTheActiveTabIsTheRecordedOneOrItsNearestSurvivor() {
  {
    Fixture f;
    f.Tab(f.current, {Now(1)});
    f.Tab(f.current, {Now(2)});
    f.Tab(f.current, {Now(3)});
    f.Tab(f.current, {Now(4)});
    f.current.active_terminal_tab_index = 1;
    (void)f.service.ReviveRecordedHostPanes(f.current, "e2", HostRootListing{.handles = {2, 4}});
    Expect(Fixture::Handles(f.current) == std::vector<std::uint64_t>({2, 4}) && f.current.active_terminal_tab_index == 0,
           "the recorded active tab survived and stays active");
  }
  {
    Fixture f;
    f.Tab(f.current, {Now(1)});
    f.Tab(f.current, {Now(2)});
    f.Tab(f.current, {Now(3)});
    f.Tab(f.current, {Now(4)});
    f.current.active_terminal_tab_index = 2;
    (void)f.service.ReviveRecordedHostPanes(f.current, "e2", HostRootListing{.handles = {2, 4}});
    Expect(Fixture::Handles(f.current) == std::vector<std::uint64_t>({2, 4}) && f.current.active_terminal_tab_index == 1,
           "the active one was stale: the nearest survivor after it is active");
  }
  {
    Fixture f;
    f.Tab(f.current, {Now(1)});
    f.Tab(f.current, {Now(2)});
    f.current.active_terminal_tab_index = 1;
    (void)f.service.ReviveRecordedHostPanes(f.current, "e2", HostRootListing{.handles = {1}});
    Expect(Fixture::Handles(f.current) == std::vector<std::uint64_t>({1}) && f.current.active_terminal_tab_index == 0,
           "the last one was stale: the one before it is active");
  }
}

void TestASplitLosesOnlyItsStalePane() {
  Fixture f;
  f.Tab(f.current, {Now(1), Now(2)});
  f.current.terminal_tabs[0]->active_pane = 1;
  f.Tab(f.current, {Now(3), Now(4), Now(5)});
  f.current.terminal_tabs[1]->active_pane = 0;
  (void)f.service.ReviveRecordedHostPanes(f.current, "e2", HostRootListing{.handles = {1, 4, 5}});
  const auto& first = *f.current.terminal_tabs[0];
  const auto& second = *f.current.terminal_tabs[1];
  Expect(first.pane_count() == 1 && first.active_pane == 0 && first.active() != nullptr &&
             first.active()->session.host_identity().handle == 1,
         "the focused pane was the stale one: the live one is focused");
  Expect(second.pane_count() == 2 && second.active_pane == 0 && second.weights.size() == 2 &&
             second.active()->session.host_identity().handle == 4,
         "a stale first pane goes; the focus lands on its neighbour, the shares follow");
}

void TestABackgroundProjectsReplyTouchesOnlyItsOwnState() {
  Fixture f;
  f.Tab(f.background, {Now(1)});
  f.host->ready = true;
  f.Tab(f.current, {Now(9)});
  f.current.panel.content = PanelContentKind::Terminal;
  f.current.surface.focus = FocusTarget::Panel;
  f.background.panel.content = PanelContentKind::Terminal;
  f.background.surface.focus = FocusTarget::Panel;
  const Calls before = f.calls;
  (void)f.service.ReviveRecordedHostPanes(f.background, "e2", HostRootListing{});
  f.service.HideEmptyTerminalPanel(f.background);
  Expect(f.background.terminal_tabs.empty() && f.background.panel.content == PanelContentKind::None &&
             f.background.surface.focus == FocusTarget::Editor,
         "the background project's panel ends as closing its last tab would");
  Expect(f.calls.clear_selection == before.clear_selection && f.calls.layout == before.layout &&
             f.calls.frame == before.frame,
         "with no selection, layout or frame of the current project's touched");
  Expect(f.current.terminal_tabs.size() == 1 && f.current.panel.content == PanelContentKind::Terminal &&
             f.current.surface.focus == FocusTarget::Panel,
         "and the current project as it was");
}

}

void RegisterHostPaneRevivalTests(std::vector<TestCase>& tests) {
  AddTest(tests, "HostPaneRevival/PlanFollowsTheServersListing", TestHostPaneRevivalFollowsTheServersListing);
  AddTest(tests, "HostPaneRevival/ARecordedPaneWaitsForTheListingOnAConnectedHost",
          TestARecordedPaneWaitsForTheListingOnAConnectedHost);
  AddTest(tests, "HostPaneRevival/ARevivedLayoutWithRecordedPanesAsksForTheListing",
          TestARevivedLayoutWithRecordedPanesAsksForTheListing);
  AddTest(tests, "HostPaneRevival/AnAdoptedTerminalIsAttachedAtOnce", TestAnAdoptedTerminalIsAttachedAtOnce);
  AddTest(tests, "HostPaneRevival/RecordedPanesHoldBackTheUnrecordedUntilTheReply",
          TestRecordedPanesHoldBackTheUnrecordedUntilTheReply);
  AddTest(tests, "HostPaneRevival/TheProjectsOwnTerminalIsNotANewerOne", TestTheProjectsOwnTerminalIsNotANewerOne);
  AddTest(tests, "HostPaneRevival/TheReplyKeepsThePanelWhenATerminalRemains",
          TestTheReplyKeepsThePanelWhenATerminalRemains);
  AddTest(tests, "HostPaneRevival/TheActiveTabIsTheRecordedOneOrItsNearestSurvivor",
          TestTheActiveTabIsTheRecordedOneOrItsNearestSurvivor);
  AddTest(tests, "HostPaneRevival/ASplitLosesOnlyItsStalePane", TestASplitLosesOnlyItsStalePane);
  AddTest(tests, "HostPaneRevival/ABackgroundProjectsReplyTouchesOnlyItsOwnState",
          TestABackgroundProjectsReplyTouchesOnlyItsOwnState);
}

}

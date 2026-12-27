#include "workspace/state/WorkspaceAgentState.h"
#include "workspace/services/TerminalPanelService.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "platform/HostPlatform.h"
#include "platform/ProcessLauncher.h"
#include "terminal/TerminalSession.h"
#include "workspace/TabReorder.h"
#include "workspace/WorkspaceFileDrop.h"
#include "workspace/services/StatusBarModelService.h"
#include "util/InvokeIfSet.h"
#include "util/StringUtil.h"
#include "terminal/TerminalSelection.h"

namespace microide::workspace {

namespace {

template <typename Visit>
void ForEachProjectHostPane(ProjectWorkspaceState& state, Visit&& visit) {
  for (const std::unique_ptr<TerminalTabState>& tab : state.terminal_tabs) {
    for (const std::unique_ptr<TerminalPaneState>& pane : tab->panes) {
      if (pane != nullptr && pane->launcher == nullptr) {
        visit(*pane);
      }
    }
  }
}

bool RecordedPaneWaits(const TerminalPaneState& pane) {
  return pane.session.host_pending() && !pane.session.host_identity().empty();
}

template <typename Current, typename Catalog, typename Visit>
void ForEachOpenProjectPane(Current& current, Catalog& catalog, Visit&& visit) {
  const auto panes_of = [&](auto& state) {
    for (auto& tab : state.terminal_tabs) {
      if (tab == nullptr) {
        continue;
      }
      for (auto& pane : tab->panes) {
        if (pane != nullptr) {
          visit(*tab, *pane);
        }
      }
    }
  };
  panes_of(current);
  for (std::size_t i = 0; i < catalog.entries.size(); ++i) {
    if (auto* background = catalog.entries[i].get();
        background != nullptr && i != catalog.active_index && background != &current) {
      panes_of(*background);
    }
  }
}

}

TerminalPanelService::TerminalPanelService(ProjectWorkspaceState& state, Operations operations)
    : state_(state), operations_(std::move(operations)) {}

std::optional<std::string> TerminalPanelService::ReadPrimarySelectionText() const {
  return operations_.read_primary_selection_text();
}

void TerminalPanelService::ClearTerminalSelection() {
  operations_.clear_terminal_selection();
}

void TerminalPanelService::AppendTerminalPendingInput(std::string_view input) {
  operations_.append_terminal_pending_input(input);
}

std::optional<TerminalLinkHit> TerminalPanelService::TerminalLinkAtPoint(float x, float y) const {
  return operations_.terminal_link_at_point(x, y);
}

bool TerminalPanelService::HoverLink(TerminalTabState& tab, const std::optional<TerminalLinkHit>& link) {
  bool changed = false;
  for (std::size_t i = 0; i < tab.pane_count(); ++i) {
    std::optional<terminal::TerminalLinkSpan> hovered;
    if (link.has_value() && link->pane == i) {
      hovered = link->span;
    }
    if (hovered != tab.panes[i]->hovered_link) {
      tab.panes[i]->hovered_link = hovered;
      changed = true;
    }
  }
  return changed;
}

bool TerminalPanelService::OpenExternalUrl(std::string_view url) const {
  return operations_.open_external_url(url);
}

std::string TerminalPanelService::DroppedPathText(const TerminalPaneState* pane,
                                                  const std::filesystem::path& local_path) const {
  const platform::ProcessLauncher& launcher =
      pane != nullptr && pane->launcher != nullptr ? *pane->launcher : state_.launcher();
  return TerminalDropText(launcher.ResolveWorkingDirectory(local_path));
}

bool TerminalPanelService::OpenUrlForPane(const TerminalPaneState* pane, std::string_view url) const {
  const platform::ProcessLauncher& launcher =
      pane != nullptr && pane->launcher != nullptr ? *pane->launcher : state_.launcher();
  if (operations_.open_host_local_url && operations_.open_host_local_url(launcher, url)) {
    return true;
  }
  return OpenExternalUrl(url);
}

void TerminalPanelService::SyncPrimarySelectionWithTerminalSelection() {
  operations_.sync_primary_selection_with_terminal_selection();
}

bool TerminalPanelService::PanelShowsTerminal() const {
  return state_.panel.content == PanelContentKind::Terminal && state_.active_terminal_pane() != nullptr;
}

void TerminalPanelService::NotePanelVisibilityChanged(bool was_visible) {
  if (PanelVisible() != was_visible) {
    operations_.note_layout_inputs_changed();
    operations_.request_frame();
  } else if (PanelVisible()) {
    operations_.request_frame();
  }
}

void TerminalPanelService::ShowTerminalContent(bool focus) {
  state_.panel.content = PanelContentKind::Terminal;
  if (focus) {
    state_.surface.focus = FocusTarget::Panel;
  }
}

void TerminalPanelService::HidePanel() {
  if (state_.panel.content != PanelContentKind::None) {
    state_.panel.restore_content = state_.panel.content;
  }
  ClearBottomPanelContent(state_);
}

void TerminalPanelService::OpenTerminal(std::string command, bool focus_terminal, bool log_feedback,
                                        std::filesystem::path cwd) {
  (void) log_feedback;
  if (state_.root.empty()) {
    return;
  }
  const bool was_visible = PanelVisible();
  const bool panel_already_showing_terminal = state_.panel.content == PanelContentKind::Terminal;
  std::unique_ptr<TerminalPaneState> pane =
      StartPane(std::move(command), {}, {}, std::move(cwd), {});
  (void)PushTerminalTab(std::move(pane), focus_terminal || panel_already_showing_terminal,
                        focus_terminal, was_visible);
}

bool TerminalPanelService::OpenTerminalOn(std::shared_ptr<const platform::ProcessLauncher> launcher,
                                          std::string label_prefix, std::string command, TerminalReuse reuse) {
  if (reuse == TerminalReuse::FocusRunning) {
    for (std::size_t tab = 0; tab < state_.terminal_tabs.size(); ++tab) {
      const auto& panes = state_.terminal_tabs[tab]->panes;
      for (std::size_t pane = 0; pane < panes.size(); ++pane) {
        if (panes[pane]->launch_command == command && panes[pane]->label_prefix == label_prefix &&
            panes[pane]->session.running()) {
          return FocusPane(tab, pane);
        }
      }
    }
  }
  const bool was_visible = PanelVisible();
  return PushTerminalTab(StartPane(std::move(command), std::move(launcher),
                                                       std::move(label_prefix), {}, {}),
                         true, true, was_visible);
}

bool TerminalPanelService::OpenTerminalAttached(terminal::HostIdentity identity) {
  if (state_.root.empty()) {
    return false;
  }
  const bool was_visible = PanelVisible();
  return PushTerminalTab(StartPane({}, {}, {}, {}, terminal::ListedTerminal{std::move(identity)}), true, true,
                         was_visible);
}

bool TerminalPanelService::AdoptHostTerminal(ProjectWorkspaceState& state, terminal::HostIdentity identity) {
  if (state.root.empty() || identity.empty() || !operations_.make_host_pane) {
    return false;
  }
  std::unique_ptr<TerminalPaneState> pane = operations_.make_host_pane(state, terminal::ListedTerminal{std::move(identity)});
  if (pane == nullptr) {
    return false;
  }
  const bool first = state.terminal_tabs.empty();
  state.terminal_tabs.push_back(MakeTerminalTab(std::move(pane)));
  if (first) {
    state.active_terminal_tab_index = 0;
  }
  state.host_terminals_unrecorded = true;
  if (&state == &state_) {
    operations_.note_layout_inputs_changed();
    operations_.request_frame();
  }
  return true;
}

bool TerminalPanelService::PushTerminalTab(std::unique_ptr<TerminalPaneState> pane, bool show, bool focus,
                                           bool was_visible) {
  if (pane == nullptr) {
    return false;
  }
  state_.terminal_tabs.push_back(MakeTerminalTab(std::move(pane)));
  state_.active_terminal_tab_index = state_.terminal_tabs.size() - 1;
  if (show) {
    ShowTerminalContent(focus);
  }
  operations_.note_layout_inputs_changed();
  NotePanelVisibilityChanged(was_visible);
  return true;
}

std::unique_ptr<TerminalPaneState> TerminalPanelService::StartPane(
    std::string command, std::shared_ptr<const platform::ProcessLauncher> launcher, std::string label_prefix,
    std::filesystem::path cwd, terminal::HostAttach attach) {
  StartedTerminalPane started = operations_.make_started_pane(std::move(command), std::move(launcher),
                                                              std::move(label_prefix), std::move(cwd),
                                                              std::move(attach));
  if (started.pane != nullptr || !started.failure.empty()) {
    ReportStart(started.pane != nullptr, started.failure);
  }
  return std::move(started.pane);
}

void TerminalPanelService::ReportStart(bool started, const std::string& failure) {
  if (started) {
    util::InvokeIfSet(operations_.dismiss_notification, kOpenFailedNotificationKey);
    return;
  }
  util::InvokeIfSet(operations_.notify, NotificationService::Request{
                                            .tone = NotificationService::Tone::Warning,
                                            .key = std::string(kOpenFailedNotificationKey),
                                            .message = failure.empty() ? std::string("Could not open a terminal")
                                                                       : "Could not open a terminal: " + failure,
                                        });
}

void TerminalPanelService::OpenTerminalsForProjectInit() {
  TerminalLayoutRecord layout = std::move(state_.terminal_layout_to_revive);
  state_.terminal_layout_to_revive = {};
  const bool focus_panel = state_.panel.maximized;
  if (!layout.empty() && (!operations_.revive_terminals || operations_.revive_terminals())) {
    for (TerminalTabRecord& record : layout.tabs) {
      std::unique_ptr<TerminalTabState> tab;
      for (TerminalPaneRecord& pane_record : record.panes) {
        std::error_code error;
        if (!pane_record.cwd.empty() && !std::filesystem::is_directory(pane_record.cwd, error)) {
          pane_record.cwd.clear();
        }
        std::unique_ptr<TerminalPaneState> pane =
            StartPane(std::move(pane_record.command), {}, {},
                                          std::move(pane_record.cwd),
                                          terminal::RecordedTerminal{std::move(pane_record.host)});
        if (pane == nullptr) {
          continue;
        }
        pane->seen_host_screen = pane_record.seen_host_screen;
        if (tab == nullptr) {
          tab = MakeTerminalTab(std::move(pane));
        } else {
          (void)tab->InsertPane(tab->pane_count(), std::move(pane));
        }
      }
      if (tab == nullptr) {
        continue;
      }
      if (record.weights.size() == tab->pane_count() &&
          std::all_of(record.weights.begin(), record.weights.end(),
                      [](float w) { return std::isfinite(w) && w > 0.0f; })) {
        tab->weights.clear();
        for (const float weight : record.weights) {
          tab->weights.push_back(std::max(weight, kTerminalPaneMinShare));
        }
        NormalizeTerminalPaneWeights(tab->weights);
      }
      tab->active_pane = std::min(record.active_pane, tab->pane_count() - 1);
      state_.terminal_tabs.push_back(std::move(tab));
    }
    if (!state_.terminal_tabs.empty()) {
      bool recorded_waits = false;
      ForEachProjectHostPane(state_, [&](const TerminalPaneState& pane) {
        recorded_waits = recorded_waits || RecordedPaneWaits(pane);
      });
      if (recorded_waits) {
        util::InvokeIfSet(operations_.list_host_terminals, state_.root);
      }
      state_.active_terminal_tab_index = std::min(layout.active_tab, state_.terminal_tabs.size() - 1);
      ShowTerminalContent(focus_panel);
      operations_.note_layout_inputs_changed();
      return;
    }
  }
  if (!terminal::UsePlaceholderTerminalsForTesting() ||
      terminal::HostTerminalsFor(state_.launcher()) != nullptr) {
    OpenTerminal({}, focus_panel, false);
    ShowTerminalContent(focus_panel);
    return;
  }
  state_.terminal_tabs.push_back(MakeTerminalTab(std::make_unique<TerminalPaneState>()));
  state_.active_terminal_tab_index = state_.terminal_tabs.size() - 1;
  ShowTerminalContent(focus_panel);
}

TerminalLayoutRecord TerminalPanelService::CaptureLayout(const ProjectWorkspaceState& state) {
  TerminalLayoutRecord layout;
  for (std::size_t t = 0; t < state.terminal_tabs.size(); ++t) {
    const TerminalTabState& tab = *state.terminal_tabs[t];
    TerminalTabRecord record;
    bool all_panes_kept = true;
    for (std::size_t p = 0; p < tab.pane_count(); ++p) {
      const TerminalPaneState& pane = *tab.panes[p];
      if (pane.launcher != nullptr) {
        all_panes_kept = false;
        continue;
      }
      if (p == tab.active_pane) {
        record.active_pane = record.panes.size();
      }
      const std::uint64_t shown_screen = pane.session.host_screen_fingerprint();
      record.panes.push_back(TerminalPaneRecord{
          .cwd = PaneWorkingDirectory(state, pane),
          .command = pane.launch_command,
          .host = pane.session.host_identity(),
          .seen_host_screen = tab.has_unseen_output ? 0 : shown_screen != 0 ? shown_screen : pane.seen_host_screen});
    }
    if (record.panes.empty()) {
      continue;
    }
    if (all_panes_kept) {
      record.weights.assign(tab.weights.begin(), tab.weights.end());
    }
    if (t == state.active_terminal_tab_index) {
      layout.active_tab = layout.tabs.size();
    }
    layout.tabs.push_back(std::move(record));
  }
  return layout;
}

namespace {

std::string FirstLine(std::string_view text) {
  return std::string(text.substr(0, text.find('\n')));
}


void EraseTerminalTab(ProjectWorkspaceState& state, std::size_t index) {
  state.terminal_tabs.erase(state.terminal_tabs.begin() + static_cast<std::ptrdiff_t>(index));
  if (state.terminal_tabs.empty()) {
    state.active_terminal_tab_index = 0;
    return;
  }
  const std::size_t active = state.active_terminal_tab_index;
  state.active_terminal_tab_index = std::min(active > index ? active - 1 : active, state.terminal_tabs.size() - 1);
}

}

bool TerminalPanelService::HasUnseenTerminalActivity(const ProjectWorkspaceState& state) {
  return std::any_of(state.terminal_tabs.begin(), state.terminal_tabs.end(), [](const auto& tab) {
    return tab != nullptr && (tab->has_unseen_output || tab->has_unseen_bell);
  });
}

std::optional<std::chrono::milliseconds> TerminalPanelService::HostDetachDelay(
    const ProjectWorkspaceState& current, const ProjectCatalogState& catalog) {
  std::optional<std::chrono::milliseconds> soonest;
  ForEachOpenProjectPane(current, catalog, [&](const TerminalTabState&, const TerminalPaneState& pane) {
    if (const auto delay = pane.session.host_status().detach_in; delay.has_value() && (!soonest || *delay < *soonest)) {
      soonest = delay;
    }
  });
  return soonest;
}

bool TerminalPanelService::PublishHostOutageNews(ProjectWorkspaceState& current, ProjectCatalogState& catalog,
                                                 StatusBarModelService& status_bar, std::uint64_t now_ms) {
  bool frame = false;
  ForEachOpenProjectPane(current, catalog, [&](const TerminalTabState& tab, TerminalPaneState& pane) {
    const terminal::HostOutageNews news = pane.session.ConsumeHostOutageNews();
    frame = frame || news.detached || news.typing_off;
    if (news.typing_off) {
      const std::string title = tab.Title();
      status_bar.PostMessage("Typing is off in " + (title.empty() ? std::string("Terminal") : title) + " until " +
                                 (news.host.empty() ? std::string("the host") : news.host) + " is back",
                             StatusTone::Default, now_ms);
    }
  });
  return frame;
}

std::optional<TerminalAlertTarget> TerminalPanelService::NextAlert(
    std::span<const ProjectWorkspaceState* const> projects, std::size_t active) {
  if (active >= projects.size() || projects[active] == nullptr) {
    return std::nullopt;
  }
  const auto rang = [&](std::size_t project, std::size_t first, std::size_t last) -> std::optional<TerminalAlertTarget> {
    const auto& tabs = projects[project]->terminal_tabs;
    for (std::size_t tab = first; tab < std::min(last, tabs.size()); ++tab) {
      if (tabs[tab] != nullptr && TerminalTabWantsAttention(*tabs[tab])) {
        return TerminalAlertTarget{.project = project, .tab = tab};
      }
    }
    return std::nullopt;
  };
  const std::size_t all = static_cast<std::size_t>(-1);
  const std::size_t after = projects[active]->active_terminal_tab_index + 1;
  if (const auto found = rang(active, after, all)) {
    return found;
  }
  for (std::size_t step = 1; step < projects.size(); ++step) {
    const std::size_t project = (active + step) % projects.size();
    if (projects[project] != nullptr) {
      if (const auto found = rang(project, 0, all)) {
        return found;
      }
    }
  }
  return rang(active, 0, after);
}

bool TerminalPanelService::HasHostOpenInFlight(const ProjectWorkspaceState& state) {
  for (const std::unique_ptr<TerminalTabState>& tab : state.terminal_tabs) {
    for (const std::unique_ptr<TerminalPaneState>& pane : tab->panes) {
      if (pane != nullptr && pane->launcher == nullptr && pane->session.is_host_terminal() &&
          pane->session.running() && pane->session.host_identity().empty()) {
        return true;
      }
    }
  }
  return false;
}

void TerminalPanelService::ReleaseHostTerminals(ProjectWorkspaceState& state) const {
  const bool keep = !operations_.revive_terminals || operations_.revive_terminals();
  ForEachProjectHostPane(state, [keep](TerminalPaneState& pane) {
    if (!pane.session.is_host_terminal()) {
      return;
    }
    if (!keep || pane.session.host_status().shell_exited) {
      pane.session.Stop();
    } else {
      pane.session.LeaveHost(terminal::HostLeave::Detach);
    }
  });
}

std::size_t TerminalPanelService::StartPendingHostPanes(ProjectWorkspaceState& state) {
  bool recorded_waits = false;
  ForEachProjectHostPane(state, [&](const TerminalPaneState& pane) {
    recorded_waits = recorded_waits || RecordedPaneWaits(pane);
  });
  if (recorded_waits) {
    return 0;
  }
  std::size_t started = 0;
  const platform::ProcessLauncher& launcher = state.launcher();
  ForEachProjectHostPane(state, [&](TerminalPaneState& pane) {
    if (pane.session.host_pending() && pane.session.StartPendingOnHost(launcher)) {
      ++started;
    }
  });
  if (started != 0) {
    state.host_terminals_unrecorded = true;
  }
  return started;
}

HostTerminalClaims TerminalPanelService::ReviveRecordedHostPanes(ProjectWorkspaceState& state,
                                                                 std::string_view epoch,
                                                                 const std::optional<HostRootListing>& listing) {
  struct RecordedPane {
    std::size_t tab = 0;
    std::size_t pane = 0;
  };
  std::vector<RecordedPane> where;
  std::vector<terminal::HostIdentity> recorded;
  std::vector<std::uint64_t> held;
  std::vector<TerminalPaneState*> unrecorded;
  for (std::size_t tab = 0; tab < state.terminal_tabs.size(); ++tab) {
    const auto& panes = state.terminal_tabs[tab]->panes;
    for (std::size_t pane = 0; pane < panes.size(); ++pane) {
      if (panes[pane]->launcher != nullptr) {
        continue;
      }
      const terminal::TerminalSession& session = panes[pane]->session;
      terminal::HostIdentity identity = session.host_identity();
      if (!session.host_pending()) {
        if (!epoch.empty() && identity.epoch == epoch) {
          held.push_back(identity.handle);
        }
      } else if (identity.empty()) {
        unrecorded.push_back(panes[pane].get());
      } else {
        where.push_back(RecordedPane{.tab = tab, .pane = pane});
        recorded.push_back(std::move(identity));
      }
    }
  }
  HostPaneRevivalPlan plan = PlanHostPaneRevival(recorded, epoch, listing, held);
  const platform::ProcessLauncher& launcher = state.launcher();
  for (std::size_t i = 0; i < where.size(); ++i) {
    if (!PaneIsRemoved(plan.fates[i])) {
      (void)state.terminal_tabs[where[i].tab]->panes[where[i].pane]->session.StartPendingOnHost(launcher);
    }
  }
  for (TerminalPaneState* pane : unrecorded) {
    (void)pane->session.StartPendingOnHost(launcher);
  }
  const bool current = &state == &state_;
  bool selection_cleared = false;
  for (std::size_t i = where.size(); i-- > 0;) {
    if (!PaneIsRemoved(plan.fates[i])) {
      continue;
    }
    if (current && !selection_cleared && where[i].tab == state.active_terminal_tab_index) {
      operations_.clear_terminal_selection();
      selection_cleared = true;
    }
    TerminalTabState& tab = *state.terminal_tabs[where[i].tab];
    if (tab.pane_count() > 1) {
      (void)tab.RemovePane(where[i].pane);
    } else {
      EraseTerminalTab(state, where[i].tab);
    }
  }
  if (!where.empty() || !unrecorded.empty()) {
    state.host_terminals_unrecorded = true;
    if (current) {
      operations_.note_layout_inputs_changed();
      operations_.request_frame();
    }
  }
  ForEachProjectHostPane(state, [&](const TerminalPaneState& pane) {
    if (const terminal::HostIdentity identity = pane.session.host_identity(); !epoch.empty() && identity.epoch == epoch) {
      plan.claims.handles.push_back(identity.handle);
    }
  });
  return std::move(plan.claims);
}

void TerminalPanelService::SetPendingHostStatus(ProjectWorkspaceState& state, std::string_view line) {
  ForEachProjectHostPane(state, [line](TerminalPaneState& pane) { pane.session.SetPendingStatus(line); });
}

std::filesystem::path TerminalPanelService::PaneWorkingDirectory(const ProjectWorkspaceState& state,
                                                                const TerminalPaneState& pane) {
  const platform::ProcessLauncher& launcher =
      pane.launcher != nullptr ? *pane.launcher : state.launcher();
  std::filesystem::path cwd = pane.session.reported_working_directory();
  if (cwd.empty() && launcher.is_local()) {
    cwd = platform::ProcessWorkingDirectory(pane.session.child_process_id());
  }
  if (!cwd.empty() && !launcher.is_local()) {
    cwd = launcher.LocalPathFromHost(std::move(cwd));
  }
  return cwd.empty() ? pane.launch_working_directory : cwd;
}

void TerminalPanelService::CloseTerminalTab(std::size_t index) {
  if (index >= state_.terminal_tabs.size()) {
    return;
  }
  EraseTerminalTab(state_, index);
  if (state_.terminal_tabs.empty()) {
    HideEmptyTerminalPanel(state_);
    return;
  }
  operations_.note_layout_inputs_changed();
  operations_.request_frame();
}

void TerminalPanelService::HideEmptyTerminalPanel(ProjectWorkspaceState& state) {
  if (!state.terminal_tabs.empty()) {
    return;
  }
  const bool was_visible = state.panel.content != PanelContentKind::None;
  state.active_terminal_tab_index = 0;
  if (state.panel.content == PanelContentKind::Terminal) {
    state.panel.content = PanelContentKind::None;
    state.panel.restore_content = PanelContentKind::Terminal;
  }
  if (state.surface.focus == FocusTarget::Panel) {
    state.surface.focus = FocusTarget::Editor;
  }
  if (&state == &state_) {
    operations_.clear_terminal_selection();
    if (PanelVisible() != was_visible) {
      operations_.note_layout_inputs_changed();
    }
    operations_.request_frame();
  }
}

bool TerminalPanelService::MoveActiveTerminalTabTo(std::size_t index) {
  if (!ReorderActive(state_.terminal_tabs, state_.active_terminal_tab_index, index)) {
    return false;
  }
  state_.surface.focus = FocusTarget::Panel;
  return true;
}

bool TerminalPanelService::ActivateTerminalTab(std::size_t index) {
  if (index >= state_.terminal_tabs.size()) {
    return false;
  }
  const bool was_visible = PanelVisible();
  state_.active_terminal_tab_index = index;
  ShowTerminalContent(true);
  operations_.note_layout_inputs_changed();
  NotePanelVisibilityChanged(was_visible);
  return true;
}

bool TerminalPanelService::RenameActiveTerminalTab(std::string name) {
  TerminalTabState* tab = state_.active_terminal_tab();
  if (tab == nullptr) {
    return false;
  }
  tab->name = util::TrimAsciiWhitespace(name);
  operations_.request_frame();
  return true;
}

bool TerminalPanelService::FocusPane(std::size_t tab, std::size_t pane) {
  if (tab >= state_.terminal_tabs.size() || state_.terminal_tabs[tab] == nullptr ||
      pane >= state_.terminal_tabs[tab]->pane_count()) {
    return false;
  }
  if (state_.terminal_tabs[tab]->active_pane != pane) {
    operations_.clear_terminal_selection();
    state_.terminal_tabs[tab]->active_pane = pane;
  }
  return ActivateTerminalTab(tab);
}

bool TerminalPanelService::CycleTerminalTab(int delta) {
  const std::size_t count = state_.terminal_tabs.size();
  if (count < 2) {
    return false;
  }
  const std::size_t current = std::min(state_.active_terminal_tab_index, count - 1);
  const auto wrapped = static_cast<std::size_t>(
      ((static_cast<long long>(current) + delta) % static_cast<long long>(count) +
       static_cast<long long>(count)) %
      static_cast<long long>(count));
  return ActivateTerminalTab(wrapped);
}

bool TerminalPanelService::SplitActivePane() {
  TerminalTabState* tab = state_.active_terminal_tab();
  const TerminalPaneState* active = tab != nullptr ? tab->active() : nullptr;
  if (tab == nullptr || tab->full() || (state_.root.empty() && (active == nullptr || !active->launcher))) {
    return false;
  }
  std::unique_ptr<TerminalPaneState> pane = StartPane(
      {}, active != nullptr ? active->launcher : nullptr,
      active != nullptr ? active->label_prefix : std::string(),
      active != nullptr && active->launcher == nullptr ? PaneWorkingDirectory(*active)
                                                       : std::filesystem::path(),
      {});
  if (pane == nullptr) {
    return false;
  }
  const bool was_visible = PanelVisible();
  if (!tab->InsertPane(tab->active_pane + 1, std::move(pane))) {
    return false;
  }
  operations_.clear_terminal_selection();
  ShowTerminalContent(true);
  operations_.note_layout_inputs_changed();
  NotePanelVisibilityChanged(was_visible);
  return true;
}

bool TerminalPanelService::CloseActivePane() {
  TerminalTabState* tab = state_.active_terminal_tab();
  if (tab == nullptr || tab->active() == nullptr) {
    return false;
  }
  if (tab->pane_count() <= 1) {
    CloseTerminalTab(state_.active_terminal_tab_index);
    return true;
  }
  operations_.clear_terminal_selection();
  tab->RemovePane(tab->active_pane);
  operations_.note_layout_inputs_changed();
  operations_.request_frame();
  return true;
}

bool TerminalPanelService::FocusPaneInDirection(int delta) {
  TerminalTabState* tab = state_.active_terminal_tab();
  if (tab == nullptr || tab->pane_count() < 2) {
    return false;
  }
  const long long target = static_cast<long long>(tab->active_pane) + delta;
  if (target < 0 || target >= static_cast<long long>(tab->pane_count())) {
    return false;
  }
  operations_.clear_terminal_selection();
  tab->active_pane = static_cast<std::size_t>(target);
  const bool was_visible = PanelVisible();
  ShowTerminalContent(true);
  operations_.note_layout_inputs_changed();
  NotePanelVisibilityChanged(was_visible);
  return true;
}

TerminalPaneState* TerminalPanelService::PaneAt(const WorkspaceLayout& layout, float x, float y) {
  TerminalTabState* tab = state_.active_terminal_tab();
  if (tab == nullptr || !PanelShowsTerminal()) {
    return nullptr;
  }
  const TerminalPaneRectsLayout rects = PaneRects(layout);
  const std::size_t index = TerminalPaneIndexAt(rects, x, y);
  return index < tab->pane_count() ? tab->panes[index].get() : nullptr;
}

bool TerminalPanelService::ActivatePaneAt(const WorkspaceLayout& layout, float x, float y) {
  TerminalTabState* tab = state_.active_terminal_tab();
  if (tab == nullptr || !PanelShowsTerminal()) {
    return false;
  }
  const std::size_t index = TerminalPaneIndexAt(PaneRects(layout), x, y);
  if (index >= tab->pane_count() || index == tab->active_pane) {
    return false;
  }
  operations_.clear_terminal_selection();
  tab->active_pane = index;
  operations_.request_frame();
  return true;
}

bool TerminalPanelService::CanRelaunch(const TerminalPaneState& pane) {
  return !pane.session.running() && !pane.session.host_pending() &&
         !pane.session.host_status().shell_returns_with_link && !pane.launch_working_directory.empty();
}

bool TerminalPanelService::RelaunchActivePane() {
  TerminalPaneState* pane = state_.active_terminal_pane();
  if (pane == nullptr || !CanRelaunch(*pane) || !operations_.relaunch_pane) {
    return false;
  }
  const bool started = operations_.relaunch_pane(*pane);
  ReportStart(started, pane->session.start_failure());
  if (!started) {
    return false;
  }
  operations_.clear_terminal_selection();
  pane->follow_tail = true;
  pane->scroll_row = 0;
  pane->row_space.Restart();
  pane->has_last_command = false;
  pane->pending_input.clear();
  pane->pending_input_truncated = false;
  if (TerminalTabState* tab = state_.active_terminal_tab(); tab != nullptr) {
    ++tab->layout_revision;
  }
  operations_.request_frame();
  return true;
}

TerminalPaneRectsLayout TerminalPanelService::PaneRects(const WorkspaceLayout& layout) const {
  const TerminalTabState* tab = state_.active_terminal_tab();
  if (tab == nullptr || state_.panel.content != PanelContentKind::Terminal) {
    return {};
  }
  return tab->PaneRects(BottomPanelContentRect(layout));
}

std::optional<TerminalPaneDividerRect> TerminalPanelService::DividerAt(const WorkspaceLayout& layout,
                                                                       float x,
                                                                       float y) const {
  for (const TerminalPaneDividerRect& divider : PaneRects(layout).dividers) {
    const SDL_FRect& r = divider.rect;
    if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) {
      return divider;
    }
  }
  return std::nullopt;
}

bool TerminalPanelService::ResizeActiveTabDivider(std::size_t boundary, float first_share) {
  TerminalTabState* tab = state_.active_terminal_tab();
  if (tab == nullptr || !tab->ResizeDivider(boundary, first_share)) {
    return false;
  }
  operations_.request_frame();
  return true;
}

bool TerminalPanelService::ResetActiveTabDivider(std::size_t boundary) {
  return ResizeActiveTabDivider(boundary, 0.5f);
}

void TerminalPanelService::TogglePanel() {
  const bool was_visible = PanelVisible();
  if (was_visible) {
    HidePanel();
  } else {
    PanelContentKind content = state_.panel.restore_content;
    if (content == PanelContentKind::None) {
      content = PanelContentKind::Terminal;
    }
    if (content == PanelContentKind::Terminal) {
      if (state_.terminal_tabs.empty()) {
        OpenTerminal({}, true, false);
        return;
      }
      ShowTerminalContent(true);
    } else {
      state_.panel.content = content;
      state_.surface.focus = FocusTarget::Panel;
    }
  }
  operations_.note_layout_inputs_changed();
  NotePanelVisibilityChanged(was_visible);
}

void TerminalPanelService::ToggleTerminal() {
  const bool was_visible = PanelVisible();
  if (PanelShowsTerminal() && state_.surface.focus == FocusTarget::Panel) {
    HidePanel();
    operations_.note_layout_inputs_changed();
    NotePanelVisibilityChanged(was_visible);
    return;
  }
  if (state_.terminal_tabs.empty()) {
    OpenTerminal({}, true, false);
    return;
  }
  ShowTerminalContent(true);
  operations_.note_layout_inputs_changed();
  NotePanelVisibilityChanged(was_visible);
}

bool TerminalPanelService::RevealTerminal() {
  if (state_.terminal_tabs.empty()) {
    return false;
  }
  const bool was_visible = PanelVisible();
  ShowTerminalContent(true);
  operations_.note_layout_inputs_changed();
  NotePanelVisibilityChanged(was_visible);
  return true;
}

void TerminalPanelService::SetPanelMaximized(bool maximized) {
  const bool was_visible = PanelVisible();
  if (maximized && !PanelVisible()) {
    if (state_.terminal_tabs.empty()) {
      state_.panel.maximized = true;
      OpenTerminal({}, true, false);
      return;
    }
    ShowTerminalContent(true);
  }
  if (maximized) {
    state_.surface.focus = FocusTarget::Panel;
  }
  if (maximized != state_.panel.maximized) {
    state_.panel.maximized_seen_focus.reset();
  }
  state_.panel.maximized = maximized;
  operations_.note_layout_inputs_changed();
  if (PanelVisible() != was_visible || PanelVisible()) {
    operations_.request_frame();
  }
}

void TerminalPanelService::TogglePanelMaximized() {
  SetPanelMaximized(!state_.panel.maximized);
}

void TerminalPanelService::SyncPanelMaximizedWithFocus() {
  if (!state_.panel.maximized || !PanelVisible()) {
    state_.panel.maximized_seen_focus.reset();
    return;
  }
  const FocusTarget focus = state_.surface.focus;
  const bool hidden_surface = focus == FocusTarget::Editor;
  const bool editor_overlay = focus == FocusTarget::Overlay && state_.overlay.visible &&
                              !OverlayIsQuickOpen(state_.overlay.mode);
  if (!state_.panel.maximized_seen_focus.has_value()) {
    if (hidden_surface) {
      state_.surface.focus = FocusTarget::Panel;
      operations_.request_frame();
    }
    state_.panel.maximized_seen_focus = state_.surface.focus;
    state_.panel.maximized_seen_editor_overlay = editor_overlay;
    return;
  }
  const bool moved = focus != *state_.panel.maximized_seen_focus ||
                     editor_overlay != state_.panel.maximized_seen_editor_overlay;
  state_.panel.maximized_seen_focus = focus;
  state_.panel.maximized_seen_editor_overlay = editor_overlay;
  if (!moved || (!hidden_surface && !editor_overlay)) {
    return;
  }
  state_.panel.maximized = false;
  state_.panel.maximized_seen_focus.reset();
  operations_.note_layout_inputs_changed();
  operations_.request_frame();
}

void TerminalPanelService::NoteActiveTabShown() {
  if (state_.panel.content != PanelContentKind::Terminal) {
    return;
  }
  if (TerminalTabState* tab = state_.active_terminal_tab();
      tab != nullptr && (tab->has_unseen_output || tab->has_unseen_bell)) {
    tab->has_unseen_output = false;
    tab->has_unseen_bell = false;
    operations_.request_frame();
  }
}

std::optional<terminal::TerminalSelectionBounds> TerminalPanelService::ActiveSelectionBounds(const ProjectWorkspaceState& state) {
  const auto* terminal_tab = state.active_terminal_pane();
  if (terminal_tab == nullptr || !terminal_tab->selection_anchor.has_value() ||
      !terminal_tab->selection_head.has_value()) {
    return std::nullopt;
  }

  return terminal::NormalizeTerminalSelection(terminal_tab->selection_anchor, terminal_tab->selection_head);
}

bool TerminalPanelService::HasSelection(const ProjectWorkspaceState& state) {
  const auto selection = ActiveSelectionBounds(state);
  return selection.has_value() &&
         (selection->start.row != selection->end.row ||
          selection->start.column != selection->end.column);
}

std::string TerminalPanelService::SelectedText(const ProjectWorkspaceState& state) {
  const auto selection = ActiveSelectionBounds(state);
  const auto* terminal_tab = state.active_terminal_pane();
  if (!selection.has_value() || terminal_tab == nullptr) {
    return {};
  }
  constexpr std::size_t kChunkRows = 256;
  const terminal::TerminalSession& session = terminal_tab->session;
  std::vector<terminal::TerminalLine> chunk;
  for (int attempt = 0;; ++attempt) {
    const std::uint64_t trims = session.ScrollbackTrimTotal();
    const std::uint64_t shifts = session.RowShiftSequence();
    terminal::TerminalSelectionTextBuilder builder(*selection);
    bool next_row_continues = false;
    for (std::size_t row = selection->start.row; row <= selection->end.row;) {
      const std::size_t count = std::min(kChunkRows, selection->end.row - row + 1);
      session.SnapshotLineRangeInto(row, count + 1, chunk);
      const std::size_t fed = std::min(count, chunk.size());
      bool more = fed == count;
      for (std::size_t i = 0; i < fed && more; ++i) {
        more = builder.AddRow(row + i, chunk[i]);
      }
      next_row_continues = more && chunk.size() > count && chunk[count].wrapped_from_previous;
      if (!more) {
        break;
      }
      row += count;
    }
    if (attempt == 2 || (trims == session.ScrollbackTrimTotal() && shifts == session.RowShiftSequence())) {
      return builder.Finish(next_row_continues);
    }
  }
}

bool TerminalPanelService::SelectAll() {
  TerminalPaneState* pane = state_.active_terminal_pane();
  if (pane == nullptr) {
    return false;
  }
  const std::size_t line_count = pane->session.LineCount();
  const std::size_t tail = std::min(line_count, std::max<std::size_t>(1, pane->session.rows()));
  const std::vector<terminal::TerminalLine> last_rows = pane->session.SnapshotLineRange(line_count - tail, tail);
  for (std::size_t index = last_rows.size(); index > 0; --index) {
    if (const auto bounds = terminal::TerminalLineBoundsAt(last_rows[index - 1], line_count - tail + index - 1);
        bounds.has_value()) {
      pane->mouse_selecting = false;
      pane->selection_unit = terminal::TerminalSelectionUnit::Cell;
      pane->selection_origin = terminal::TerminalSelectionBounds{.start = {0, 0}, .end = {0, 0}};
      pane->selection_anchor = terminal::TerminalSelectionPoint{0, 0};
      pane->selection_head = bounds->end;
      SyncPrimarySelectionWithTerminalSelection();
      return true;
    }
  }
  return false;
}

bool TerminalPanelService::HasLastCommand(const ProjectWorkspaceState& state) {
  const auto* terminal_tab = state.active_terminal_pane();
  return terminal_tab != nullptr && terminal_tab->has_last_command &&
         !terminal_tab->last_command_invocation.empty();
}

std::optional<std::string> TerminalPanelService::LastCommandText(const ProjectWorkspaceState& state) {
  if (!HasLastCommand(state)) {
    return std::nullopt;
  }
  const auto* terminal_tab = state.active_terminal_pane();

  if (terminal_tab->session.using_alternate_screen()) {
    return terminal_tab->last_command_invocation;
  }

  const std::size_t line_count = terminal_tab->session.LineCount();
  if (terminal_tab->last_command_start_row >= line_count) {
    return terminal_tab->last_command_invocation;
  }
  const std::size_t available = line_count - terminal_tab->last_command_start_row;
  const std::size_t capped_lines = std::min(available, kDefaultLastTerminalCommandMaxLines);
  const bool source_truncated = available > capped_lines;
  const auto lines =
      terminal_tab->session.SnapshotLineRange(terminal_tab->last_command_start_row, capped_lines);
  if (lines.empty()) {
    return terminal_tab->last_command_invocation;
  }

  std::vector<std::string> rows;
  rows.reserve(lines.size());
  for (const auto& line : lines) {
    rows.push_back(terminal::TerminalLineText(line));
  }

  std::string transcript = BuildLastTerminalCommandTranscript(
      rows, terminal::TrimTrailingTerminalBlanks(terminal_tab->last_command_prompt_prefix),
      FirstLine(terminal_tab->last_command_invocation), source_truncated);

  return transcript.empty() ? std::optional<std::string>(terminal_tab->last_command_invocation)
                            : std::optional<std::string>(std::move(transcript));
}

}

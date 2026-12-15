#include "workspace/services/AgentStatusService.h"

#include <algorithm>
#include <atomic>
#include <tuple>
#include <utility>

#include "editor/WelcomeView.h"
#include "util/Fnv1a.h"
#include "util/Parse.h"
#include "workspace/WorkspaceContext.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/services/TabStripService.h"
#include "workspace/state/WorkspaceAgentState.h"

namespace microide::workspace {

std::uint64_t NextTerminalPaneSerial() {
  static std::atomic<std::uint64_t> next{1};
  return next.fetch_add(1, std::memory_order_relaxed);
}

namespace {

using terminal::ProgramBlockKind;
using terminal::ProgramState;
using terminal::ProgramStatusRecord;
using SidebarItem = plugin::PluginHost::SidebarItem;

constexpr std::string_view kGroupPrefix = "project:";
constexpr std::string_view kPanePrefix = "pane:";

int UrgencyRank(const ProgramStatusRecord& record, std::uint64_t seen_serial) {
  const bool seen = ProgramRecordSeen(record, seen_serial);
  switch (record.state) {
    case ProgramState::Blocked:
      return 0;
    case ProgramState::Error:
      return seen ? 5 : 1;
    case ProgramState::Done:
      return seen ? 6 : 2;
    case ProgramState::Working:
      return 3;
    case ProgramState::Idle:
      return 4;
  }
  return 6;
}

SidebarItem::Status StatusOf(ProgramState state) {
  switch (state) {
    case ProgramState::Idle:
      return SidebarItem::Status::Idle;
    case ProgramState::Working:
      return SidebarItem::Status::Working;
    case ProgramState::Blocked:
      return SidebarItem::Status::Blocked;
    case ProgramState::Done:
      return SidebarItem::Status::Done;
    case ProgramState::Error:
      return SidebarItem::Status::Error;
  }
  return SidebarItem::Status::None;
}

bool IsResult(ProgramState state) { return state == ProgramState::Done || state == ProgramState::Error; }

std::string Detail(const ProgramStatusRecord& record) {
  std::string scratch;
  std::string detail(AgentStatusService::StatePhrase(record, scratch));
  if (!record.msg.empty()) {
    detail.append(" \xe2\x80\x94 ").append(record.msg);
  }
  return detail;
}

std::size_t HeadlineIndex(const std::vector<ProgramStatusRecord>& records, std::uint64_t seen_serial) {
  std::size_t best = 0;
  for (std::size_t i = 1; i < records.size(); ++i) {
    if (UrgencyRank(records[i], seen_serial) < UrgencyRank(records[best], seen_serial)) {
      best = i;
    }
  }
  return best;
}

std::string BaseAgentName(const ProjectWorkspaceState& state, std::size_t tab, const TerminalPaneState& pane) {
  const std::vector<ProgramStatusRecord>& records = pane.program_status;
  if (!records.empty() && records.front().id.empty() && !records.front().title.empty()) {
    return records.front().title;
  }
  const TerminalTabState* terminal = tab < state.terminal_tabs.size() ? state.terminal_tabs[tab].get() : nullptr;
  const TerminalPaneState* shown = terminal != nullptr ? terminal->active() : nullptr;
  if (shown == nullptr) {
    return {};
  }
  if (!terminal->name.empty() || shown->session.HasProgramTitle()) {
    return TerminalTitleLabel(state, *terminal, *shown);
  }
  for (std::size_t i = 0; i < records.size(); ++i) {
    if (const std::string_view app = terminal::EffectiveProgramApp(records, i); !app.empty()) {
      return std::string(app);
    }
  }
  return TerminalTitleLabel(state, *terminal, *shown);
}

bool NamedByItsTab(const ProjectWorkspaceState& state, std::size_t tab, const TerminalPaneState& pane) {
  const TerminalTabState* terminal = tab < state.terminal_tabs.size() ? state.terminal_tabs[tab].get() : nullptr;
  const TerminalPaneState* shown = terminal != nullptr ? terminal->active() : nullptr;
  return shown != nullptr && BaseAgentName(state, tab, pane) == TerminalTitleLabel(state, *terminal, *shown);
}

std::string ChildLabel(const ProgramStatusRecord& record) {
  if (!record.title.empty()) {
    return record.title;
  }
  const std::size_t slash = record.id.rfind('/');
  return slash == std::string::npos ? record.id : record.id.substr(slash + 1);
}

struct PaneRef {
  const TerminalPaneState* pane = nullptr;
  AgentPaneLocation location;
  int rank = 0;
};

struct GroupRef {
  std::size_t project = 0;
  const ProjectWorkspaceState* state = nullptr;
  std::vector<PaneRef> panes;
  std::size_t needing_you = 0;
};

template <typename Visit>
void ForEachAgentPane(const ProjectWorkspaceState& state, Visit&& visit) {
  for (std::size_t t = 0; t < state.terminal_tabs.size(); ++t) {
    const TerminalTabState* tab = state.terminal_tabs[t].get();
    if (tab == nullptr) {
      continue;
    }
    for (std::size_t p = 0; p < tab->panes.size(); ++p) {
      const TerminalPaneState* pane = tab->panes[p].get();
      if (pane != nullptr && !pane->program_status.empty()) {
        visit(*pane, t, p);
      }
    }
  }
}

std::vector<GroupRef> OrderedGroups(const AgentProjects& projects) {
  std::vector<GroupRef> groups;
  for (std::size_t i = 0; i < projects.size(); ++i) {
    const ProjectWorkspaceState* state = projects.At(i);
    if (state == nullptr) {
      continue;
    }
    GroupRef group{.project = i, .state = state};
    ForEachAgentPane(*state, [&](const TerminalPaneState& pane, std::size_t tab, std::size_t index) {
      const std::size_t headline = HeadlineIndex(pane.program_status, pane.program_status_seen_serial);
      group.panes.push_back(PaneRef{
          .pane = &pane,
          .location = {.project = i, .tab = tab, .pane = index},
          .rank = UrgencyRank(pane.program_status[headline], pane.program_status_seen_serial)});
      group.needing_you += TerminalPaneNeedsYouCount(pane);
    });
    if (group.panes.empty()) {
      continue;
    }
    std::stable_sort(group.panes.begin(), group.panes.end(),
                     [](const PaneRef& a, const PaneRef& b) { return a.rank < b.rank; });
    groups.push_back(std::move(group));
  }
  std::stable_sort(groups.begin(), groups.end(),
                   [](const GroupRef& a, const GroupRef& b) { return a.panes.front().rank < b.panes.front().rank; });
  return groups;
}

}

std::string_view AgentStatusService::StatePhrase(const ProgramStatusRecord& record, std::string& scratch) {
  switch (record.state) {
    case ProgramState::Blocked:
      switch (record.kind) {
        case ProgramBlockKind::Permission:
          return "needs permission";
        case ProgramBlockKind::Question:
          return "has a question";
        case ProgramBlockKind::Auth:
          return "needs authentication";
        case ProgramBlockKind::None:
          return "needs you";
      }
      return "needs you";
    case ProgramState::Working:
      if (record.progress <= 100) {
        scratch = "working " + std::to_string(record.progress) + "%";
        return scratch;
      }
      return "working";
    case ProgramState::Done:
      return "done";
    case ProgramState::Error:
      return "failed";
    case ProgramState::Idle:
      return "idle";
  }
  return {};
}

std::string AgentStatusService::AgentName(const ProjectWorkspaceState& state, std::size_t tab,
                                          const TerminalPaneState& pane) {
  std::string name = BaseAgentName(state, tab, pane);
  std::size_t same = 0;
  std::size_t position = 0;
  ForEachAgentPane(state, [&](const TerminalPaneState& other, std::size_t other_tab, std::size_t) {
    if (&other == &pane || BaseAgentName(state, other_tab, other) == name) {
      ++same;
      position = &other == &pane ? same : position;
    }
  });
  if (same > 1) {
    AppendHintSegment(name, std::to_string(position).append(" of ").append(std::to_string(same)));
  }
  return name;
}

std::uint64_t AgentStatusService::FoldAgentNames(std::uint64_t hash, const AgentProjects& projects) {
  for (std::size_t i = 0; i < projects.size(); ++i) {
    const ProjectWorkspaceState* state = projects.At(i);
    if (state == nullptr) {
      continue;
    }
    ForEachAgentPane(*state, [&](const TerminalPaneState&, std::size_t tab, std::size_t) {
      const TerminalTabState& terminal = *state->terminal_tabs[tab];
      const TerminalPaneState* shown = terminal.active();
      hash = util::Fnv1aValue(hash, tab);
      if (shown != nullptr) {
        hash = FoldTerminalTitleLabel(hash, *state, terminal, *shown);
        hash = util::Fnv1aValue(hash, shown->session.HasProgramTitle() ? 1u : 0u);
      }
    });
  }
  return hash;
}

std::optional<AgentStatusAlert> AgentStatusService::CacheProgramStatus(const ProjectWorkspaceState& state,
                                                                       std::size_t tab, TerminalPaneState& pane) {
  if (pane.session.ProgramStatusGeneration() == pane.program_status_generation) {
    return std::nullopt;
  }
  std::vector<ProgramStatusRecord> next = pane.session.ProgramStatusSnapshot(&pane.program_status_generation);
  std::optional<std::size_t> alerting;
  int alert_rank = 3;
  for (std::size_t i = 0; i < next.size(); ++i) {
    const ProgramStatusRecord& record = next[i];
    if (record.state != ProgramState::Blocked && !IsResult(record.state)) {
      continue;
    }
    const auto before = std::find_if(pane.program_status.begin(), pane.program_status.end(),
                                     [&](const ProgramStatusRecord& old) { return old.id == record.id; });
    const bool entered = before == pane.program_status.end() || before->state != record.state ||
                         (record.state == ProgramState::Blocked && before->msg != record.msg);
    const int rank = UrgencyRank(record, 0);
    if (!entered || rank >= alert_rank) {
      continue;
    }
    alert_rank = rank;
    alerting = i;
  }
  pane.program_status = std::move(next);
  if (!alerting.has_value()) {
    return std::nullopt;
  }
  const ProgramStatusRecord& record = pane.program_status[*alerting];
  const bool child_titled = !record.id.empty() && !record.title.empty();
  std::string who = child_titled ? record.title : AgentName(state, tab, pane);
  const std::string_view verb = record.state == ProgramState::Blocked ? " needs you"
                                : record.state == ProgramState::Done  ? " finished"
                                                                      : " failed";
  std::string scratch;
  return AgentStatusAlert{.title = std::move(who).append(verb),
                          .body = record.msg.empty() ? std::string(StatePhrase(record, scratch)) : record.msg,
                          .names_its_tab = !child_titled && NamedByItsTab(state, tab, pane)};
}

std::optional<std::uint64_t> AgentStatusService::RowSerial(std::string_view row_id) {
  if (!row_id.starts_with(kPanePrefix)) {
    return std::nullopt;
  }
  row_id.remove_prefix(kPanePrefix.size());
  const std::string_view digits = row_id.substr(0, row_id.find('/'));
  const std::optional<std::int64_t> serial =
      !digits.empty() && digits.front() != '-' && digits.front() != '+' ? util::ParseInt64(digits) : std::nullopt;
  return serial.has_value() && *serial > 0 ? std::optional<std::uint64_t>(static_cast<std::uint64_t>(*serial))
                                          : std::nullopt;
}

std::string_view AgentStatusService::RowTarget(std::string_view row_id) {
  return RowSerial(row_id).has_value() ? row_id.substr(kPanePrefix.size()) : std::string_view();
}

std::string AgentStatusService::RowOfTarget(std::string_view target) {
  return std::string(kPanePrefix).append(target);
}

std::string AgentStatusService::RowOfPane(const TerminalPaneState& pane) {
  return RowOfTarget(std::to_string(pane.serial));
}

std::size_t AgentProjects::size() const { return catalog.entries.size(); }

const ProjectWorkspaceState* AgentProjects::At(std::size_t index) const {
  if (index >= catalog.entries.size()) {
    return nullptr;
  }
  return index == catalog.active_index ? &current : catalog.entries[index].get();
}

AgentProjects AgentStatusService::ProjectsOf(const WorkspaceContext& context) {
  return AgentProjects{.catalog = context.project_catalog, .current = context.current_project_state};
}

void AgentStatusService::MarkShownPanesSeen() {
  ProjectWorkspaceState& front = context_.current_project_state;
  if (!context_.interaction_state.window_has_input_focus || front.panel.content != PanelContentKind::Terminal) {
    return;
  }
  TerminalTabState* tab = front.active_terminal_tab();
  if (tab == nullptr) {
    return;
  }
  for (const auto& pane : tab->panes) {
    if (pane == nullptr) {
      continue;
    }
    for (const ProgramStatusRecord& record : pane->program_status) {
      pane->program_status_seen_serial = std::max(pane->program_status_seen_serial, record.serial);
    }
  }
}

std::uint64_t AgentStatusService::Fingerprint() const {
  const AgentProjects projects = ProjectsOf(context_);
  std::uint64_t hash = util::Fnv1aValue(util::kFnv1aOffsetBasis, projects.size());
  for (std::size_t i = 0; i < projects.size(); ++i) {
    const ProjectWorkspaceState* state = projects.At(i);
    if (state == nullptr) {
      continue;
    }
    bool any = false;
    ForEachAgentPane(*state, [&](const TerminalPaneState& pane, std::size_t tab, std::size_t index) {
      any = true;
      hash = util::Fnv1aValue(hash, (static_cast<std::uint64_t>(tab) << 32) | index);
      hash = util::Fnv1aValue(hash, pane.serial);
      hash = util::Fnv1aValue(hash, pane.program_status_generation);
      hash = util::Fnv1aValue(hash, pane.program_status_seen_serial);
    });
    if (!any) {
      continue;
    }
    for (const auto& terminal : state->terminal_tabs) {
      const TerminalPaneState* pane = terminal != nullptr ? terminal->active() : nullptr;
      hash = pane != nullptr ? FoldTerminalTitleLabel(hash, *state, *terminal, *pane) : util::Fnv1aValue(hash, 0u);
    }
    hash = util::Fnv1aValue(hash, i);
    hash = state->id.FoldIdentity(hash);
    hash = util::Fnv1aValue(hash, state->id.IsRemote()
                                      ? 1u + static_cast<std::uint64_t>(editor::WorstRemoteStage(state->remote_status))
                                      : 0u);
  }
  return hash;
}

bool AgentStatusService::Refresh() {
  MarkShownPanesSeen();
  const std::uint64_t fingerprint = Fingerprint();
  AgentStatusState& state = context_.agent_status;
  if (fingerprint == state.fingerprint) {
    return false;
  }
  state.fingerprint = fingerprint;
  ++state.revision;
  Recount();
  return true;
}

void AgentStatusService::Recount() {
  AgentStatusState& state = context_.agent_status;
  state.records = 0;
  state.needs_you = 0;
  state.working = 0;
  const AgentProjects projects = ProjectsOf(context_);
  for (std::size_t i = 0; i < projects.size(); ++i) {
    if (const ProjectWorkspaceState* project = projects.At(i); project != nullptr) {
      ForEachAgentPane(*project, [&](const TerminalPaneState& pane, std::size_t, std::size_t) {
        state.needs_you += TerminalPaneNeedsYouCount(pane);
        for (const ProgramStatusRecord& record : pane.program_status) {
          ++state.records;
          state.working += record.state == terminal::ProgramState::Working ? 1u : 0u;
        }
      });
    }
  }
}

std::optional<std::string> AgentStatusService::FollowActivePane() {
  const ProjectWorkspaceState& front = context_.current_project_state;
  const TerminalPaneState* pane = front.active_terminal_pane();
  const std::uint64_t serial = pane != nullptr ? pane->serial : 0;
  AgentStatusState& state = context_.agent_status;
  if (serial == state.followed_pane_serial) {
    return std::nullopt;
  }
  state.followed_pane_serial = serial;
  if (pane == nullptr || pane->program_status.empty()) {
    return std::nullopt;
  }
  std::string row = RowOfPane(*pane);
  const std::string_view selected = front.sidebar.dock_selected;
  if (selected == row || (selected.starts_with(row) && selected.size() > row.size() && selected[row.size()] == '/')) {
    return std::nullopt;
  }
  return row;
}

std::vector<SidebarItem> AgentStatusService::Rows() const {
  const std::vector<GroupRef> groups = OrderedGroups(ProjectsOf(context_));

  std::vector<SidebarItem> rows;
  for (const GroupRef& group : groups) {
    const project::ProjectId& id = group.state->id;
    SidebarItem& header = rows.emplace_back();
    header.id = std::string(kGroupPrefix).append(id.Location());
    header.label = id.Label();
    header.collapsible = true;
    header.collapsed = context_.agent_status.collapsed_groups.contains(header.id);
    if (const project::ProjectId::Remote* remote = id.remote(); remote != nullptr) {
      header.detail = remote->host;
      header.remote_state = editor::WorstRemoteStage(group.state->remote_status);
    }
    if (group.needing_you > 0) {
      header.detail.append(header.detail.empty() ? "" : " \xc2\xb7 ")
          .append(std::to_string(group.needing_you))
          .append(group.needing_you == 1 ? " needs you" : " need you");
    }
    if (header.collapsed) {
      continue;
    }
    for (const PaneRef& ref : group.panes) {
      const TerminalPaneState& pane = *ref.pane;
      const std::vector<ProgramStatusRecord>& records = pane.program_status;
      const ProgramStatusRecord& headline = records[HeadlineIndex(records, pane.program_status_seen_serial)];
      const std::string pane_id = RowOfPane(pane);
      SidebarItem& row = rows.emplace_back();
      row.id = pane_id;
      row.label = AgentName(*group.state, ref.location.tab, pane);
      row.detail = Detail(headline);
      row.depth = 1;
      row.status = StatusOf(headline.state);
      row.dimmed = IsResult(headline.state) && ProgramRecordSeen(headline, pane.program_status_seen_serial);
      if (records.size() == 1 && records.front().id.empty()) {
        continue;
      }
      for (const ProgramStatusRecord& record : records) {
        if (record.id.empty()) {
          continue;
        }
        SidebarItem& child = rows.emplace_back();
        child.id = pane_id + "/" + record.id;
        child.label = ChildLabel(record);
        child.detail = Detail(record);
        child.depth = 2;
        child.status = StatusOf(record.state);
        child.dimmed = IsResult(record.state) && ProgramRecordSeen(record, pane.program_status_seen_serial);
      }
    }
  }
  return rows;
}

bool AgentStatusService::ToggleGroup(std::string_view row_id) {
  if (!row_id.starts_with(kGroupPrefix)) {
    return false;
  }
  std::set<std::string>& collapsed = context_.agent_status.collapsed_groups;
  if (const auto it = collapsed.find(std::string(row_id)); it != collapsed.end()) {
    collapsed.erase(it);
  } else {
    collapsed.emplace(row_id);
  }
  return true;
}

std::optional<AgentPaneLocation> AgentStatusService::LocatePane(
    const AgentProjects& projects, const std::function<bool(const TerminalPaneState&)>& matches) {
  for (std::size_t i = 0; i < projects.size(); ++i) {
    const ProjectWorkspaceState* state = projects.At(i);
    if (state == nullptr) {
      continue;
    }
    for (std::size_t t = 0; t < state->terminal_tabs.size(); ++t) {
      const TerminalTabState* tab = state->terminal_tabs[t].get();
      for (std::size_t p = 0; tab != nullptr && p < tab->panes.size(); ++p) {
        if (tab->panes[p] != nullptr && matches(*tab->panes[p])) {
          return AgentPaneLocation{.project = i, .tab = t, .pane = p};
        }
      }
    }
  }
  return std::nullopt;
}

std::optional<AgentPaneLocation> AgentStatusService::Locate(const AgentProjects& projects, std::uint64_t serial) {
  return LocatePane(projects, [serial](const TerminalPaneState& pane) { return pane.serial == serial; });
}

std::optional<AgentPaneLocation> AgentStatusService::MostUrgent(const AgentProjects& projects) {
  const std::vector<GroupRef> groups = OrderedGroups(projects);
  if (groups.empty() || !TerminalPaneNeedsYou(*groups.front().panes.front().pane)) {
    return std::nullopt;
  }
  return groups.front().panes.front().location;
}

std::vector<AgentRosterPane> AgentStatusService::Roster(const AgentProjects& projects) {
  std::vector<AgentRosterPane> roster;
  for (std::size_t i = 0; i < projects.size(); ++i) {
    const ProjectWorkspaceState* state = projects.At(i);
    if (state == nullptr) {
      continue;
    }
    ForEachAgentPane(*state, [&](const TerminalPaneState& pane, std::size_t tab, std::size_t index) {
      AgentRosterPane& entry = roster.emplace_back();
      entry.location = {.project = i, .tab = tab, .pane = index};
      entry.serial = pane.serial;
      entry.remote = state->id.IsRemote();
      entry.needs_you = TerminalPaneNeedsYou(pane);
      for (const ProgramStatusRecord& record : pane.program_status) {
        entry.records.push_back(AgentRosterRecord{
            .id = record.id,
            .state = record.state,
            .seen = ProgramRecordSeen(record, pane.program_status_seen_serial),
            .needs_you = ProgramRecordNeedsYou(record, pane.program_status_seen_serial)});
      }
    });
  }
  return roster;
}

std::vector<std::string> AgentStatusService::Faults(const ProjectWorkspaceState& state) {
  std::vector<std::string> faults;
  ForEachAgentPane(state, [&](const TerminalPaneState& pane, std::size_t tab, std::size_t index) {
    if (std::string fault = terminal::ProgramStatusTableFault(pane.program_status); !fault.empty()) {
      faults.push_back("terminal " + std::to_string(tab) + " pane " + std::to_string(index) + ": " + fault);
    }
  });
  return faults;
}

}

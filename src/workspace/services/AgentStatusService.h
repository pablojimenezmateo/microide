#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plugin/PluginHost.h"
#include "terminal/ProgramStatus.h"

namespace microide::workspace {

struct WorkspaceContext;
struct ProjectCatalogState;
struct ProjectWorkspaceState;
struct TerminalPaneState;

struct AgentProjects {
  const ProjectCatalogState& catalog;
  const ProjectWorkspaceState& current;

  std::size_t size() const;
  const ProjectWorkspaceState* At(std::size_t index) const;
};

struct AgentPaneLocation {
  std::size_t project = 0;
  std::size_t tab = 0;
  std::size_t pane = 0;
  bool operator==(const AgentPaneLocation&) const = default;
};

struct AgentStatusAlert {
  std::string title;
  std::string body;
  bool names_its_tab = false;
};

struct AgentRosterRecord {
  std::string id;
  terminal::ProgramState state = terminal::ProgramState::Idle;
  bool seen = false;
  bool needs_you = false;
};

struct AgentRosterPane {
  AgentPaneLocation location;
  std::uint64_t serial = 0;
  bool remote = false;
  bool needs_you = false;
  std::vector<AgentRosterRecord> records;
};

class AgentStatusService {
 public:
  explicit AgentStatusService(WorkspaceContext& context) : context_(context) {}

  static std::optional<AgentStatusAlert> CacheProgramStatus(const ProjectWorkspaceState& state, std::size_t tab,
                                                            TerminalPaneState& pane);
  static std::string AgentName(const ProjectWorkspaceState& state, std::size_t tab, const TerminalPaneState& pane);
  static std::uint64_t FoldAgentNames(std::uint64_t hash, const AgentProjects& projects);
  static std::optional<std::uint64_t> RowSerial(std::string_view row_id);
  static std::string_view RowTarget(std::string_view row_id);
  static std::string RowOfTarget(std::string_view target);
  static std::string RowOfPane(const TerminalPaneState& pane);
  static std::string_view StatePhrase(const terminal::ProgramStatusRecord& record, std::string& scratch);

  static std::optional<AgentPaneLocation> LocatePane(const AgentProjects& projects,
                                                     const std::function<bool(const TerminalPaneState&)>& matches);
  static std::optional<AgentPaneLocation> Locate(const AgentProjects& projects, std::uint64_t serial);
  static std::optional<AgentPaneLocation> MostUrgent(const AgentProjects& projects);
  static std::vector<AgentRosterPane> Roster(const AgentProjects& projects);
  static std::vector<std::string> Faults(const ProjectWorkspaceState& state);
  static AgentProjects ProjectsOf(const WorkspaceContext& context);

  bool Refresh();
  std::optional<std::string> FollowActivePane();
  std::vector<plugin::PluginHost::SidebarItem> Rows() const;
  bool ToggleGroup(std::string_view row_id);

 private:
  void MarkShownPanesSeen();
  void Recount();
  std::uint64_t Fingerprint() const;

  WorkspaceContext& context_;
};

}

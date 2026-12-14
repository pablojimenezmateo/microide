#pragma once

#include <cstdint>
#include <set>
#include <string>

#include "terminal/ProgramStatus.h"
#include "workspace/state/WorkspaceTabState.h"

namespace microide::workspace {

struct AgentStatusState {
  std::set<std::string> collapsed_groups;
  std::uint64_t fingerprint = 0;
  std::uint64_t revision = 0;
  std::uint64_t followed_pane_serial = 0;
  std::uint32_t records = 0;
  std::uint32_t needs_you = 0;
  std::uint32_t working = 0;
};


inline bool ProgramRecordSeen(const terminal::ProgramStatusRecord& record, std::uint64_t seen_serial) {
  return record.serial <= seen_serial;
}

inline bool ProgramRecordNeedsYou(const terminal::ProgramStatusRecord& record, std::uint64_t seen_serial) {
  switch (record.state) {
    case terminal::ProgramState::Blocked:
      return true;
    case terminal::ProgramState::Done:
    case terminal::ProgramState::Error:
      return !ProgramRecordSeen(record, seen_serial);
    case terminal::ProgramState::Idle:
    case terminal::ProgramState::Working:
      return false;
  }
  return false;
}

inline std::uint32_t TerminalPaneNeedsYouCount(const TerminalPaneState& pane) {
  std::uint32_t count = 0;
  for (const terminal::ProgramStatusRecord& record : pane.program_status) {
    count += ProgramRecordNeedsYou(record, pane.program_status_seen_serial) ? 1u : 0u;
  }
  return count;
}

inline bool TerminalPaneNeedsYou(const TerminalPaneState& pane) { return TerminalPaneNeedsYouCount(pane) > 0; }

inline bool TerminalTabNeedsYou(const TerminalTabState& tab) {
  for (const auto& pane : tab.panes) {
    if (pane != nullptr && TerminalPaneNeedsYou(*pane)) {
      return true;
    }
  }
  return false;
}

inline bool TerminalTabWantsAttention(const TerminalTabState& tab) {
  return tab.has_unseen_bell || TerminalTabNeedsYou(tab);
}

template <typename Tabs>
bool TerminalTabsNeedYou(const Tabs& tabs) {
  for (const auto& tab : tabs) {
    if (tab != nullptr && TerminalTabNeedsYou(*tab)) {
      return true;
    }
  }
  return false;
}

}

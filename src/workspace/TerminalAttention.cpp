#include "workspace/TerminalAttention.h"

namespace microide::workspace {

TerminalAlertOutcome DecideTerminalAlert(const TerminalAlert& alert) {
  TerminalAlertOutcome outcome;
  const bool announces = alert.notification || alert.program_status;
  if (!alert.bell && !announces) {
    return outcome;
  }
  outcome.mark_tab = !alert.tab_on_screen && (alert.bell || alert.notification);
  if (announces && !alert.tab_on_screen) {
    if (!alert.project_in_front && !alert.project_label.empty()) {
      outcome.toast.append(alert.project_label).append(" — ");
    }
    if (!alert.title_names_terminal) {
      outcome.toast.append(alert.terminal_label).append(": ");
    }
    if (!alert.title.empty()) {
      outcome.toast.append(alert.title);
      if (!alert.body.empty()) {
        outcome.toast.append(" — ");
      }
    }
    outcome.toast.append(alert.body);
  }
  if (alert.window_focused || !alert.alert_when_unfocused) {
    return outcome;
  }
  DesktopNotification desktop;
  if (!alert.project_label.empty()) {
    desktop.summary.append(alert.project_label).append(" — ");
  }
  if (announces && alert.title_names_terminal) {
    desktop.summary.append(alert.title);
    desktop.body.append(alert.body);
  } else if (announces) {
    desktop.summary.append(alert.terminal_label);
    desktop.body.append(alert.title);
    if (!alert.title.empty() && !alert.body.empty()) {
      desktop.body.append(" — ");
    }
    desktop.body.append(alert.body);
  } else {
    desktop.summary.append(alert.terminal_label);
    desktop.body.append(kBellNotificationBody);
  }
  outcome.desktop = std::move(desktop);
  return outcome;
}

bool AdmitDesktopNotification(std::uint64_t now_ms, std::uint64_t& last_posted_ms) {
  if (last_posted_ms != 0 && now_ms - last_posted_ms < kDesktopNotificationSpacingMs) {
    return false;
  }
  last_posted_ms = now_ms == 0 ? 1 : now_ms;
  return true;
}

}

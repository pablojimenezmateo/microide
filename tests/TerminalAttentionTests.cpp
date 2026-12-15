#include "TestSupport.h"

#include "workspace/TerminalAttention.h"

#include <cstdint>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::AdmitDesktopNotification;
using microide::workspace::DecideTerminalAlert;
using microide::workspace::kDesktopNotificationSpacingMs;
using microide::workspace::TerminalAlert;
using microide::workspace::TerminalAlertOutcome;

TerminalAlert AgentAlert() {
  return TerminalAlert{
      .bell = false,
      .notification = true,
      .title = {},
      .body = "needs your input",
      .project_label = "alpha",
      .terminal_label = "claude",
      .project_in_front = true,
      .tab_on_screen = true,
      .window_focused = true,
      .alert_when_unfocused = true,
  };
}

void TestAlertSeenOnScreenInAFocusedWindowDoesNothing() {
  const TerminalAlertOutcome outcome = DecideTerminalAlert(AgentAlert());
  Expect(!outcome.mark_tab && outcome.toast.empty(), "the program is already showing it");
  Expect(!outcome.desktop.has_value(), "and the user is looking at the window");

  Expect(!DecideTerminalAlert(TerminalAlert{}).mark_tab, "no signal, no mark");
}

void TestAlertBehindAnotherTabToastsAndMarks() {
  TerminalAlert alert = AgentAlert();
  alert.tab_on_screen = false;
  TerminalAlertOutcome outcome = DecideTerminalAlert(alert);
  Expect(outcome.mark_tab, "a tab out of sight is marked");
  Expect(outcome.toast == "claude: needs your input", "the front project's toast names the terminal: " + outcome.toast);
  Expect(!outcome.desktop.has_value(), "a focused window needs no desktop alert");

  alert.project_in_front = false;
  alert.title = "Claude Code";
  outcome = DecideTerminalAlert(alert);
  Expect(outcome.toast == "alpha \xe2\x80\x94 claude: Claude Code \xe2\x80\x94 needs your input",
         "a background project's toast names the project, and a title leads the body: " + outcome.toast);

  alert.notification = false;
  alert.bell = true;
  outcome = DecideTerminalAlert(alert);
  Expect(outcome.mark_tab && outcome.toast.empty(), "a bell marks the tab without a toast");
}

void TestAlertInAnUnfocusedWindowReachesTheDesktop() {
  TerminalAlert alert = AgentAlert();
  alert.window_focused = false;
  TerminalAlertOutcome outcome = DecideTerminalAlert(alert);
  Expect(outcome.desktop.has_value(), "the notification is posted to the desktop");
  if (outcome.desktop.has_value()) {
    Expect(outcome.desktop->summary == "alpha \xe2\x80\x94 claude",
           "the summary says which project and terminal: " + outcome.desktop->summary);
    Expect(outcome.desktop->body == "needs your input", "the body is the program's text: " + outcome.desktop->body);
  }
  Expect(!outcome.mark_tab && outcome.toast.empty(), "the tab on screen still needs neither mark nor toast");

  alert.notification = false;
  alert.bell = true;
  alert.title = {};
  alert.body = {};
  outcome = DecideTerminalAlert(alert);
  Expect(outcome.desktop.has_value() && outcome.desktop->summary == "alpha \xe2\x80\x94 claude" &&
             outcome.desktop->body == "Rang the bell",
         "a bell posts a notification of its own, naming the project and the terminal, never the window's title");

  alert.alert_when_unfocused = false;
  alert.notification = true;
  outcome = DecideTerminalAlert(alert);
  Expect(!outcome.desktop.has_value(), "the setting turns it off");
}

void TestAnAgentNamedByItsTabIsNotNamedTwice() {
  TerminalAlert alert = AgentAlert();
  alert.notification = false;
  alert.program_status = true;
  alert.tab_on_screen = false;
  alert.window_focused = false;
  alert.terminal_label = "\xe2\x9c\xb3 Theme revamp";
  alert.title = "\xe2\x9c\xb3 Theme revamp needs you";
  alert.body = "Allow Edit(src/a.cpp)?";
  alert.title_names_terminal = true;
  TerminalAlertOutcome outcome = DecideTerminalAlert(alert);
  Expect(outcome.toast == "\xe2\x9c\xb3 Theme revamp needs you \xe2\x80\x94 Allow Edit(src/a.cpp)?",
         "a toast whose agent is named by its tab names the tab once: " + outcome.toast);
  Expect(outcome.desktop.has_value() &&
             outcome.desktop->summary == "alpha \xe2\x80\x94 \xe2\x9c\xb3 Theme revamp needs you" &&
             outcome.desktop->body == "Allow Edit(src/a.cpp)?",
         "so does the desktop notification: " + (outcome.desktop.has_value() ? outcome.desktop->summary + " / " +
                                                                                   outcome.desktop->body
                                                                             : std::string("<none>")));

  alert.title = "Reviewer needs you";
  alert.title_names_terminal = false;
  outcome = DecideTerminalAlert(alert);
  Expect(outcome.toast == "\xe2\x9c\xb3 Theme revamp: Reviewer needs you \xe2\x80\x94 Allow Edit(src/a.cpp)?",
         "an agent named otherwise keeps the tab's name before it: " + outcome.toast);
  Expect(outcome.desktop.has_value() && outcome.desktop->summary == "alpha \xe2\x80\x94 \xe2\x9c\xb3 Theme revamp" &&
             outcome.desktop->body == "Reviewer needs you \xe2\x80\x94 Allow Edit(src/a.cpp)?",
         "and the desktop notification names the tab in its summary");
}

void TestDesktopNotificationsAreSpaced() {
  std::uint64_t last = 0;
  Expect(AdmitDesktopNotification(0, last), "the first is posted, even at tick 0");
  Expect(!AdmitDesktopNotification(kDesktopNotificationSpacingMs - 1, last), "one inside the spacing is dropped");
  Expect(AdmitDesktopNotification(kDesktopNotificationSpacingMs + 1, last), "one past it is posted");
  Expect(!AdmitDesktopNotification(kDesktopNotificationSpacingMs + 2, last), "and restarts the spacing");
}

}

void RegisterTerminalAttentionTests(std::vector<TestCase>& tests) {
  AddTest(tests, "TerminalAttention/SeenOnScreenInAFocusedWindowDoesNothing",
          TestAlertSeenOnScreenInAFocusedWindowDoesNothing);
  AddTest(tests, "TerminalAttention/BehindAnotherTabToastsAndMarks", TestAlertBehindAnotherTabToastsAndMarks);
  AddTest(tests, "TerminalAttention/UnfocusedWindowReachesTheDesktop",
          TestAlertInAnUnfocusedWindowReachesTheDesktop);
  AddTest(tests, "TerminalAttention/DesktopNotificationsAreSpaced", TestDesktopNotificationsAreSpaced);
  AddTest(tests, "TerminalAttention/AnAgentNamedByItsTabIsNotNamedTwice", TestAnAgentNamedByItsTabIsNotNamedTwice);
}

}

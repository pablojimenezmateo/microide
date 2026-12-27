#include "TestRunner.h"
#include "TestSupport.h"
#include "WorkspaceShellEventHelpers.h"
#include "render/DrawRecorder.h"
#include "support/FlowFixture.h"
#include "project/FileWriteGate.h"
#include "project/NoteReminderFiles.h"
#include "project/NoteReminders.h"
#include "project/NotesLibrary.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/services/NotesService.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using microide::workspace::NoteReminderService;
using microide::workspace::NotesService;
using microide::workspace::NotificationService;
using microide::workspace::TreeContextTargetKind;
using ActionId = microide::workspace::WorkspaceShell::ActionId;
using Access = microide::workspace::WorkspaceShell::TestAccess;
using Mark = plugin::PluginHost::SidebarItem::Mark;

std::filesystem::path ProjectFolderOf(const std::filesystem::path&) { return notes::NotesRoot(); }

struct Homes {
  TemporaryDirectory dir;
  ScopedEnvVar data_home{"XDG_DATA_HOME", (dir.path() / "data").string()};
  ScopedAppHomes app_homes{dir.path() / "state", dir.path() / "config"};
};

struct ReminderFixture {
  explicit ReminderFixture(const std::function<void(const std::filesystem::path&)>& before_open = {})
      : flow{"main.c", "int main;\n", [&before_open](const std::filesystem::path& root) {
               WriteFile(ProjectFolderOf(root) / "plan.md", "\n# Ship the release\nbody\n");
               if (before_open) {
                 before_open(root);
               }
             }} {}

  Homes homes;
  FlowFixture flow;

  std::filesystem::path Plan() { return ProjectFolderOf(flow.root) / "plan.md"; }
  std::string ToastKey() {
    return NoteReminderService::NotificationKey("plan.md");
  }
  NoteReminderService& Reminders() { return Access::NoteReminders(flow.shell); }
  std::int64_t Now() { return Reminders().Now(); }

  void ShowPlace() {
    Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show notes"), "the Notes place shows");
    Settle();
  }
  void Settle() {
    Access::SettleFileWrites(flow.shell);
    flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
    (void)flow.shell.ConsumePendingRenderInvalidation();
  }
  const plugin::PluginHost::SidebarItem* Row(std::string_view label) {
    for (const plugin::PluginHost::SidebarItem& item : Access::PluginSidebarItems(flow.shell)) {
      if (item.label == label) {
        return &item;
      }
    }
    return nullptr;
  }
  void SelectPlan() {
    const auto& items = Access::PluginSidebarItems(flow.shell);
    for (std::size_t index = 0; index < items.size(); ++index) {
      if (items[index].label == "plan") {
        Access::SetPluginSidebarSelectedIndex(flow.shell, index);
      }
    }
  }
  const NotificationService::Notification* Toast() {
    for (const NotificationService::Notification& row : Access::ActiveNotifications(flow.shell)) {
      if (row.key == ToastKey()) {
        return &row;
      }
    }
    return nullptr;
  }
  std::uint32_t RailBadge() {
    const std::optional<workspace::SidebarRailItemPaint> notes_item =
        Access::PreparedRailItem(flow.shell, workspace::SidebarMode::Notes);
    return notes_item.has_value() ? notes_item->badge : 0;
  }
  void FireNow() {
    Expect(Reminders().Set(Plan(), {.due = Now() - 1}), "a reminder that is already due is set");
    Reminders().FireDue();
    Settle();
  }
};

void TestNoReminderStartsNoAlarm() {
  ReminderFixture fixture;
  Expect(fixture.Reminders().Empty() && !Access::NoteReminderAlarmExists(fixture.flow.shell),
         "with no reminder there is no alarm, thread or descriptor");
  fixture.ShowPlace();
  Expect(fixture.Row("plan") != nullptr && fixture.Row("plan")->mark == Mark::None &&
             fixture.Row("plan")->detail.empty(),
         "a note without a reminder has no mark and no detail");
  fixture.SelectPlan();
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-remind 2h"), "notes-remind with a time runs");
  Expect(Access::NoteReminderAlarmExists(fixture.flow.shell), "the first reminder creates the alarm");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-remind-clear"), "notes-remind-clear runs");
  Expect(fixture.Reminders().Empty(), "clearing the only reminder empties the table");
}

util::JsonValue NoteClockMovedAhead(ReminderFixture& fixture, std::int64_t seconds) {
  util::JsonObject args;
  args["advance"] = util::JsonValue(seconds);
  return Access::ControlQueryWithArgs(fixture.flow.shell, "note-clock", util::JsonValue(std::move(args)));
}

void TestTheNoteClockMovedAheadRingsWhatIsDueByThen() {
  ReminderFixture fixture;
  fixture.ShowPlace();
  fixture.SelectPlan();
  const std::int64_t set_at = fixture.Now();
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-remind 2h"), "notes-remind with a time runs");
  const util::JsonValue before = Access::ControlQuery(fixture.flow.shell, "note-clock");
  Expect(before["aheadSeconds"].AsInt(-1) == 0 && before["reminders"].AsArray().size() == 1,
         "the note clock starts at the wall clock and lists the one reminder");
  const std::int64_t due = before["reminders"].AsArray()[0]["due"].AsInt();
  Expect(before["reminders"].AsArray()[0]["note"].AsString() == "plan.md" && due >= set_at + 2 * 60 * 60 &&
             !before["reminders"].AsArray()[0]["unseen"].AsBool(true),
         "the reminder is the note's, due in two hours and not rung");

  const util::JsonValue early = NoteClockMovedAhead(fixture, 60 * 60);
  fixture.Settle();
  Expect(early["aheadSeconds"].AsInt() == 60 * 60 && early["now"].AsInt() >= set_at + 60 * 60 &&
             fixture.Now() >= set_at + 60 * 60,
         "an hour ahead, the service reads the moved clock");
  Expect(fixture.Toast() == nullptr && early["reminders"].AsArray()[0]["due"].AsInt() == due,
         "and a reminder not due by then does not ring");

  const util::JsonValue late = NoteClockMovedAhead(fixture, due - fixture.Now());
  Expect(late["now"].AsInt() >= due && late["reminders"].AsArray()[0]["due"].AsInt() == due &&
             !late["reminders"].AsArray()[0]["unseen"].AsBool(true),
         "moved to the minute it is due, the answer is of the moment the ring was asked for, not yet won");
  fixture.Settle();
  Expect(fixture.Toast() != nullptr && fixture.Toast()->message == "Reminder: plan",
         "once its ring is claimed it rings as it does when its time comes, not as overdue");
  const util::JsonValue rung = Access::ControlQuery(fixture.flow.shell, "note-clock");
  Expect(rung["reminders"].AsArray()[0]["unseen"].AsBool() && rung["reminders"].AsArray()[0]["due"].AsInt(-1) == 0,
         "and the next answer shows it rung");

  std::string error;
  util::JsonObject back;
  back["advance"] = util::JsonValue(std::int64_t{-5});
  bool ok = true;
  (void)Access::ControlQueryAnswer(fixture.flow.shell, "note-clock", util::JsonValue(std::move(back)), &ok, &error);
  Expect(!ok && error.starts_with("note-clock: advance is a number of seconds from 0"),
         [&] { return "the clock does not move back: " + error; });
  Expect(Access::ControlQuery(fixture.flow.shell, "note-clock")["aheadSeconds"].AsInt() == late["aheadSeconds"].AsInt(),
         "and a refused move leaves it where it was");
}

void TestTheAlarmIsSetOnTheWallClockWhateverTheNoteClockSays() {
  workspace::NoteClock clock;
  Expect(clock.WallTimeOf(1000) == std::optional<std::int64_t>(1000) && !clock.WallTimeOf(std::nullopt).has_value(),
         "unmoved, a due time is its own wall time, and no due time is none");
  const std::int64_t wall = workspace::NoteClock::WallNow();
  clock.ahead_seconds = 90;
  Expect(clock.Now() >= wall + 90, "the note clock runs ahead of the wall clock by what it was moved");
  Expect(clock.WallTimeOf(clock.Now() + 30) >= std::optional<std::int64_t>(wall + 30) &&
             clock.WallTimeOf(1000) == std::optional<std::int64_t>(910),
         "what is due in 30 s of the note clock is 30 s away on the wall clock the alarm waits on");
}

void TestTheRowMenuOffersRemindersAboveRename() {
  ReminderFixture fixture;
  fixture.ShowPlace();
  fixture.SelectPlan();
  Access::OpenTreeContextMenuForPath(fixture.flow.shell, TreeContextTargetKind::NoteRow, fixture.Plan());
  const std::vector<std::string> labels = Access::OpenContextMenuLabels(fixture.flow.shell);
  const std::vector<std::string> head(labels.begin(), labels.begin() + std::min<std::size_t>(labels.size(), 8));
  Expect(head == std::vector<std::string>{"Remind in 15 Minutes", "Remind in 1 Hour", "Remind Tomorrow at 9:00",
                                          "Remind Me…", "Remove Reminder", "Rename…", "Move to Folder…", "Delete"},
         [&] { return "the reminder items lead the note's menu, got " + (labels.empty() ? "" : labels.front()); });
  Expect(Access::IsActionEnabled(fixture.flow.shell, ActionId::RemindAboutNote), "Remind is available on a note");
  Expect(!Access::IsActionEnabled(fixture.flow.shell, ActionId::RemoveNoteReminder) &&
             Access::ActionDisabledReason(fixture.flow.shell, ActionId::RemoveNoteReminder) ==
                 "this note has no reminder",
         "Remove Reminder says why it is off");
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::RemindAboutNote, {"15m"},
                               workspace::WorkspaceShell::ActionSource::ContextMenu),
         "the 15-minute preset runs");
  const NoteReminderService::Reminder* reminder = fixture.Reminders().Find(fixture.Plan());
  Expect(reminder != nullptr && reminder->due >= fixture.Now() + 15 * 60 - 2 && reminder->due <= fixture.Now() + 15 * 60,
         "the preset is the same action with a time");
  Expect(Access::IsActionEnabled(fixture.flow.shell, ActionId::RemoveNoteReminder),
         "Remove Reminder is available once a reminder is set");
}

void TestARowShowsItsReminder() {
  ReminderFixture fixture;
  fixture.ShowPlace();
  fixture.SelectPlan();
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-remind every weekday 9:00"), "a recurring reminder");
  fixture.Settle();
  const plugin::PluginHost::SidebarItem* row = fixture.Row("plan");
  Expect(row != nullptr && row->mark == Mark::Reminder && row->detail == "every weekday 09:00" &&
             row->detail_trailing,
         [&] { return "the row shows a clock and its schedule, got '" + (row ? row->detail : "") + "'"; });
  const std::optional<std::size_t> paint_index = [&]() -> std::optional<std::size_t> {
    for (std::size_t i = 0; i < Access::PluginSidebarItems(fixture.flow.shell).size(); ++i) {
      if (&Access::PluginSidebarItems(fixture.flow.shell)[i] == row) {
        return i;
      }
    }
    return std::nullopt;
  }();
  Expect(paint_index.has_value(), "the row is listed");
  (void)fixture.flow.shell.PrepareFrameOnce(fixture.flow.canvas.renderer(), fixture.flow.width, fixture.flow.height);
  const workspace::RenderInvalidation again = fixture.flow.shell.ConsumePendingRenderInvalidation();
  Expect(!again.full && again.rects.empty(), "a settled frame with a pending reminder derives no damage");
}

void TestThePromptPreviewsAndRefuses() {
  ReminderFixture fixture;
  fixture.ShowPlace();
  fixture.SelectPlan();
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::RemindAboutNote, {}), "Remind Me… runs");
  Expect(Access::PromptSurfaceVisible(fixture.flow.shell) && Access::PromptSurfaceTitle(fixture.flow.shell) == "Remind Me",
         "it asks when");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell).starts_with("When should plan remind you? For example "),
         "an empty input shows the examples");
  Access::SetPromptSurfaceInput(fixture.flow.shell, "every day 9:00");
  const std::string preview = Access::PromptSurfaceMessage(fixture.flow.shell);
  Expect(preview.starts_with("Reminds about plan every day 09:00, next on "),
         [&] { return "a readable time previews the schedule, got '" + preview + "'"; });
  Access::SetPromptSurfaceInput(fixture.flow.shell, "25:00");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell).starts_with("When should plan remind you?"),
         "an unreadable time keeps the examples while typing");
  (void)DispatchEvents(fixture.flow.shell, {KeyDownEvent(SDLK_RETURN)});
  fixture.Settle();
  Expect(Access::PromptSurfaceVisible(fixture.flow.shell), "a refused time keeps the prompt open");
  const std::string shown(workspace::ShownPromptRefusal(Access::CurrentPromptSurface(fixture.flow.shell)));
  Expect(shown == notes::DescribeWhenRefusal(notes::WhenRefusal::NoSuchTime),
         [&] { return "and says why, got '" + shown + "'"; });
  Access::SetPromptSurfaceInput(fixture.flow.shell, "45 min");
  (void)DispatchEvents(fixture.flow.shell, {KeyDownEvent(SDLK_RETURN)});
  fixture.Settle();
  Expect(!Access::PromptSurfaceVisible(fixture.flow.shell) && fixture.Reminders().Find(fixture.Plan()) != nullptr,
         "a readable time sets the reminder and closes the prompt");
}

void TestFiringMarksTheNoteAndOpeningClearsIt() {
  ReminderFixture fixture;
  fixture.ShowPlace();
  fixture.FireNow();
  const NotificationService::Notification* toast = fixture.Toast();
  Expect(toast != nullptr && toast->sticky && toast->message == "Reminder: plan" && toast->actions.size() == 2 &&
             toast->actions[0].label == "Snooze 15 min" && toast->actions[1].label == "Open Note",
         "a sticky toast names the note and offers Snooze and Open Note");
  Expect(fixture.Row("plan") != nullptr && fixture.Row("plan")->mark == Mark::Attention,
         "the row wants attention");
  Expect(fixture.RailBadge() == 1, "the Notes rail item counts it");
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::NotificationAction, {fixture.ToastKey(), "Open Note"}),
         "Open Note is pressed by name");
  fixture.Settle();
  const auto& group = Access::CurrentProjectState(fixture.flow.shell).focused_group();
  Expect(group.open_tabs[group.active_tab_index].path == fixture.Plan(), "the note opens");
  Expect(fixture.Toast() == nullptr && fixture.RailBadge() == 0 && fixture.Reminders().Empty(),
         "and the toast, the badge and the fired one-shot are gone");
  Expect(fixture.Row("plan") != nullptr && fixture.Row("plan")->mark == Mark::None, "the row has no mark left");
}

void TestOpeningTheNoteFromAnywhereSeesIt() {
  for (const bool already_open : {false, true}) {
    ReminderFixture fixture;
    if (already_open) {
      Access::OpenFile(fixture.flow.shell, fixture.Plan());
      fixture.Settle();
    }
    fixture.FireNow();
    Expect(fixture.Toast() != nullptr && fixture.Reminders().UnseenCount() == 1, "the reminder rang");
    Access::OpenFile(fixture.flow.shell, fixture.Plan());
    fixture.Settle();
    Expect(fixture.Toast() == nullptr && fixture.Reminders().Empty(),
           std::string("opening the note outside the Notes place, as Quick Open or the file tree does, sees it; the note ") +
               (already_open ? "was already open in a tab" : "opens in a new tab"));
  }
}

void TestARestoredNoteTabLeavesItsReminderRinging() {
  Homes homes;
  const std::filesystem::path plan = notes::NotesRoot() / "plan.md";
  WriteFile(plan, "\n# Ship the release\nbody\n");
  const std::filesystem::path project = homes.dir.path() / "project";
  WriteFile(project / "main.c", "int main;\n");
  {
    workspace::WorkspaceShell shell;
    Expect(Access::OpenProjectTab(shell, project, false, false), "a project opens");
    Access::OpenFile(shell, plan);
    Access::SettleFileWrites(shell);
    Access::SaveSessionState(shell);
    Access::SaveWorkspaceSession(shell);
  }
  Expect(notes::StoreReminderFile(project::LocalFileWriteGate(), notes::NotesRoot(), "plan.md",
                                  notes::ReminderRecord{.due = 1'700'000'000, .changed = 1'699'999'000}),
         "a reminder comes due while the app is closed");
  workspace::WorkspaceShell restored;
  Access::SettleFileWrites(restored);
  Expect(Access::NoteReminders(restored).UnseenCount() == 1, "the reminder rings at the launch");
  Expect(Access::RestoreWorkspaceSession(restored), "the session with the note's tab comes back");
  Access::SettleFileWrites(restored);
  Expect(Access::ActiveEditor(restored).path() == plan.lexically_normal(), [&] {
    std::string seen = "projects=" + std::to_string(Access::ProjectCount(restored)) + " root=" + Access::ProjectRoot(restored).string() + " tabs:";
    for (const auto& tab : Access::OpenTabs(restored)) { seen += " " + tab.path.string(); }
    return "the note's tab is restored and active: " + seen;
  });
  Expect(Access::NoteReminders(restored).UnseenCount() == 1,
         "restoring the note's tab is not the user opening it: the reminder still rings");
  Access::OpenFile(restored, plan);
  Access::SettleFileWrites(restored);
  Expect(Access::NoteReminders(restored).UnseenCount() == 0, "opening the note sees it");
}

void TestANoteWithAReminderIsListedOnce() {
  ReminderFixture fixture;
  Expect(fixture.Reminders().Set(fixture.Plan(), {.due = fixture.Now() + 3600}), "a reminder is set");
  fixture.Settle();
  Expect(std::filesystem::is_regular_file(notes::NotesRoot() / notes::ReminderFilePath("plan.md")),
         "its file sits beside the notes, under the same name in a dot folder");
  fixture.ShowPlace();
  const auto rows_named = [&fixture](std::string_view label) {
    return std::ranges::count_if(Access::PluginSidebarItems(fixture.flow.shell),
                                 [label](const plugin::PluginHost::SidebarItem& item) { return item.label == label; });
  };
  Expect(rows_named("plan") == 1 && rows_named(notes::kRemindersFolder) == 0,
         "the pane lists the note once and not the reminders folder");
  Access::Notes(fixture.flow.shell).Search().SetFilter("plan");
  Access::FlushPendingFileReads(fixture.flow.shell);
  fixture.Settle();
  Expect(rows_named("plan") == 1, "searching for it finds it once");
  Expect(notes::CountNotesUnder(notes::NotesRoot()) == 1, "the notes count counts it once");
}

void TestClosingTheToastAcknowledgesIt() {
  ReminderFixture fixture;
  fixture.ShowPlace();
  fixture.FireNow();
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "focus-notifications"), "the toast takes the keyboard");
  (void)DispatchEvents(fixture.flow.shell, {KeyDownEvent(SDLK_DELETE)});
  fixture.Settle();
  Expect(fixture.Toast() == nullptr && fixture.Reminders().UnseenCount() == 0 && fixture.RailBadge() == 0,
         "closing the toast by hand acknowledges the reminder");
}

void TestSnoozeFromTheToastKeepsItPending() {
  ReminderFixture fixture;
  fixture.ShowPlace();
  fixture.FireNow();
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::NotificationAction, {fixture.ToastKey(), "Snooze 15 min"}),
         "Snooze is pressed by name");
  fixture.Settle();
  const NoteReminderService::Reminder* reminder = fixture.Reminders().Find(fixture.Plan());
  Expect(fixture.Toast() == nullptr && reminder != nullptr && !reminder->unseen &&
             reminder->due >= fixture.Now() + notes::kReminderSnoozeSeconds - 2,
         "snoozing closes the toast and sets the reminder 15 minutes out");
  Expect(fixture.Row("plan") != nullptr && fixture.Row("plan")->mark == Mark::Reminder, "the row shows the clock again");
}

void TestAnOverdueReminderFiresAtStartup() {
  Homes homes;
  const std::filesystem::path idea = notes::NotesRoot() / "General" / "ideas.md";
  WriteFile(idea, "Call the printer people\n");
  Expect(notes::StoreReminderFile(project::LocalFileWriteGate(), notes::NotesRoot(), "General/ideas.md",
                                  notes::ReminderRecord{.due = 1'700'000'000, .changed = 1'699'999'000}),
         "an overdue reminder is on disk before the app starts");
  FlowFixture flow{"main.c", "int main;\n"};
  flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
  const std::string key = NoteReminderService::NotificationKey("General/ideas.md");
  const auto& rows = Access::ActiveNotifications(flow.shell);
  const auto toast = std::find_if(rows.begin(), rows.end(), [&key](const auto& row) { return row.key == key; });
  const std::string expected =
      "Reminder: ideas, was due " + notes::ReminderDateLabel(1'700'000'000, Access::NoteReminders(flow.shell).Now());
  Expect(toast != rows.end() && toast->message == expected,
         [&] { return "the overdue reminder is on screen in the first frame, got '" +
                      (toast != rows.end() ? toast->message : std::string("none")) + "'"; });
  Expect(std::count_if(rows.begin(), rows.end(), [&key](const auto& row) { return row.key == key; }) == 1,
         "it fires once");
  Expect(Access::NoteReminders(flow.shell).UnseenCount() == 1, "it waits to be seen");
  Expect(!Access::NoteReminderAlarmExists(flow.shell), "nothing else is pending, so no alarm runs");
  Access::SettleFileWrites(flow.shell);
  const std::optional<notes::ReminderRecord> saved =
      notes::ReadReminderFile(notes::NotesRoot() / notes::ReminderFilePath("General/ideas.md"));
  Expect(saved.has_value() && saved->unseen && saved->due == 0 && saved->changed == 1'700'000'000,
         "the fired one-shot is kept only as unseen, so a relaunch shows the mark without a second toast, and its "
         "change time is when it was due, so another machine that rang it writes the same bytes");
}

struct RowDraws {
  std::vector<std::string> texts;
  std::optional<workspace::CutRowLabel> cut;
};

RowDraws DrawsOfRow(ReminderFixture& fixture, std::string_view name) {
  fixture.Settle();
  const workspace::PreparedFrameState::SidebarListPaint& list = Access::PreparedSidebarList(fixture.flow.shell);
  const std::string_view text = list.text;
  const auto row = std::ranges::find_if(list.rows, [&](const auto& candidate) {
    return text.substr(candidate.primary_at, candidate.primary_length) == name;
  });
  Expect(row != list.rows.end(), "the note's row is prepared: " + std::string(name));
  if (row == list.rows.end()) {
    return {};
  }
  const SDL_FRect rect = row->rect;
  std::vector<render::RecordedDraw> draws;
  {
    const render::DrawRecorder recorder(draws, true);
    Access::RenderFrameWithRenderer(fixture.flow.shell, fixture.flow.canvas.renderer());
  }
  RowDraws found;
  for (const render::RecordedDraw& draw : draws) {
    const bool inside = draw.extent.y >= rect.y && draw.extent.y + draw.extent.h <= rect.y + rect.h &&
                        draw.extent.x >= rect.x && draw.extent.x + draw.extent.w <= rect.x + rect.w;
    if (const std::size_t at = draw.what.rfind(" at "); inside && at != std::string::npos) {
      found.texts.push_back(draw.what.substr(0, at));
    }
  }
  found.cut = Access::CutSidebarListRowLabelAt(fixture.flow.shell, SDL_FPoint{rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f});
  return found;
}

bool AnyStartsWith(const std::vector<std::string>& texts, std::string_view prefix) {
  return std::ranges::any_of(texts, [prefix](const std::string& text) { return text.starts_with(prefix); });
}

std::string Joined(const std::vector<std::string>& texts) {
  std::string joined;
  for (const std::string& text : texts) {
    joined += "[" + text + "]";
  }
  return joined;
}

void TestANarrowRowKeepsTheNameBeforeTheReminder() {
  constexpr std::string_view kLong = "a-very-long-note-name-that-needs-truncation";
  ReminderFixture fixture([kLong](const std::filesystem::path& root) {
    WriteFile(ProjectFolderOf(root) / (std::string(kLong) + ".md"), "Long\n");
  });
  const std::filesystem::path note = ProjectFolderOf(fixture.flow.root) / (std::string(kLong) + ".md");
  Expect(fixture.Reminders().Remind(note, "every mon wed fri 18:30").empty(), "a three-day reminder is set");
  Access::SetSidebarWidth(fixture.flow.shell, 240.0f);
  fixture.ShowPlace();
  const RowDraws narrow = DrawsOfRow(fixture, kLong);
  Expect(AnyStartsWith(narrow.texts, "a-very-"),
         [&] { return "a narrow row still draws the note's name, drew " + Joined(narrow.texts); });
  const bool label_cut = std::ranges::any_of(narrow.texts, [](const std::string& text) {
    return text.starts_with("every") && text.ends_with("\xE2\x80\xA6");
  });
  Expect(label_cut && !AnyStartsWith(narrow.texts, "every Mon Wed Fri 18:30"),
         [&] { return "and the reminder's label is cut to what is left, drew " + Joined(narrow.texts); });
  Expect(narrow.cut.has_value() && narrow.cut->label == kLong && narrow.cut->detail == "every Mon Wed Fri 18:30",
         "the hover tooltip of the cut row names the note and its whole label");

  Access::SetSidebarWidth(fixture.flow.shell, 150.0f);
  const RowDraws narrower = DrawsOfRow(fixture, kLong);
  Expect(AnyStartsWith(narrower.texts, "a-very") && !AnyStartsWith(narrower.texts, "ev"),
         [&] { return "with no room to say anything the label is dropped and the name stays, drew " +
                      Joined(narrower.texts); });
}

void TestAWideRowShowsTheNameAndTheWholeReminder() {
  ReminderFixture fixture;
  Expect(fixture.Reminders().Remind(fixture.Plan(), "every mon wed fri 18:30").empty(), "a three-day reminder is set");
  Access::SetSidebarWidth(fixture.flow.shell, 420.0f);
  fixture.ShowPlace();
  const RowDraws wide = DrawsOfRow(fixture, "plan");
  Expect(std::ranges::find(wide.texts, "plan") != wide.texts.end() &&
             std::ranges::find(wide.texts, "every Mon Wed Fri 18:30") != wide.texts.end(),
         [&] { return "a wide row shows the whole name and the whole label, drew " + Joined(wide.texts); });
  Expect(!wide.cut.has_value(), "and nothing on it is cut");
}

struct TwoNotesFixture : ReminderFixture {
  TwoNotesFixture()
      : ReminderFixture{[](const std::filesystem::path& root) { WriteFile(ProjectFolderOf(root) / "own.md", "own\n"); }} {
    ShowPlace();
    Run("open " + workspace::QuoteCommandArg(Plan().string()));
    Settle();
    SelectRow("own");
  }
  std::filesystem::path Own() { return ProjectFolderOf(flow.root) / "own.md"; }
  void Run(const std::string& command) {
    Expect(Access::ExecuteCommandLine(flow.shell, command), [&] { return command + " runs"; });
  }
  void SelectRow(std::string_view label) {
    const auto& items = Access::PluginSidebarItems(flow.shell);
    const auto row = std::ranges::find(items, label, &plugin::PluginHost::SidebarItem::label);
    Expect(row != items.end(), [&] { return std::string(label) + " is listed"; });
    Access::SetPluginSidebarSelectedIndex(flow.shell, static_cast<std::size_t>(row - items.begin()));
  }
  std::string Reminded() {
    return std::string(Reminders().Find(Plan()) != nullptr ? "plan" : "") +
           (Reminders().Find(Own()) != nullptr ? "own" : "");
  }
};

void TestACommandTypedInANoteActsOnThatNote() {
  TwoNotesFixture fixture;
  fixture.Run("focus editor");
  fixture.Run("notes-remind 2h");
  Expect(fixture.Reminded() == "plan",
         [&] { return "the note with the keyboard is reminded, not the row left selected, got " + fixture.Reminded(); });
  Expect(Access::IsActionEnabled(fixture.flow.shell, ActionId::RemoveNoteReminder),
         "and Remove Reminder is offered for it");
  fixture.Run("notes-remind-clear");
  Expect(fixture.Reminders().Empty(), "notes-remind-clear clears the same note");
}

void TestTheSelectedNoteWinsWhileThePlaceHasTheKeyboard() {
  TwoNotesFixture fixture;
  fixture.Run("focus sidebar");
  fixture.Run("notes-remind 2h");
  Expect(fixture.Reminded() == "own", [&] { return "the selected row is reminded, got " + fixture.Reminded(); });
}

void TestARowsMenuActsOnItsRowWhereverTheKeyboardIs() {
  TwoNotesFixture fixture;
  fixture.Run("focus editor");
  Access::OpenTreeContextMenuForPath(fixture.flow.shell, TreeContextTargetKind::NoteRow, fixture.Own());
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::RemindAboutNote, {"15m"},
                               microide::workspace::WorkspaceShell::ActionSource::ContextMenu),
         "Remind in 15 Minutes runs");
  Expect(fixture.Reminded() == "own", [&] { return "the menu's row is reminded, got " + fixture.Reminded(); });
}

void TestThePaletteActsOnWhatHadTheKeyboard() {
  {
    TwoNotesFixture from_place;
    from_place.Run("focus sidebar");
    from_place.Run("command-palette");
    Expect(!Access::IsActionEnabled(from_place.flow.shell, ActionId::RemoveNoteReminder), "own has no reminder yet");
    Expect(from_place.Reminders().Remind(from_place.Own(), "2h").empty(), "own is reminded");
    Expect(Access::IsActionEnabled(from_place.flow.shell, ActionId::RemoveNoteReminder),
           "the palette opened from the place offers what the selected row can do");
  }
  TwoNotesFixture from_editor;
  Expect(from_editor.Reminders().Remind(from_editor.Own(), "2h").empty(), "own is reminded");
  from_editor.Run("focus editor");
  from_editor.Run("command-palette");
  Expect(!Access::IsActionEnabled(from_editor.flow.shell, ActionId::RemoveNoteReminder),
         "the palette opened from plan offers what plan can do");
}

void TestMovingFromANoteMovesThatNote() {
  TwoNotesFixture fixture;
  std::filesystem::create_directories(ProjectFolderOf(fixture.flow.root) / "Work");
  fixture.Run("focus editor");
  fixture.Run("notes-move Work");
  fixture.Settle();
  Expect(std::filesystem::exists(ProjectFolderOf(fixture.flow.root) / "Work" / "plan.md") &&
             std::filesystem::exists(fixture.Own()),
         "notes-move moves the note with the keyboard and leaves the selected row's note");
}

void TestDeletingFromANoteDeletesThatNote() {
  TwoNotesFixture fixture;
  fixture.Run("focus editor");
  fixture.Run("notes-delete");
  fixture.Settle();
  Expect(!std::filesystem::exists(fixture.Plan()) && std::filesystem::exists(fixture.Own()),
         "notes-delete takes the note with the keyboard and leaves the selected row's note");
  Expect(std::ranges::any_of(Access::ActiveNotifications(fixture.flow.shell),
                             [](const NotificationService::Notification& toast) {
                               return toast.message == "Moved \u201cplan\u201d to the trash";
                             }),
         "and says which note went to the trash");
}

void TestDeletingFromThePlaceDeletesTheSelectedNote() {
  TwoNotesFixture fixture;
  fixture.Run("focus sidebar");
  fixture.Run("notes-delete");
  fixture.Settle();
  Expect(std::filesystem::exists(fixture.Plan()) && !std::filesystem::exists(fixture.Own()),
         "notes-delete takes the selected note while the place has the keyboard");
}

void TestDeletingOnARowThatIsNoNoteLeavesTheOpenNote() {
  TwoNotesFixture fixture;
  fixture.Run("focus sidebar");
  Access::SetPluginSidebarSelectedIndex(fixture.flow.shell, Access::PluginSidebarItems(fixture.flow.shell).size());
  Expect(!Access::IsActionEnabled(fixture.flow.shell, ActionId::DeleteNote) &&
             !Access::ExecuteCommandLine(fixture.flow.shell, "notes-delete"),
         "with the keyboard in the place and no note selected there is nothing to delete");
  fixture.Settle();
  Expect(std::filesystem::exists(fixture.Plan()) && std::filesystem::exists(fixture.Own()),
         "so the open note is not taken instead");
}

void TestDeletingWithNoNoteInSightIsRefused() {
  ReminderFixture fixture;
  fixture.flow.shell.Render(fixture.flow.canvas.renderer(), fixture.flow.width, fixture.flow.height);
  Expect(!Access::ExecuteCommandLine(fixture.flow.shell, "notes-delete") &&
             !Access::ExecuteCommandLine(fixture.flow.shell, "notes-rename"),
         "with a source file open and no Notes place, delete and rename are refused");
  Expect(!Access::ActionDisabledReason(fixture.flow.shell, ActionId::DeleteNote).empty(), "and say why");
  Expect(std::filesystem::exists(fixture.Plan()), "and nothing is deleted");
}

}

void RegisterNoteRemindersShellTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NoteRemindersShell/NoReminderStartsNoAlarm", TestNoReminderStartsNoAlarm);
  AddTest(tests, "NoteRemindersShell/TheRowMenuOffersRemindersAboveRename", TestTheRowMenuOffersRemindersAboveRename);
  AddTest(tests, "NoteRemindersShell/TheNoteClockMovedAheadRingsWhatIsDueByThen",
          TestTheNoteClockMovedAheadRingsWhatIsDueByThen);
  AddTest(tests, "NoteRemindersShell/TheAlarmIsSetOnTheWallClockWhateverTheNoteClockSays",
          TestTheAlarmIsSetOnTheWallClockWhateverTheNoteClockSays);
  AddTest(tests, "NoteRemindersShell/ARowShowsItsReminder", TestARowShowsItsReminder);
  AddTest(tests, "NoteRemindersShell/ThePromptPreviewsAndRefuses", TestThePromptPreviewsAndRefuses);
  AddTest(tests, "NoteRemindersShell/FiringMarksTheNoteAndOpeningClearsIt", TestFiringMarksTheNoteAndOpeningClearsIt);
  AddTest(tests, "NoteRemindersShell/OpeningTheNoteFromAnywhereSeesIt", TestOpeningTheNoteFromAnywhereSeesIt);
  AddTest(tests, "NoteRemindersShell/ARestoredNoteTabLeavesItsReminderRinging",
          TestARestoredNoteTabLeavesItsReminderRinging);
  AddTest(tests, "NoteRemindersShell/ANoteWithAReminderIsListedOnce", TestANoteWithAReminderIsListedOnce);
  AddTest(tests, "NoteRemindersShell/ClosingTheToastAcknowledgesIt", TestClosingTheToastAcknowledgesIt);
  AddTest(tests, "NoteRemindersShell/SnoozeFromTheToastKeepsItPending", TestSnoozeFromTheToastKeepsItPending);
  AddTest(tests, "NoteRemindersShell/AnOverdueReminderFiresAtStartup", TestAnOverdueReminderFiresAtStartup);
  AddTest(tests, "NoteRemindersShell/ANarrowRowKeepsTheNameBeforeTheReminder",
          TestANarrowRowKeepsTheNameBeforeTheReminder);
  AddTest(tests, "NoteRemindersShell/AWideRowShowsTheNameAndTheWholeReminder",
          TestAWideRowShowsTheNameAndTheWholeReminder);
  AddTest(tests, "NoteRemindersShell/ACommandTypedInANoteActsOnThatNote", TestACommandTypedInANoteActsOnThatNote);
  AddTest(tests, "NoteRemindersShell/TheSelectedNoteWinsWhileThePlaceHasTheKeyboard",
          TestTheSelectedNoteWinsWhileThePlaceHasTheKeyboard);
  AddTest(tests, "NoteRemindersShell/ARowsMenuActsOnItsRowWhereverTheKeyboardIs",
          TestARowsMenuActsOnItsRowWhereverTheKeyboardIs);
  AddTest(tests, "NoteRemindersShell/ThePaletteActsOnWhatHadTheKeyboard", TestThePaletteActsOnWhatHadTheKeyboard);
  AddTest(tests, "NoteRemindersShell/MovingFromANoteMovesThatNote", TestMovingFromANoteMovesThatNote);
  AddTest(tests, "NoteRemindersShell/DeletingFromANoteDeletesThatNote", TestDeletingFromANoteDeletesThatNote);
  AddTest(tests, "NoteRemindersShell/DeletingFromThePlaceDeletesTheSelectedNote",
          TestDeletingFromThePlaceDeletesTheSelectedNote);
  AddTest(tests, "NoteRemindersShell/DeletingOnARowThatIsNoNoteLeavesTheOpenNote",
          TestDeletingOnARowThatIsNoNoteLeavesTheOpenNote);
  AddTest(tests, "NoteRemindersShell/DeletingWithNoNoteInSightIsRefused", TestDeletingWithNoNoteInSightIsRefused);
}

}

#include "TestRunner.h"
#include "TestSupport.h"

#include "workspace/services/NoteReminderService.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using workspace::NoteReminderService;
using workspace::NotificationService;
using workspace::PersistedNoteReminder;
using workspace::PersistedNoteRemindersState;
namespace notes = project::notes;

const std::filesystem::path kRoot = "/home/u/.local/share/microide/notes";
const std::filesystem::path kPlan = kRoot / "General" / "plan.md";
const std::filesystem::path kTodo = kRoot / "app" / "todo.md";

struct Harness {
  std::int64_t now = 1'800'000'000;
  std::vector<std::optional<std::int64_t>> armed;
  std::vector<NotificationService::Request> toasts;
  std::vector<std::string> dismissed;
  std::vector<NoteReminderService::DesktopNotice> desktop;
  std::vector<PersistedNoteRemindersState> saved;
  int changed = 0;
  NoteReminderService service{kRoot, NoteReminderService::Operations{
                                         .now = [this] { return now; },
                                         .arm = [this](std::optional<std::int64_t> due) { armed.push_back(due); },
                                         .notify = [this](NotificationService::Request r) { toasts.push_back(r); },
                                         .dismiss = [this](std::string_view key) { dismissed.emplace_back(key); },
                                         .notify_desktop =
                                             [this](NoteReminderService::DesktopNotice notice) {
                                               desktop.push_back(std::move(notice));
                                             },
                                         .save = [this](const PersistedNoteRemindersState& s) { saved.push_back(s); },
                                         .changed = [this] { ++changed; },
                                     }};
};

notes::ReminderRepeat Daily() { return notes::ReminderRepeat{}; }

void TestSetReplaceAndRemove() {
  Harness h;
  Expect(h.service.Empty() && h.armed.empty(), "a new service arms nothing");
  (void)h.service.Set(kPlan, {.due = h.now + 600});
  const PersistedNoteReminder* plan = h.service.Find(kPlan);
  Expect(plan != nullptr && plan->note == "General/plan.md" && plan->due == h.now + 600 && !plan->repeat,
         "set stores the note relative to the notes root");
  Expect(h.armed.size() == 1 && h.armed.back() == h.now + 600, "the alarm is armed to the due time");
  Expect(h.saved.size() == 1 && h.saved.back().reminders.size() == 1, "set saves");
  (void)h.service.Set(kPlan, {.due = h.now + 60, .repeat = Daily()});
  Expect(h.service.Reminders().size() == 1 && h.service.Find(kPlan)->due == h.now + 60 &&
             h.service.Find(kPlan)->repeat == Daily(),
         "a second reminder on the same note replaces the first");
  Expect(h.armed.back() == h.now + 60, "the alarm follows the earliest due");
  (void)h.service.Set(kTodo, {.due = h.now + 30});
  Expect(h.armed.back() == h.now + 30, "a sooner reminder elsewhere re-arms the alarm");
  Expect(h.service.Remove(kTodo) && h.armed.back() == h.now + 60, "removing the soonest re-arms to the next");
  Expect(h.service.Remove(kPlan) && h.service.Empty(), "removing the last reminder empties the table");
  Expect(h.armed.back() == std::nullopt, "and disarms the alarm");
  Expect(!h.service.Remove(kPlan), "removing what is not there reports nothing removed");
  Expect(!h.service.Set(kRoot.parent_path() / "elsewhere.md", {.due = h.now + 60}) &&
             !h.service.Set(kRoot / "General" / "image.png", {.due = h.now + 60}) &&
             !h.service.Set(kPlan, {.due = 0}) &&
             !h.service.Set(kPlan, {.due = h.now + 60, .repeat = notes::ReminderRepeat{.weekdays = 0}}),
         "a path outside the notes, a non-note, no time or an invalid repeat is refused");
  Expect(h.service.Empty(), "and sets nothing");
}

void TestASpentWakeBeforeTheDueSecondRearms() {
  Harness h;
  const std::int64_t due = h.now + 60;
  (void)h.service.Set(kPlan, {.due = due});
  const std::size_t arms = h.armed.size();
  h.now = due - 1;
  h.service.FireDue();
  Expect(h.toasts.empty(), "a wake one second early fires nothing");
  Expect(h.armed.size() == arms + 1 && h.armed.back() == due, "and arms the spent timer for the same due again");
  h.now = due;
  h.service.FireDue();
  Expect(h.toasts.size() == 1, "at the due second it fires once");
}

void TestTheCapIsReported() {
  Harness h;
  for (std::size_t i = 0; i < workspace::kMaxPersistedNoteReminders; ++i) {
    Expect(h.service.Set(kRoot / "General" / ("n" + std::to_string(i) + ".md"), {.due = h.now + 60}),
           "a reminder below the cap is set");
  }
  Expect(h.service.Remind(kPlan, "1h") == workspace::kTooManyNoteReminders, "a reminder past the cap is refused");
  Expect(h.service.Remind(kRoot / "General" / "n0.md", "2h").empty(), "replacing an existing one is not");
  Expect(h.service.Remind(kPlan, "whenever") == notes::DescribeWhenRefusal(notes::WhenRefusal::Unreadable),
         "an unreadable time says so");
}

void TestFireOneShot() {
  Harness h;
  (void)h.service.Set(kPlan, {.due = h.now + 60});
  h.now += 59;
  h.service.FireDue();
  Expect(h.toasts.empty() && h.service.UnseenCount() == 0, "nothing fires before it is due");
  h.now += 1;
  const int changes = h.changed;
  h.service.FireDue();
  const PersistedNoteReminder* plan = h.service.Find(kPlan);
  Expect(plan != nullptr && plan->unseen && plan->due == 0, "a fired one-shot stays as an unseen mark only");
  Expect(h.service.UnseenCount() == 1 && h.changed > changes, "the unseen count rises and the rows change");
  Expect(h.armed.back() == std::nullopt, "nothing is left to arm");
  Expect(h.toasts.size() == 1, "one toast");
  const NotificationService::Request& toast = h.toasts.back();
  Expect(toast.sticky && toast.key == "note.reminder:General/plan.md" && toast.message == "Reminder: plan",
         [&] { return "a sticky toast keyed by the note names it on time, got '" + toast.message + "'"; });
  Expect(toast.actions.size() == 2 && toast.actions[0].label == "Snooze 15 min" &&
             toast.actions[0].id == workspace::ActionId::SnoozeNoteReminder && toast.actions[1].label == "Open Note" &&
             toast.actions[1].id == workspace::ActionId::OpenNote && toast.actions[1].args == std::vector{kPlan.string()},
         "the toast offers Snooze and Open Note for this note");
  Expect(toast.on_dismiss.has_value() && toast.on_dismiss->id == workspace::ActionId::AcknowledgeNoteReminder,
         "dismissing the toast acknowledges the reminder");
  Expect(h.desktop.size() == 1 && h.desktop.back().note == kPlan && h.desktop.back().summary == "Reminder: plan",
         "and one desktop notification names the note");
  h.service.FireDue();
  Expect(h.toasts.size() == 1, "a fired reminder does not fire again");
  Expect(h.service.MarkSeen(kPlan) && h.service.Empty() && h.service.UnseenCount() == 0,
         "seeing a fired one-shot forgets it");
  Expect(h.dismissed.back() == "note.reminder:General/plan.md", "and closes its toast");
  Expect(!h.service.MarkSeen(kPlan), "seeing it twice changes nothing");
}

void TestFireRecurringKeepsTheSchedule() {
  ScopedEnvVar tz("TZ", "UTC0");
  tzset();
  Harness h;
  const std::int64_t first = notes::NextReminderOccurrence(Daily(), h.now);
  (void)h.service.Set(kPlan, {.due = first, .repeat = Daily()});
  h.now = first;
  h.service.FireDue();
  const PersistedNoteReminder* plan = h.service.Find(kPlan);
  Expect(plan != nullptr && plan->unseen && plan->repeat == Daily() && plan->due == first + 24 * 3600,
         "a recurring reminder re-arms to its next occurrence when it fires");
  Expect(h.armed.back() == first + 24 * 3600, "the alarm follows it");
  Expect(h.service.MarkSeen(kPlan) && h.service.Find(kPlan) != nullptr && !h.service.Find(kPlan)->unseen,
         "seeing a recurring reminder keeps its schedule");
}

void TestOverdueOnRestoreFiresOnce() {
  ScopedEnvVar tz("TZ", "UTC0");
  tzset();
  Harness h;
  const std::int64_t missed = notes::NextReminderOccurrence(Daily(), h.now - 4 * 24 * 3600);
  h.service.Restore(PersistedNoteRemindersState{
      .reminders = {PersistedNoteReminder{.note = "General/plan.md", .due = missed, .repeat = Daily()},
                    PersistedNoteReminder{.note = "app/todo.md", .due = h.now - 2},
                    PersistedNoteReminder{.note = "General/later.md", .due = h.now + 3600},
                    PersistedNoteReminder{.note = "../escape.md", .due = h.now - 10}}});
  Expect(h.toasts.size() == 2 && h.desktop.size() == 2, "each overdue reminder fires once at restore");
  Expect(h.toasts[0].message.starts_with("Reminder: plan, was due ") &&
             h.toasts[1].message.starts_with("Reminder: todo, was due "),
         [&] { return "a reminder due while the app was closed says when, however late, got '" +
                      h.toasts[1].message + "'"; });
  const PersistedNoteReminder* plan = h.service.Find(kPlan);
  Expect(plan != nullptr && plan->due == notes::NextReminderOccurrence(Daily(), h.now),
         "a recurring reminder that missed several occurrences re-arms to the coming one");
  Expect(h.service.Find(kRoot / "General" / "later.md")->due == h.now + 3600 && h.armed.back() == h.now + 3600,
         "a reminder still ahead stays armed; the alarm takes the earliest");
  Expect(h.service.Reminders().size() == 3, "an entry outside the notes root is dropped");
  Expect(h.service.UnseenCount() == 2, "both fired reminders are unseen");
}

void TestRestoreWithNothingDueArmsOnlyWhatIsPending() {
  Harness h;
  h.service.Restore(PersistedNoteRemindersState{});
  Expect(h.armed.empty() && h.saved.empty() && h.toasts.empty(), "an empty table arms and saves nothing");
  h.service.Restore(PersistedNoteRemindersState{
      .reminders = {PersistedNoteReminder{.note = "General/plan.md", .unseen = true}}});
  Expect(h.armed.empty() && h.toasts.empty() && h.service.UnseenCount() == 1,
         "an unseen mark restores without a toast or an alarm");
}

void TestSnoozeDelaysOnlyTheCurrentOccurrence() {
  ScopedEnvVar tz("TZ", "UTC0");
  tzset();
  Harness h;
  const std::int64_t first = notes::NextReminderOccurrence(Daily(), h.now);
  (void)h.service.Set(kPlan, {.due = first, .repeat = Daily()});
  Expect(!h.service.Snooze(kPlan), "a reminder that has not fired cannot be snoozed");
  h.now = first;
  h.service.FireDue();
  h.now += 5;
  Expect(h.service.Snooze(kPlan), "a fired reminder snoozes");
  const PersistedNoteReminder* plan = h.service.Find(kPlan);
  Expect(plan->due == h.now + notes::kReminderSnoozeSeconds && plan->repeat == Daily() && !plan->unseen,
         "snooze delays the occurrence by 15 minutes and keeps the schedule");
  Expect(h.dismissed.back() == "note.reminder:General/plan.md", "snoozing closes the toast");
  h.now = plan->due;
  h.service.FireDue();
  Expect(h.service.Find(kPlan)->due == first + 24 * 3600, "after the snooze fires the schedule continues");

  (void)h.service.Set(kTodo, {.due = h.now + 10});
  h.now += 10;
  h.service.FireDue();
  Expect(h.service.Snooze(kTodo) && h.service.Find(kTodo)->due == h.now + notes::kReminderSnoozeSeconds &&
             !h.service.Find(kTodo)->repeat,
         "a one-shot snoozes back into a pending one-shot");
}

void TestRenameAndDeleteFollowTheNote() {
  Harness h;
  (void)h.service.Set(kPlan, {.due = h.now + 60});
  const std::filesystem::path renamed = kRoot / "General" / "roadmap.md";
  h.service.FollowRename(kPlan, renamed);
  Expect(h.service.Find(kPlan) == nullptr && h.service.Find(renamed) != nullptr &&
             h.service.Find(renamed)->due == h.now + 60,
         "a rename carries the reminder to the new name");
  (void)h.service.Set(kTodo, {.due = h.now + 30});
  h.service.FollowRename(renamed, kTodo);
  Expect(h.service.Reminders().size() == 1 && h.service.Find(kTodo)->due == h.now + 60,
         "renaming onto a note with a reminder keeps the renamed note's");
  h.service.Forget(kTodo);
  Expect(h.service.Empty() && h.armed.back() == std::nullopt, "deleting the note forgets its reminder");
  const std::size_t saves = h.saved.size();
  h.service.Forget(kPlan);
  h.service.FollowRename(kPlan, renamed);
  Expect(h.saved.size() == saves, "following a note without a reminder saves nothing");
}

void TestRenameAndDeleteOfAFolderFollowItsNotes() {
  Harness h;
  const std::filesystem::path nested = kRoot / "Work" / "Clients" / "acme.md";
  const std::filesystem::path other = kRoot / "Workshop" / "plan.md";
  (void)h.service.Set(nested, {.due = h.now + 60});
  (void)h.service.Set(other, {.due = h.now + 90});
  h.service.FollowRename(kRoot / "Work", kRoot / "Job");
  Expect(h.service.Find(nested) == nullptr && h.service.Find(kRoot / "Job" / "Clients" / "acme.md") != nullptr &&
             h.service.Find(kRoot / "Job" / "Clients" / "acme.md")->due == h.now + 60,
         "renaming a folder carries the reminders of the notes inside it at any depth");
  Expect(h.service.Find(other) != nullptr, "a folder whose name only starts the same is not touched");
  h.service.FollowRename(kRoot / "Job" / "Clients", kRoot / "Archive" / "Clients");
  Expect(h.service.Find(kRoot / "Archive" / "Clients" / "acme.md") != nullptr, "a moved folder carries them too");
  h.service.Forget(kRoot / "Archive");
  Expect(h.service.Reminders().size() == 1 && h.service.Find(other) != nullptr,
         "deleting a folder forgets the reminders of the notes inside it, and only those");
}

}

void RegisterNoteReminderServiceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NoteReminderService/RenameAndDeleteOfAFolderFollowItsNotes",
          TestRenameAndDeleteOfAFolderFollowItsNotes);
  AddTest(tests, "NoteReminderService/SetReplaceAndRemove", TestSetReplaceAndRemove);
  AddTest(tests, "NoteReminderService/FireOneShot", TestFireOneShot);
  AddTest(tests, "NoteReminderService/ASpentWakeBeforeTheDueSecondRearms", TestASpentWakeBeforeTheDueSecondRearms);
  AddTest(tests, "NoteReminderService/TheCapIsReported", TestTheCapIsReported);
  AddTest(tests, "NoteReminderService/FireRecurringKeepsTheSchedule", TestFireRecurringKeepsTheSchedule);
  AddTest(tests, "NoteReminderService/OverdueOnRestoreFiresOnce", TestOverdueOnRestoreFiresOnce);
  AddTest(tests, "NoteReminderService/RestoreWithNothingDueArmsOnlyWhatIsPending",
          TestRestoreWithNothingDueArmsOnlyWhatIsPending);
  AddTest(tests, "NoteReminderService/SnoozeDelaysOnlyTheCurrentOccurrence", TestSnoozeDelaysOnlyTheCurrentOccurrence);
  AddTest(tests, "NoteReminderService/RenameAndDeleteFollowTheNote", TestRenameAndDeleteFollowTheNote);
}

}

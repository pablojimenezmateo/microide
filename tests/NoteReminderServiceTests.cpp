#include "TestRunner.h"
#include "TestSupport.h"

#include "workspace/services/NoteReminderService.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using workspace::NoteReminderService;
using workspace::NotificationService;
using Reminder = workspace::NoteReminderService::Reminder;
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
  std::map<std::string, notes::ReminderRecord> files;
  std::size_t stores = 0;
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
                                         .store =
                                             [this](std::string note, std::optional<notes::ReminderRecord> record) {
                                               ++stores;
                                               if (record.has_value()) {
                                                 files[note] = *record;
                                               } else {
                                                 files.erase(note);
                                               }
                                             },
                                         .changed = [this] { ++changed; },
                                     }};
};

notes::ReminderRepeat Daily() { return notes::ReminderRepeat{}; }

std::vector<notes::ReminderFile> Files(const std::vector<Reminder>& reminders) {
  std::vector<notes::ReminderFile> files;
  for (const Reminder& reminder : reminders) {
    files.push_back(notes::ReminderFile{.note = reminder.note, .record = NoteReminderService::RecordOf(reminder)});
  }
  return files;
}

void TestSetReplaceAndRemove() {
  Harness h;
  Expect(h.service.Empty() && h.armed.empty(), "a new service arms nothing");
  (void)h.service.Set(kPlan, {.due = h.now + 600});
  const Reminder* plan = h.service.Find(kPlan);
  Expect(plan != nullptr && plan->note == "General/plan.md" && plan->due == h.now + 600 && !plan->repeat,
         "set stores the note relative to the notes root");
  Expect(h.armed.size() == 1 && h.armed.back() == h.now + 600, "the alarm is armed to the due time");
  Expect(h.stores == 1 && h.files.size() == 1 && h.files.contains("General/plan.md"), "set saves");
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
  for (std::size_t i = 0; i < notes::kMaxReminderFiles; ++i) {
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
  const Reminder* plan = h.service.Find(kPlan);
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
  const Reminder* plan = h.service.Find(kPlan);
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
  h.service.Restore(Files({Reminder{.note = "General/plan.md", .due = missed, .repeat = Daily()},
                           Reminder{.note = "app/todo.md", .due = h.now - 2},
                           Reminder{.note = "General/later.md", .due = h.now + 3600},
                           Reminder{.note = "../escape.md", .due = h.now - 10}}));
  Expect(h.toasts.size() == 2 && h.desktop.size() == 2, "each overdue reminder fires once at restore");
  Expect(h.toasts[0].message.starts_with("Reminder: plan, was due ") &&
             h.toasts[1].message.starts_with("Reminder: todo, was due "),
         [&] { return "a reminder due while the app was closed says when, however late, got '" +
                      h.toasts[1].message + "'"; });
  const Reminder* plan = h.service.Find(kPlan);
  Expect(plan != nullptr && plan->due == notes::NextReminderOccurrence(Daily(), h.now),
         "a recurring reminder that missed several occurrences re-arms to the coming one");
  Expect(h.service.Find(kRoot / "General" / "later.md")->due == h.now + 3600 && h.armed.back() == h.now + 3600,
         "a reminder still ahead stays armed; the alarm takes the earliest");
  Expect(h.service.Reminders().size() == 3, "an entry outside the notes root is dropped");
  Expect(h.service.UnseenCount() == 2, "both fired reminders are unseen");
}

void TestRestoreWithNothingDueArmsOnlyWhatIsPending() {
  Harness h;
  h.service.Restore({});
  Expect(h.armed.empty() && h.stores == 0 && h.toasts.empty(), "an empty table arms and saves nothing");
  h.service.Restore(Files({Reminder{.note = "General/plan.md", .unseen = true}}));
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
  const Reminder* plan = h.service.Find(kPlan);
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
  const std::size_t saves = h.stores;
  h.service.Forget(kPlan);
  h.service.FollowRename(kPlan, renamed);
  Expect(h.stores == saves, "following a note without a reminder saves nothing");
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

void TestAReminderSetElsewhereIsArmedHereWithoutWritingBack() {
  Harness h;
  h.service.Pulled("General/plan.md", notes::ReminderRecord{.due = h.now + 600, .changed = h.now});
  const Reminder* plan = h.service.Find(kPlan);
  Expect(plan != nullptr && plan->due == h.now + 600 && h.armed.back() == h.now + 600 && h.changed == 1,
         "a reminder pulled from another machine is pending here and arms the alarm");
  Expect(h.stores == 0, "a pulled reminder is not written back");
  const int changes = h.changed;
  h.service.Pulled("General/plan.md", notes::ReminderRecord{.due = h.now + 600, .changed = h.now});
  Expect(h.changed == changes, "the same reminder pulled again changes nothing");
  h.now += 600;
  h.service.FireDue();
  Expect(h.toasts.size() == 1, "it rings here from this machine's clock");
}

void TestAReminderSeenElsewhereIsSeenHere() {
  Harness h;
  (void)h.service.Set(kPlan, {.due = h.now - 1});
  h.service.FireDue();
  Expect(h.toasts.size() == 1 && h.service.UnseenCount() == 1, "the reminder rang here");
  const std::size_t stores = h.stores;
  h.service.Pulled("General/plan.md", std::nullopt);
  Expect(h.service.Find(kPlan) == nullptr && h.service.UnseenCount() == 0 &&
             h.dismissed.back() == NoteReminderService::NotificationKey("General/plan.md"),
         "opened on the other machine, its toast closes here and its dot and count go");
  Expect(h.stores == stores, "and nothing is written back");

  (void)h.service.Set(kTodo, {.due = h.now - 1, .repeat = Daily()});
  h.service.FireDue();
  const Reminder rung = *h.service.Find(kTodo);
  h.service.Pulled("app/todo.md",
                   notes::ReminderRecord{.due = rung.due, .repeat = rung.repeat, .unseen = false, .changed = h.now + 5});
  Expect(h.service.UnseenCount() == 0 && h.service.Find(kTodo)->due == rung.due &&
             h.dismissed.back() == NoteReminderService::NotificationKey("app/todo.md"),
         "a recurring reminder seen elsewhere is seen here and keeps its next occurrence");
}

void TestAReminderSnoozedElsewhereFollowsTheSnooze() {
  Harness h;
  (void)h.service.Set(kPlan, {.due = h.now - 1});
  h.service.FireDue();
  const std::int64_t snoozed = h.now + notes::kReminderSnoozeSeconds;
  h.service.Pulled("General/plan.md", notes::ReminderRecord{.due = snoozed, .changed = h.now});
  Expect(h.service.UnseenCount() == 0 && h.armed.back() == snoozed &&
             h.dismissed.back() == NoteReminderService::NotificationKey("General/plan.md"),
         "snoozed on the other machine, the toast closes here and the alarm moves to the snooze");
  h.now = snoozed;
  h.service.FireDue();
  Expect(h.toasts.size() == 2, "and it rings once more here when the snooze ends");
}

void TestAMoveMadeElsewhereBeforeThisRingReplacesIt() {
  Harness h;
  (void)h.service.Set(kPlan, {.due = h.now - 1});
  h.service.FireDue();
  const std::size_t stores = h.stores;
  const std::int64_t moved_to = h.now + 900;
  h.service.Pulled("General/plan.md", notes::ReminderRecord{.due = moved_to, .changed = h.now - 500});
  Expect(h.service.UnseenCount() == 0 && h.armed.back() == moved_to &&
             h.dismissed.back() == NoteReminderService::NotificationKey("General/plan.md") && h.stores == stores,
         "a move made elsewhere before this machine rang the old time closes the toast, re-arms for the new time "
         "and is not written back, though its change time is older than the ring");
  h.now = moved_to;
  h.service.FireDue();
  Expect(h.toasts.size() == 2 && h.service.UnseenCount() == 1, "and it rings at the new time");
}

void TestARingPulledBeforeThisMachineRangRingsOnce() {
  Harness h;
  (void)h.service.Set(kPlan, {.due = h.now + 5});
  h.service.Pulled("General/plan.md", notes::ReminderRecord{.due = 0, .unseen = true, .changed = h.now + 5});
  Expect(h.toasts.size() == 1 && h.desktop.size() == 1 && h.service.UnseenCount() == 1,
         "a ring that arrives from a machine whose clock got there first rings here");
  h.now += 5;
  h.service.FireDue();
  Expect(h.toasts.size() == 1, "this machine's own alarm does not ring it a second time");
}

void TestWithSyncOnAnOverdueReminderWaitsForTheFirstSync() {
  Harness h;
  h.service.Restore(Files({Reminder{.note = "General/plan.md", .due = h.now - 600},
                           Reminder{.note = "app/todo.md", .due = h.now + 60}}),
                    NoteReminderService::LaunchRings::AfterFirstSync);
  Expect(h.service.HoldsLaunchRings() && h.toasts.empty() && h.armed.back() == h.now + 60,
         "an overdue reminder does not ring before the first sync, and the alarm waits for the next one ahead");
  h.now += 60;
  h.service.FireDue();
  Expect(h.toasts.size() == 1 && h.toasts.back().key == NoteReminderService::NotificationKey("app/todo.md"),
         "a reminder due after the start rings on time while the overdue one waits");
  h.service.RingHeldLaunch(Files({Reminder{.note = "General/plan.md", .due = h.now - 660}}));
  Expect(!h.service.HoldsLaunchRings() && h.toasts.size() == 2 &&
             h.toasts.back().message.starts_with("Reminder: plan, was due "),
         "after the first sync the overdue reminder still on disk rings, saying when it was due");
}

void TestAReminderSeenElsewhereWhileOffDoesNotRingAfterTheFirstSync() {
  Harness h;
  h.service.Restore(Files({Reminder{.note = "General/plan.md", .due = h.now - 600}}),
                    NoteReminderService::LaunchRings::AfterFirstSync);
  h.service.RingHeldLaunch({});
  Expect(h.toasts.empty() && h.desktop.empty() && h.service.Empty() && h.stores == 0,
         "a reminder the first sync removed does not ring and is not written back");
}

void TestRestoringNothingAsksForNoFrame() {
  Harness h;
  h.service.Restore({});
  Expect(h.changed == 0, "a start with no reminder files changes nothing on screen, so it asks for no frame");
  h.service.Restore(Files({Reminder{.note = "General/plan.md", .due = h.now + 600}}));
  Expect(h.changed == 1, "a restored reminder shows its dot");
}

void TestWithNothingOverdueNothingIsHeld() {
  Harness h;
  h.service.Restore(Files({Reminder{.note = "General/plan.md", .due = h.now + 600}}),
                    NoteReminderService::LaunchRings::AfterFirstSync);
  Expect(!h.service.HoldsLaunchRings() && h.armed.back() == h.now + 600, "only an overdue reminder waits");
}

void RegisterNoteReminderServiceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NoteReminderService/WithSyncOnAnOverdueReminderWaitsForTheFirstSync",
          TestWithSyncOnAnOverdueReminderWaitsForTheFirstSync);
  AddTest(tests, "NoteReminderService/AReminderSeenElsewhereWhileOffDoesNotRingAfterTheFirstSync",
          TestAReminderSeenElsewhereWhileOffDoesNotRingAfterTheFirstSync);
  AddTest(tests, "NoteReminderService/WithNothingOverdueNothingIsHeld", TestWithNothingOverdueNothingIsHeld);
  AddTest(tests, "NoteReminderService/RestoringNothingAsksForNoFrame", TestRestoringNothingAsksForNoFrame);
  AddTest(tests, "NoteReminderService/AMoveMadeElsewhereBeforeThisRingReplacesIt",
          TestAMoveMadeElsewhereBeforeThisRingReplacesIt);
  AddTest(tests, "NoteReminderService/AReminderSetElsewhereIsArmedHereWithoutWritingBack",
          TestAReminderSetElsewhereIsArmedHereWithoutWritingBack);
  AddTest(tests, "NoteReminderService/AReminderSeenElsewhereIsSeenHere", TestAReminderSeenElsewhereIsSeenHere);
  AddTest(tests, "NoteReminderService/AReminderSnoozedElsewhereFollowsTheSnooze",
          TestAReminderSnoozedElsewhereFollowsTheSnooze);
  AddTest(tests, "NoteReminderService/ARingPulledBeforeThisMachineRangRingsOnce",
          TestARingPulledBeforeThisMachineRangRingsOnce);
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

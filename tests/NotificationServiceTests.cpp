#include "TestSupport.h"
#include "TestSupportSdl.h"

#include "support/RetainedRedraw.h"
#include "support/SoftwareCanvas.h"

#include "render/SurfacePrimitives.h"
#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/WorkspaceContext.h"
#include "workspace/render/NotificationLayout.h"
#include "workspace/render/NotificationToastPaint.h"
#include "workspace/render/PreparedFrameState.h"
#include "workspace/render/RenderViewModelBuilder.h"
#include "workspace/services/NotificationService.h"

#include <memory>
#include <optional>

#include <limits>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::NotificationService;

void TestNotificationServiceExpiresAfterDuration() {
  NotificationService service;
  service.Show(NotificationService::Tone::Info, "hello", 1000);
  Expect(service.Active().size() == 1, "showing a notification should make it active");
  Expect(service.Active().front().expiry_ms == 1000 + NotificationService::DurationMs(),
         "expiry should be now + duration");

  Expect(!service.ExpireDue(1000 + NotificationService::DurationMs() - 1),
         "a not-yet-expired notification must not be removed");
  Expect(service.NextExpiryDelayMs(1000).value_or(0) == NotificationService::DurationMs(),
         "next-expiry delay should equal the remaining lifetime");

  Expect(service.ExpireDue(1000 + NotificationService::DurationMs()),
         "an expired notification should be removed and report a change");
  Expect(service.Empty(), "no notifications should remain after expiry");
  Expect(!service.NextExpiryDelayMs(0).has_value(),
         "an empty service should report no scheduled wake");
}

void TestNotificationServiceInfoWithoutActionsExpiresAfterFourSeconds() {
  NotificationService service;
  service.Show(NotificationService::Tone::Info, "Pushed to remote", 0);
  Expect(!service.ExpireDue(3999), "an info row is still there just before 4 s");
  Expect(service.ExpireDue(4000), "an info row without actions dismisses itself after 4 s");

  service.Show({.tone = NotificationService::Tone::Error,
                .message = "Push failed",
                .actions = {microide::workspace::DetailsAction("git.operation")}},
               0);
  Expect(!service.ExpireDue(4000), "a row with Details outlives the 4 s info timeout");
}

void TestNotificationServiceRemembersRecentPostings() {
  microide::workspace::NotificationService service;
  using Tone = microide::workspace::NotificationService::Tone;
  service.Show({.tone = Tone::Warning, .key = "link", .message = "Reconnecting", .sticky = true}, 0);
  service.Show({.tone = Tone::Info, .key = "link", .message = "Connected", .sticky = true}, 0);
  (void)service.DismissKey("link");
  Expect(service.Active().empty(), "the row is gone");
  Expect(service.Recent().size() == 2 && service.Recent()[0].row.message == "Reconnecting" &&
             service.Recent()[1].row.message == "Connected" && service.Recent()[0].seq == 1 &&
             service.Recent()[1].seq == 2,
         "both postings of the keyed row are remembered, oldest first");
  for (std::size_t i = 0; i < 2 * microide::workspace::NotificationService::kRecentCapacity; ++i) {
    service.Show(Tone::Info, "toast " + std::to_string(i), 0);
  }
  Expect(service.Recent().size() == microide::workspace::NotificationService::kRecentCapacity &&
             service.Recent().back().seq == 2 + 2 * microide::workspace::NotificationService::kRecentCapacity &&
             service.Recent().back().row.message ==
                 "toast " + std::to_string(2 * microide::workspace::NotificationService::kRecentCapacity - 1),
         "the memory is bounded and keeps the newest");
}

void TestARepeatedToastIsRememberedAsPostedAgain() {
  NotificationService service;
  using Tone = NotificationService::Tone;
  service.Show(Tone::Info, "Loaded 2 plugins", 0);
  service.Show(Tone::Info, "Loaded 2 plugins", 100);
  Expect(service.Active().size() == 1, "the same words are one toast");
  Expect(service.Recent().size() == 2 && service.Recent().back().seq == 2 &&
             service.Recent().back().row.message == "Loaded 2 plugins",
         "and both postings are remembered");
}

void TestNotificationServiceShowReportsPaintedChanges() {
  using Request = NotificationService::Request;
  NotificationService service;
  const auto row = [](std::string message, std::vector<workspace::NotificationAction> actions = {}) {
    return Request{.tone = NotificationService::Tone::Warning,
                   .key = "remote.conflict.a",
                   .message = std::move(message),
                   .sticky = true,
                   .actions = std::move(actions)};
  };
  const workspace::NotificationAction keep{.label = "Keep Local",
                                           .id = workspace::ActionId::RemoteResolveConflict,
                                           .args = {"/m/a", "local"}};
  Expect(service.Show(row("a changed locally and on h", {keep}), 0), "a new row paints");
  Expect(!service.Show(row("a changed locally and on h", {keep}), 10), "the same row again paints nothing");
  Expect(service.Show(row("a changed locally and on h (2)", {keep}), 20), "new text paints");
  Expect(service.Show(row("a changed locally and on h (2)"), 30), "a removed button paints");
  Expect(service.Show(Request{.tone = NotificationService::Tone::Info, .message = "hi"}, 40),
         "a new anonymous row paints");
  Expect(!service.Show(Request{.tone = NotificationService::Tone::Info, .message = "hi"}, 50),
         "an anonymous repeat refreshes the one shown and paints nothing");
  Expect(service.Active().size() == 2, "and nothing stacked");
}

void TestNotificationServiceDelayClampsToZeroWhenDue() {
  NotificationService service;
  service.Show(NotificationService::Tone::Warning, "warn", 0);
  Expect(service.NextExpiryDelayMs(NotificationService::DurationMs() + 5) == 0,
         "an overdue notification should report a zero (immediate) wake delay");
}

void TestNotificationServiceDropsOldestBeyondMax() {
  NotificationService service;
  for (std::size_t i = 0; i < NotificationService::MaxVisible() + 2; ++i) {
    service.Show(NotificationService::Tone::Info, "n" + std::to_string(i), 0);
  }
  Expect(service.Active().size() == NotificationService::MaxVisible(),
         "the queue should cap at MaxVisible entries");
  Expect(service.Active().front().message == "n2",
         "the two oldest notifications should have been dropped");
  Expect(service.Active().back().message ==
             "n" + std::to_string(NotificationService::MaxVisible() + 1),
         "the newest notification should be retained at the back");
}

void TestNotificationServiceExpirySaturatesNearMax() {
  NotificationService service;
  const std::uint64_t near_max = std::numeric_limits<std::uint64_t>::max() - 1;
  service.Show(NotificationService::Tone::Info, "late", near_max);
  Expect(service.Active().size() == 1, "notification shown near clock max stays active");
  Expect(service.Active().front().expiry_ms == std::numeric_limits<std::uint64_t>::max(),
         "expiry should saturate at UINT64_MAX rather than wrap");
  Expect(!service.Active().front().sticky,
         "a row posted without a key or progress is never sticky");
  Expect(!service.ExpireDue(near_max),
         "the saturated notification must not be treated as already expired");
}

void TestNotificationServiceCollapsesRepeatedMessage() {
  NotificationService service;
  service.Show(NotificationService::Tone::Warning, "no repo here", 1000);
  service.Show(NotificationService::Tone::Warning, "no repo here", 3000);
  Expect(service.Active().size() == 1, "an identical repeat should not stack a second toast");
  Expect(service.Active().front().expiry_ms == 3000 + NotificationService::DurationMs(),
         "the repeat should refresh the existing toast's expiry");

  service.Show(NotificationService::Tone::Error, "no repo here", 3000);
  Expect(service.Active().size() == 2, "a different tone is a distinct notification");
  service.Show(NotificationService::Tone::Warning, "something else", 3000);
  Expect(service.Active().size() == 3, "different text still stacks");
}

void TestNotificationServiceToneAndEmptyHandling() {
  Expect(NotificationService::ToneFromLevel("error") == NotificationService::Tone::Error,
         "'error' should map to the error tone");
  Expect(NotificationService::ToneFromLevel("warn") == NotificationService::Tone::Warning,
         "'warn' should map to the warning tone");
  Expect(NotificationService::ToneFromLevel("anything") == NotificationService::Tone::Info,
         "unknown levels should fall back to info");

  NotificationService service;
  service.Show(NotificationService::Tone::Info, "", 0);
  Expect(service.Empty(), "empty messages should be ignored");
}

void TestNotificationServiceByteCapsOversizedMessage() {
  NotificationService service;

  service.Show(NotificationService::Tone::Info, "short", 0);
  Expect(service.Active().back().message == "short" && !service.Active().back().truncated,
         "a short message is stored unchanged and not marked truncated");

  const std::string huge(NotificationService::MaxMessageBytes() * 4, 'x');
  service.Show(NotificationService::Tone::Error, huge, 0);
  const auto& capped = service.Active().back();
  Expect(capped.truncated, "an oversized message is flagged truncated");
  Expect(capped.message.size() <= NotificationService::MaxMessageBytes() + 4,
         "the stored message is bounded by the byte cap plus the ellipsis marker");
  Expect(capped.message.size() < huge.size(), "the stored message is shorter than the input");

  std::string accents;
  while (accents.size() <= NotificationService::MaxMessageBytes() * 2) {
    accents += "\xC3\xA9";
  }
  service.Show(NotificationService::Tone::Info, accents, 0);
  const std::string& acc_msg = service.Active().back().message;
  Expect(service.Active().back().truncated, "the accented message is truncated");
  const std::string ellipsis = "…";
  Expect(acc_msg.size() >= ellipsis.size() &&
             acc_msg.compare(acc_msg.size() - ellipsis.size(), ellipsis.size(), ellipsis) == 0,
         "a truncated message ends with the ellipsis marker");
  const std::size_t kept = acc_msg.size() - ellipsis.size();
  Expect(kept % 2 == 0, "truncation kept whole 2-byte codepoints (no split multi-byte sequence)");
}

void TestNotificationToastWidthScalesWithWindow() {
  using microide::workspace::NotificationToastLayoutAt;
  using microide::workspace::NotificationToastTextBudget;
  using microide::workspace::kNotificationToastMargin;
  using microide::workspace::ui::kToastMaxTextWidth;
  using microide::workspace::ui::kToastMinTextWidth;

  Expect(NotificationToastTextBudget(1440.0f) > 320.0f,
         "a wide window should give a toast more room than the old flat cap");
  Expect(NotificationToastTextBudget(320.0f) == kToastMinTextWidth,
         "a narrow window should still get the readable floor");
  Expect(NotificationToastTextBudget(4000.0f) == kToastMaxTextWidth,
         "an ultrawide window must not let one message span the screen");

  for (const float window_width : {320.0f, 1440.0f, 4000.0f}) {
    const SDL_FRect status_bar{0.0f, 700.0f, window_width, 20.0f};
    const auto toast = NotificationToastLayoutAt(
        status_bar, 16.0f, microide::workspace::NotificationStackBottom(status_bar), 100000.0f);
    Expect(toast.rect.x >= 0.0f, "a toast card must not start left of the window");
    Expect(toast.rect.x + toast.rect.w <= window_width - kNotificationToastMargin + 0.01f,
           "a toast card must stay inside the window margin");
    Expect(toast.text.w > 0.0f && toast.text.x + toast.text.w <= toast.rect.x + toast.rect.w,
           "the toast text box must stay inside its card");

    Expect(toast.progress_track.x >= toast.rect.x &&
               toast.progress_track.x + toast.progress_track.w <=
                   toast.rect.x + toast.rect.w + 0.01f,
           "the progress track must stay within the card horizontally");
    Expect(toast.progress_track.y >= toast.rect.y &&
               toast.progress_track.y + toast.progress_track.h <=
                   toast.rect.y + toast.rect.h + 0.01f,
           "the progress track must sit inside the card, not below it");
    Expect(toast.progress_track.h > 0.0f, "the progress track must be drawable");
  }

  const SDL_FRect status_bar{0.0f, 700.0f, 1280.0f, 20.0f};
  const auto plain = NotificationToastLayoutAt(
      status_bar, 16.0f, microide::workspace::NotificationStackBottom(status_bar), 300.0f);
  const auto second = NotificationToastLayoutAt(
      status_bar, 16.0f, plain.rect.y - microide::workspace::kNotificationToastGap, 300.0f);
  Expect(second.rect.y < plain.rect.y, "older toasts stack upward from the status bar");
  Expect(second.rect.h == plain.rect.h, "a progress row does not get a taller card");
}


void TestNotificationServiceKeyedRowUpdatesInPlace() {
  NotificationService service;
  service.Show(NotificationService::Tone::Info, "first", 0);
  service.Show(NotificationService::Request{.key = "sync", .message = "41 files changed"}, 0);
  service.Show(NotificationService::Tone::Info, "last", 0);
  Expect(service.Active().size() == 3, "three distinct rows");

  service.Show(NotificationService::Request{.key = "sync", .message = "58 files changed"}, 10);
  Expect(service.Active().size() == 3, "an update replaces rather than stacks");
  Expect(service.Active()[1].message == "58 files changed",
         "the keyed row updates IN PLACE — same stack position, new text");
  Expect(service.Active()[2].message == "last",
         "and the rows around it do not move");

  service.Show(NotificationService::Request{.key = "build", .message = "building"}, 10);
  Expect(service.Active().size() == 4, "a different key is a different row");
}

void TestNotificationServiceStickyRowOutlivesTheTimer() {
  NotificationService service;
  service.Show(NotificationService::Request{
                   .key = "conn", .message = "Disconnected from build-box", .sticky = true},
               0);
  Expect(service.Active().size() == 1 && service.Active().front().sticky,
         "a keyed sticky row is posted sticky");
  Expect(!service.ExpireDue(NotificationService::DurationMs() * 100),
         "a sticky row does not expire on the timer");
  Expect(service.Active().size() == 1, "and is still on screen");
  Expect(!service.NextExpiryDelayMs(0).has_value(),
         "a stack of only sticky rows schedules no wake — there is nothing to expire");

  Expect(service.DismissKey("conn"), "its owner ends it by key");
  Expect(service.Empty(), "and it is gone");
  Expect(!service.DismissKey("conn"), "dismissing it twice is not an error");
}

void TestNotificationServiceKeylessStickyIsRefused() {
  NotificationService service;
  service.Show(NotificationService::Request{.message = "no key", .sticky = true}, 0);
  Expect(service.Active().size() == 1, "the message is still shown");
  Expect(!service.Active().front().sticky, "but not as a row nothing can dismiss");
  Expect(service.ExpireDue(NotificationService::DurationMs() + 1), "it expires normally");
}

void TestNotificationServiceProgressIsStickyAndOutsideTheVisibleCap() {
  NotificationService service;
  service.Show(NotificationService::Request{
                   .key = "sync", .message = "Syncing", .progress = 0.25f},
               0);
  Expect(service.Active().front().sticky, "a progress row is sticky by construction");
  Expect(service.Active().front().progress.has_value() &&
             service.Active().front().progress.value() == 0.25f,
         "and carries its fraction");

  for (std::size_t i = 0; i < NotificationService::MaxVisible() + 2; ++i) {
    service.Show(NotificationService::Tone::Warning, "warning " + std::to_string(i), 0);
  }
  std::size_t transient = 0;
  bool kept_progress = false;
  for (const auto& row : service.Active()) {
    transient += row.sticky ? 0 : 1;
    kept_progress = kept_progress || row.key == "sync";
  }
  Expect(transient == NotificationService::MaxVisible(),
         "transient rows are still capped at MaxVisible");
  Expect(kept_progress, "the sticky progress row survives a burst of warnings");

  service.Show(NotificationService::Request{
                   .key = "sync", .message = "Syncing", .progress = 0.9f},
               0);
  Expect(service.Active().front().progress.value() == 0.9f,
         "and updates its fraction in place");
}

NotificationService::Request StickyRow(NotificationService::Tone tone, const std::string& key) {
  return NotificationService::Request{.tone = tone, .key = key, .message = "state " + key, .sticky = true};
}

std::string ShownKeys(const NotificationService& service) {
  std::string keys;
  for (const auto& row : service.Active()) {
    keys += row.key + " ";
  }
  return keys;
}

void TestNotificationServiceStickyRowsPastTheCapWait() {
  using Tone = NotificationService::Tone;
  NotificationService service;
  for (const std::string key : {"a", "b", "c"}) {
    Expect(service.Show(StickyRow(Tone::Warning, key), 0), key + " is shown");
  }
  Expect(!service.Show(StickyRow(Tone::Warning, "d"), 0), "a fourth changes nothing on the screen");
  service.Show(StickyRow(Tone::Warning, "e"), 0);
  Expect(ShownKeys(service) == "a b c ", "three sticky rows are shown at most: " + ShownKeys(service));
  Expect(service.Waiting().size() == 2 && service.Recent().size() == 5, "the others wait and count as posted");

  service.Show(StickyRow(Tone::Warning, "d"), 0);
  Expect(service.DismissKey("b"), "a row leaves by its key");
  Expect(ShownKeys(service) == "a c d ", "the one that waited longest takes its place: " + ShownKeys(service));
  Expect(!service.DismissKey("e"), "dismissing a waiting row changes nothing on the screen");
  (void)service.DismissByUser(0);
  Expect(ShownKeys(service) == "c d ", "and it does not come up later: " + ShownKeys(service));
}

void TestNotificationServiceAnErrorIsShownBeforeLesserStickyRows() {
  using Tone = NotificationService::Tone;
  NotificationService service;
  service.Show(StickyRow(Tone::Info, "reminder"), 0);
  service.Show(StickyRow(Tone::Error, "sync"), 0);
  service.Show(StickyRow(Tone::Warning, "held"), 0);
  Expect(service.Show(StickyRow(Tone::Error, "save"), 0), "an error is shown with the stack full");
  Expect(ShownKeys(service) == "sync held save ", "in the place of the least serious row: " + ShownKeys(service));
  service.DismissKey("save");
  Expect(ShownKeys(service) == "sync held reminder ", "which comes back after it: " + ShownKeys(service));

  service.Show(StickyRow(Tone::Info, "waits"), 0);
  Expect(service.Waiting().size() == 1, "an equal row waits");
  Expect(service.Show(StickyRow(Tone::Error, "waits"), 0), "a waiting row that becomes an error is shown");
  Expect(ShownKeys(service) == "sync held waits ", ShownKeys(service));
}

void TestNotificationServiceARowInUseKeepsItsPlace() {
  using Tone = NotificationService::Tone;
  NotificationService service;
  for (const std::string key : {"a", "b", "c"}) {
    service.Show(StickyRow(Tone::Info, key), 0);
  }
  service.Focus();
  service.SetHovered(1, std::nullopt, 0);
  service.Show(StickyRow(Tone::Error, "error"), 0);
  Expect(ShownKeys(service) == "b c error ", "neither the focused nor the hovered row moves away: " + ShownKeys(service));
}

void TestNotificationServiceAToastThatTurnsStickyKeepsTheCap() {
  using Tone = NotificationService::Tone;
  NotificationService service;
  for (const std::string key : {"a", "b", "c"}) {
    service.Show(StickyRow(Tone::Warning, key), 0);
  }
  service.Show(NotificationService::Request{.key = "turns", .message = "transient"}, 0);
  service.Show(StickyRow(Tone::Error, "turns"), 0);
  Expect(ShownKeys(service) == "a b turns ", "three sticky rows are shown: " + ShownKeys(service));
  service.Show(StickyRow(Tone::Warning, "late"), 0);
  service.Show(NotificationService::Request{.key = "late", .message = "over"}, 0);
  service.DismissKey("a");
  service.DismissKey("b");
  Expect(ShownKeys(service) == "turns late c ", "a waiting row reposted as a toast is one: " + ShownKeys(service));
}

void TestNotificationServiceActionsAreCappedData() {
  using microide::workspace::ActionId;
  NotificationService service;
  NotificationService::Request request{.message = "formatter failed"};
  request.actions.push_back({.label = "", .id = ActionId::Goto});
  for (int i = 0; i < 5; ++i) {
    request.actions.push_back({.label = "Action " + std::to_string(i), .id = ActionId::Goto,
                               .args = {std::to_string(i)}});
  }
  request.actions[1].label = std::string(200, 'x');
  service.Show(std::move(request), 0);
  const auto& row = service.Active().at(0);
  Expect(row.actions.size() == NotificationService::MaxActions(),
         "a row carries at most MaxActions buttons");
  Expect(row.actions[0].label.size() <= NotificationService::MaxActionLabelBytes() + 3,
         "a long label is byte-capped at ingress");
  Expect(row.actions[1].label == "Action 1" && row.actions[1].args.at(0) == "1",
         "an empty label is dropped and the next action keeps its arguments");
  Expect(row.expiry_ms == NotificationService::ActionDurationMs(),
         "a row with buttons gets the longer lifetime");
  service.Show(NotificationService::Tone::Info, "plain", 0);
  Expect(service.Active().at(1).expiry_ms == NotificationService::DurationMs(),
         "a plain row keeps the short lifetime");
}

void TestNotificationServiceKeyedRowReplacesActionsInPlace() {
  using microide::workspace::ActionId;
  NotificationService service;
  NotificationService::Request first{.key = "remote", .message = "Disconnected", .sticky = true};
  first.actions.push_back({.label = "Reconnect", .id = ActionId::Goto});
  first.actions.push_back({.label = "Show Log", .id = ActionId::Goto});
  service.Show(std::move(first), 0);
  service.Show(NotificationService::Tone::Info, "newer", 0);
  Expect(service.SetHovered(0, 1, 0), "hovering the second button is a visible change");

  NotificationService::Request second{.key = "remote", .message = "Reconnecting", .sticky = true};
  second.actions.push_back({.label = "Cancel", .id = ActionId::Goto});
  service.Show(std::move(second), 5);
  Expect(service.Active().size() == 2, "a repost does not stack");
  Expect(service.Active()[0].message == "Reconnecting" && service.Active()[0].actions.size() == 1 &&
             service.Active()[0].actions[0].label == "Cancel",
         "the keyed row's text and buttons are replaced in place");
  Expect(!service.Active()[0].hovered_action.has_value(),
         "a hovered button that no longer exists stops being hovered");
}

void TestNotificationServiceTakeActionDismissRules() {
  using microide::workspace::ActionId;
  NotificationService service;
  NotificationService::Request transient{.message = "saved unformatted"};
  transient.actions.push_back({.label = "Copy", .id = ActionId::Goto, .keep_open = true});
  transient.actions.push_back({.label = "Show Output", .id = ActionId::Goto, .args = {"7"}});
  service.Show(std::move(transient), 0);

  auto kept = service.TakeAction(0, 0);
  Expect(kept.has_value() && kept->label == "Copy", "the action is returned");
  Expect(service.Active().size() == 1, "a keep_open action leaves the row up");
  auto taken = service.TakeAction(0, 1);
  Expect(taken.has_value() && taken->args.at(0) == "7", "the action carries its arguments");
  Expect(service.Empty(), "a transient row is dismissed after its action runs");
  Expect(!service.TakeAction(0, 0).has_value(), "a stale index resolves to nothing");

  NotificationService::Request sticky{.key = "state", .message = "Offline", .sticky = true};
  sticky.actions.push_back({.label = "Reconnect", .id = ActionId::Goto});
  service.Show(std::move(sticky), 0);
  Expect(service.TakeAction(0, 0).has_value() && service.Active().size() == 1,
         "a sticky row survives its action");
}

void TestNotificationServiceOnlyTheUserDismissalRunsOnDismiss() {
  using microide::workspace::ActionId;
  using microide::workspace::NotificationAction;
  const NotificationAction seen{.label = "Dismiss", .id = ActionId::Goto, .args = {"seen"}};
  const auto post = [&seen](NotificationService& service, std::string key, bool sticky) {
    service.Show(NotificationService::Request{.key = std::move(key), .message = "Reminder", .sticky = sticky,
                                              .on_dismiss = seen},
                 0);
  };

  NotificationService service;
  post(service, "a", true);
  const std::optional<NotificationService::Action> clicked = service.DismissByUser(0);
  Expect(clicked.has_value() && clicked->args == std::vector<std::string>{"seen"} && service.Empty(),
         "closing a row by hand removes it and hands back its dismiss action");
  Expect(!service.DismissByUser(0).has_value(), "a stale index dismisses nothing");

  post(service, "b", true);
  Expect(service.Focus(), "focus the row");
  const NotificationService::FocusKeyResult closed = service.HandleFocusKey(NotificationService::FocusKey::Close);
  Expect(closed.changed && closed.action.has_value() && closed.action->args == std::vector<std::string>{"seen"} &&
             service.Empty(),
         "the close key returns the dismiss action to run");

  post(service, "c", true);
  Expect(service.DismissKey("c") && service.Empty(), "dismissing by key removes the row");
  post(service, "d", false);
  Expect(service.ExpireDue(NotificationService::DurationMs() * 10) && service.Empty(),
         "an unsticky row with a dismiss action still expires");
  post(service, "e", true);
  const std::optional<NotificationService::Action> no_dismiss = service.TakeAction(0, 0);
  Expect(!no_dismiss.has_value() && service.Active().size() == 1, "a row without buttons has no action to take");
  service.Clear();
  Expect(service.Empty(), "clearing drops rows without running anything: the service holds no callback");

  post(service, "f", true);
  service.Show(NotificationService::Request{.key = "f", .message = "Reminder", .sticky = true}, 0);
  Expect(!service.DismissByUser(0).has_value(), "replacing a keyed row replaces its dismiss action too");
}

void TestNotificationServiceHoveredRowDoesNotExpire() {
  NotificationService service;
  service.Show(NotificationService::Tone::Info, "hold me", 0);
  Expect(service.SetHovered(0, std::nullopt, 100), "entering a row is a change");
  Expect(!service.SetHovered(0, std::nullopt, 200), "staying on it is not");
  Expect(!service.ExpireDue(NotificationService::DurationMs() * 10),
         "a hovered row does not expire");
  Expect(!service.NextExpiryDelayMs(0).has_value(), "nothing to wake for while hovered");

  const std::uint64_t left_at = NotificationService::DurationMs() * 10;
  Expect(service.SetHovered(std::nullopt, std::nullopt, left_at), "leaving is a change");
  Expect(!service.ExpireDue(left_at), "leaving an expired row does not remove it at once");
  Expect(service.ExpireDue(left_at + NotificationService::HoverGraceMs()),
         "it expires once the grace period passes");
}

void TestNotificationServiceKeyboardFocus() {
  using microide::workspace::ActionId;
  using FocusKey = NotificationService::FocusKey;
  NotificationService service;
  Expect(!service.Focus(), "an empty stack cannot take focus");
  service.Show(NotificationService::Request{.key = "older", .message = "older", .sticky = true}, 0);
  NotificationService::Request request{.message = "newer"};
  request.actions.push_back({.label = "A", .id = ActionId::Goto, .args = {"1"}});
  request.actions.push_back({.label = "B", .id = ActionId::Goto, .args = {"2"}});
  service.Show(std::move(request), 0);

  Expect(service.Focus() && service.HasFocus(), "focus lands on the stack");
  Expect(service.Active()[1].focused && service.Active()[1].focused_action == std::size_t{1},
         "on the newest row's primary (last) button");
  Expect(!service.ExpireDue(1'000'000) && service.Active().size() == 2,
         "a focused row does not expire");

  Expect(service.HandleFocusKey(FocusKey::Next).changed &&
             service.Active()[1].focused_action == std::size_t{0},
         "Next wraps to the first button");
  Expect(service.HandleFocusKey(FocusKey::Previous).changed &&
             service.Active()[1].focused_action == std::size_t{1},
         "Previous wraps back");
  Expect(!service.HandleFocusKey(FocusKey::Newer).changed, "nothing below the newest row");
  Expect(service.HandleFocusKey(FocusKey::Older).changed && service.Active()[0].focused &&
             !service.Active()[1].focused,
         "Older moves up the stack");
  Expect(!service.HandleFocusKey(FocusKey::Activate).action.has_value(),
         "a row without buttons has nothing to activate");
  Expect(service.HandleFocusKey(FocusKey::Newer).changed, "back down");

  const auto activated = service.HandleFocusKey(FocusKey::Activate);
  Expect(activated.action.has_value() && activated.action->args.at(0) == "2",
         "Enter returns the focused button's action");
  Expect(service.Active().size() == 1 && !service.HasFocus(),
         "the transient row closed behind its action and took the focus with it");

  Expect(service.Focus(), "refocus");
  Expect(service.HandleFocusKey(FocusKey::Close).changed && service.Empty() && !service.HasFocus(),
         "Delete dismisses the focused row");
  service.Show(NotificationService::Tone::Info, "x", 0);
  Expect(service.Focus() && service.HandleFocusKey(FocusKey::Leave).changed && !service.HasFocus() &&
             service.Active().size() == 1,
         "Escape gives focus back and keeps the row");
}

void TestToastActionsArePlainTextActions() {
  EnsureDummySdlVideoInitialized();
  constexpr int kWidth = 900;
  constexpr int kHeight = 240;
  SoftwareCanvas canvas(kWidth, kHeight);
  render::Theme theme = render::MakeDefaultTheme();
  const SDL_Color black{0, 0, 0, 255};
  theme.overlay_background = black;
  theme.text_primary = SDL_Color{255, 255, 255, 255};
  theme.surface_raised = SDL_Color{255, 0, 0, 255};
  theme.border = SDL_Color{0, 255, 0, 255};
  theme.accent = SDL_Color{0, 0, 255, 255};
  render::TextRenderer text;
  text.EnsureInitialized(canvas.renderer(), 1.0f, 1.0f);
  render::FillRect(canvas.renderer(), SDL_FRect{0.0f, 0.0f, kWidth, kHeight}, black);

  NotificationService service;
  Expect(service.Show(NotificationService::Request{
                          .tone = NotificationService::Tone::Warning,
                          .key = "toast.actions",
                          .message = "notes.md changed locally and on the host",
                          .sticky = true,
                          .actions = {NotificationService::Action{.label = "Merge"},
                                      NotificationService::Action{.label = "Keep Local"},
                                      NotificationService::Action{.label = "Take Remote"}},
                      },
                      0),
         "a toast with three actions posts");
  workspace::WorkspaceContext context;
  const auto frame = std::make_unique<workspace::PreparedFrameState>();
  frame->notification_toasts = workspace::RenderViewModelBuilder(context).BuildNotifications(
      service, SDL_FRect{0.0f, 0.0f, static_cast<float>(kWidth), static_cast<float>(kHeight)},
      SDL_FRect{0.0f, static_cast<float>(kHeight) - 20.0f, static_cast<float>(kWidth), 20.0f}, text);
  Expect(frame->notification_toasts.entries.size() == 1 && frame->notification_toasts.entries[0].buttons.size() == 3,
         "the toast lays out its three actions");
  workspace::PaintNotificationToasts(canvas.renderer(), *frame, theme, text);

  const auto& entry = frame->notification_toasts.entries[0];
  const auto any_pixel = [&](const SDL_FRect& rect, bool (*matches)(SDL_Color)) {
    for (int y = static_cast<int>(rect.y); y < static_cast<int>(rect.y + rect.h); ++y) {
      for (int x = static_cast<int>(rect.x); x < static_cast<int>(rect.x + rect.w); ++x) {
        if (matches(canvas.PixelAt(x, y))) {
          return true;
        }
      }
    }
    return false;
  };
  const SDL_FRect inside{entry.layout.rect.x + 2.0f, entry.layout.rect.y + 2.0f, entry.layout.rect.w - 4.0f,
                         entry.layout.rect.h - 4.0f};
  Expect(!any_pixel(inside, [](SDL_Color p) { return p.r == 255 && p.g == 0 && p.b == 0; }),
         "no toast action is a filled button");
  Expect(!any_pixel(inside, [](SDL_Color p) { return p.r == 0 && p.g == 255 && p.b == 0; }),
         "no toast action is a bordered box");
  for (const workspace::NotificationButtonViewModel& button : entry.buttons) {
    Expect(any_pixel(button.rect, [](SDL_Color p) { return p.b > 160 && p.r == 0 && p.g == 0; }),
           "every toast action is a plain text action in the accent: " + std::string(button.label));
  }
}

void TestAToastWhoseCutTailChangesDamagesNothing() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  EnsureDummySdlVideoInitialized();
  constexpr int kWidth = 480;
  constexpr int kHeight = 240;
  SoftwareCanvas canvas(kWidth, kHeight);
  const render::Theme theme = render::MakeDefaultTheme();
  render::TextRenderer text;
  text.EnsureInitialized(canvas.renderer(), 1.0f, 1.0f);
  NotificationService service;
  const workspace::WorkspaceContext context;
  const auto frame = std::make_unique<workspace::PreparedFrameState>();
  std::vector<SDL_FRect> damaged;
  const std::string host_root = "qa-local:/home/someone/projects/" + std::string(200, 'w') + "/taskflow";
  const auto show = [&](const std::string& message) {
    Expect(service.Show(NotificationService::Request{.tone = NotificationService::Tone::Info,
                                                     .key = "remote.project",
                                                     .message = message,
                                                     .sticky = true},
                        0),
           "the sync toast posts");
    damaged.clear();
    workspace::PrepareNotificationToastsFrame(
        *frame, canvas.renderer(),
        workspace::RenderViewModelBuilder(context).BuildNotifications(
            service, SDL_FRect{0.0f, 0.0f, static_cast<float>(kWidth), static_cast<float>(kHeight)},
            SDL_FRect{0.0f, static_cast<float>(kHeight) - 20.0f, static_cast<float>(kWidth), 20.0f}, text),
        theme, text, [&damaged](const SDL_FRect& rect) { damaged.push_back(rect); });
    render::FillRect(canvas.renderer(), SDL_FRect{0.0f, 0.0f, kWidth, kHeight}, SDL_Color{0, 0, 0, 255});
    workspace::PaintNotificationToasts(canvas.renderer(), *frame, theme, text);
    SDL_FlushRenderer(canvas.renderer());
  };
  show("Syncing " + host_root + "\xe2\x80\xa6 (1890 files to fetch)");
  Expect(frame->notification_toasts.entries.size() == 1 && damaged.empty(),
         "the first prepared frame shows the toast and is the baseline");
  SDL_Surface* first = SDL_DuplicateSurface(canvas.surface());
  show("Syncing " + host_root + "\xe2\x80\xa6 (1826 files to fetch)");
  Expect(CountPixelDifferences(first, canvas.surface()) == 0,
         "the count sits past the cut of a path this long: the two toasts paint the same pixels");
  Expect(damaged.empty(), "a toast whose drawn text did not change damages nothing: " +
                              std::to_string(damaged.size()) + " rect(s)");
  show("Synced " + host_root);
  Expect(CountPixelDifferences(first, canvas.surface()) != 0 && damaged.size() == 1,
         "a toast whose drawn text changed is damaged");
  SDL_DestroySurface(first);
}

void TestTheToastStackStaysInsideTheWindow() {
  EnsureDummySdlVideoInitialized();
  constexpr float kWidth = 712.0f;
  constexpr float kHeight = 400.0f;
  SoftwareCanvas canvas(static_cast<int>(kWidth), static_cast<int>(kHeight));
  render::TextRenderer text;
  text.EnsureInitialized(canvas.renderer(), 1.0f, 1.0f);
  NotificationService service;
  const std::string long_message =
      "2 files on the host could not be read and are not in the mirror (qa-weird/long-line.txt: the host cannot "
      "read it) and this goes on for long enough to wrap onto every line a toast may have";
  for (std::size_t i = 0; i < NotificationService::MaxSticky(); ++i) {
    Expect(service.Show(NotificationService::Request{.tone = NotificationService::Tone::Warning,
                                                     .key = "sticky." + std::to_string(i),
                                                     .message = long_message,
                                                     .sticky = true,
                                                     .actions = {NotificationService::Action{.label = "Retry"}}},
                        0),
           "a sticky toast posts");
  }
  for (std::size_t i = 0; i < NotificationService::MaxVisible(); ++i) {
    Expect(service.Show(NotificationService::Tone::Info, long_message + " " + std::to_string(i), 0),
           "a transient toast posts");
  }
  const std::size_t posted = service.Active().size();
  Expect(posted == NotificationService::MaxSticky() + NotificationService::MaxVisible(), "every toast is active");
  const SDL_FRect window{0.0f, 0.0f, kWidth, kHeight};
  const SDL_FRect status_bar{0.0f, kHeight - 20.0f, kWidth, 20.0f};
  const workspace::WorkspaceContext context;
  const auto stack = [&] {
    return workspace::RenderViewModelBuilder(context).BuildNotifications(service, window, status_bar, text);
  };
  const auto expect_inside = [&](const workspace::NotificationsViewModel& vm, const std::string& when) {
    for (const workspace::NotificationEntryViewModel& entry : vm.entries) {
      Expect(entry.layout.rect.y >= window.y && entry.layout.rect.y + entry.layout.rect.h <= status_bar.y,
             when + ": toast " + std::to_string(entry.index) + " is inside the window, at y " +
                 std::to_string(entry.layout.rect.y));
    }
  };
  const workspace::NotificationsViewModel settled = stack();
  expect_inside(settled, "unfocused");
  Expect(!settled.entries.empty() && settled.entries.size() < posted && settled.entries[0].index == posted - 1,
         "the newest toasts are the ones shown when not all fit: " + std::to_string(settled.entries.size()));
  Expect(service.Focus(), "the newest toast takes the focus");
  while (service.HandleFocusKey(NotificationService::FocusKey::Older).changed) {
    const workspace::NotificationsViewModel vm = stack();
    expect_inside(vm, "focus moving to older toasts");
    Expect(std::any_of(vm.entries.begin(), vm.entries.end(),
                       [](const workspace::NotificationEntryViewModel& entry) { return entry.focused; }),
           "the focused toast is shown");
  }
  Expect(service.Active().front().focused, "the focus reached the oldest toast");
}

}

void RegisterNotificationServiceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotificationService/ByteCapsOversizedMessage",
          TestNotificationServiceByteCapsOversizedMessage);
  AddTest(tests, "NotificationService/RemembersRecentPostings", TestNotificationServiceRemembersRecentPostings);
  AddTest(tests, "NotificationService/ARepeatedToastIsRememberedAsPostedAgain", TestARepeatedToastIsRememberedAsPostedAgain);
  AddTest(tests, "NotificationService/ShowReportsPaintedChanges",
          TestNotificationServiceShowReportsPaintedChanges);
  AddTest(tests, "NotificationService/InfoWithoutActionsExpiresAfterFourSeconds",
          TestNotificationServiceInfoWithoutActionsExpiresAfterFourSeconds);
  AddTest(tests, "NotificationService/ExpiresAfterDuration",
          TestNotificationServiceExpiresAfterDuration);
  AddTest(tests, "NotificationService/DelayClampsToZeroWhenDue",
          TestNotificationServiceDelayClampsToZeroWhenDue);
  AddTest(tests, "NotificationService/DropsOldestBeyondMax",
          TestNotificationServiceDropsOldestBeyondMax);
  AddTest(tests, "NotificationService/ExpirySaturatesNearMax",
          TestNotificationServiceExpirySaturatesNearMax);
  AddTest(tests, "NotificationService/CollapsesRepeatedMessage",
          TestNotificationServiceCollapsesRepeatedMessage);
  AddTest(tests, "NotificationService/ToneAndEmptyHandling",
          TestNotificationServiceToneAndEmptyHandling);
  AddTest(tests, "NotificationService/KeyedRowUpdatesInPlace",
          TestNotificationServiceKeyedRowUpdatesInPlace);
  AddTest(tests, "NotificationService/StickyRowOutlivesTheTimer",
          TestNotificationServiceStickyRowOutlivesTheTimer);
  AddTest(tests, "NotificationService/KeylessStickyIsRefused",
          TestNotificationServiceKeylessStickyIsRefused);
  AddTest(tests, "NotificationService/ProgressIsStickyAndOutsideTheVisibleCap",
          TestNotificationServiceProgressIsStickyAndOutsideTheVisibleCap);
  AddTest(tests, "NotificationService/StickyRowsPastTheCapWait", TestNotificationServiceStickyRowsPastTheCapWait);
  AddTest(tests, "NotificationService/AnErrorIsShownBeforeLesserStickyRows",
          TestNotificationServiceAnErrorIsShownBeforeLesserStickyRows);
  AddTest(tests, "NotificationService/ARowInUseKeepsItsPlace", TestNotificationServiceARowInUseKeepsItsPlace);
  AddTest(tests, "NotificationService/AToastThatTurnsStickyKeepsTheCap",
          TestNotificationServiceAToastThatTurnsStickyKeepsTheCap);
  AddTest(tests, "NotificationService/ActionsAreCappedData",
          TestNotificationServiceActionsAreCappedData);
  AddTest(tests, "NotificationService/KeyedRowReplacesActionsInPlace",
          TestNotificationServiceKeyedRowReplacesActionsInPlace);
  AddTest(tests, "NotificationService/TakeActionDismissRules",
          TestNotificationServiceTakeActionDismissRules);
  AddTest(tests, "NotificationService/OnlyTheUserDismissalRunsOnDismiss",
          TestNotificationServiceOnlyTheUserDismissalRunsOnDismiss);
  AddTest(tests, "NotificationService/HoveredRowDoesNotExpire",
          TestNotificationServiceHoveredRowDoesNotExpire);
  AddTest(tests, "NotificationService/KeyboardFocus", TestNotificationServiceKeyboardFocus);
  AddTest(tests, "NotificationService/ToastWidthScalesWithWindow",
          TestNotificationToastWidthScalesWithWindow);
  AddTest(tests, "NotificationService/ToastActionsArePlainTextActions", TestToastActionsArePlainTextActions);
  AddTest(tests, "NotificationService/TheToastStackStaysInsideTheWindow", TestTheToastStackStaysInsideTheWindow);
  AddTest(tests, "NotificationService/AToastWhoseCutTailChangesDamagesNothing",
          TestAToastWhoseCutTailChangesDamagesNothing);
}

}

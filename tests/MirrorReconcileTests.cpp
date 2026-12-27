#include "TestSupport.h"

#include "project/remote/HeldDeletes.h"
#include "project/remote/MirrorReconcile.h"
#include "project/remote/MirrorStore.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using project::remote::HostChange;
using project::remote::HostHeld;
using project::remote::ManifestEntryKind;
using project::remote::ManifestRow;
using project::remote::MirrorPlan;
using project::remote::MirrorStore;
using project::remote::Reconciled;

struct Mirror {
  TemporaryDirectory temp;
  MirrorStore store{temp.path() / "m"};
  std::set<std::string> underway;
  std::set<std::string> waiting_saves;
  bool synced_once = true;
  bool transfers_wait = false;
  MirrorPlan plan;

  Mirror() {
    std::string error;
    Expect(store.Open(&error), "the mirror opens: " + error);
  }

  [[nodiscard]] project::remote::ReconcileInputs Inputs() const {
    return {.store = store,
            .max_file_bytes = 1024,
            .synced_once = synced_once,
            .change_underway = [this](const std::string& path) { return underway.contains(path); },
            .save_waits = [this](const std::string& path) { return waiting_saves.contains(path); },
            .pull_waits = [this](std::uint64_t) { return transfers_wait; }};
  }

  MirrorStore::Entry Agreed(const std::string& path, const std::string& text) {
    WriteFile(store.tree() / path, text);
    MirrorStore::Entry entry;
    entry.has_remote = true;
    entry.remote.hash = util::HashContent(text);
    entry.remote.size = text.size();
    entry.base = entry.remote.hash;
    store.RecordLocal(path, entry);
    return entry;
  }

  [[nodiscard]] Reconciled Listed(const std::string& path, const std::string& host_text,
                                  const MirrorStore::Entry* held, std::uint64_t manifest = 7) {
    return project::remote::ReconcileListedRow(
        Inputs(),
        ManifestRow{.path = path, .size = host_text.size(), .hash = util::HashContent(host_text)}, held, false,
        manifest, plan);
  }

  [[nodiscard]] Reconciled Unlisted(const std::string& path, const MirrorStore::Entry& held,
                                    HostHeld host_held = HostHeld::AsListed) {
    return project::remote::ReconcileUnlisted(Inputs(), path, held, host_held, plan);
  }
};

bool Put(const Reconciled& reconciled) { return reconciled.write == Reconciled::Write::Put; }

void TestAListedRowWhoseTransferMustWaitPlansNoPull() {
  Mirror mirror;
  mirror.transfers_wait = true;
  const Reconciled fresh = mirror.Listed("new.txt", "host\n", nullptr);
  Expect(Put(fresh) && fresh.entry.has_remote && mirror.plan.pulls.empty(),
         "a file only the host holds is listed, and not pulled while its transfer must wait");
  const MirrorStore::Entry agreed = mirror.Agreed("a.txt", "one\n");
  const Reconciled moved = mirror.Listed("a.txt", "two\n", &agreed);
  Expect(Put(moved) && !moved.entry.conflict && mirror.plan.pulls.empty(), "nor is a file the host changed");
  mirror.transfers_wait = false;
  Expect(Put(mirror.Listed("a.txt", "two\n", &agreed)) && mirror.plan.pulls.size() == 1,
         "the next listing pulls it once nothing has to wait");
}

void TestAListedRowPlansAPullOnlyWhenTheHostMoved() {
  Mirror mirror;
  const Reconciled fresh = mirror.Listed("new.txt", "host\n", nullptr);
  Expect(Put(fresh) && fresh.entry.has_remote && !fresh.entry.base.has_value() && mirror.plan.pulls.size() == 1 &&
             mirror.plan.pulls[0].path == "new.txt" && mirror.plan.pulls[0].want == util::HashContent("host\n"),
         "a file only the host holds is pulled");
  Expect(fresh.host_change == Reconciled::HostChanged{.kind = HostChange::Kind::Added, .previous = std::nullopt},
         "and is an addition on the host");

  const MirrorStore::Entry agreed = mirror.Agreed("a.txt", "one\n");
  mirror.plan = {};
  const Reconciled same = mirror.Listed("a.txt", "one\n", &agreed);
  Expect(Put(same) && same.entry == agreed && mirror.plan.pulls.empty() && mirror.plan.pushes.empty() &&
             !same.host_change.has_value(),
         "a file both hold alike plans nothing");
  const Reconciled moved = mirror.Listed("a.txt", "two\n", &agreed);
  Expect(Put(moved) && !moved.entry.conflict && mirror.plan.pulls.size() == 1 &&
             mirror.plan.pulls[0].base == util::HashContent("one\n") &&
             moved.host_change ==
                 Reconciled::HostChanged{.kind = HostChange::Kind::Modified, .previous = util::HashContent("one\n")},
         "a file the host changed and this side did not is pulled over its base");

  mirror.plan = {};
  mirror.synced_once = false;
  Expect(!mirror.Listed("a.txt", "two\n", &agreed).host_change.has_value() && mirror.plan.pulls.size() == 1,
         "before the first sync nothing counts as a change on the host");
  const Reconciled large = project::remote::ReconcileListedRow(
      mirror.Inputs(), ManifestRow{.path = "big.bin", .size = 4096, .hash = util::HashContent("big")}, nullptr, false,
      7, mirror.plan);
  Expect(Put(large) && large.entry.has_remote && mirror.plan.pulls.size() == 1,
         "a file over the size limit is listed and not pulled");
}

void TestAListedRowMeetsAChangeHere() {
  Mirror mirror;
  const MirrorStore::Entry agreed = mirror.Agreed("a.txt", "one\n");
  WriteFile(mirror.store.tree() / "a.txt", "mine, and longer\n");
  const Reconciled pushed = mirror.Listed("a.txt", "one\n", &agreed);
  Expect(Put(pushed) && pushed.entry.push_pending && !pushed.entry.conflict &&
             mirror.plan.pushes == std::vector<std::string>{"a.txt"},
         "a change here over what the host still holds is pushed");

  mirror.plan = {};
  mirror.waiting_saves.insert("a.txt");
  const Reconciled waits = mirror.Listed("a.txt", "one\n", &agreed);
  Expect(Put(waits) && !waits.entry.push_pending && mirror.plan.pushes.empty(), "unless its save is still waiting");
  mirror.waiting_saves.clear();

  const Reconciled both = mirror.Listed("a.txt", "theirs\n", &agreed);
  Expect(Put(both) && both.entry.conflict && !both.entry.push_pending && mirror.plan.pulls.empty() &&
             mirror.plan.pushes.empty(),
         "a change on both sides is a conflict and plans nothing");

  WriteFile(mirror.store.tree() / "a.txt", "theirs\n");
  const Reconciled alike = mirror.Listed("a.txt", "theirs\n", &agreed);
  Expect(Put(alike) && !alike.entry.conflict && alike.entry.base == util::HashContent("theirs\n") &&
             mirror.plan.pulls.empty() && mirror.plan.pushes.empty(),
         "both sides changed to the same bytes agree");

  std::filesystem::remove(mirror.store.tree() / "a.txt");
  mirror.underway.insert("a.txt");
  const Reconciled moving = mirror.Listed("a.txt", "theirs\n", &agreed);
  Expect(Put(moving) && moving.entry.base == agreed.base && mirror.plan.pulls.empty(),
         "a file missing here while a change of it is underway is not pulled back");
  mirror.underway.clear();
  Expect(Put(mirror.Listed("a.txt", "theirs\n", &agreed)) && mirror.plan.pulls.size() == 1,
         "and is pulled once nothing is underway");
}

void TestARowOlderThanThePushItFollowsWritesNothing() {
  Mirror mirror;
  MirrorStore::Entry pushed = mirror.Agreed("a.txt", "pushed\n");
  pushed.pushed_manifest = 9;
  const Reconciled older = mirror.Listed("a.txt", "before the push\n", &pushed, 9);
  Expect(older.write == Reconciled::Write::Nothing && !older.host_change.has_value() && mirror.plan.pulls.empty(),
         "a row listed no later than the push it would undo is ignored");
  Expect(Put(mirror.Listed("a.txt", "after the push\n", &pushed, 10)) && mirror.plan.pulls.size() == 1,
         "a later one is followed");
}

void TestAFileTheHostNoLongerListsIsDeletedHereUnlessItChanged() {
  Mirror mirror;
  const MirrorStore::Entry agreed = mirror.Agreed("a.txt", "one\n");
  const Reconciled gone = mirror.Unlisted("a.txt", agreed);
  Expect(Put(gone) && gone.entry == agreed && mirror.plan.deletes == std::vector<std::string>{"a.txt"} &&
             gone.host_change ==
                 Reconciled::HostChanged{.kind = HostChange::Kind::Deleted, .previous = util::HashContent("one\n")},
         "a file unchanged here is deleted here, and its row stays until the delete is done");

  mirror.plan = {};
  WriteFile(mirror.store.tree() / "a.txt", "mine, and longer\n");
  const Reconciled changed = mirror.Unlisted("a.txt", agreed);
  Expect(Put(changed) && changed.entry.conflict && !changed.entry.has_remote && mirror.plan.deletes.empty(),
         "one changed here is a conflict and is not deleted");

  std::filesystem::remove(mirror.store.tree() / "a.txt");
  Expect(mirror.Unlisted("a.txt", agreed).write == Reconciled::Write::Erase && mirror.plan.deletes.empty(),
         "one already gone here only leaves the table");

  MirrorStore::Entry unsent = agreed;
  unsent.push_pending = true;
  const Reconciled kept = mirror.Unlisted("a.txt", unsent);
  Expect(Put(kept) && !kept.entry.has_remote && !kept.entry.conflict &&
             mirror.plan.pushes == std::vector<std::string>{"a.txt"} && mirror.plan.deletes.empty(),
         "an unsent edit is kept and pushed again");

  mirror.plan = {};
  MirrorStore::Entry created;
  created.local_only = true;
  created.base = util::HashContent("one\n");
  Expect(Put(mirror.Unlisted("a.txt", created)) && mirror.plan.deletes.empty(),
         "a file the host never listed stays as this side's own");
  WriteFile(mirror.store.tree() / "a.txt", "one\n");
  mirror.store.RecordLocal("a.txt", created);
  const Reconciled pushed_then_gone = mirror.Unlisted("a.txt", created, HostHeld::ThePushToo);
  Expect(Put(pushed_then_gone) && mirror.plan.deletes == std::vector<std::string>{"a.txt"} &&
             pushed_then_gone.host_change.has_value(),
         "unless the host held its push and then removed it: that is a delete on the host");
}

void TestAFileGoneAndTheSameBytesAddedIsARename() {
  Mirror mirror;
  const auto row = [](const std::string& path, const std::string& text) {
    return ManifestRow{.path = path, .size = text.size(), .hash = util::HashContent(text)};
  };
  mirror.store.Put("old.md", mirror.Agreed("old.md", "one\n"));
  mirror.store.Put("stays.md", mirror.Agreed("stays.md", "two\n"));
  mirror.store.Put("twin-a.md", mirror.Agreed("twin-a.md", "twin\n"));
  mirror.store.Put("twin-b.md", mirror.Agreed("twin-b.md", "twin\n"));
  const std::vector<ManifestRow> listed = {row("moved-twin.md", "twin\n"), row("new.md", "one\n"),
                                           row("other.md", "three\n"), row("stays.md", "two\n")};
  using project::remote::HostRename;
  using project::remote::RemovedByBase;
  const RemovedByBase gone = project::remote::RemovedFromHost(mirror.store, listed, nullptr);
  Expect(gone.size() == 2 && gone.at(util::HashContent("one\n")) == std::vector<std::string>{"old.md"} &&
             gone.at(util::HashContent("twin\n")).size() == 2,
         "what a full listing no longer names is gone, by the bytes this side last agreed on");
  Expect(project::remote::HostRenamesAmong(mirror.store, listed, gone) ==
             std::vector<HostRename>{{.from = "old.md", .to = "new.md"}},
         "one file gone and one added with its bytes is a rename; two candidates are not");

  const std::vector<std::string> deleted = {"old.md", "never-held.md"};
  const RemovedByBase from_delta = project::remote::RemovedFromHost(mirror.store, {}, &deleted);
  Expect(from_delta.size() == 1 && from_delta.contains(util::HashContent("one\n")),
         "a delta names what is gone itself");
  mirror.store.Put("new.md", mirror.Agreed("new.md", "one\n"));
  Expect(project::remote::HostRenamesAmong(mirror.store, listed, gone).empty(),
         "a path this side already holds is no rename target");
}

void TestAMassDeleteIsHeldUnlessTheRepositoryJustMoved() {
  using project::remote::HeldDeletes;
  using project::remote::RecentlyDeleted;
  using namespace std::chrono_literals;
  TemporaryDirectory temp;
  const HeldDeletes::Limits limits{.min_rows = 3, .fraction = 0.5};
  const HeldDeletes::TimePoint start = HeldDeletes::TimePoint{} + 1h;
  const auto deleting = [](std::vector<std::string> paths) {
    MirrorPlan plan;
    plan.deletes = std::move(paths);
    return plan;
  };
  {
    HeldDeletes held;
    RecentlyDeleted recent(temp.path() / "recent");
    MirrorPlan few = deleting({"a", "b"});
    held.HoldAMassDelete(few, 4, recent, limits, start);
    Expect(few.deletes.size() == 2 && held.size() == 0, "fewer rows than the minimum are deleted");
    MirrorPlan small_share = deleting({"a", "b", "c"});
    held.HoldAMassDelete(small_share, 10, recent, limits, start);
    Expect(small_share.deletes.size() == 3 && held.size() == 0, "as is a small share of what the host listed");
    MirrorPlan most = deleting({"a", "b", "c"});
    held.HoldAMassDelete(most, 4, recent, limits, start);
    Expect(most.deletes.empty() && held.size() == 3, "most of the mirror going at once is held");

    MirrorPlan moved;
    held.RepositoryMoved(moved, start + 5s);
    Expect(moved.deletes == std::vector<std::string>({"a", "b", "c"}) && held.size() == 0 &&
               held.InBranchEvent(start + 15s) && !held.InBranchEvent(start + 16s),
           "a repository move within 10 s explains the hold and releases it");
    MirrorPlan during = deleting({"d", "e", "f"});
    held.HoldAMassDelete(during, 3, recent, limits, start + 15s);
    Expect(during.deletes.size() == 3 && held.size() == 0, "and nothing is held while the move is recent");
    MirrorPlan later = deleting({"d", "e", "f"});
    held.HoldAMassDelete(later, 3, recent, limits, start + 16s);
    Expect(later.deletes.empty() && held.size() == 3, "after it, a mass delete is held again");
    MirrorPlan late_move;
    held.RepositoryMoved(late_move, start + 27s);
    Expect(late_move.deletes.empty() && held.size() == 3, "a move more than 10 s after a hold does not release it");
    held.Release("e");
    held.Hold("z");
    Expect(held.TakeAll() == std::vector<std::string>({"d", "f", "z"}) && held.size() == 0,
           "a held path the host lists again is released, and the rest is handed over at once");
  }
  {
    HeldDeletes held;
    RecentlyDeleted recent(temp.path() / "window");
    recent.Keep({.path = "x", .aside = temp.path() / "x-aside", .entry = {}, .at = start, .trashed = false});
    recent.Keep({.path = "y", .aside = temp.path() / "y-aside", .entry = {}, .at = start + 8s, .trashed = false});
    MirrorPlan one_more = deleting({"a"});
    held.HoldAMassDelete(one_more, 2, recent, limits, start + 9s);
    Expect(one_more.deletes.empty() && held.size() == 1 && one_more.restores.size() == 2 && recent.size() == 0,
           "deletes of the last 10 s count with the new ones, and are put back when the sum is held");
    recent.Keep({.path = "x", .aside = temp.path() / "x-aside", .entry = {}, .at = start, .trashed = false});
    MirrorPlan much_later = deleting({"b"});
    held.HoldAMassDelete(much_later, 2, recent, limits, start + 11s);
    Expect(much_later.deletes.size() == 1 && recent.size() == 0, "older ones no longer count");
  }
}

void TestAListingNamesWhatItAnswersAndWhatItNoLongerLists() {
  using project::remote::HostHeld;
  using project::remote::Unlisted;
  Mirror mirror;
  const auto pushed_at = [&](const std::string& path, std::uint64_t manifest) {
    MirrorStore::Entry entry = mirror.Agreed(path, path);
    entry.pushed_manifest = manifest;
    mirror.store.Put(path, std::move(entry));
  };
  pushed_at("a-listed.md", 0);
  pushed_at("b-gone.md", 0);
  pushed_at("c-pushed-before.md", 5);
  pushed_at("d-pushed-at.md", 7);
  pushed_at("e-pushed-listed.md", 5);
  const std::vector<ManifestRow> rows = {ManifestRow{.path = "a-listed.md"}, ManifestRow{.path = "e-pushed-listed.md"},
                                         ManifestRow{.path = "f-new.md"}};
  const project::remote::ListingDiff diff = project::remote::AgainstListing(mirror.store, rows);
  Expect(diff.acknowledged == std::vector<std::string>({"c-pushed-before.md", "d-pushed-at.md", "e-pushed-listed.md"}),
         "a full listing answers every push that waited for one");
  Expect(diff.unlisted == std::vector<Unlisted>({{"b-gone.md", HostHeld::AsListed},
                                                 {"c-pushed-before.md", HostHeld::ThePushToo},
                                                 {"d-pushed-at.md", HostHeld::ThePushToo}}),
         "what it does not name is gone, and the host held every push it answered before the listing was asked for");

  const std::vector<std::string> deleted = {"b-gone.md", "c-pushed-before.md", "d-pushed-at.md", "never-held.md"};
  Expect(project::remote::UnlistedByDelta(mirror.store, deleted, 7) ==
             std::vector<Unlisted>({{"b-gone.md", HostHeld::AsListed}, {"c-pushed-before.md", HostHeld::ThePushToo}}),
         "a delta removes what it names unless the push here is as new as the delta");
}

void TestAnEditHereWaitsWhileTheHostCannotReadTheFile() {
  Mirror mirror;
  const MirrorStore::Entry agreed = mirror.Agreed("a.txt", "one\n");
  const auto unreadable = [&](const MirrorStore::Entry* held) {
    return project::remote::ReconcileUnreadableRow(mirror.Inputs(), "a.txt", held);
  };
  Expect(!Put(unreadable(nullptr)) && !Put(unreadable(&agreed)), "nothing to hold for a file unknown or unchanged here");
  WriteFile(mirror.store.tree() / "a.txt", "edited here\n");
  const Reconciled edited = unreadable(&agreed);
  Expect(Put(edited) && edited.entry.push_pending && !edited.host_change.has_value() && mirror.plan.pushes.empty(),
         "an edit here is marked to push and nothing is sent yet");
  MirrorStore::Entry conflict = agreed;
  conflict.conflict = true;
  Expect(!Put(unreadable(&conflict)), "a conflict stays as it is");
}

}

void RegisterMirrorReconcileTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MirrorReconcile/AListedRowWhoseTransferMustWaitPlansNoPull",
          TestAListedRowWhoseTransferMustWaitPlansNoPull);
  AddTest(tests, "MirrorReconcile/AListedRowPlansAPullOnlyWhenTheHostMoved",
          TestAListedRowPlansAPullOnlyWhenTheHostMoved);
  AddTest(tests, "MirrorReconcile/AListedRowMeetsAChangeHere", TestAListedRowMeetsAChangeHere);
  AddTest(tests, "MirrorReconcile/ARowOlderThanThePushItFollowsWritesNothing",
          TestARowOlderThanThePushItFollowsWritesNothing);
  AddTest(tests, "MirrorReconcile/AFileGoneAndTheSameBytesAddedIsARename", TestAFileGoneAndTheSameBytesAddedIsARename);
  AddTest(tests, "MirrorReconcile/AMassDeleteIsHeldUnlessTheRepositoryJustMoved",
          TestAMassDeleteIsHeldUnlessTheRepositoryJustMoved);
  AddTest(tests, "MirrorReconcile/AListingNamesWhatItAnswersAndWhatItNoLongerLists",
          TestAListingNamesWhatItAnswersAndWhatItNoLongerLists);
  AddTest(tests, "MirrorReconcile/AnEditHereWaitsWhileTheHostCannotReadTheFile",
          TestAnEditHereWaitsWhileTheHostCannotReadTheFile);
  AddTest(tests, "MirrorReconcile/AFileTheHostNoLongerListsIsDeletedHereUnlessItChanged",
          TestAFileTheHostNoLongerListsIsDeletedHereUnlessItChanged);
}

}

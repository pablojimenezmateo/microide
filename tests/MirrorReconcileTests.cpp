#include "TestSupport.h"

#include "project/remote/MirrorReconcile.h"
#include "project/remote/MirrorStore.h"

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
            .save_waits = [this](const std::string& path) { return waiting_saves.contains(path); }};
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

}

void RegisterMirrorReconcileTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MirrorReconcile/AListedRowPlansAPullOnlyWhenTheHostMoved",
          TestAListedRowPlansAPullOnlyWhenTheHostMoved);
  AddTest(tests, "MirrorReconcile/AListedRowMeetsAChangeHere", TestAListedRowMeetsAChangeHere);
  AddTest(tests, "MirrorReconcile/ARowOlderThanThePushItFollowsWritesNothing",
          TestARowOlderThanThePushItFollowsWritesNothing);
  AddTest(tests, "MirrorReconcile/AFileTheHostNoLongerListsIsDeletedHereUnlessItChanged",
          TestAFileTheHostNoLongerListsIsDeletedHereUnlessItChanged);
}

}

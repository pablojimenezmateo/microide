#include "TestSupport.h"

#include "persistence/PersistedRecordReader.h"
#include "persistence/PersistedRecordWriter.h"
#include "project/remote/MirrorLock.h"
#include "project/remote/MirrorObjects.h"
#include "project/remote/MirrorStore.h"
#include "util/ByteCodec.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

namespace microide::tests {
namespace {

using project::remote::ManifestEntryKind;
using project::remote::MirrorLock;
using project::remote::MirrorStore;

template <typename Change>
void Edit(MirrorStore& store, std::string_view path, Change&& change) {
  const MirrorStore::Entry* held = store.Find(path);
  MirrorStore::Entry entry = held != nullptr ? *held : MirrorStore::Entry{};
  change(entry);
  store.Put(path, std::move(entry));
}

void TestMirrorStoreACutObjectIsWrittenAgain() {
  TemporaryDirectory temp;
  const std::string bytes = "the whole object\n";
  const util::ContentHash hash = util::HashContent(bytes);
  project::remote::MirrorObjects objects(temp.path());
  objects.Put(hash, bytes);
  const std::filesystem::path stored = temp.path() / hash.Hex().substr(0, 2) / hash.Hex();
  Expect(std::filesystem::exists(stored), "the object is stored under its hash");
  std::filesystem::resize_file(stored, 0);
  objects.Put(hash, bytes);
  Expect(objects.Get(hash) == bytes, "an object cut by a power loss is written again");
}

void TestMirrorStoreRoundTrips() {
  TemporaryDirectory temp;
  std::string error;
  {
    MirrorStore store(temp.path() / "m");
    Expect(store.Open(&error), "a new mirror opens empty: " + error);
    Expect(std::filesystem::is_directory(store.tree()), "tree/ exists");
    store.set_manifest_id(42);
    Edit(store, "src/a.c", [](MirrorStore::Entry& file) {
      file.has_remote = true;
      file.remote.size = 3;
      file.remote.mode = 0755;
      file.remote.mtime_ns = -7;
      file.remote.hash = util::HashContent("abc");
      file.base = util::HashContent("abc");
      file.local_known = true;
      file.local_size = 3;
      file.local_mtime_ns = 1234567890123;
      file.push_pending = true;
      file.unacknowledged = {util::HashContent("sent"), util::HashContent("sent later")};
    });
    Edit(store, "lnk", [](MirrorStore::Entry& link) {
      link.has_remote = true;
      link.remote.kind = ManifestEntryKind::Symlink;
      link.remote.link_target = "src/a.c";
    });
    Edit(store, ".env", [](MirrorStore::Entry& local_only) {
      local_only.local_only = true;
      local_only.conflict = true;
    });
    Expect(store.tally().files == 1 && store.tally().remote == 2 && store.tally().conflicts == 1 &&
               store.tally().dirty == 1 && store.unsent().contains("src/a.c") &&
               store.conflicts().contains(".env"),
           "the tallies follow every entry put");
    Expect(store.Save(&error), "it saves: " + error);
  }
  MirrorStore reopened(temp.path() / "m");
  Expect(reopened.Open(&error), "it reopens: " + error);
  Expect(reopened.manifest_id() == 42 && reopened.entries().size() == 3, "every entry is back");
  const MirrorStore::Entry* file = reopened.Find("src/a.c");
  Expect(file != nullptr && file->push_pending && file->base == util::HashContent("abc") &&
             file->remote.mode == 0755 && file->remote.mtime_ns == -7 && file->local_known &&
             file->local_mtime_ns == 1234567890123,
         "a file entry survives intact, its pending push included");
  Expect(file->unacknowledged ==
             std::vector<util::ContentHash>{util::HashContent("sent"), util::HashContent("sent later")},
         "and what it sent without an answer");
  const MirrorStore::Entry* link = reopened.Find("lnk");
  Expect(link != nullptr && link->remote.kind == ManifestEntryKind::Symlink &&
             link->remote.link_target == "src/a.c" && !link->base.has_value(),
         "a link entry survives");
  const MirrorStore::Entry* env = reopened.Find(".env");
  Expect(env != nullptr && env->local_only && env->conflict && !env->has_remote,
         "a local-only entry survives");
}

void TestMirrorStoreJournalOverridesALaggingState() {
  TemporaryDirectory temp;
  std::string error;
  {
    MirrorStore store(temp.path() / "m");
    Expect(store.Open(&error), "opens");
    Edit(store, "a.txt", [](MirrorStore::Entry& entry) { entry.push_pending = true; });
    Edit(store, "b.txt", [](MirrorStore::Entry&) {});
    Expect(store.Save(&error), "the full state (a.txt pending)");
    Edit(store, "a.txt", [](MirrorStore::Entry& entry) { entry.push_pending = false; });
    Edit(store, "b.txt", [](MirrorStore::Entry& entry) { entry.push_pending = true; });
    store.pending_tree_ops().push_back(
        MirrorStore::PendingTreeOp{MirrorStore::PendingTreeOp::Kind::Delete, "gone.txt", {}});
    Expect(store.SaveJournal(&error), "only the journal after that");
  }
  MirrorStore reopened(temp.path() / "m");
  Expect(reopened.Open(&error), "reopens: " + error);
  Expect(!reopened.Find("a.txt")->push_pending && reopened.Find("b.txt")->push_pending,
         "the journal's pending set wins over the older state");
  Expect(reopened.pending_tree_ops().size() == 1 && reopened.pending_tree_ops()[0].path == "gone.txt",
         "and its tree operations");
}

void TestMirrorStoreJournalCarriesPullsTheStateLacks() {
  TemporaryDirectory temp;
  std::string error;
  const auto old = util::HashContent("one\n");
  const auto pulled = util::HashContent("two\n");
  {
    MirrorStore store(temp.path() / "m");
    Expect(store.Open(&error), "opens");
    for (const char* name : {"a.txt", "saved.txt", "edited.txt"}) {
      Edit(store, name, [&](MirrorStore::Entry& entry) {
        entry.has_remote = true;
        entry.remote.hash = old;
        entry.base = old;
      });
      WriteFile(store.tree() / name, "one\n");
    }
    Expect(store.Save(&error), "the state, every base at the old version");
    for (const char* name : {"a.txt", "saved.txt", "edited.txt"}) {
      WriteFile(store.tree() / name, "two\n");
      Edit(store, name, [&](MirrorStore::Entry& entry) { entry.base = pulled; });
      store.NotePulled(name, pulled);
    }
    WriteFile(store.tree() / "saved.txt", "user\n");
    Edit(store, "saved.txt", [](MirrorStore::Entry& entry) { entry.push_pending = true; });
    WriteFile(store.tree() / "edited.txt", "tool\n");
    Expect(store.WritePulledHint(), "only the hint (what a pull batch writes)");
    Expect(store.SaveJournal(&error), "and the journal (what the save made through the gate writes): " + error);
  }
  {
    MirrorStore reopened(temp.path() / "m");
    Expect(reopened.Open(&error), "reopens: " + error);
    Expect(reopened.Find("a.txt")->base == std::optional(pulled), "the pulled bytes are the base");
    Expect(reopened.Find("saved.txt")->base == std::optional(pulled) && reopened.Find("saved.txt")->push_pending,
           "a save journaled after the pull was made on top of it: its base is the pull");
    Expect(reopened.Find("edited.txt")->base == std::optional(old),
           "a file rewritten since holds neither: left for the reconcile");
    Expect(reopened.SaveJournal(&error), "the journal again");
    MirrorStore again(temp.path() / "m");
    Expect(again.Open(&error) && again.Find("a.txt")->base == std::optional(pulled), "still carried");
    Expect(again.Save(&error), "the state");
  }
  {
    MirrorStore reopened(temp.path() / "m");
    Expect(reopened.Open(&error) && reopened.Find("a.txt")->base == std::optional(pulled), "recorded by the state");
    Expect(!std::filesystem::exists(reopened.pulled_hint_path()), "and the hint is gone");
    WriteFile(reopened.pulled_hint_path(), "garbage");
    MirrorStore tolerant(temp.path() / "m");
    Expect(tolerant.Open(&error) && tolerant.Find("a.txt")->base == std::optional(pulled),
           "a corrupt hint is ignored: " + error);
  }
}

void TestMirrorStorePulledHintIsAppendedAndSurvivesATornTail() {
  TemporaryDirectory temp;
  std::string error;
  const auto base = util::HashContent("base\n");
  const auto first = util::HashContent("first\n");
  const auto second = util::HashContent("second\n");
  const std::filesystem::path dir = temp.path() / "m";
  {
    MirrorStore store(dir);
    Expect(store.Open(&error), "opens");
    for (const char* name : {"a.txt", "b.txt"}) {
      Edit(store, name, [&](MirrorStore::Entry& entry) {
        entry.has_remote = true;
        entry.remote.hash = base;
        entry.base = base;
      });
      WriteFile(store.tree() / name, "base\n");
    }
    Expect(store.Save(&error), "the state");
    WriteFile(store.tree() / "a.txt", "first\n");
    store.NotePulled("a.txt", first);
    Expect(store.WritePulledHint(), "batch one");
    WriteFile(store.tree() / "a.txt", "second\n");
    store.NotePulled("a.txt", second);
    Expect(store.WritePulledHint(), "batch two");
    Expect(store.WritePulledHint(), "a write with nothing new adds nothing");
    Expect(std::filesystem::file_size(store.pulled_hint_path()) == 1 + 2 * (1 + 5 + 32),
           "each batch appended its own record: " +
               std::to_string(std::filesystem::file_size(store.pulled_hint_path())));
  }
  {
    MirrorStore reopened(dir);
    Expect(reopened.Open(&error) && reopened.Find("a.txt")->base == std::optional(second),
           "the later record wins: " + error);
  }
  {
    std::ofstream torn(MirrorStore(dir).pulled_hint_path(), std::ios::binary | std::ios::app);
    torn << "\x05a.t";
  }
  {
    MirrorStore reopened(dir);
    Expect(reopened.Open(&error) && reopened.Find("a.txt")->base == std::optional(second),
           "a torn last record is dropped, the rest kept");
    WriteFile(reopened.tree() / "b.txt", "first\n");
    reopened.NotePulled("b.txt", first);
    Expect(reopened.WritePulledHint(), "an append after the torn tail");
  }
  {
    MirrorStore reopened(dir);
    Expect(reopened.Open(&error) && reopened.Find("b.txt")->base == std::optional(first) &&
               reopened.Find("a.txt")->base == std::optional(second),
           "the hint was rewritten whole, so what came after the tear is read");
  }
  {
    std::string v1;
    util::PutVarint(v1, 1);
    util::PutVarint(v1, 1);
    util::PutBytes(v1, "b.txt");
    v1.append(second.raw());
    MirrorStore probe(dir);
    WriteFile(probe.tree() / "b.txt", "second\n");
    WriteFile(probe.pulled_hint_path(), v1);
    MirrorStore reopened(dir);
    Expect(reopened.Open(&error) && reopened.Find("b.txt")->base == std::optional(second),
           "a version-1 hint is adopted");
  }
}

void TestMirrorStoreCorruptStateIsAnError() {
  TemporaryDirectory temp;
  std::string error;
  MirrorStore store(temp.path() / "m");
  Expect(store.Open(&error), "opens");
  WriteFile(store.state_path(), "not a record");
  std::filesystem::remove(store.state_path().string() + ".bak");
  MirrorStore reopened(temp.path() / "m");
  Expect(!reopened.Open(&error) && error.find("unreadable") != std::string::npos,
         "a corrupt state file is refused, never read as an empty mirror: " + error);
}

void TestMirrorStoreCheckLocal() {
  TemporaryDirectory temp;
  std::string error;
  MirrorStore store(temp.path() / "m");
  Expect(store.Open(&error), "opens");
  MirrorStore::Entry entry;
  entry.base = util::HashContent("base");
  Expect(store.CheckLocal("f.txt", entry) == MirrorStore::LocalState::Missing, "missing");
  WriteFile(store.tree() / "f.txt", "base");
  Expect(store.CheckLocal("f.txt", entry) == MirrorStore::LocalState::MatchesBase,
         "matching bytes match, found by hash");
  Expect(!entry.local_known,
         "a stat seconds old does not vouch for the bytes (a same-size rewrite in the same "
         "tick would keep it): the next check hashes again");
  std::filesystem::last_write_time(store.tree() / "f.txt",
                                   std::filesystem::file_time_type::clock::now() - std::chrono::hours(1));
  WriteFile(store.tree() / "g.txt", "base");
  MirrorStore::Entry old_entry;
  old_entry.base = util::HashContent("base");
  std::filesystem::last_write_time(store.tree() / "g.txt",
                                   std::filesystem::file_time_type::clock::now() - std::chrono::hours(1));
  Expect(store.CheckLocal("g.txt", old_entry) == MirrorStore::LocalState::MatchesBase &&
             old_entry.local_known,
         "an old mtime vouches once the bytes are confirmed");
  WriteFile(store.tree() / "f.txt", "edit");
  Expect(store.CheckLocal("f.txt", entry) == MirrorStore::LocalState::Differs, "an edit differs");
  MirrorStore::Entry no_base;
  Expect(store.CheckLocal("f.txt", no_base) == MirrorStore::LocalState::Differs,
         "a file with no base to match differs");
}

void TestMirrorStoreDefaultDirectory() {
  const auto a = MirrorStore::DefaultDirectory("build-box", "/home/u/src/app");
  const auto b = MirrorStore::DefaultDirectory("build-box", "/home/v/src/app");
  Expect(a != b && a.parent_path() == b.parent_path(), "two roots with one basename differ");
  Expect(a.filename().string().rfind("app-", 0) == 0, "the slug starts with the basename");
  const auto odd = MirrorStore::DefaultDirectory("../evil/host", "/x");
  Expect(odd.parent_path().filename() == ".._evil_host", "a host string is one safe component");
  const std::string long_host = "ec2-user@ec2-203-0-113-125.ap-southeast-2.compute.amazonaws.com:";
  const auto one = MirrorStore::DefaultDirectory(long_host + "2222", "/srv/app");
  const auto other = MirrorStore::DefaultDirectory(long_host + "2223", "/srv/app");
  Expect(one != other, "two hosts alike in all that fits a name do not share a mirror: " + one.string());
  Expect(one.parent_path().filename().string().size() <= 64, "and the name still fits");
  const auto with_a_port = MirrorStore::DefaultDirectory("box:22", "/srv/app");
  Expect(with_a_port != MirrorStore::DefaultDirectory("box_22", "/srv/app"),
         "a host with a port and a host named like it do not share a mirror: " + with_a_port.string());
}

}

void TestMirrorStoreOpenSweepsAbandonedStaging() {
  TemporaryDirectory temp;
  MirrorStore store(temp.path() / "mirror");
  std::string error;
  Expect(store.Open(&error), "opens: " + error);
  Expect(std::filesystem::is_directory(store.staging()), "the staging directory exists");
  const std::filesystem::path abandoned = store.staging() / ".big.bin.microide-2147483646-0.tmp";
  const std::filesystem::path live = store.staging() / (".a.txt.microide-" + std::to_string(::getpid()) + "-1.tmp");
  const std::filesystem::path in_tree = store.tree() / "src/deep/.main.cpp.microide-2147483646-3.tmp";
  const std::filesystem::path live_in_tree =
      store.tree() / "src" / (".b.txt.microide-" + std::to_string(::getpid()) + "-2.tmp");
  const std::filesystem::path a_file = store.tree() / "src/deep/main.cpp";
  WriteFile(abandoned, "partial");
  WriteFile(live, "in progress");
  WriteFile(in_tree, "partial");
  WriteFile(live_in_tree, "in progress");
  WriteFile(a_file, "int main() {}\n");
  MirrorStore reopened(temp.path() / "mirror");
  Expect(reopened.Open(&error), "reopens: " + error);
  Expect(!std::filesystem::exists(abandoned), "a crashed writer's temporary is removed");
  Expect(std::filesystem::exists(live), "a live writer's stays");
  Expect(!std::filesystem::exists(in_tree),
         "a crashed writer's temporary beside the file it was writing, in the project's tree, is removed too");
  Expect(std::filesystem::exists(live_in_tree) && std::filesystem::exists(a_file),
         "a live writer's and the project's files stay");
}

void TestMirrorStoreRemoveSetsTheMirrorAsideBeforeDeletingIt() {
  TemporaryDirectory temp;
  const std::filesystem::path host_dir = temp.path() / "build-box";
  const std::filesystem::path mirror = host_dir / "app-1";
  const std::filesystem::path other = host_dir / "lib-2";
  const std::filesystem::path abandoned = host_dir / ".app-0.microide-staging.2147483646.0";
  const std::filesystem::path live = host_dir / (".app-9.microide-staging." + std::to_string(::getpid()) + ".7");
  for (const std::filesystem::path& dir : {mirror, other}) {
    WriteFile(dir / "meta" / "remote", "record");
    WriteFile(dir / "tree" / "src" / "main.c", "int main(void) { return 0; }\n");
  }
  WriteFile(abandoned / "tree" / "left.c", "a removal a crash cut short\n");
  WriteFile(live / "tree" / "busy.c", "a removal still running\n");
  std::string error;
  Expect(!MirrorStore::Remove(host_dir / "src", &error) && error.find("not a mirror") != std::string::npos,
         "a folder with no record is not removed: " + error);
  Expect(MirrorStore::Remove(mirror, &error), "removes: " + error);
  Expect(!std::filesystem::exists(mirror), "the mirror is gone");
  Expect(!std::filesystem::exists(abandoned), "and so is what a removal a crash cut short set aside");
  Expect(std::filesystem::exists(live / "tree" / "busy.c"), "a removal still in progress is left to finish");
  Expect(std::filesystem::exists(other / "tree" / "src" / "main.c"), "another mirror of the host stays");
  std::size_t entries = 0;
  for (const auto& entry : std::filesystem::directory_iterator(host_dir)) {
    (void)entry;
    ++entries;
  }
  Expect(entries == 2, "nothing else is left beside them: " + std::to_string(entries));
}

MirrorStore::Entry FileAt(std::string_view content) {
  MirrorStore::Entry file;
  file.has_remote = true;
  file.remote.size = content.size();
  file.remote.hash = util::HashContent(content);
  file.base = util::HashContent(content);
  return file;
}

void SaveFilesIn(MirrorStore& store, std::size_t files) {
  std::string error;
  Expect(store.Open(&error), "opens: " + error);
  for (std::size_t i = 0; i < files; ++i) {
    store.Put("src/f" + std::to_string(i) + ".c", FileAt("v1 " + std::to_string(i)));
  }
  Expect(store.Save(&error), "the first save: " + error);
}

void TestMirrorStoreAChangeIsAppendedNotRewritten() {
  TemporaryDirectory temp;
  std::string error;
  {
    MirrorStore store(temp.path() / "m");
    SaveFilesIn(store, 200);
    const std::string base = ReadFile(store.state_path());
    Expect(!std::filesystem::exists(store.state_log_path()), "the first save writes the whole state");
    store.Put("src/f7.c", FileAt("v2"));
    store.Erase("src/f8.c");
    store.Put("src/new.c", FileAt("new"));
    store.set_manifest_id(9);
    Expect(store.Save(&error), "a save of three changes: " + error);
    Expect(ReadFile(store.state_path()) == base, "the state is not rewritten for three files of 200");
    const std::uintmax_t log_size = std::filesystem::file_size(store.state_log_path());
    Expect(log_size < base.size() / 10, "the log holds the three: " + std::to_string(log_size) + " bytes");
  }
  MirrorStore reopened(temp.path() / "m");
  Expect(reopened.Open(&error), "reopens: " + error);
  Expect(reopened.entries().size() == 200 && reopened.manifest_id() == 9, "the base and the log, replayed");
  Expect(reopened.Find("src/f7.c")->base == util::HashContent("v2") && reopened.Find("src/f8.c") == nullptr &&
             reopened.Find("src/new.c") != nullptr && reopened.Find("src/f9.c")->base == util::HashContent("v1 9"),
         "the changed, erased and added entries are as last saved, the rest as the base");
  Expect(reopened.tally().files == 200, "and counted");
}

void TestMirrorStoreASaveWithNothingChangedWritesNothing() {
  TemporaryDirectory temp;
  std::string error;
  MirrorStore store(temp.path() / "m");
  SaveFilesIn(store, 50);
  const auto stamp = std::filesystem::last_write_time(store.state_path());
  MirrorStore::Entry same = *store.Find("src/f3.c");
  store.Put("src/f3.c", same);
  same.blocked = "the host refused it";
  same.pushed_manifest = 77;
  store.Put("src/f3.c", same);
  Expect(store.Save(&error), "saves: " + error);
  Expect(std::filesystem::last_write_time(store.state_path()) == stamp &&
             !std::filesystem::exists(store.state_log_path()),
         "an entry put back as it was, or changed only where nothing is persisted, is no change");
}

void TestMirrorStoreTheLogIsFoldedIntoTheStateOnceItGrows() {
  TemporaryDirectory temp;
  std::string error;
  std::size_t saves = 0;
  {
    MirrorStore store(temp.path() / "m");
    SaveFilesIn(store, 20);
    const std::string base = ReadFile(store.state_path());
    while (ReadFile(store.state_path()) == base) {
      store.Put("src/f" + std::to_string(saves % 20) + ".c", FileAt("round " + std::to_string(saves)));
      Expect(store.Save(&error), "saves: " + error);
      Expect(++saves < 2000, "the log is folded in at some size");
    }
    Expect(!std::filesystem::exists(store.state_log_path()), "the folded log is removed");
    Expect(saves > 100, "and not too often: after " + std::to_string(saves) + " saves");
  }
  MirrorStore reopened(temp.path() / "m");
  Expect(reopened.Open(&error), "reopens: " + error);
  const std::size_t last = saves - 1;
  Expect(reopened.Find("src/f" + std::to_string(last % 20) + ".c")->base ==
             util::HashContent("round " + std::to_string(last)),
         "the newest change survives the fold");
}

void TestMirrorStoreALogOlderThanItsStateIsIgnored() {
  TemporaryDirectory temp;
  std::string error;
  const std::filesystem::path stale = temp.path() / "stale.log";
  {
    MirrorStore store(temp.path() / "m");
    SaveFilesIn(store, 20);
    store.Put("src/f1.c", FileAt("in the old log"));
    Expect(store.Save(&error), "a delta: " + error);
    std::filesystem::copy_file(store.state_log_path(), stale);
    for (std::size_t i = 0; i < 20; ++i) {
      store.Put("src/f" + std::to_string(i) + ".c", FileAt("folded"));
    }
    Expect(store.Save(&error), "every entry changed: the state is rewritten");
    Expect(!std::filesystem::exists(store.state_log_path()), "and its log removed");
    std::filesystem::copy_file(stale, store.state_log_path());
  }
  MirrorStore reopened(temp.path() / "m");
  Expect(reopened.Open(&error), "reopens: " + error);
  Expect(reopened.Find("src/f1.c")->base == util::HashContent("folded"),
         "a log the crash left beside the newer state it was folded into is not replayed over it");
  Expect(reopened.Save(&error) && !std::filesystem::exists(reopened.state_log_path()),
         "and the next save starts the log over");
}

void TestMirrorStoreATornLogTailLosesOnlyTheLastSave() {
  TemporaryDirectory temp;
  std::string error;
  {
    MirrorStore store(temp.path() / "m");
    SaveFilesIn(store, 20);
    store.Put("src/f1.c", FileAt("first delta"));
    Expect(store.Save(&error), "saves: " + error);
    store.Put("src/f2.c", FileAt("second delta"));
    Expect(store.Save(&error), "saves: " + error);
  }
  MirrorStore store(temp.path() / "m");
  std::filesystem::resize_file(store.state_log_path(), std::filesystem::file_size(store.state_log_path()) - 3);
  const std::string base = ReadFile(store.state_path());
  Expect(store.Open(&error), "reopens: " + error);
  Expect(store.Find("src/f1.c")->base == util::HashContent("first delta") &&
             store.Find("src/f2.c")->base == util::HashContent("v1 2"),
         "the save the cut tore is lost, the one before it is not");
  store.Put("src/f3.c", FileAt("after the cut"));
  Expect(store.Save(&error), "saves: " + error);
  Expect(ReadFile(store.state_path()) != base && !std::filesystem::exists(store.state_log_path()),
         "a log with a torn tail is not appended to: the state is rewritten");
  MirrorStore again(temp.path() / "m");
  Expect(again.Open(&error) && again.Find("src/f3.c")->base == util::HashContent("after the cut") &&
             again.Find("src/f1.c")->base == util::HashContent("first delta"),
         "and holds everything since");
}

void TestMirrorLockIsHeldByOneOpenerUntilItCloses() {
  TemporaryDirectory temp;
  const std::filesystem::path meta = temp.path() / "meta";
  std::string error;
  auto first = std::make_unique<MirrorLock>(meta);
  Expect(first->Take(&error) == MirrorLock::Result::Held, "the first opener holds the lock: " + error);
  Expect(first->Take(&error) == MirrorLock::Result::Held, "taking it again keeps it");
  MirrorLock second(meta);
  Expect(second.Take(&error) == MirrorLock::Result::HeldElsewhere, "a second opener of the folder is refused");
  Expect(second.Take(&error) == MirrorLock::Result::HeldElsewhere, "and stays refused while the first holds it");
  first.reset();
  Expect(second.Take(&error) == MirrorLock::Result::Held, "once the first closes, the second takes the lock");
  MirrorLock third(meta);
  Expect(third.Take(&error) == MirrorLock::Result::HeldElsewhere, "a third is refused while the second holds it");
}

void TestMirrorLockIsHeldUntilItsLastOwnerReleasesIt() {
  TemporaryDirectory dir;
  const std::filesystem::path meta = dir.path() / "meta";
  std::string error;
  MirrorLock shared(meta);
  Expect(shared.Take(&error) == MirrorLock::Result::Held, "the closing project holds the lock: " + error);
  Expect(shared.Take(&error) == MirrorLock::Result::Held, "the project reopened after it shares it");
  MirrorLock other(meta);
  shared.Release();
  Expect(other.Take(&error) == MirrorLock::Result::HeldElsewhere, "one owner left keeps every other window out");
  shared.Release();
  Expect(other.Take(&error) == MirrorLock::Result::Held, "the last one frees it: " + error);
  shared.Release();
  Expect(shared.Take(&error) == MirrorLock::Result::HeldElsewhere, "a released lock is taken anew, never assumed");
}

void TestMirrorLockIsFreeOnceClosedThoughAChildStillHoldsItsDescriptor() {
  TemporaryDirectory dir;
  const std::filesystem::path meta = dir.path() / "meta";
  std::string error;
  auto closing = std::make_unique<MirrorLock>(meta);
  Expect(closing->Take(&error) == MirrorLock::Result::Held, "the lock is taken: " + error);
  std::vector<util::UniqueFd> starting_child;
  for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) {
    std::error_code gone;
    if (std::filesystem::read_symlink(entry.path(), gone) == closing->path()) {
      starting_child.emplace_back(::fcntl(std::stoi(entry.path().filename().string()), F_DUPFD_CLOEXEC, 0));
    }
  }
  Expect(starting_child.size() == 1 && starting_child.front().IsValid(), "a child inherited its descriptor");
  closing.reset();
  MirrorLock next(meta);
  Expect(next.Take(&error) == MirrorLock::Result::Held, "closing it frees the lock before the child runs its program");
}

std::byte StateVersionOf(const std::filesystem::path& state) {
  const auto record = persistence::PersistedRecordReader::ReadFile(state);
  Expect(record.has_value() && !record->body.empty(), "the state file is readable");
  return record->body.front();
}

void WriteStateAsTheVersionBefore(const std::filesystem::path& state) {
  auto record = persistence::PersistedRecordReader::ReadFile(state);
  Expect(record.has_value() && !record->body.empty(), "the state file is readable");
  record->body.front() = static_cast<std::byte>(std::to_integer<int>(record->body.front()) - 1);
  Expect(persistence::PersistedRecordWriter::WriteFile(state, record->body, 0), "the older state is written");
}

void TestMirrorStoreTheFirstSaveOverAnOlderStateRewritesIt() {
  TemporaryDirectory temp;
  std::string error;
  std::filesystem::path state;
  std::byte current{};
  {
    MirrorStore store(temp.path() / "m");
    Expect(store.Open(&error), "a new mirror opens: " + error);
    for (int i = 0; i < 40; ++i) {
      Edit(store, "f" + std::to_string(i) + ".c", [](MirrorStore::Entry& entry) { entry.has_remote = true; });
    }
    Expect(store.Save(&error), "it saves: " + error);
    state = store.state_path();
    current = StateVersionOf(state);
  }
  WriteStateAsTheVersionBefore(state);
  MirrorStore upgraded(temp.path() / "m");
  Expect(upgraded.Open(&error) && upgraded.entries().size() == 40, "a state of the version before opens: " + error);
  Edit(upgraded, "f1.c", [](MirrorStore::Entry& entry) { entry.unacknowledged = {util::HashContent("sent")}; });
  Expect(upgraded.Save(&error), "one changed entry saves: " + error);
  Expect(StateVersionOf(state) == current && !std::filesystem::exists(upgraded.state_log_path()),
         "the state is rewritten in this version: a log beside the older one would hold fields its reader cannot tell");
}

void RegisterMirrorStoreTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MirrorStore/MirrorLockIsHeldByOneOpenerUntilItCloses", TestMirrorLockIsHeldByOneOpenerUntilItCloses);
  AddTest(tests, "MirrorStore/MirrorLockIsHeldUntilItsLastOwnerReleasesIt",
          TestMirrorLockIsHeldUntilItsLastOwnerReleasesIt);
  AddTest(tests, "MirrorStore/MirrorLockIsFreeOnceClosedThoughAChildStillHoldsItsDescriptor",
          TestMirrorLockIsFreeOnceClosedThoughAChildStillHoldsItsDescriptor);
  AddTest(tests, "MirrorStore/AChangeIsAppendedNotRewritten", TestMirrorStoreAChangeIsAppendedNotRewritten);
  AddTest(tests, "MirrorStore/ASaveWithNothingChangedWritesNothing", TestMirrorStoreASaveWithNothingChangedWritesNothing);
  AddTest(tests, "MirrorStore/TheLogIsFoldedIntoTheStateOnceItGrows",
          TestMirrorStoreTheLogIsFoldedIntoTheStateOnceItGrows);
  AddTest(tests, "MirrorStore/ALogOlderThanItsStateIsIgnored", TestMirrorStoreALogOlderThanItsStateIsIgnored);
  AddTest(tests, "MirrorStore/ATornLogTailLosesOnlyTheLastSave", TestMirrorStoreATornLogTailLosesOnlyTheLastSave);
  AddTest(tests, "MirrorStore/ACutObjectIsWrittenAgain", TestMirrorStoreACutObjectIsWrittenAgain);
  AddTest(tests, "MirrorStore/RoundTrips", TestMirrorStoreRoundTrips);
  AddTest(tests, "MirrorStore/TheFirstSaveOverAnOlderStateRewritesIt",
          TestMirrorStoreTheFirstSaveOverAnOlderStateRewritesIt);
  AddTest(tests, "MirrorStore/OpenSweepsAbandonedStaging", TestMirrorStoreOpenSweepsAbandonedStaging);
  AddTest(tests, "MirrorStore/RemoveSetsTheMirrorAsideBeforeDeletingIt",
          TestMirrorStoreRemoveSetsTheMirrorAsideBeforeDeletingIt);
  AddTest(tests, "MirrorStore/CorruptStateIsAnError", TestMirrorStoreCorruptStateIsAnError);
  AddTest(tests, "MirrorStore/JournalOverridesALaggingState", TestMirrorStoreJournalOverridesALaggingState);
  AddTest(tests, "MirrorStore/PulledHintIsAppendedAndSurvivesATornTail",
          TestMirrorStorePulledHintIsAppendedAndSurvivesATornTail);
  AddTest(tests, "MirrorStore/JournalCarriesPullsTheStateLacks", TestMirrorStoreJournalCarriesPullsTheStateLacks);
  AddTest(tests, "MirrorStore/CheckLocal", TestMirrorStoreCheckLocal);
  AddTest(tests, "MirrorStore/DefaultDirectory", TestMirrorStoreDefaultDirectory);
}

}

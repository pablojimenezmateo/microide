#include "TestSupport.h"
#include "support/DesktopTrash.h"
#include "support/CounterDelta.h"
#include "support/MirrorSession.h"
#include "support/StoppedProcess.h"

#include "platform/Trash.h"
#include "project/FileWriteGate.h"
#include "project/remote/MirrorObjects.h"
#include "project/remote/MirrorPush.h"
#include "project/remote/MirrorRoutingWriteGate.h"
#include "project/remote/MirrorStore.h"
#include "project/remote/MirrorSyncEngine.h"
#include "project/remote/MirrorWriteGate.h"
#include "project/remote/RecentlyDeleted.h"
#include "project/remote/RemoteConnection.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteWorkspace.h"
#include "support/TestPaths.h"
#include "util/ContentHash.h"
#include "util/CrashPoint.h"
#include "util/Parse.h"
#include "util/PerformanceCounters.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <thread>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

namespace microide::tests {
namespace {

namespace remote = project::remote;
using ContentState = remote::MirrorSyncEngine::ContentState;

void TestMirrorInitialSyncAndHostChanges() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "alpha\n");
  WriteFile(session.host / "src/b.cpp", "int b;\n");
  WriteFile(session.host / "doomed.txt", "bye\n");
  std::filesystem::create_symlink("a.txt", session.host / "link");
  session.Connect();
  session.Sync();
  const auto status = session.engine->status();
  Expect(status.error.empty() && status.synced_once() && !status.syncing, "synced: " + status.error);
  Expect(ReadFile(session.Tree("a.txt")) == "alpha\n" && ReadFile(session.Tree("src/b.cpp")) == "int b;\n",
         "the mirror holds the host's bytes");
  Expect(std::filesystem::is_symlink(session.Tree("link")) &&
             std::filesystem::read_symlink(session.Tree("link")) == "a.txt",
         "an in-root link is a link in the mirror");
  Expect(session.engine->StateOf("a.txt") == ContentState::Current, "a pulled file is current");

  WriteFile(session.host / "a.txt", "alpha v2\n");
  std::filesystem::remove(session.host / "doomed.txt");
  WriteFile(session.host / "new/c.txt", "c\n");
  session.Sync();
  Expect(ReadFile(session.Tree("a.txt")) == "alpha v2\n", "an edit on the host is pulled");
  Expect(!std::filesystem::exists(session.Tree("doomed.txt")), "a delete on the host is applied");
  Expect(ReadFile(session.Tree("new/c.txt")) == "c\n", "a new host file arrives");
  Expect(session.engine->StateOf("doomed.txt") == ContentState::Unknown, "and the deleted one is gone");
}

void TestMirrorFlushesAPullOncePerSaveNotPerFile() {
  MirrorSession session;
  for (int i = 0; i < 300; ++i) {
    WriteFile(session.host / ("f" + std::to_string(i) + ".txt"), "content " + std::to_string(i) + "\n");
  }
  session.Connect();
  util::ResetPerformanceCounters();
  session.Sync();
  Expect(session.engine->status().error.empty(), "synced: " + session.engine->status().error);
  Expect(ReadFile(session.Tree("f299.txt")) == "content 299\n", "the files are there");
  Expect(util::ReadPerformanceCounter(util::PerfCounterId::RemoteTreeFileFsyncs) == 0,
         "no pulled file was flushed on its own: " +
             std::to_string(util::ReadPerformanceCounter(util::PerfCounterId::RemoteTreeFileFsyncs)));
  const std::uint64_t flushes = util::ReadPerformanceCounter(util::PerfCounterId::RemoteTreeFlushes);
  Expect(flushes >= 1 && flushes <= 4,
         "the tree is flushed once per state save: " + std::to_string(flushes));
}

void TestMirrorRecordsChangedOnHost() {
  using Kind = remote::HostChange::Kind;
  MirrorSession session;
  WriteFile(session.host / "a.txt", "alpha\n");
  WriteFile(session.host / "doomed.txt", "bye\n");
  WriteFile(session.host / "mine.txt", "mine\n");
  session.Connect();
  session.Sync();
  Expect(session.engine->HostChanges().empty(), "the first sync is not a list of host changes");

  WriteFile(session.Tree("mine.txt"), "edited here\n");
  session.engine->NotifyLocalWrite("mine.txt");
  session.engine->Flush();
  session.Sync();
  Expect(session.engine->HostChanges().empty(), "a push the host echoes back is not a host change");

  WriteFile(session.host / "a.txt", "alpha v2\n");
  std::filesystem::remove(session.host / "doomed.txt");
  session.Sync();
  WriteFile(session.host / "new.txt", "n\n");
  session.Sync();
  const auto changes = session.engine->HostChanges();
  Expect(changes.size() == 3, "three host changes, got " + std::to_string(changes.size()));
  Expect(changes.size() == 3 && changes[0].path == "new.txt" && changes[0].kind == Kind::Added,
         "newest first: the added file");
  const auto find = [&](std::string_view path) -> const remote::HostChange* {
    for (const auto& change : changes) {
      if (change.path == path) {
        return &change;
      }
    }
    return nullptr;
  };
  const auto* a = find("a.txt");
  Expect(a != nullptr && a->kind == Kind::Modified && a->previous == util::HashContent("alpha\n"),
         "a modification remembers the version the user last had");
  std::optional<std::filesystem::path> before;
  session.engine->FetchPreviousCopy("a.txt", [&](std::optional<std::filesystem::path> copy, std::string) {
    before = std::move(copy);
  });
  session.engine->Flush();
  Expect(before.has_value() && ReadFile(*before) == "alpha\n",
         "the version before the change comes back from the object store for a compare");
  const auto* doomed = find("doomed.txt");
  Expect(doomed != nullptr && doomed->kind == Kind::Deleted, "a host delete is listed");
  Expect(session.engine->status().host_changes >= 3, "the status counts them");
  const auto announced = session.engine->HostChangesSince(0);
  Expect(announced.files == 3 && !announced.more, "since nothing was announced, all three are new");
  Expect(session.engine->HostChangesSince(announced.through).files == 0,
         "once announced, the same changes are not new again");
  WriteFile(session.host / "later.txt", "l\n");
  session.Sync();
  const auto later = session.engine->HostChangesSince(announced.through);
  Expect(later.files == 1 && !later.more,
         "one more change on the host is one new file, not the list's running total of " +
             std::to_string(session.engine->status().host_changed_files));
  std::filesystem::remove(session.host / "later.txt");
  session.Sync();

  std::filesystem::remove(session.host / "new.txt");
  session.Sync();
  const auto after = session.engine->HostChanges();
  Expect(after.size() == 2 && std::none_of(after.begin(), after.end(),
                                           [](const auto& change) { return change.path == "new.txt"; }),
         "added then deleted on the host is nothing the user ever had");
  session.engine->ClearHostChanges();
  Expect(session.engine->HostChanges().empty() && session.engine->status().host_changes == 0,
         "Clear empties the list");

  const std::uint64_t before_flood = session.engine->HostChangesSince(0).through;
  for (std::size_t i = 0; i <= remote::HostChangeList::kMaxFiles; ++i) {
    WriteFile(session.host / ("flood-" + std::to_string(i) + ".txt"), "f\n");
  }
  session.Sync();
  const auto flood = session.engine->HostChangesSince(before_flood);
  Expect(flood.files == remote::HostChangeList::kMaxFiles && flood.more,
         "past the list's cap the tally says there were more, not the cap as an exact count");
}

void TestMirrorKeepsEveryReplacedVersionOfAFile() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "v1\n");
  WriteFile(session.host / "doomed.txt", "last words\n");
  session.Connect();
  session.Sync();
  Expect(session.engine->FileVersions("a.txt").empty(), "the first sync replaced nothing");

  WriteFile(session.host / "a.txt", "v2\n");
  session.Sync();
  WriteFile(session.host / "a.txt", "v3\n");
  std::filesystem::remove(session.host / "doomed.txt");
  session.Sync();
  auto versions = session.engine->FileVersions("a.txt");
  Expect(versions.size() == 2 && versions[0].hash == util::HashContent("v2\n") &&
             versions[1].hash == util::HashContent("v1\n"),
         "both replaced versions, newest first: " + std::to_string(versions.size()));
  Expect(!versions.empty() && versions[0].replaced_at > 1'600'000'000, "each with the time it was replaced");
  const auto doomed = session.engine->FileVersions("doomed.txt");
  Expect(doomed.size() == 1 && doomed[0].hash == util::HashContent("last words\n"),
         "a file the host deleted keeps its last version");

  std::optional<std::filesystem::path> copy;
  session.engine->FetchVersionCopy("a.txt", util::HashContent("v1\n"),
                                   [&](std::optional<std::filesystem::path> fetched, std::string) {
                                     copy = std::move(fetched);
                                   });
  session.engine->Flush();
  Expect(copy.has_value() && ReadFile(*copy) == "v1\n", "the oldest version's bytes come back for a compare");

  session.engine->ClearHostChanges();
  Expect(session.engine->FileVersions("a.txt").size() == 2, "Clear empties Changed on Host, not the history");

  session.engine->PersistNow().wait();
  session.Connect();
  session.Sync();
  versions = session.engine->FileVersions("a.txt");
  Expect(versions.size() == 2 && versions[0].hash == util::HashContent("v2\n"),
         "the history is the mirror's, not the session's: " + std::to_string(versions.size()));

  const std::string hex = util::HashContent("v1\n").Hex();
  Expect(std::filesystem::remove(session.store->meta() / "objects" / hex.substr(0, 2) / hex),
         "the oldest version's object is where the store keeps it");
  versions = session.engine->FileVersions("a.txt");
  Expect(versions.size() == 1 && versions[0].hash == util::HashContent("v2\n"),
         "a version without bytes is not offered: " + std::to_string(versions.size()));
}

void TestMirrorPulledFilesAreTrustedAtOnce() {
  MirrorSession session;
  WriteFile(session.host / "old.txt", "four\n");
  const auto an_hour_ago = std::filesystem::file_time_type::clock::now() - std::chrono::hours(1);
  std::filesystem::last_write_time(session.host / "old.txt", an_hour_ago);
  session.Connect();
  session.Sync();
  const remote::MirrorStore::Entry* entry = session.store->Find("old.txt");
  Expect(entry != nullptr && entry->local_known, "the pulled file's stat is recorded as trustworthy");
  Expect(std::filesystem::last_write_time(session.Tree("old.txt")) ==
             std::filesystem::last_write_time(session.host / "old.txt"),
         "it carries the host's mtime");
  WriteFile(session.Tree("old.txt"), "FOUR\n");
  session.Sync();
  Expect(ReadFile(session.host / "old.txt") == "FOUR\n",
         "a same-size rewrite in the mirror is still seen, and pushed");
}

void TestMirrorPullsLargeFilesLast() {
  MirrorSession session;
  const std::string big(9 * 1024 * 1024 + 3, 'L');
  WriteFile(session.host / "big.bin", big);
  WriteFile(session.host / "huge.bin", std::string(2 * 1024 * 1024, 'H'));
  WriteFile(session.host / "small.txt", "s\n");
  remote::MirrorSyncEngine::Options options;
  options.max_file_bytes = 10 * 1024 * 1024;
  options.large_file_bytes = 1024 * 1024;
  session.Connect(options);
  session.Sync();
  Expect(ReadFile(session.Tree("small.txt")) == "s\n", "small files arrive");
  Expect(std::filesystem::exists(session.Tree("big.bin")) &&
             std::filesystem::file_size(session.Tree("big.bin")) == big.size(),
         "a large file arrives too");
  Expect(std::filesystem::exists(session.Tree("huge.bin")), "each large file, one after the other");
  options.max_file_bytes = 4 * 1024 * 1024;
  MirrorSession capped;
  WriteFile(capped.host / "big.bin", big);
  capped.Connect(options);
  capped.Sync();
  Expect(!std::filesystem::exists(capped.Tree("big.bin")) &&
             capped.engine->StateOf("big.bin") == ContentState::Absent,
         "a file over the ceiling stays absent, and says so");
}

void TestMirrorLargePullsAtTheSameTimeEachLandTheirOwnBytes() {
  MirrorSession session;
  WriteFile(session.host / "a.bin", "a\n");
  WriteFile(session.host / "b.bin", "b\n");
  remote::MirrorSyncEngine::Options options;
  options.large_file_bytes = 64 * 1024;
  session.Connect(options);
  session.Sync();
  const std::string a_bytes(6 * 1024 * 1024, 'A');
  const std::string b_bytes(6 * 1024 * 1024, 'B');
  WriteFile(session.host / "a.bin", a_bytes);
  WriteFile(session.host / "b.bin", b_bytes);
  const auto changed = [&](std::string path, const std::string& content) {
    session.engine->WatchSink()(remote::RemoteWorkspace::WatchDelta{
        .manifest_id = 1U << 20,
        .deleted = {},
        .rows = {remote::ManifestRow{.path = std::move(path),
                                     .kind = remote::ManifestEntryKind::File,
                                     .size = content.size(),
                                     .mode = 0644,
                                     .mtime_ns = 0,
                                     .hash = util::HashContent(content),
                                     .link_target = {}}},
        .repository_moved = false});
  };
  changed("a.bin", a_bytes);
  changed("b.bin", b_bytes);
  session.engine->Flush();
  Expect(ReadFile(session.Tree("a.bin")) == a_bytes, "the first large file holds its own bytes");
  Expect(ReadFile(session.Tree("b.bin")) == b_bytes, "and the second holds its own");
  Expect(session.engine->StateOf("a.bin") == ContentState::Current &&
             session.engine->StateOf("b.bin") == ContentState::Current,
         "both are current");
  Expect(std::filesystem::is_empty(session.store->meta() / "incoming"), "no staged copy is left behind");
}

void TestMirrorPullsAnEditAsADelta() {
  MirrorSession session;
  std::string source;
  for (int i = 0; i < 4000; ++i) {
    source += "int function_" + std::to_string(i) + "(int x) { return x * " + std::to_string(i) + "; }\n";
  }
  InitializeGitRepo(session.host);
  WriteFile(session.host / "big.cpp", source);
  WriteFile(session.host / "small.txt", "v1\n");
  CommitAll(session.host, "init", "mirror delta");
  session.Connect();
  session.Sync();
  Expect(session.engine->status().pulled_as_delta == 0, "a first pull has nothing to diff against");

  std::string edited = source;
  const std::size_t at = edited.find("int function_2000(");
  edited.replace(at, edited.find('\n', at) - at, "int function_2000(int x) { return -x; }");
  WriteFile(session.host / "big.cpp", edited);
  WriteFile(session.host / "small.txt", "v2\n");
  session.Sync();
  Expect(ReadFile(session.Tree("big.cpp")) == edited && ReadFile(session.Tree("small.txt")) == "v2\n",
         "the mirror has the host's new bytes");
  Expect(session.engine->status().pulled_as_delta == 1,
         "the big edit arrived as a delta, the tiny one whole: " +
             std::to_string(session.engine->status().pulled_as_delta));
  Expect(session.engine->StateOf("big.cpp") == ContentState::Current, "and the file is current");
}

void TestMirrorRefillsKnownBytesFromItsObjectStore() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", std::string(5000, 'A'));
  session.Connect();
  session.Sync();
  WriteFile(session.host / "a.txt", std::string(5000, 'B'));
  session.Sync();
  Expect(session.engine->status().pulled_from_store == 0, "new bytes come from the host");
  WriteFile(session.host / "a.txt", std::string(5000, 'A'));
  session.Sync();
  Expect(ReadFile(session.Tree("a.txt")) == std::string(5000, 'A'), "the mirror has the bytes back");
  Expect(session.engine->status().pulled_from_store == 1,
         "they came from the object store, not the link: " +
             std::to_string(session.engine->status().pulled_from_store));
  remote::MirrorObjects objects(session.mirror_dir / "meta" / "objects");
  const util::ContentHash a = util::HashContent(std::string(5000, 'A'));
  const util::ContentHash b = util::HashContent(std::string(5000, 'B'));
  Expect(objects.Has(a) && objects.Has(b), "both versions are stored under the default budget");
  const auto swept = objects.Sweep({a.Hex()}, 0);
  Expect(objects.Has(a) && !objects.Has(b) && swept.removed == 1,
         "a zero budget drops what nothing needs, never what a path does");
}

void TestMirrorPullsAFileOverSixtyFourMegabytes() {
  MirrorSession session;
  std::string big(64 * 1024 * 1024 + 4097, '\0');
  for (std::size_t i = 0; i < big.size(); i += 4093) {
    big[i] = static_cast<char>('a' + (i / 4093) % 26);
  }
  WriteFile(session.host / "data/huge.bin", big);
  WriteFile(session.host / "small.txt", "s\n");
  session.Connect();
  session.Sync();
  Expect(session.engine->status().error.empty(), "synced: " + session.engine->status().error);
  Expect(std::filesystem::exists(session.Tree("data/huge.bin")) &&
             util::HashFileContent(session.Tree("data/huge.bin")) == util::HashContent(big),
         "the whole file arrived, byte for byte");
  Expect(session.engine->StateOf("data/huge.bin") == ContentState::Current, "and it is current");
  std::error_code ignored;
  Expect(std::filesystem::is_empty(session.mirror_dir / "meta" / "incoming", ignored),
         "no staging copy is left behind");
}

void TestMirrorPrioritizedLargeFileStreamsAtOnce() {
  MirrorSession session;
  std::string big(64 * 1024 * 1024 + 4097, '\0');
  for (std::size_t i = 0; i < big.size(); i += 4093) {
    big[i] = static_cast<char>('a' + (i / 4093) % 26);
  }
  WriteFile(session.host / "logs/big.log", big);
  WriteFile(session.host / "small.txt", "s\n");
  remote::MirrorSyncEngine::Options options;
  options.max_file_bytes = 1024 * 1024;
  session.Connect(options);
  session.Sync();
  Expect(!std::filesystem::exists(session.Tree("logs/big.log")) &&
             session.engine->StateOf("logs/big.log") == ContentState::Absent,
         "the backfill did not pull it");
  std::atomic<bool> landed{false};
  session.engine->Prioritize({"logs/big.log"}, [&] { landed = true; });
  session.engine->Flush();
  Expect(landed.load(), "the caller hears when it has landed (an editor opens it then)");
  Expect(util::HashFileContent(session.Tree("logs/big.log")) == util::HashContent(big) &&
             session.engine->StateOf("logs/big.log") == ContentState::Current,
         "opening it streams it now: " + session.engine->status().error);
  std::error_code ignored;
  Expect(std::filesystem::is_empty(session.mirror_dir / "meta" / "incoming", ignored),
         "no staging copy is left behind");
}

void TestMirrorSkipsAnUnreadableHostFile() {
  MirrorSession session;
  WriteFile(session.host / "ok.txt", "ok\n");
  WriteFile(session.host / "secret.txt", "no\n");
  std::filesystem::permissions(session.host / "secret.txt", std::filesystem::perms::none);
  if (::access((session.host / "secret.txt").c_str(), R_OK) == 0) {
    return;
  }
  session.Connect();
  session.Sync();
  const auto status = session.engine->status();
  Expect(status.error.empty() && status.synced_once(), "the sync succeeds: " + status.error);
  Expect(!std::filesystem::exists(session.Tree("secret.txt")), "the unreadable file is not mirrored");
  Expect(ReadFile(session.Tree("ok.txt")) == "ok\n", "everything else arrives");
  std::filesystem::permissions(session.host / "secret.txt", std::filesystem::perms::owner_all);
  session.Sync();
  Expect(session.engine->status().unreadable == 0 && ReadFile(session.Tree("secret.txt")) == "no\n",
         "made readable, the next sync pulls it");
}


bool MadeUnreadable(const std::filesystem::path& path) {
  std::filesystem::permissions(path, std::filesystem::perms::none);
  return ::access(path.c_str(), R_OK) != 0;
}

void TestMirrorAHostFileTurningUnreadableKeepsItsMirrorCopy() {
  MirrorSession session;
  WriteFile(session.host / "ok.txt", "ok\n");
  WriteFile(session.host / "secret.txt", "first\n");
  session.Connect();
  session.Sync();
  Expect(ReadFile(session.Tree("secret.txt")) == "first\n", "the file is pulled while readable");
  if (!MadeUnreadable(session.host / "secret.txt")) {
    return;
  }
  const CounterDelta reads_counted(util::PerfCounterId::RemoteFileReads);
  session.Sync();
  const auto status = session.engine->status();
  const remote::MirrorStore::Entry* entry = session.store->Find("secret.txt");
  Expect(status.error.empty() && status.unreadable == 1 && status.first_unreadable.starts_with("secret.txt"),
         "the sync succeeds and counts the file the host cannot read: error=\"" + status.error +
             "\" unreadable=" + std::to_string(status.unreadable) + " first=" + status.first_unreadable);
  Expect(ReadFile(session.Tree("secret.txt")) == "first\n" && entry != nullptr && entry->has_remote &&
             entry->remote.hash == util::HashContent("first\n"),
         "the mirror keeps its copy and the entry as last listed");
  Expect(reads_counted() == 0 && session.engine->StateOf("secret.txt") == ContentState::Current,
         "nothing is fetched and the copy stays current");
  std::filesystem::permissions(session.host / "secret.txt", std::filesystem::perms::owner_all);
  WriteFile(session.host / "secret.txt", "second\n");
  session.Sync();
  Expect(session.engine->status().unreadable == 0 && ReadFile(session.Tree("secret.txt")) == "second\n",
         "readable again with new content, the next sync pulls it and counts nothing unreadable");
}

void TestMirrorAHostFileUnreadableFromTheStartIsListedButNotPulled() {
  MirrorSession session;
  WriteFile(session.host / "ok.txt", "ok\n");
  WriteFile(session.host / "secret.txt", "no\n");
  if (!MadeUnreadable(session.host / "secret.txt")) {
    return;
  }
  session.Connect();
  session.Sync();
  Expect(session.store->Find("secret.txt") == nullptr && !std::filesystem::exists(session.Tree("secret.txt")),
         "a file never readable gets no entry and no copy");
  Expect(session.engine->StateOf("secret.txt") == ContentState::HostUnreadable &&
             session.engine->StateOf("never.txt") == ContentState::Unknown,
         "but the engine knows the host lists it");
  session.Connect();
  Expect(session.engine->StateOf("secret.txt") == ContentState::Unknown,
         "a relinked engine knows nothing the host has not listed to it");
  session.Sync();
  Expect(session.engine->StateOf("secret.txt") == ContentState::HostUnreadable, "until its first listing");
  std::filesystem::remove(session.host / "secret.txt");
  session.Sync();
  Expect(session.engine->StateOf("secret.txt") == ContentState::Unknown && session.engine->status().unreadable == 0,
         "a later listing without the row forgets it");
}

void TestMirrorAFileTheHostCanReadAgainIsNoLongerCountedUnreadable() {
  MirrorSession session;
  WriteFile(session.host / "locked.txt", "locked\n");
  WriteFile(session.host / "removed.txt", "removed\n");
  WriteFile(session.host / "secret.txt", "secret\n");
  if (!MadeUnreadable(session.host / "locked.txt") || !MadeUnreadable(session.host / "removed.txt") ||
      !MadeUnreadable(session.host / "secret.txt")) {
    return;
  }
  session.Connect();
  bool native = false;
  std::string error;
  Expect(session.workspace->SubscribeWatch(session.engine->WatchSink(), &native, &error), "the watch starts: " + error);
  session.Sync();
  Expect(session.engine->status().unreadable == 3, "three files cannot be read");
  std::filesystem::permissions(session.host / "secret.txt", std::filesystem::perms::owner_all);
  std::filesystem::remove(session.host / "removed.txt");
  Await([&] { return std::filesystem::exists(session.Tree("secret.txt")); }, "the file made readable arrives");
  Await([&] { return session.engine->StateOf("removed.txt") == ContentState::Unknown; }, "the removed one is forgotten");
  session.Settle();
  const auto status = session.engine->status();
  Expect(status.unreadable == 1 && status.first_unreadable.starts_with("locked.txt"),
         "with no new listing, only the file still locked is reported: " + std::to_string(status.unreadable) + ", " +
             status.first_unreadable);
}

void TestMirrorAnEditToAFileTheHostCannotReadWaitsUntilItCan() {
  MirrorSession session;
  WriteFile(session.host / "secret.txt", "first\n");
  session.Connect();
  session.Sync();
  if (!MadeUnreadable(session.host / "secret.txt")) {
    return;
  }
  WriteFile(session.Tree("secret.txt"), "edited here\n");
  const CounterDelta writes_counted(util::PerfCounterId::RemoteFileWrites);
  for (int sync = 0; sync < 3; ++sync) {
    session.engine->RescanLocalAndSync();
    session.engine->Flush();
  }
  session.Settle();
  const std::uint64_t writes = writes_counted();
  std::filesystem::permissions(session.host / "secret.txt", std::filesystem::perms::owner_all);
  const remote::MirrorStore::Entry* entry = session.store->Find("secret.txt");
  Expect(writes == 0, "a sync does not try a write the host cannot check: " + std::to_string(writes) +
                          " writes for 3 syncs");
  Expect(ReadFile(session.host / "secret.txt") == "first\n" &&
             ReadFile(session.Tree("secret.txt")) == "edited here\n" && entry != nullptr && entry->push_pending &&
             session.engine->status().unreadable == 1,
         "the host's file is untouched, the edit waits here, and the status counts the file the host cannot read");
  session.engine->RescanLocalAndSync();
  session.engine->Flush();
  Await([&]() { return ReadFile(session.host / "secret.txt") == "edited here\n"; }, "readable again, the next sync pushes the edit");
}

void TestMirrorCountsAnEditHeldUntilTheHostReadsApartFromASaveItCanSend() {
  MirrorSession session;
  WriteFile(session.host / "secret.txt", "first\n");
  WriteFile(session.host / "locked.txt", "never edited here\n");
  WriteFile(session.host / "ok.txt", "ok\n");
  session.Connect();
  session.Sync();
  if (!MadeUnreadable(session.host / "secret.txt") || !MadeUnreadable(session.host / "locked.txt")) {
    return;
  }
  WriteFile(session.Tree("secret.txt"), "edited here\n");
  session.engine->RescanLocalAndSync();
  session.engine->Flush();
  session.Settle();
  const auto held = session.engine->status();
  Expect(held.unreadable == 2 && held.dirty == 1 && held.dirty_until_host_reads == 1,
         "of two files the host cannot read, the one edited here is an unsent save that waits for the host to read "
         "it (soak 464a40fee2bd: such a project owes nothing it can send, and its status could not say so): " +
             std::to_string(held.unreadable) + " unreadable, " + std::to_string(held.dirty) + " unsent, " +
             std::to_string(held.dirty_until_host_reads) + " of them held");

  std::filesystem::permissions(session.host / "secret.txt", std::filesystem::perms::owner_all);
  session.engine->RescanLocalAndSync();
  session.engine->Flush();
  Await([&]() { return ReadFile(session.host / "secret.txt") == "edited here\n"; }, "readable again, the edit is pushed");
  session.Settle();
  const auto sent = session.engine->status();
  Expect(sent.dirty == 0 && sent.dirty_until_host_reads == 0,
         "and nothing is held: " + std::to_string(sent.dirty) + " unsent, " +
             std::to_string(sent.dirty_until_host_reads) + " held");

  session.connection->Close("the link is gone");
  WriteFile(session.Tree("ok.txt"), "edited with no link\n");
  session.engine->NotifyLocalWrite("ok.txt");
  session.engine->Flush();
  const auto unsent = session.engine->status();
  Expect(unsent.dirty == 1 && unsent.dirty_until_host_reads == 0,
         "a save that waits for the link is unsent and not held for the host to read: " +
             std::to_string(unsent.dirty) + " unsent, " + std::to_string(unsent.dirty_until_host_reads) + " held");
}

void TestMirrorCarriesNonUtf8Names() {
  MirrorSession session;
  const std::string name("caf\xe9.txt");
  WriteFile(session.host / name, "latin-1 name\n");
  session.Connect();
  session.Sync();
  Expect(ReadFile(session.Tree(name)) == "latin-1 name\n", "pulled");
  WriteFile(session.Tree(name), "edited\n");
  session.engine->NotifyLocalWrite(name);
  session.engine->Flush();
  Expect(ReadFile(session.host / name) == "edited\n", "and pushed back");
}

void TestMirrorPushesLocalWritesUnderCompareAndSwap() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "host\n");
  session.Connect();
  session.Sync();

  WriteFile(session.Tree("a.txt"), "local edit\n");
  session.engine->NotifyLocalWrite("a.txt");
  session.engine->Flush();
  Expect(ReadFile(session.host / "a.txt") == "local edit\n", "a local save reaches the host");
  Expect(session.engine->StateOf("a.txt") == ContentState::Current, "and the file is current");

  WriteFile(session.Tree("fresh.txt"), "made here\n");
  session.engine->NotifyLocalWrite("fresh.txt");
  session.engine->Flush();
  Expect(ReadFile(session.host / "fresh.txt") == "made here\n", "a file created locally is created");

  session.materialized.clear();
  session.Sync();
  Expect(session.materialized.empty(), "our own push echoed by the manifest pulls nothing");
  Expect(session.engine->StateOf("a.txt") == ContentState::Current, "still current");
}

void TestMirrorIgnoresAWatchRowOlderThanItsPush() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "one\n");
  session.Connect();
  session.Sync();

  WriteFile(session.Tree("a.txt"), "two\n");
  session.engine->NotifyLocalWrite("a.txt");
  session.engine->Flush();
  Expect(ReadFile(session.host / "a.txt") == "two\n", "the save reaches the host");
  const std::uint64_t acknowledged = session.store->Find("a.txt")->pushed_manifest;
  Expect(acknowledged > 0, "the host's answer says which manifest it had built by then");

  const auto row = [](std::string_view content) {
    return remote::ManifestRow{.path = "a.txt",
                               .kind = remote::ManifestEntryKind::File,
                               .size = content.size(),
                               .mode = 0644,
                               .mtime_ns = 0,
                               .hash = util::HashContent(content),
                               .link_target = {}};
  };
  session.engine->WatchSink()(remote::RemoteWorkspace::WatchDelta{
      .manifest_id = acknowledged, .deleted = {}, .rows = {row("one\n")}, .repository_moved = false});
  session.engine->Flush();
  Expect(ReadFile(session.Tree("a.txt")) == "two\n" &&
             session.engine->StateOf("a.txt") == ContentState::Current,
         "a row older than the push is not taken over the save");

  WriteFile(session.Tree("a.txt"), "three\n");
  session.engine->NotifyLocalWrite("a.txt");
  session.engine->Flush();
  Expect(ReadFile(session.host / "a.txt") == "three\n" &&
             session.engine->StateOf("a.txt") == ContentState::Current,
         "so the next save lands, with no conflict");

  WriteFile(session.host / "a.txt", "host four\n");
  session.engine->WatchSink()(remote::RemoteWorkspace::WatchDelta{
      .manifest_id = session.store->Find("a.txt")->pushed_manifest + 1,
      .deleted = {},
      .rows = {row("host four\n")},
      .repository_moved = false});
  session.engine->Flush();
  Expect(ReadFile(session.Tree("a.txt")) == "host four\n",
         "a newer row is a host change and is pulled");
}

void TestMirrorIgnoresAWatchRowOlderThanItsKeepLocal() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "base\n");
  session.Connect();
  session.Sync();
  WriteFile(session.host / "a.txt", "host\n");
  WriteFile(session.Tree("a.txt"), "mine\n");
  session.engine->NotifyLocalWrite("a.txt");
  session.engine->Flush();
  Expect(session.engine->Conflicts() == std::vector<std::string>{"a.txt"}, "both sides moved");
  session.engine->FetchHostCopy("a.txt", [](std::optional<std::filesystem::path>, std::string) {});
  session.engine->ResolveConflict("a.txt", remote::Resolution::KeepLocal);
  session.engine->Flush();
  Expect(ReadFile(session.host / "a.txt") == "mine\n", "Keep Local writes the host");
  const std::uint64_t acknowledged = session.store->Find("a.txt")->pushed_manifest;
  const std::uint64_t before_answer = session.store->manifest_id();

  const std::string_view stale = "base\n";
  session.engine->WatchSink()(remote::RemoteWorkspace::WatchDelta{
      .manifest_id = before_answer,
      .deleted = {},
      .rows = {remote::ManifestRow{.path = "a.txt",
                                   .kind = remote::ManifestEntryKind::File,
                                   .size = stale.size(),
                                   .mode = 0644,
                                   .mtime_ns = 0,
                                   .hash = util::HashContent(stale),
                                   .link_target = {}}},
      .repository_moved = false});
  session.engine->Flush();
  Expect(ReadFile(session.Tree("a.txt")) == "mine\n" &&
             session.engine->StateOf("a.txt") == ContentState::Current,
         "a row older than the Keep Local is not taken over it");
  WriteFile(session.Tree("a.txt"), "mine again\n");
  session.engine->NotifyLocalWrite("a.txt");
  session.engine->Flush();
  Expect(ReadFile(session.host / "a.txt") == "mine again\n" &&
             session.engine->StateOf("a.txt") == ContentState::Current,
         "so the next save lands, with no conflict");
  Expect(before_answer > 0 && acknowledged >= before_answer,
         "the answer's manifest is recorded, as a push's is: " + std::to_string(acknowledged));
}

void TestMirrorReconnectToANewServerFlushesTheJournal() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "one\n");
  session.Connect();
  for (int i = 0; i < 6; ++i) {
    session.Sync();
  }
  WriteFile(session.Tree("a.txt"), "two\n");
  session.engine->NotifyLocalWrite("a.txt");
  session.engine->Flush();
  Expect(ReadFile(session.host / "a.txt") == "two\n", "the save reaches the host");
  Expect(session.store->Find("a.txt")->pushed_manifest > 3, "acknowledged well into the sequence");

  session.connection->Replace(nullptr);
  WriteFile(session.Tree("a.txt"), "three\n");
  session.engine->NotifyLocalWrite("a.txt");
  session.engine->Flush();
  Expect(ReadFile(session.host / "a.txt") == "two\n" && session.engine->status().dirty == 1,
         "offline, the save waits in the journal");

  session.client = session.StartServer();
  session.connection->Replace(session.client);
  session.Sync();
  Expect(ReadFile(session.host / "a.txt") == "three\n",
         "the reconnect's sync pushes the journaled save: '" + ReadFile(session.host / "a.txt") + "'");
  Expect(session.engine->StateOf("a.txt") == ContentState::Current && session.engine->status().dirty == 0,
         "and the file is current, nothing left unsent");
}

void TestMirrorAFileMadeAgainWhileTheLinkWasDownComesWithTheReconnect() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "a\n");
  session.Connect();
  for (int i = 0; i < 6; ++i) {
    session.Sync();
  }
  using TreeOp = project::FileWriteGate::TreeOp;
  remote::MirrorWriteGate gate(*session.store, *session.engine);
  Expect(gate.ApplyTreeOps(std::vector<TreeOp>{{.kind = TreeOp::Kind::Delete, .path = session.Tree("a.txt")}}).ok,
         "the file is deleted here");
  session.engine->Flush();
  Expect(!std::filesystem::exists(session.host / "a.txt"), "and on the host");

  session.connection->Replace(nullptr);
  WriteFile(session.host / "a.txt", "made again\n");
  session.client = session.StartServer();
  session.connection->Replace(session.client);
  session.Sync();
  Expect(session.store->manifest_id() < 6, "the new link's listings are numbered from the start");
  Expect(std::filesystem::exists(session.Tree("a.txt")) && ReadFile(session.Tree("a.txt")) == "made again\n",
         "a listing asked for after the delete holds the file, whatever number the delete was answered with");
}

void TestMirrorAPushedFileDeletedWhileTheLinkWasDownGoesWithTheReconnect() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "a\n");
  session.Connect();
  for (int i = 0; i < 6; ++i) {
    session.Sync();
  }
  WriteFile(session.Tree("made-here.txt"), "mine\n");
  session.engine->NotifyLocalWrite("made-here.txt");
  session.engine->Flush();
  Expect(session.store->Find("made-here.txt")->pushed_manifest > 3, "a file made here reaches the host");

  session.connection->Replace(nullptr);
  std::filesystem::remove(session.host / "made-here.txt");
  session.client = session.StartServer();
  session.connection->Replace(session.client);
  session.Sync();
  Expect(!std::filesystem::exists(session.Tree("made-here.txt")) && session.store->Find("made-here.txt") == nullptr,
         "the host held it and no longer lists it, so it goes here too, whatever number the push was answered with");
}

void TestMirrorAFileTheHostIgnoresIsNoRenameOfItsCopy() {
  MirrorSession session;
  WriteFile(session.host / ".gitignore", "*.log\n");
  RequireGitCommandSuccess(session.host, {"init", "-q"}, "the host is a repository");
  remote::MirrorSyncEngine::Options options;
  options.policy.follow_host_renames = true;
  session.Connect(options);
  session.Sync();
  WriteFile(session.Tree("mine.log"), "the same text\n");
  session.engine->NotifyLocalWrite("mine.log");
  session.engine->Flush();
  Expect(ReadFile(session.host / "mine.log") == "the same text\n", "the host has it");

  WriteFile(session.host / "copy.txt", "the same text\n");
  session.Sync();
  Expect(ReadFile(session.Tree("mine.log")) == "the same text\n",
         "a file the host still has, though it lists it nowhere, was not renamed to a copy of it");
  Expect(ReadFile(session.Tree("copy.txt")) == "the same text\n", "and the copy is a file of its own");
}

void TestMirrorAFileMadeHereThatTheHostIgnoresStaysHere() {
  MirrorSession session;
  WriteFile(session.host / ".gitignore", "*.log\n");
  RequireGitCommandSuccess(session.host, {"init", "-q"}, "the host is a repository");
  session.Connect();
  session.Sync();
  WriteFile(session.Tree("notes.log"), "mine\n");
  session.engine->NotifyLocalWrite("notes.log");
  session.engine->Flush();
  Expect(ReadFile(session.host / "notes.log") == "mine\n", "the host takes the file");
  session.Sync();
  session.Sync();
  Expect(std::filesystem::exists(session.Tree("notes.log")),
         "no listing names a file the host ignores, and that says nothing about it being gone");
}

pid_t PidIn(const std::filesystem::path& pid_file) {
  const std::string text = ReadFile(pid_file);
  const std::optional<std::int64_t> pid = util::ParseInt64(text.substr(0, text.find('\n')));
  Expect(pid.has_value() && *pid > 0, [&] { return "the server's pid is known: '" + text + "'"; });
  return static_cast<pid_t>(*pid);
}

void TestMirrorAClosedConnectionGivesAQueuedJobNoClient() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "one\n");
  session.Connect();
  session.Sync();
  const std::shared_ptr<remote::RemoteServerClient> before = session.connection->client();
  session.connection->Close("the project is closed");
  Expect(before->peer().closed(), "a call under way ends with its client");
  Expect(session.connection->client() == nullptr, "a closed connection gives no client");

  session.client = session.StartServer();
  session.connection->Replace(session.client);
  Expect(session.connection->client() == nullptr && !session.client->peer().closed(),
         "nor one that connected too late, however healthy");
  WriteFile(session.Tree("a.txt"), "two\n");
  session.engine->NotifyLocalWrite("a.txt");
  session.engine->Flush();
  Expect(ReadFile(session.host / "a.txt") == "one\n" && session.engine->status().dirty == 1,
         "a job queued after the close calls nobody, and its save waits for the next open");
}

enum class NewerSave { WhileOpen, WhileClosed };

void ExpectANewerSaveLandsOverAPushWhoseAnswerWasLost(NewerSave newer) {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "one\n");
  session.Connect();
  session.Sync();
  const std::filesystem::path pid_file = session.temp.path() / "server.pid";
  session.client = session.StartServer(pid_file);
  session.connection->Replace(session.client);
  session.Sync();
  const pid_t server = PidIn(pid_file);
  const StoppedProcess stopped(server);

  const std::size_t before = session.client->peer().pending_request_count();
  WriteFile(session.Tree("a.txt"), "two\n");
  session.engine->NotifyLocalWrite("a.txt");
  Await([&] { return session.client->peer().pending_request_count() > before; }, "the push is on the wire");
  session.client->peer().Fail("the link dropped mid-write");
  session.engine->Flush();
  ::kill(server, SIGKILL);
  WriteFile(session.host / "a.txt", "two\n");
  Expect(session.engine->status().dirty == 1, "unanswered, the save stays in the journal");

  if (newer == NewerSave::WhileClosed) {
    session.engine.reset();
    WriteFile(session.Tree("a.txt"), "three\n");
    session.Connect();
  } else {
    WriteFile(session.Tree("a.txt"), "three\n");
    session.engine->NotifyLocalWrite("a.txt");
    session.engine->Flush();
    session.client = session.StartServer();
    session.connection->Replace(session.client);
  }
  session.Sync();
  {
    const auto status = session.engine->status();
    Expect(ReadFile(session.host / "a.txt") == "three\n",
           "the newer save lands over the lost push's bytes: '" + ReadFile(session.host / "a.txt") +
               "' (mirror '" + ReadFile(session.Tree("a.txt")) + "', state " +
               std::to_string(static_cast<int>(session.engine->StateOf("a.txt"))) + ", dirty " +
               std::to_string(status.dirty) + ", conflicts " + std::to_string(status.conflicts) + ", error '" +
               status.error + "')");
  }
  Expect(session.engine->StateOf("a.txt") == ContentState::Current && session.engine->status().conflicts == 0 &&
             session.engine->status().dirty == 0,
         "with no conflict and nothing left unsent");
}

struct FolderPushedToAStoppedHost {
  static constexpr std::size_t kFiles = 20;

  explicit FolderPushedToAStoppedHost(const std::function<void(MirrorSession&)>& prepare_host = {}) {
    WriteFile(session.host / "a.txt", "one\n");
    session.Connect();
    const std::filesystem::path pid_file = session.temp.path() / "server.pid";
    session.client = session.StartServer(pid_file);
    session.connection->Replace(session.client);
    session.Sync();
    if (prepare_host) {
      prepare_host(session);
    }
    host.emplace(PidIn(pid_file));
    const std::size_t before = session.client->peer().pending_request_count();
    std::vector<remote::LocalTreeOp> created;
    for (std::size_t index = 0; index < kFiles; ++index) {
      WriteFile(session.Tree(Path(index)), Text(index));
      created.push_back({.kind = remote::LocalTreeOp::Kind::CreateFile, .path = Path(index), .new_path = {}});
    }
    session.engine->NotifyLocalTreeOps(std::move(created));
    Await([&] { return session.client->peer().pending_request_count() == before + kFiles; },
          "every file is sent while the host has answered none");
  }

  static std::string Path(std::size_t index) { return "new/f" + std::to_string(index) + ".txt"; }
  static std::string Text(std::size_t index) { return "text " + std::to_string(index) + "\n"; }

  void HostAnswers() {
    host->Continue();
    session.engine->Flush();
  }

  void ExpectOnTheHostExcept(const std::vector<std::size_t>& others) {
    for (std::size_t index = 0; index < kFiles; ++index) {
      if (std::ranges::find(others, index) == others.end()) {
        Expect(ReadFile(session.host / Path(index)) == Text(index), Path(index) + " is on the host");
        const ContentState state = session.engine->StateOf(Path(index));
        Expect(state == ContentState::Current || state == ContentState::LocalOnly, Path(index) + " has nothing left to send");
      }
    }
  }

  MirrorSession session;
  std::optional<StoppedProcess> host;
};

void TestMirrorABatchIsSentWithoutWaitingForAnAnswer() {
  FolderPushedToAStoppedHost pushed;
  pushed.HostAnswers();
  pushed.ExpectOnTheHostExcept({});
  Expect(pushed.session.engine->status().dirty == 0, "nothing is left unsent");
}

void TestMirrorOneRefusalOrConflictInABatchIsItsOwn() {
  FolderPushedToAStoppedHost pushed([](MirrorSession& session) {
    WriteFile(session.host / FolderPushedToAStoppedHost::Path(3), "the host's own\n");
    std::filesystem::create_symlink("/nonexistent-qa/one", session.host / FolderPushedToAStoppedHost::Path(5));
  });
  pushed.HostAnswers();
  pushed.ExpectOnTheHostExcept({3, 5});
  const std::vector<std::string> conflicts = pushed.session.engine->Conflicts();
  const std::vector<remote::MirrorStore::Blocked> blocked = pushed.session.engine->BlockedSaves();
  const bool link_is_set_aside =
      std::ranges::find(conflicts, FolderPushedToAStoppedHost::Path(5)) != conflicts.end() ||
      (blocked.size() == 1 && blocked.front().path == FolderPushedToAStoppedHost::Path(5));
  Expect(std::ranges::find(conflicts, FolderPushedToAStoppedHost::Path(3)) != conflicts.end() && link_is_set_aside &&
             conflicts.size() + blocked.size() == 2,
         "the two the host did not take are set aside, each on its own: " + std::to_string(conflicts.size()) +
             " in conflict, " + std::to_string(blocked.size()) + " refused");
  Expect(ReadFile(pushed.session.host / FolderPushedToAStoppedHost::Path(3)) == "the host's own\n",
         "the host's file is untouched");
}

void TestMirrorAnEditMadeWhileItsBatchIsOutIsPushedAgain() {
  FolderPushedToAStoppedHost pushed;
  WriteFile(pushed.session.Tree(FolderPushedToAStoppedHost::Path(7)), "edited meanwhile\n");
  pushed.HostAnswers();
  pushed.ExpectOnTheHostExcept({7});
  Expect(ReadFile(pushed.session.host / FolderPushedToAStoppedHost::Path(7)) == "edited meanwhile\n",
         "the edit follows its batch");
}

void TestMirrorABatchCutByALostLinkLeavesNoConflict() {
  FolderPushedToAStoppedHost pushed;
  MirrorSession& session = pushed.session;
  session.client->peer().Fail("the link dropped mid-batch");
  session.engine->Flush();
  for (std::size_t index = 0; index < 9; ++index) {
    WriteFile(session.host / FolderPushedToAStoppedHost::Path(index), FolderPushedToAStoppedHost::Text(index));
  }
  WriteFile(session.Tree(FolderPushedToAStoppedHost::Path(4)), "later\n");
  session.client = session.StartServer();
  session.connection->Replace(session.client);
  session.Sync();
  pushed.ExpectOnTheHostExcept({4});
  Expect(ReadFile(session.host / FolderPushedToAStoppedHost::Path(4)) == "later\n" &&
             session.engine->status().conflicts == 0 && session.engine->status().dirty == 0,
         "an edit made over an unanswered push lands without a conflict");
}

void TestMirrorABatchCutByALostLinkIsNotListedAsTheHostsChange() {
  FolderPushedToAStoppedHost pushed;
  MirrorSession& session = pushed.session;
  session.client->peer().Fail("the link dropped mid-batch");
  session.engine->Flush();
  for (std::size_t index = 0; index < 9; ++index) {
    WriteFile(session.host / FolderPushedToAStoppedHost::Path(index), FolderPushedToAStoppedHost::Text(index));
  }
  session.client = session.StartServer();
  session.connection->Replace(session.client);
  session.Sync();
  pushed.ExpectOnTheHostExcept({});
  const std::size_t listed = session.engine->HostChanges().size();
  Expect(listed == 0, "what this side pushed is not told as the host's change: " + std::to_string(listed));
}

std::atomic<std::size_t> g_state_writes{0};

int CountStateWrites(const char* site, std::string_view) {
  const std::string_view name(site);
  if (name == "persisted-log.synced" || name == "durable.renamed") {
    g_state_writes.fetch_add(1);
  }
  return 0;
}

std::size_t StateWritesToPush(std::size_t files) {
  MirrorSession session;
  for (std::size_t index = 0; index < 200; ++index) {
    WriteFile(session.host / ("old/" + std::to_string(index)), "old\n");
  }
  session.Connect();
  session.Sync();
  std::vector<remote::LocalTreeOp> created;
  for (std::size_t index = 0; index < files; ++index) {
    const std::string path = "new/" + std::to_string(index);
    WriteFile(session.Tree(path), "new " + std::to_string(index) + "\n");
    created.push_back({.kind = remote::LocalTreeOp::Kind::CreateFile, .path = path, .new_path = {}});
  }
  g_state_writes = 0;
  util::SetCrashPointHook(&CountStateWrites);
  session.engine->NotifyLocalTreeOps(std::move(created));
  session.engine->Flush();
  util::SetCrashPointHook(nullptr);
  Expect(session.engine->status().dirty == 0, "the files are pushed");
  return g_state_writes.load();
}

void TestMirrorABatchCostsTheSameStateWritesHoweverManyFilesItHolds() {
  const std::size_t few = StateWritesToPush(2);
  const std::size_t many = StateWritesToPush(60);
  Expect(few > 0 && many == few,
         "2 files cost " + std::to_string(few) + " state writes and 60 cost " + std::to_string(many));
}

void TestMirrorPushBatchesKeepTheirBounds() {
  TemporaryDirectory tree;
  std::vector<std::string> paths;
  for (const auto& [name, size] : std::vector<std::pair<std::string, std::size_t>>{
           {"a", 40}, {"b", 40}, {"c", 40}, {"large", 500}, {"d", 1}, {"e", 1}, {"f", 1}, {"g", 1}}) {
    WriteFile(tree.path() / name, std::string(size, 'x'));
    paths.push_back(name);
  }
  paths.emplace_back("a");
  paths.emplace_back("gone");
  using Batches = std::vector<std::vector<std::string>>;
  Expect(remote::PushBatches(paths, tree.path(), {.files = 3, .bytes = 100}) ==
             Batches{{"a", "b"}, {"c"}, {"large"}, {"d", "e", "f"}, {"g", "gone"}},
         "a batch ends at its files or its bytes, a larger file goes alone, and a path goes once");
  Expect(remote::PushBatches({}, tree.path(), {}).empty(), "nothing to push is no batch");
}

void TestMirrorAPushWhoseAnswerWasLostIsNotAConflict() {
  ExpectANewerSaveLandsOverAPushWhoseAnswerWasLost(NewerSave::WhileOpen);
}

void TestMirrorAPushWhoseAnswerWasLostIsNotAConflictOnceReopened() {
  ExpectANewerSaveLandsOverAPushWhoseAnswerWasLost(NewerSave::WhileClosed);
}

void TestMirrorParksConflictsAndNeverOverwritesLocalEdits() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "base\n");
  session.Connect();
  session.Sync();

  WriteFile(session.host / "a.txt", "agent\n");
  WriteFile(session.Tree("a.txt"), "human\n");
  session.engine->NotifyLocalWrite("a.txt");
  session.engine->Flush();
  Expect(ReadFile(session.host / "a.txt") == "agent\n", "the push is refused: the host keeps its bytes");
  Expect(ReadFile(session.Tree("a.txt")) == "human\n", "the mirror keeps the user's bytes");
  Expect(session.engine->StateOf("a.txt") == ContentState::Conflict, "the path is a conflict");
  session.Sync();
  Expect(ReadFile(session.Tree("a.txt")) == "human\n", "a later sync does not pull over it");
  Expect(session.engine->status().conflicts == 1, "and still reports it");
}

void TestMirrorAParkedConflictIsNotAPendingPull() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "base\n");
  session.Connect();
  session.Sync();

  WriteFile(session.host / "a.txt", "agent\n");
  WriteFile(session.Tree("a.txt"), "human\n");
  session.engine->NotifyLocalWrite("a.txt");
  session.engine->Flush();
  session.Sync();
  const auto status = session.engine->status();
  Expect(session.engine->StateOf("a.txt") == ContentState::Conflict && status.conflicts == 1,
         "the path is a parked conflict");
  Expect(status.stale == 0 && status.absent == 0,
         "and not a pull still to come: stale " + std::to_string(status.stale) + ", absent " +
             std::to_string(status.absent));
}

void TestMirrorANameTheHostCannotTakeIsRefused() {
  MirrorSession session;
  WriteFile(session.host / "docs/a.txt", "a\n");
  session.Connect();
  session.Sync();
  remote::MirrorWriteGate gate(*session.store, *session.engine);
  using TreeOp = project::FileWriteGate::TreeOp;
  const std::vector<TreeOp> rename = {TreeOp{.kind = TreeOp::Kind::Rename, .path = session.Tree("docs"),
                                             .new_path = session.Tree(std::string(256, 'x'))}};
  const auto renamed = gate.ApplyTreeOps(rename);
  Expect(!renamed.ok && renamed.error_message.find("cannot be synced") != std::string::npos,
         "the rename is refused, saying why: " + renamed.error_message);
  const std::vector<TreeOp> create = {TreeOp{.kind = TreeOp::Kind::CreateFile, .path = session.Tree(std::string(256, 'a'))}};
  Expect(!gate.ApplyTreeOps(create).ok, "a new file with such a name is refused");
  Expect(!gate.WriteText(session.Tree(std::string(256, 'c')), "x\n", project::WriteExpectation::Anything()).ok, "and so is a save to one");
  session.engine->Flush();
  session.Sync();
  Expect(ReadFile(session.host / "docs/a.txt") == "a\n" && ReadFile(session.Tree("docs/a.txt")) == "a\n",
         "the folder is still there on both sides");
}

void TestMirrorCarriesNamesWithABackslash() {
  MirrorSession session;
  WriteFile(session.host / "from\\host/a\\b.txt", "made there\n");
  session.Connect();
  session.Sync();
  Expect(ReadFile(session.Tree("from\\host/a\\b.txt")) == "made there\n", "a file the host names so is pulled");

  WriteFile(session.Tree("..\\made here.txt"), "by another program\n");
  session.engine->NotifyLocalWrite("..\\made here.txt");
  remote::MirrorWriteGate gate(*session.store, *session.engine);
  Expect(gate.WriteText(session.Tree("from\\host/a\\b.txt"), "edited here\n", project::WriteExpectation::Anything()).ok,
         "a save to one is taken");
  session.engine->Flush();
  session.Sync();
  Expect(ReadFile(session.host / "..\\made here.txt") == "by another program\n", "a file made here reaches the host");
  Expect(ReadFile(session.host / "from\\host/a\\b.txt") == "edited here\n", "and so does the save");
}

void TestMirrorASaveThroughAFolderLinkPushesItsRealPath() {
  MirrorSession session;
  WriteFile(session.host / "d/a.txt", "a\n");
  std::filesystem::create_directory_symlink(".", session.host / "d/loop");
  session.Connect();
  session.Sync();
  Expect(std::filesystem::is_symlink(session.Tree("d/loop")), "the folder link is a link in the mirror");
  remote::MirrorWriteGate gate(*session.store, *session.engine);
  Expect(gate.WriteText(session.Tree("d/loop/new.txt"), "through the folder link\n", project::WriteExpectation::Anything()).ok,
         "the save through the folder link lands");
  session.engine->Flush();
  Expect(std::filesystem::exists(session.host / "d/new.txt") &&
             ReadFile(session.host / "d/new.txt") == "through the folder link\n",
         "the host gets the file where it really is");
  const auto status = session.engine->status();
  Expect(status.dirty == 0 && status.blocked == 0 && status.error.empty(),
         "nothing is unsent or blocked: dirty=" + std::to_string(status.dirty) +
             " blocked=" + std::to_string(status.blocked) + " " + status.error);
}

void TestMirrorTreeOpsThroughAFolderLinkReachTheHost() {
  MirrorSession session;
  WriteFile(session.host / "d/a.txt", "a\n");
  WriteFile(session.host / "d/doomed.txt", "doomed\n");
  WriteFile(session.host / "d/orig.txt", "orig\n");
  std::filesystem::create_directory_symlink(".", session.host / "d/loop");
  session.Connect();
  session.Sync();
  remote::MirrorWriteGate gate(*session.store, *session.engine);
  using TreeOp = project::FileWriteGate::TreeOp;
  const std::vector<TreeOp> ops = {
      TreeOp{.kind = TreeOp::Kind::CreateDirectory, .path = session.Tree("d/loop/sub")},
      TreeOp{.kind = TreeOp::Kind::CreateFile, .path = session.Tree("d/loop/sub/empty.txt")},
      TreeOp{.kind = TreeOp::Kind::Rename, .path = session.Tree("d/loop/a.txt"),
             .new_path = session.Tree("d/loop/renamed.txt")},
      TreeOp{.kind = TreeOp::Kind::Copy, .path = session.Tree("d/orig.txt"),
             .new_path = session.Tree("d/loop/copy.txt")},
      TreeOp{.kind = TreeOp::Kind::Delete, .path = session.Tree("d/loop/doomed.txt")},
  };
  const auto applied = gate.ApplyTreeOps(ops);
  Expect(applied.ok, "the ops through the folder link apply locally: " + applied.error_message);
  Expect(gate.WriteText(session.Tree("d/loop/sub/saved.txt"), "saved\n", project::WriteExpectation::Anything()).ok,
         "a save into the new folder lands");
  session.engine->Flush();
  session.Sync();
  Expect(std::filesystem::is_directory(session.host / "d/sub"), "the host gets the new folder");
  Expect(std::filesystem::exists(session.host / "d/sub/empty.txt"), "and the new file in it");
  Expect(std::filesystem::exists(session.host / "d/sub/saved.txt") &&
             ReadFile(session.host / "d/sub/saved.txt") == "saved\n",
         "and the file saved into it");
  Expect(!std::filesystem::exists(session.host / "d/a.txt") &&
             std::filesystem::exists(session.host / "d/renamed.txt"),
         "the rename reaches the host");
  Expect(std::filesystem::exists(session.host / "d/copy.txt") &&
             ReadFile(session.host / "d/copy.txt") == "orig\n",
         "the copy reaches the host");
  Expect(!std::filesystem::exists(session.host / "d/doomed.txt"), "the delete reaches the host");
  Expect(std::filesystem::is_symlink(session.host / "d/loop"), "the host's folder link stays a link");
  const auto status = session.engine->status();
  Expect(status.dirty == 0 && status.blocked == 0 && status.error.empty(),
         "nothing is unsent or blocked: dirty=" + std::to_string(status.dirty) +
             " blocked=" + std::to_string(status.blocked) + " " + status.error);
}

void TestMirrorWhatComesFromOutsideReachesTheHost() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "a\n");
  WriteFile(session.temp.path() / "outside/copied/in.txt", "copied\n");
  WriteFile(session.temp.path() / "outside/moved.txt", "moved\n");
  session.Connect();
  session.Sync();
  remote::MirrorWriteGate gate(*session.store, *session.engine);
  using TreeOp = project::FileWriteGate::TreeOp;
  const std::vector<TreeOp> ops = {
      TreeOp{.kind = TreeOp::Kind::Copy, .path = session.temp.path() / "outside/copied",
             .new_path = session.Tree("copied")},
      TreeOp{.kind = TreeOp::Kind::Rename, .path = session.temp.path() / "outside/moved.txt",
             .new_path = session.Tree("moved.txt")},
  };
  const auto applied = gate.ApplyTreeOps(ops);
  Expect(applied.ok, "both land in the mirror: " + applied.error_message);
  session.engine->Flush();
  Expect(Holds(session.host / "copied/in.txt", "copied\n"), "the host gets the copied folder's file");
  Expect(Holds(session.host / "moved.txt", "moved\n"), "and the moved file");
}

void TestMirrorACopiedFolderDoesNotSendAWritersLeftoverToTheHost() {
  MirrorSession session;
  WriteFile(session.host / "d/a.txt", "a\n");
  session.Connect();
  session.Sync();
  const std::string leftover = ".a.txt.microide-2147483646-1.tmp";
  WriteFile(session.Tree("d") / leftover, "ha");
  remote::MirrorWriteGate gate(*session.store, *session.engine);
  using TreeOp = project::FileWriteGate::TreeOp;
  const std::vector<TreeOp> ops = {
      TreeOp{.kind = TreeOp::Kind::Copy, .path = session.Tree("d"), .new_path = session.Tree("e")}};
  const auto applied = gate.ApplyTreeOps(ops);
  Expect(applied.ok, "the folder is copied: " + applied.error_message);
  session.engine->Flush();
  session.Sync();
  Expect(std::filesystem::exists(session.host / "e/a.txt"), "the copy reaches the host");
  Expect(!std::filesystem::exists(session.host / "e" / leftover) &&
             !session.store->entries().contains("e/" + leftover),
         "the temporary a killed writer left in the folder is not a file of the project: it was pushed to the "
         "host, deleted there, and stayed in the mirror's record as a file only it had");
  const auto status = session.engine->status();
  Expect(status.dirty == 0 && status.blocked == 0 && status.error.empty(),
         "nothing is unsent or blocked: dirty=" + std::to_string(status.dirty) +
             " blocked=" + std::to_string(status.blocked) + " " + status.error);
}

std::function<void()> HoldTheQueue(remote::MirrorSyncEngine& engine) {
  auto parked = std::make_shared<std::promise<void>>();
  auto release = std::make_shared<std::promise<void>>();
  engine.Prioritize({}, [parked, held = release->get_future().share()]() {
    parked->set_value();
    held.wait();
  });
  parked->get_future().wait();
  return [release]() { release->set_value(); };
}

void TestMirrorASyncEndsWhenItsLastLargeFileIsGone() {
  MirrorSession session;
  WriteFile(session.host / "small.txt", "s\n");
  WriteFile(session.host / "zlarge.bin", std::string(200 * 1024, 'L'));
  remote::MirrorSyncEngine::Options options;
  options.large_file_bytes = 64 * 1024;
  session.Connect(options);
  session.engine->Flush();
  const std::function<void()> release = HoldTheQueue(*session.engine);
  session.engine->RequestSync();
  session.engine->WatchSink()(remote::RemoteWorkspace::WatchDelta{
      .manifest_id = 1U << 20, .deleted = {"zlarge.bin"}, .rows = {}, .repository_moved = false});
  release();
  session.engine->Flush();
  const auto status = session.engine->status();
  Expect(ReadFile(session.Tree("small.txt")) == "s\n", "the small file arrives");
  Expect(session.engine->StateOf("zlarge.bin") == ContentState::Unknown, "the large one left before its turn");
  Expect(!status.syncing && status.synced_once(), "and the sync is over");
}

remote::RemoteWorkspace::WatchDelta HostWrote(std::string path, const std::string& content) {
  return remote::RemoteWorkspace::WatchDelta{
      .manifest_id = 1U << 20,
      .deleted = {},
      .rows = {remote::ManifestRow{.path = std::move(path),
                                   .kind = remote::ManifestEntryKind::File,
                                   .size = content.size(),
                                   .mode = 0644,
                                   .mtime_ns = 0,
                                   .hash = util::HashContent(content),
                                   .link_target = {}}},
      .repository_moved = false};
}

void TestMirrorASyncFetchesWhatAnotherOneFailedToFetch() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "a\n");
  const std::filesystem::path pid_file = session.temp.path() / "server.pid";
  session.Connect();
  const std::shared_ptr<remote::RemoteServerClient> stuck = session.StartServer(pid_file);
  session.connection->Replace(stuck);
  session.Sync();
  const pid_t server = PidIn(pid_file);

  WriteFile(session.host / "shared.txt", "both want it\n");
  const StoppedProcess stopped(server);
  session.engine->WatchSink()(HostWrote("shared.txt", "both want it\n"));
  Await([&] { return session.engine->StateOf("shared.txt") == ContentState::Absent; }, "the change is known here");
  HoldTheQueue(*session.engine)();

  session.connection->Replace(session.StartServer());
  WriteFile(session.host / "own.txt", "only the second wants it\n");
  session.engine->RequestSync();
  Await([&] { return std::filesystem::exists(session.Tree("own.txt")); }, "a sync over the new link fetches its own file");
  Expect(!std::filesystem::exists(session.Tree("shared.txt")), "and leaves the other to the pull underway");

  Expect(::kill(server, SIGKILL) == 0, "the first link dies");
  session.engine->Flush();
  Expect(session.engine->StateOf("shared.txt") == ContentState::Current,
         "the sync fetches the file that pull failed to bring");
  Expect(!session.engine->status().syncing, "and ends");
}

remote::MirrorWriteGate::TreeResult ApplyWithASweepQueuedFirst(MirrorSession& session, remote::MirrorWriteGate& gate,
                                                                const std::vector<project::FileWriteGate::TreeOp>& ops) {
  const std::function<void()> release = HoldTheQueue(*session.engine);
  session.engine->RequestSync();
  const remote::MirrorWriteGate::TreeResult applied = gate.ApplyTreeOps(ops);
  release();
  session.engine->Flush();
  return applied;
}

void TestMirrorADeleteRacingASyncIsNotUndone() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "a\n");
  session.Connect();
  session.Sync();
  remote::MirrorWriteGate gate(*session.store, *session.engine);
  using TreeOp = project::FileWriteGate::TreeOp;
  const auto applied = ApplyWithASweepQueuedFirst(
      session, gate, {TreeOp{.kind = TreeOp::Kind::Delete, .path = session.Tree("a.txt")}});
  Expect(applied.ok, "the delete applies here: " + applied.error_message);
  Expect(!std::filesystem::exists(session.Tree("a.txt")),
         "the sync that ran between the delete and its record did not fetch the file back");
  Expect(!std::filesystem::exists(session.host / "a.txt") && session.store->Find("a.txt") == nullptr,
         "the delete reaches the host and the mirror forgets the file");
  const auto status = session.engine->status();
  Expect(status.dirty == 0 && status.error.empty(),
         "nothing is left unsent: dirty=" + std::to_string(status.dirty) + " " + status.error);
}

remote::ManifestRow HostFileRow(std::string path, std::string_view content) {
  return remote::ManifestRow{.path = std::move(path),
                             .kind = remote::ManifestEntryKind::File,
                             .size = content.size(),
                             .mode = 0644,
                             .mtime_ns = 0,
                             .hash = util::HashContent(content),
                             .link_target = {}};
}

void DeliverRows(MirrorSession& session, std::uint64_t manifest_id, std::vector<remote::ManifestRow> rows) {
  session.engine->WatchSink()(remote::RemoteWorkspace::WatchDelta{
      .manifest_id = manifest_id, .deleted = {}, .rows = std::move(rows), .repository_moved = false});
  session.engine->Flush();
}

void ApplyHere(MirrorSession& session, std::vector<project::FileWriteGate::TreeOp> ops) {
  remote::MirrorWriteGate gate(*session.store, *session.engine);
  const auto applied = gate.ApplyTreeOps(ops);
  session.engine->Flush();
  Expect(applied.ok, "the tree op applies here: " + applied.error_message);
}

void TestMirrorIgnoresAWatchRowOlderThanItsDelete() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "a\n");
  session.Connect();
  session.Sync();
  const std::uint64_t listed = session.store->manifest_id();
  using TreeOp = project::FileWriteGate::TreeOp;
  ApplyHere(session, {TreeOp{.kind = TreeOp::Kind::Delete, .path = session.Tree("a.txt")}});
  Expect(!std::filesystem::exists(session.host / "a.txt") && session.store->Find("a.txt") == nullptr,
         "the delete reaches the host and the mirror forgets the file");

  DeliverRows(session, listed, {HostFileRow("a.txt", "a\n")});
  Expect(!std::filesystem::exists(session.Tree("a.txt")) && session.store->Find("a.txt") == nullptr,
         "a row the host listed before it took the delete does not bring the file back");

  WriteFile(session.host / "a.txt", "made again\n");
  DeliverRows(session, listed + 1, {HostFileRow("a.txt", "made again\n")});
  Expect(ReadFile(session.Tree("a.txt")) == "made again\n",
         "the same name made again on the host after the delete is pulled");
}

void TestMirrorIgnoresAWatchRowOlderThanItsRename() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "a\n");
  session.Connect();
  session.Sync();
  const std::uint64_t listed = session.store->manifest_id();
  using TreeOp = project::FileWriteGate::TreeOp;
  ApplyHere(session,
            {TreeOp{.kind = TreeOp::Kind::Rename, .path = session.Tree("a.txt"), .new_path = session.Tree("b.txt")}});
  Expect(ReadFile(session.host / "b.txt") == "a\n" && !std::filesystem::exists(session.host / "a.txt"),
         "the rename reaches the host");

  DeliverRows(session, listed, {HostFileRow("a.txt", "a\n")});
  Expect(!std::filesystem::exists(session.Tree("a.txt")) && session.store->Find("a.txt") == nullptr,
         "a row for the old name, listed before the rename, does not bring it back");
  Expect(ReadFile(session.Tree("b.txt")) == "a\n", "the new name stays");
}

void TestMirrorIgnoresAWatchRowOlderThanItsFolderDelete() {
  MirrorSession session;
  WriteFile(session.host / "dir/x.txt", "x\n");
  WriteFile(session.host / "dir/sub/y.txt", "y\n");
  WriteFile(session.host / "kept.txt", "kept\n");
  session.Connect();
  session.Sync();
  const std::uint64_t listed = session.store->manifest_id();
  using TreeOp = project::FileWriteGate::TreeOp;
  ApplyHere(session, {TreeOp{.kind = TreeOp::Kind::Delete, .path = session.Tree("dir"), .recursive = true}});
  Expect(!std::filesystem::exists(session.host / "dir"), "the folder delete reaches the host");

  WriteFile(session.host / "kept.txt", "changed on the host\n");
  DeliverRows(session, listed,
              {HostFileRow("dir/x.txt", "x\n"), HostFileRow("dir/sub/y.txt", "y\n"),
               HostFileRow("kept.txt", "changed on the host\n")});
  Expect(!std::filesystem::exists(session.Tree("dir/x.txt")) && !std::filesystem::exists(session.Tree("dir/sub/y.txt")),
         "rows under the folder, listed before it was deleted, bring nothing back");
  Expect(ReadFile(session.Tree("kept.txt")) == "changed on the host\n",
         "a row outside the folder in the same delta is still taken");
}

void TestMirrorARenameRacingASyncIsNotUndone() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "a\n");
  session.Connect();
  session.Sync();
  remote::MirrorWriteGate gate(*session.store, *session.engine);
  using TreeOp = project::FileWriteGate::TreeOp;
  const auto applied = ApplyWithASweepQueuedFirst(
      session, gate,
      {TreeOp{.kind = TreeOp::Kind::Rename, .path = session.Tree("a.txt"), .new_path = session.Tree("b.txt")}});
  Expect(applied.ok, "the rename applies here: " + applied.error_message);
  Expect(!std::filesystem::exists(session.Tree("a.txt")) && !std::filesystem::exists(session.host / "a.txt"),
         "the sync that ran between the rename and its record left no a.txt on either side");
  Expect(ReadFile(session.Tree("b.txt")) == "a\n" && ReadFile(session.host / "b.txt") == "a\n",
         "b.txt holds the text on both sides");
  Expect(session.store->Find("a.txt") == nullptr && session.store->Find("b.txt") != nullptr,
         "the mirror tracks b.txt and not a.txt");
  const auto status = session.engine->status();
  Expect(status.dirty == 0 && status.error.empty(),
         "nothing is left unsent: dirty=" + std::to_string(status.dirty) + " " + status.error);
}

void TestMirrorARescanDuringAPullAdoptsNoneOfThePulledFiles() {
  constexpr std::size_t kFiles = 200;
  MirrorSession session;
  session.Connect(remote::MirrorSyncEngine::Options{.pull_batch_files = 1});
  session.Sync();
  for (std::size_t i = 0; i < kFiles; ++i) {
    WriteFile(session.host / ("n" + std::to_string(i) + ".md"), "note " + std::to_string(i) + "\n");
  }
  const auto host_inode = [&](std::size_t i) {
    struct stat info {};
    return ::stat((session.host / ("n" + std::to_string(i) + ".md")).c_str(), &info) == 0 ? info.st_ino : ino_t{0};
  };
  std::vector<ino_t> inodes_before;
  for (std::size_t i = 0; i < kFiles; ++i) {
    inodes_before.push_back(host_inode(i));
  }
  const CounterDelta writes_counted(util::PerfCounterId::RemoteFileWrites);
  const CounterDelta reads_counted(util::PerfCounterId::RemoteFileReads);
  const CounterDelta walks_counted(util::PerfCounterId::RemoteMirrorTreeWalks);
  std::atomic<std::uint64_t> sweeps_before_half{0};
  session.on_materialized = [&](std::size_t landed) {
    if (landed == kFiles / 2) {
      sweeps_before_half = walks_counted();
    }
    if (landed % 10 == 0 && landed < kFiles) {
      session.engine->RescanLocalAndSync();
    }
  };
  session.engine->RequestSync();
  Await([&]() { return session.engine->status().files == kFiles && session.engine->status().stale == 0 &&
                                !session.engine->status().syncing; }, "the pull lands every file");
  session.engine->Flush();
  session.on_materialized = {};
  Expect(sweeps_before_half.load() >= 1,
         "the tree was swept again while half the pull was still to land: " +
             std::to_string(sweeps_before_half.load()) + " sweeps");
  std::size_t here = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(session.mirror_dir / "tree")) {
    here += entry.is_regular_file() ? 1 : 0;
    Expect(entry.path().filename().string().find("conflict") == std::string::npos,
           "no conflict copy here: " + entry.path().string());
  }
  std::size_t there = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(session.host)) {
    there += entry.is_regular_file() ? 1 : 0;
    Expect(entry.path().filename().string().find("conflict") == std::string::npos,
           "no conflict copy on the host: " + entry.path().string());
  }
  Expect(here == kFiles && there == kFiles,
         "both sides hold exactly the pulled files: here=" + std::to_string(here) + " there=" + std::to_string(there));
  for (std::size_t i = 0; i < kFiles; ++i) {
    const std::string path = "n" + std::to_string(i) + ".md";
    const remote::MirrorStore::Entry* entry = session.store->Find(path);
    Expect(entry != nullptr && entry->base.has_value() && entry->has_remote && *entry->base == entry->remote.hash &&
               !entry->push_pending && !entry->conflict && !entry->local_only,
           "the store records " + path + " as pulled, not as a new file here");
    Expect(host_inode(i) == inodes_before[i], "nothing was written back to the host's " + path);
  }
  const std::uint64_t writes = writes_counted();
  Expect(writes == 0, "no pulled file was pushed back: " + std::to_string(writes) + " writes to the host");
  const std::uint64_t reads = reads_counted();
  Expect(reads == kFiles, "each file was fetched once: " + std::to_string(reads) + " fetches for " +
                              std::to_string(kFiles) + " files");
  const auto status = session.engine->status();
  Expect(status.dirty == 0 && status.conflicts == 0 && status.error.empty(),
         "nothing was pushed back: dirty=" + std::to_string(status.dirty) + " conflicts=" +
             std::to_string(status.conflicts) + " " + status.error);
}

void TestMirrorASyncDuringAPullFetchesEachFileOnce() {
  constexpr std::size_t kFiles = 200;
  MirrorSession session;
  session.Connect(remote::MirrorSyncEngine::Options{.pull_batch_files = 1});
  session.Sync();
  for (std::size_t i = 0; i < kFiles; ++i) {
    WriteFile(session.host / ("n" + std::to_string(i) + ".md"), "note " + std::to_string(i) + "\n");
  }
  const CounterDelta reads_counted(util::PerfCounterId::RemoteFileReads);
  std::atomic<std::size_t> syncs_asked{0};
  session.on_materialized = [&](std::size_t landed) {
    if (landed % 10 == 0 && landed < kFiles) {
      ++syncs_asked;
      session.engine->RequestSync();
    }
  };
  session.engine->RequestSync();
  Await([&]() { return session.engine->status().files == kFiles && session.engine->status().stale == 0 &&
                                !session.engine->status().syncing; }, "the pull lands every file");
  session.engine->Flush();
  session.on_materialized = {};
  const std::uint64_t reads = reads_counted();
  Expect(syncs_asked.load() >= 10, "syncs were asked throughout the pull: " + std::to_string(syncs_asked.load()));
  Expect(reads == kFiles, "a sync planned while a pull is underway fetches none of its files again: " +
                              std::to_string(reads) + " fetches for " + std::to_string(kFiles) + " files");
  for (std::size_t i = 0; i < kFiles; ++i) {
    Expect(ReadFile(session.mirror_dir / "tree" / ("n" + std::to_string(i) + ".md")) ==
               "note " + std::to_string(i) + "\n",
           "every file landed");
  }
}

void TestMirrorAFileChangedOnTheHostWhileItsPullIsUnderwayIsFetchedAgain() {
  MirrorSession session;
  session.Connect(remote::MirrorSyncEngine::Options{.pull_batch_files = 1});
  session.Sync();
  for (std::size_t i = 0; i < 20; ++i) {
    WriteFile(session.host / ("n" + std::to_string(i) + ".md"), "note " + std::to_string(i) + "\n");
  }
  std::atomic<bool> changed{false};
  session.on_materialized = [&](std::size_t landed) {
    if (landed == 1 && !changed.exchange(true)) {
      WriteFile(session.host / "n19.md", "note 19, changed on the host\n");
      session.engine->RequestSync();
    }
  };
  session.engine->RequestSync();
  const std::filesystem::path pulled = session.mirror_dir / "tree" / "n19.md";
  Await(
      [&]() {
        return std::filesystem::exists(pulled) && ReadFile(pulled) == "note 19, changed on the host\n" &&
               !session.engine->status().syncing;
      },
      "a host change made while its first pull was underway still lands");
  session.on_materialized = {};
}

void TestMirrorAPullCutByALostLinkIsPulledAfterTheReconnect() {
  constexpr std::size_t kFiles = 60;
  MirrorSession session;
  session.Connect(remote::MirrorSyncEngine::Options{.pull_batch_files = 1});
  session.Sync();
  for (std::size_t i = 0; i < kFiles; ++i) {
    WriteFile(session.host / ("n" + std::to_string(i) + ".md"), "note " + std::to_string(i) + "\n");
  }
  std::atomic<bool> cut{false};
  session.on_materialized = [&](std::size_t landed) {
    if (landed == 3) {
      session.connection->Replace(nullptr);
      cut = true;
    }
  };
  session.engine->RequestSync();
  Await([&]() { return cut.load(); }, "the link is lost mid-pull");
  session.engine->Flush();
  session.on_materialized = {};
  const auto landed_here = [&]() {
    std::size_t here = 0;
    for (std::size_t i = 0; i < kFiles; ++i) {
      here += std::filesystem::exists(session.Tree("n" + std::to_string(i) + ".md")) ? 1 : 0;
    }
    return here;
  };
  const std::size_t before_reconnect = landed_here();
  Expect(before_reconnect < kFiles, "the lost link cut the pull: " + std::to_string(before_reconnect) + " landed");
  session.client = session.StartServer();
  session.connection->Replace(session.client);
  session.Sync();
  Await([&]() { return landed_here() == kFiles && !session.engine->status().syncing; },
        "the reconnect's sync pulls what the lost link cut");
}

void TestMirrorASyncAskedMidPullStaysSyncingUntilTheLastLanding() {
  constexpr std::size_t kFiles = 200;
  MirrorSession session;
  for (std::size_t i = 0; i < kFiles; ++i) {
    WriteFile(session.host / ("n" + std::to_string(i) + ".md"), "note " + std::to_string(i) + "\n");
  }
  session.Connect(remote::MirrorSyncEngine::Options{.pull_batch_files = 1});
  std::atomic<std::size_t> finished_early{0};
  std::atomic<std::size_t> first_early_landing{0};
  std::atomic<std::size_t> landings{0};
  std::atomic<bool> finish_seen{false};
  std::atomic<std::size_t> on_disk_at_finish{0};
  session.on_changed = [&]() {
    const auto status = session.engine->status();
    if (status.syncing || !status.synced_once() || finish_seen.exchange(true)) {
      return;
    }
    std::size_t landed_current = 0;
    for (std::size_t i = 0; i < kFiles; ++i) {
      const std::string path = "n" + std::to_string(i) + ".md";
      if (std::filesystem::exists(session.Tree(path)) &&
          session.engine->StateOf(path) == remote::MirrorSyncEngine::ContentState::Current) {
        ++landed_current;
      }
    }
    on_disk_at_finish = landed_current;
  };
  session.on_materialized = [&](std::size_t landed) {
    landings = landed;
    if (landed == 10) {
      session.engine->RequestSync();
    }
    if (landed == 20) {
      session.engine->RescanLocalAndSync();
    }
    const auto status = session.engine->status();
    if (landed < kFiles && (!status.syncing || status.synced_once())) {
      if (finished_early++ == 0) {
        first_early_landing = landed;
      }
    }
  };
  session.engine->RequestSync();
  Await([&]() { return landings.load() >= kFiles && !session.engine->status().syncing; }, "the pull lands every file and the sync ends");
  session.engine->Flush();
  session.on_materialized = {};
  session.on_changed = {};
  Expect(finish_seen.load() && on_disk_at_finish.load() == kFiles, [&] {
    return "when the first sync first reports itself finished every pulled file is on disk with its base: " +
           std::to_string(on_disk_at_finish.load()) + " of " + std::to_string(kFiles);
  });
  Expect(finished_early.load() == 0, [&] {
    return "the first sync is not finished while its files land: reported finished at " +
           std::to_string(finished_early.load()) + " landings, first at landing " +
           std::to_string(first_early_landing.load()) + " of " + std::to_string(kFiles);
  });
  Expect(session.engine->status().synced_once() && session.engine->status().stale == 0,
         "after the last landing the first sync is done");
}

std::filesystem::path HoldRelay() {
  return TestRoot() / "fixtures" / "remote" / "hold-relay";
}

std::filesystem::path RelayedThroughAHold(MirrorSession& session, std::string_view hold) {
  const std::filesystem::path control = session.temp.path() / "relay";
  std::filesystem::create_directories(control);
  WriteFile(control / "hold", std::string(hold));
  session.server_prefix = {"python3", HoldRelay().string(), control.string()};
  return control;
}

void TestMirrorAnOlderFetchLandingAfterANewerOneLeavesTheNewer() {
  MirrorSession session;
  WriteFile(session.host / "x.md", "old\n");
  const std::filesystem::path control = RelayedThroughAHold(session, "answer x.md");
  session.Connect(remote::MirrorSyncEngine::Options{.pull_batch_files = 1});
  session.engine->RequestSync();
  Await([&]() { return std::filesystem::exists(control / "served"); }, "the host has answered the first fetch with the old content, and the relay holds that answer");
  WriteFile(session.host / "x.md", "new\n");
  std::string error;
  std::optional<remote::RemoteWorkspace::Manifest> manifest = session.workspace->FetchManifestSync(&error);
  Expect(manifest.has_value(), "the host lists its files again: " + error);
  remote::RemoteWorkspace::WatchDelta delta{.manifest_id = manifest->id};
  for (const remote::ManifestRow& row : manifest->rows) {
    if (row.path == "x.md") {
      delta.rows.push_back(row);
    }
  }
  const util::ContentHash newer = util::HashContent("new\n");
  Expect(delta.rows.size() == 1 && delta.rows.front().hash == newer, "the host now lists the new content");
  session.engine->ApplyWatchDelta(std::move(delta));
  Await([&]() {
               return session.engine->StateOf("x.md") == remote::MirrorSyncEngine::ContentState::Current &&
                      std::filesystem::exists(session.Tree("x.md")) && ReadFile(session.Tree("x.md")) == "new\n";
             }, "the newer fetch lands first");
  WriteFile(control / "release", "");
  const CounterDelta reads_counted(util::PerfCounterId::RemoteFileReads);
  session.engine->Flush();
  Expect(ReadFile(session.Tree("x.md")) == "new\n",
         [&] { return "the older answer landing after it leaves the new content: " + ReadFile(session.Tree("x.md")); });
  const remote::MirrorStore::Entry* entry = session.store->Find("x.md");
  Expect(entry != nullptr && entry->base == std::optional(newer) && entry->remote.hash == newer,
         "the base and the remote hash stay the new content");
  Expect(!session.engine->status().syncing && session.engine->status().stale == 0, "and the mirror is settled");
  Expect(reads_counted() <= 1,
         "dropping the older answer costs at most one more fetch");
}

void TestMirrorAFileRewrittenBetweenTheListingAndItsFetchLandsWithoutAnotherListing() {
  MirrorSession session;
  WriteFile(session.host / "x.md", "listed\n");
  const std::filesystem::path control = RelayedThroughAHold(session, "request x.md");
  session.Connect(remote::MirrorSyncEngine::Options{.pull_batch_files = 1});
  const CounterDelta manifests_counted(util::PerfCounterId::RemoteManifestFetches);
  const CounterDelta reads_counted(util::PerfCounterId::RemoteFileReads);
  session.engine->RequestSync();
  Await([&]() { return std::filesystem::exists(control / "seen"); }, "the fetch of the listed content waits in the relay");
  WriteFile(session.host / "x.md", "rewritten\n");
  WriteFile(control / "release", "");
  Await([&]() {
               return std::filesystem::exists(session.Tree("x.md")) && ReadFile(session.Tree("x.md")) == "rewritten\n" &&
                      !session.engine->status().syncing;
             }, "the rewritten content lands");
  session.Settle();
  const std::uint64_t manifests = manifests_counted();
  const std::uint64_t reads = reads_counted();
  Expect(manifests == 1 && reads == 1, "the plan's own fetch lands what the host served, with no further listing: " +
                                           std::to_string(manifests) + " listings, " + std::to_string(reads) + " fetches");
  const remote::MirrorStore::Entry* entry = session.store->Find("x.md");
  const util::ContentHash rewritten = util::HashContent("rewritten\n");
  Expect(entry != nullptr && entry->base == std::optional(rewritten) && entry->remote.hash == rewritten,
         "the store records the rewritten content as pulled");
}

void TestMirrorAHostListingContentItDoesNotServeCostsOnePullPerSyncAsked() {
  MirrorSession session;
  WriteFile(session.host / "x.md", "served\n");
  const util::ContentHash served = util::HashContent("served\n");
  const util::ContentHash listed = util::HashContent("listed\n");
  const std::filesystem::path control = RelayedThroughAHold(session, "");
  WriteFile(control / "misreport", served.Hex() + " " + listed.Hex());
  session.Connect(remote::MirrorSyncEngine::Options{.pull_batch_files = 1});
  const CounterDelta manifests_counted(util::PerfCounterId::RemoteManifestFetches);
  const CounterDelta reads_counted(util::PerfCounterId::RemoteFileReads);
  constexpr int kSyncsAsked = 3;
  for (int i = 0; i < kSyncsAsked; ++i) {
    session.engine->RequestSync();
    session.engine->Flush();
    Await([&]() { return !session.engine->status().syncing; }, "the sync asked settles");
  }
  session.Settle();
  const std::uint64_t manifests = manifests_counted();
  const std::uint64_t reads = reads_counted();
  Expect(manifests == kSyncsAsked && reads == kSyncsAsked,
         "each sync asked lists once and pulls once, and nothing asks another: " + std::to_string(manifests) +
             " listings, " + std::to_string(reads) + " fetches for " + std::to_string(kSyncsAsked) + " syncs");
  Expect(std::filesystem::exists(session.Tree("x.md")) && ReadFile(session.Tree("x.md")) == "served\n",
         "the mirror holds what the host served");
  const remote::MirrorStore::Entry* entry = session.store->Find("x.md");
  Expect(entry != nullptr && entry->base == std::optional(served) && entry->remote.hash == served,
         "the store records what was served as both base and remote");
}


void TestMirrorAWakeFromAPulledWriteListsNothingMore() {
  MirrorSession session;
  WriteFile(session.host / "x.md", "on the host\n");
  std::atomic<std::size_t> landings{0};
  session.on_materialized = [&](std::size_t) {
    ++landings;
    session.engine->RescanLocal();
  };
  session.Connect();
  const CounterDelta manifests_counted(util::PerfCounterId::RemoteManifestFetches);
  session.engine->RescanLocalAndSync();
  Await([&]() { return landings.load() > 0; }, "the host's file lands");
  session.Settle();
  session.on_materialized = {};
  const std::uint64_t manifests = manifests_counted();
  Expect(manifests == 1, "the wake the pulled write causes finds nothing changed here and lists nothing: " +
                             std::to_string(manifests) + " listings");
}

void TestMirrorAWakeAfterAPullOfMisreportedContentListsNoMore() {
  MirrorSession session;
  WriteFile(session.host / "x.md", "served\n");
  const util::ContentHash served = util::HashContent("served\n");
  const std::filesystem::path control = RelayedThroughAHold(session, "");
  WriteFile(control / "misreport", served.Hex() + " " + util::HashContent("listed\n").Hex());
  std::atomic<bool> wake_on_landing{true};
  std::atomic<std::size_t> landings{0};
  session.on_materialized = [&](std::size_t) {
    ++landings;
    if (wake_on_landing) {
      session.engine->RescanLocal();
    }
  };
  session.Connect(remote::MirrorSyncEngine::Options{.pull_batch_files = 1});
  const CounterDelta manifests_counted(util::PerfCounterId::RemoteManifestFetches);
  session.engine->RescanLocalAndSync();
  Await([&]() { return landings.load() > 0; }, "the served content lands");
  session.Settle();
  wake_on_landing = false;
  const std::uint64_t manifests = manifests_counted();
  const std::size_t landed = landings.load();
  session.engine->Flush();
  session.on_materialized = {};
  Expect(manifests == 1 && landed == 1,
         "with a host that lists a hash it does not serve, the listings stop once the pull has landed: " +
             std::to_string(manifests) + " listings and " + std::to_string(landed) + " landings");
}

void TestMirrorAWakeSyncsWorkDoneHereAndOnlyThat() {
  MirrorSession session;
  WriteFile(session.host / "kept.md", "kept\n");
  WriteFile(session.host / "edited.md", "edited\n");
  WriteFile(session.host / "removed.md", "removed\n");
  session.Connect();
  session.Sync();
  session.engine->Flush();
  const auto wake = [&]() {
    const CounterDelta fetched(util::PerfCounterId::RemoteManifestFetches);
    session.engine->RescanLocal();
    session.Settle();
    return fetched();
  };
  Expect(wake() == 0, "a wake with nothing changed here lists nothing");
  const std::filesystem::path kept = session.Tree("kept.md");
  std::filesystem::last_write_time(kept, std::filesystem::last_write_time(kept) + std::chrono::seconds(5));
  Expect(wake() == 0, "a wake after a file was touched but not changed lists nothing");
  struct stat touched {};
  const remote::MirrorStore::Entry* recorded = session.store->Find("kept.md");
  Expect(::stat(kept.c_str(), &touched) == 0 && recorded != nullptr &&
             recorded->local_mtime_ns == static_cast<std::int64_t>(touched.st_mtim.tv_sec) * 1'000'000'000 +
                                             touched.st_mtim.tv_nsec,
         "the wake records the touched file's new signature, so later wakes do not hash it again");
  WriteFile(session.Tree("edited.md"), "edited here\n");
  Expect(wake() == 1 && ReadFile(session.host / "edited.md") == "edited here\n",
         "a wake after a file was edited here lists once and pushes the edit");
  WriteFile(session.Tree("made.md"), "made here\n");
  Expect(wake() == 1 && std::filesystem::exists(session.host / "made.md") &&
             ReadFile(session.host / "made.md") == "made here\n",
         "a wake after a file was made here lists once and pushes it");
  std::filesystem::remove(session.Tree("removed.md"));
  Expect(wake() == 1 && std::filesystem::exists(session.Tree("removed.md")) &&
             std::filesystem::exists(session.host / "removed.md"),
         "a wake after a file was deleted outside the app lists once and the sync restores it, as any sync does");
  Expect(wake() == 0, "and the wake after all that lists nothing");
}


void TestMirrorWakesDuringASyncCostOneRescanAfterItAndKeepAnEditMadeMeanwhile() {
  MirrorSession session;
  WriteFile(session.host / "edited.md", "from the host\n");
  session.Connect(remote::MirrorSyncEngine::Options{.pull_batch_files = 8});
  session.Sync();
  for (int i = 0; i < 400; ++i) {
    WriteFile(session.host / ("n" + std::to_string(1000 + i) + ".md"), "note " + std::to_string(i) + "\n");
  }
  std::atomic<bool> waking{true};
  std::atomic<std::size_t> landings{0};
  session.on_materialized = [&](std::size_t) {
    if (landings.fetch_add(1) == 0) {
      WriteFile(session.Tree("edited.md"), "edited here while the pulls land\n");
    }
    if (waking) {
      session.engine->RescanLocal();
    }
  };
  const CounterDelta rescans_counted(util::PerfCounterId::RemoteLocalRescans);
  const remote::MirrorSyncEngine::Status before = session.engine->status();
  const auto a_listing_failed = [&]() { return session.engine->status().listing_failures > before.listing_failures; };
  session.engine->RescanLocalAndSync();
  Await([&]() { return session.engine->status().passes_completed > before.passes_completed || a_listing_failed(); },
        "the pass that pulls the 400 files ends");
  Expect(!a_listing_failed(), [&] { return "the host lists for the pass that pulls: " + session.engine->status().error; });
  waking = false;
  const auto edit_is_on_the_host = [&]() {
    return ReadFile(session.host / "edited.md") == "edited here while the pulls land\n";
  };
  Await([&]() { return edit_is_on_the_host() || a_listing_failed(); },
        "the edit made here while the pulls landed reaches the host with no wake after the sync");
  Expect(edit_is_on_the_host(), [&] {
    return "the edit made here while the pulls landed reaches the host with no wake after the sync: " +
           session.engine->status().error;
  });
  session.Settle();
  session.on_materialized = {};
  const std::uint64_t rescans = rescans_counted();
  Expect(landings.load() > 10 && rescans >= 1 && rescans <= 2,
         "a wake on every one of " + std::to_string(landings.load()) +
             " landings costs at most two rescans, none while the sync is in flight: " + std::to_string(rescans));
}

void TestMirrorAWakeLeavesASaveUnderwayToItsWriter() {
  MirrorSession session;
  WriteFile(session.host / "note.md", "note\n");
  session.Connect();
  session.Sync();
  session.engine->ExpectLocalChanges({"note.md", "new.md"});
  WriteFile(session.Tree("note.md"), "saved\n");
  WriteFile(session.Tree("new.md"), "saved\n");
  const CounterDelta fetched(util::PerfCounterId::RemoteManifestFetches);
  session.engine->RescanLocal();
  session.Settle();
  Expect(fetched() == 0 && ReadFile(session.host / "note.md") == "note\n" &&
             !std::filesystem::exists(session.host / "new.md"),
         "a wake between a save's write and its report syncs nothing");
  session.engine->SettleLocalChanges({"note.md", "new.md"});
  session.engine->RescanLocal();
  session.Settle();
  Expect(ReadFile(session.host / "note.md") == "saved\n" && ReadFile(session.host / "new.md") == "saved\n",
         "a save its writer never reported is pushed by the next wake");
}

void TestMirrorAWakeBeforeASweepingSyncLeavesTheSweepToIt() {
  MirrorSession session;
  WriteFile(session.host / "x.md", "on the host\n");
  session.Connect();
  WriteFile(session.Tree("here.md"), "made here before the first sync\n");
  const CounterDelta manifests_counted(util::PerfCounterId::RemoteManifestFetches);
  session.engine->RescanLocal();
  session.Settle();
  Expect(manifests_counted() == 0, "a wake before the first sync lists nothing: the first sync sweeps");
  session.engine->RescanLocalAndSync();
  session.engine->RescanLocal();
  session.Settle();
  const std::uint64_t manifests = manifests_counted();
  Expect(manifests == 1 && ReadFile(session.host / "here.md") == "made here before the first sync\n" &&
             std::filesystem::exists(session.Tree("x.md")),
         "a wake while a sweeping sync waits adds no listing, and that sync takes the file made here: " +
             std::to_string(manifests) + " listings");
}

void TestMirrorAFileCreatedHereThenDeletedOnTheHostGoesFromTheMirror() {
  MirrorSession session;
  WriteFile(session.host / "d/a.txt", "a\n");
  session.Connect();
  session.Sync();
  remote::MirrorWriteGate gate(*session.store, *session.engine);
  Expect(gate.WriteText(session.Tree("d/made-here.txt"), "made in the mirror\n", project::WriteExpectation::Anything()).ok, "a new file is saved");
  session.engine->Flush();
  Expect(std::filesystem::exists(session.host / "d/made-here.txt"), "the host gets it");

  std::filesystem::remove(session.host / "d/made-here.txt");
  session.Sync();
  session.engine->Flush();
  Expect(!std::filesystem::exists(session.Tree("d/made-here.txt")),
         "the host deleted the file after it was pushed: the mirror's copy, unchanged since, goes too -- it "
         "stayed for good as a file only the mirror had");
  Expect(!session.store->entries().contains("d/made-here.txt"), "and its record with it");
  const auto status = session.engine->status();
  Expect(status.dirty == 0 && status.blocked == 0 && status.error.empty(),
         "nothing is unsent or blocked: dirty=" + std::to_string(status.dirty) +
             " blocked=" + std::to_string(status.blocked) + " " + status.error);

  Expect(gate.WriteText(session.Tree("d/edited-since.txt"), "first\n", project::WriteExpectation::Anything()).ok, "another new file is saved");
  session.engine->Flush();
  std::filesystem::remove(session.host / "d/edited-since.txt");
  WriteFile(session.Tree("d/edited-since.txt"), "edited here after the push\n");
  session.Sync();
  session.engine->Flush();
  Expect(std::filesystem::exists(session.Tree("d/edited-since.txt")) &&
             ReadFile(session.Tree("d/edited-since.txt")) == "edited here after the push\n",
         "a copy changed here since the push is kept");
}

void TestMirrorASaveThroughALinkPushesTheFileItNames() {
  MirrorSession session;
  WriteFile(session.host / "target.txt", "base\n");
  std::filesystem::create_symlink("target.txt", session.host / "link");
  std::filesystem::create_symlink("later.txt", session.host / "dangling");
  session.Connect();
  session.Sync();
  Expect(std::filesystem::is_symlink(session.Tree("link")) && std::filesystem::is_symlink(session.Tree("dangling")),
         "the in-root links are links in the mirror");
  remote::MirrorWriteGate gate(*session.store, *session.engine);
  Expect(gate.WriteText(session.Tree("link"), "through the link\n", project::WriteExpectation::Anything()).ok, "the save through the link lands");
  Expect(gate.WriteText(session.Tree("dangling"), "made by the save\n", project::WriteExpectation::Anything()).ok, "the save through the dangling link lands");
  session.engine->Flush();
  Expect(ReadFile(session.host / "target.txt") == "through the link\n",
         "the file the link names reaches the host: " + ReadFile(session.host / "target.txt"));
  Expect(std::filesystem::exists(session.host / "later.txt") &&
             ReadFile(session.host / "later.txt") == "made by the save\n",
         "the file a dangling link names is created on the host");
  Expect(std::filesystem::is_symlink(session.host / "link") && std::filesystem::is_symlink(session.host / "dangling"),
         "the host's links stay links");
  const auto status = session.engine->status();
  Expect(status.dirty == 0 && status.blocked == 0 && status.error.empty(),
         "nothing is left unsent or blocked: dirty=" + std::to_string(status.dirty) + " blocked=" +
             std::to_string(status.blocked) + " " + status.error);
}

void ExpectTheMirrorToFollowEveryChangeOfKind(bool watched) {
  struct Case {
    std::string name;
    std::function<void(const std::filesystem::path&)> before;
    std::function<void(const std::filesystem::path&)> after;
  };
  const auto write = [](const char* path, const char* text) {
    return [=](const std::filesystem::path& root) { WriteFile(root / path, text); };
  };
  const auto link = [](const char* path, const char* target) {
    return [=](const std::filesystem::path& root) { std::filesystem::create_symlink(target, root / path); };
  };
  const std::vector<Case> cases = {
      {"a link becomes a file with the same text", link("path", "other.txt"), write("path", "other\n")},
      {"a link becomes a file with another text", link("path", "other.txt"), write("path", "changed\n")},
      {"a file becomes a link", write("path", "text\n"), link("path", "other.txt")},
      {"a folder becomes a link", write("path/deep/a.txt", "a\n"), link("path", "folder")},
      {"a link becomes a folder with the same text", link("path", "folder"), write("path/deep/a.txt", "same\n")},
      {"a link becomes a folder with another text", link("path", "folder"), write("path/deep/a.txt", "changed\n")},
      {"a folder becomes a file", write("path/deep/a.txt", "a\n"), write("path", "text\n")},
      {"a file becomes a folder", write("path", "text\n"), write("path/deep/a.txt", "a\n")},
      {"a link names another file", link("path", "other.txt"), link("path", "folder/deep/a.txt")},
  };
  const auto picture = [](const std::filesystem::path& root) {
    std::map<std::string, std::string> held;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
      const std::string path = entry.path().lexically_relative(root).string();
      if (entry.is_symlink()) {
        held[path] = "link to " + std::filesystem::read_symlink(entry.path()).string();
      } else if (entry.is_regular_file()) {
        held[path] = "file: " + ReadFile(entry.path());
      }
    }
    return held;
  };
  for (const Case& c : cases) {
    const std::string& name = c.name;
    MirrorSession session;
    WriteFile(session.host / "other.txt", "other\n");
    WriteFile(session.host / "folder/deep/a.txt", "same\n");
    c.before(session.host);
    session.Connect();
    bool native = false;
    std::string error;
    Expect(!watched || session.workspace->SubscribeWatch(session.engine->WatchSink(), &native, &error),
           "the watch starts: " + error);
    session.Sync();
    Expect(picture(session.Tree("")) == picture(session.host), name + ": the mirror starts as the host is");
    std::filesystem::remove_all(session.host / "path");
    c.after(session.host);
    if (!watched) {
      session.Sync();
    }
    const auto what_is_here = [&] {
      session.Settle();
      return picture(session.Tree(""));
    };
    const auto describe = [&] {
      const auto status = session.engine->status();
      return name + ": the mirror follows; conflicts=" + std::to_string(status.conflicts) + " " + status.error;
    };
    if (watched) {
      Await([&] { return what_is_here() == picture(session.host); }, describe);
    }
    Expect(what_is_here() == picture(session.host), describe());
    const auto status = session.engine->status();
    Expect(status.conflicts == 0 && status.dirty == 0 && status.blocked == 0 && status.error.empty(),
           name + ": nothing here was edited, so nothing conflicts or waits: conflicts=" +
               std::to_string(status.conflicts) + " dirty=" + std::to_string(status.dirty) + " " + status.error);
  }
}

void TestMirrorASyncFollowsAPathThatBecomesAnotherKind() { ExpectTheMirrorToFollowEveryChangeOfKind(false); }

void TestMirrorTheWatchFollowsAPathThatBecomesAnotherKind() { ExpectTheMirrorToFollowEveryChangeOfKind(true); }

void TestMirrorComparesAPathThatChangedBetweenFileAndFolder() {
  MirrorSession session;
  WriteFile(session.host / "config", "file\n");
  session.Connect();
  session.Sync();
  const auto compare = [&](const std::string& path) {
    std::string shown;
    session.engine->FetchHostCopy(path, [&](std::optional<std::filesystem::path> copy, std::string why) {
      shown = copy.has_value() ? ReadFile(*copy) : "failed: " + why;
    });
    session.engine->Flush();
    return shown;
  };
  Expect(compare("config") == "file\n", "the file is compared");
  std::filesystem::remove(session.host / "config");
  WriteFile(session.host / "config/app.yml", "inside\n");
  session.Sync();
  const std::string inside = compare("config/app.yml");
  Expect(inside == "inside\n", "then a file in the folder of that name: " + inside);
  std::filesystem::remove_all(session.host / "config");
  WriteFile(session.host / "config", "file again\n");
  session.Sync();
  const std::string again = compare("config");
  Expect(again == "file again\n", "and then the file again: " + again);
}

void TestMirrorTheTextBothSidesReachedOnTheirOwnIsTheBaseOfTheNextMerge() {
  const auto merge_base = [](MirrorSession& session, const std::string& path) {
    WriteFile(session.host / path, "ONE\ntwo\nthree\n");
    WriteFile(session.Tree(path), "one\ntwo\nTHREE\n");
    session.engine->NotifyLocalWrite(path);
    session.engine->Flush();
    Expect(session.engine->Conflicts() == std::vector<std::string>{path}, path + ": both sides moved");
    std::string base;
    session.engine->FetchMergeSides(path, [&](std::optional<remote::MergeSides> sides, std::string why) {
      base = sides.has_value() ? ReadFile(sides->base) : "failed: " + why;
    });
    session.engine->Flush();
    return base;
  };
  const std::string agreed = "one\ntwo\nthree\n";
  {
    MirrorSession session;
    WriteFile(session.host / "pulled.txt", "old\n");
    session.Connect();
    session.Sync();
    WriteFile(session.host / "pulled.txt", agreed);
    WriteFile(session.Tree("pulled.txt"), agreed);
    session.Sync();
    session.Settle();
    Expect(session.engine->Conflicts().empty(), "the same change on both sides is no conflict");
    const std::string base = merge_base(session, "pulled.txt");
    Expect(base == agreed, "a sync that finds both sides equal keeps what they agree on: " + base);
  }
  {
    MirrorSession session;
    WriteFile(session.host / "pushed.txt", "old\n");
    session.Connect();
    session.Sync();
    WriteFile(session.host / "pushed.txt", agreed);
    WriteFile(session.Tree("pushed.txt"), agreed);
    session.engine->NotifyLocalWrite("pushed.txt");
    session.engine->Flush();
    Expect(session.engine->Conflicts().empty(), "a save the host already holds is no conflict");
    const std::string base = merge_base(session, "pushed.txt");
    Expect(base == agreed, "and so does a save the host already holds: " + base);
  }
}

void TestMirrorAnEditedFileTheHostMadeALinkIsKept() {
  MirrorSession session;
  WriteFile(session.host / "other.txt", "other\n");
  WriteFile(session.host / "path", "text\n");
  session.Connect();
  session.Sync();
  WriteFile(session.Tree("path"), "edited here\n");
  std::filesystem::remove(session.host / "path");
  std::filesystem::create_symlink("other.txt", session.host / "path");
  session.Sync();
  session.Settle();
  Expect(ReadFile(session.Tree("path")) == "edited here\n" && !std::filesystem::is_symlink(session.Tree("path")),
         "the edit stays here");
  Expect(session.engine->status().blocked == 1, "and is shown as a save the host refuses");
  Expect(ReadFile(session.host / "other.txt") == "other\n", "the file the link names is not touched");
}

void TestMirrorASaveTheHostRefusesIsBlockedNotUnsent() {
  MirrorSession session;
  WriteFile(session.host / "locked.txt", "base\n");
  std::filesystem::create_symlink("/nonexistent-qa/one", session.host / "link1");
  std::filesystem::create_symlink("/nonexistent-qa/two", session.host / "link2");
  session.Connect();
  session.Sync();
  const bool root = ::geteuid() == 0;

  std::filesystem::permissions(session.host / "locked.txt", std::filesystem::perms::none);
  for (const char* path : {"link1", "link2", "locked.txt"}) {
    WriteFile(session.Tree(path), std::string("mine ") + path + "\n");
    session.engine->NotifyLocalWrite(path);
  }
  session.engine->Flush();
  auto status = session.engine->status();
  const std::size_t refused = root ? 2 : 3;
  Expect(status.blocked == refused && status.dirty == 3 - refused && status.error.empty(),
         "refused saves are blocked, not unsent, and not a sync error: blocked=" +
             std::to_string(status.blocked) + " dirty=" + std::to_string(status.dirty) + " " + status.error);
  const std::vector<remote::MirrorStore::Blocked> blocked = session.engine->BlockedSaves();
  Expect(blocked.size() == refused && blocked[0].path == "link1" &&
             blocked[0].reason.find("not a regular file") != std::string::npos,
         "each says why, as the host did: " + (blocked.empty() ? std::string("none") : blocked[0].reason));

  session.Sync();
  status = session.engine->status();
  Expect(status.blocked == refused && status.error.empty(), "a reconnect leaves them blocked");

  if (!root) {
    std::filesystem::permissions(session.host / "locked.txt",
                                 std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    session.Sync();
    Expect(ReadFile(session.host / "locked.txt") == "mine locked.txt\n",
           "a change on the host retries the blocked save");
  }

  std::filesystem::remove(session.host / "link1");
  session.engine->RetryBlocked("link1");
  session.engine->Flush();
  Expect(ReadFile(session.host / "link1") == "mine link1\n", "Retry sends it once the host allows it");

  session.engine->ResolveConflict("link2", remote::Resolution::KeepLocal);
  session.engine->Flush();
  Expect(!std::filesystem::is_symlink(session.host / "link2") &&
             ReadFile(session.host / "link2") == "mine link2\n" &&
             !std::filesystem::exists("/nonexistent-qa"),
         "Replace on Host puts the file where the link was");
  status = session.engine->status();
  Expect(status.blocked == 0 && status.dirty == 0 && session.engine->BlockedSaves().empty(),
         "nothing is left blocked or unsent");
}

void TestMirrorWhatWaitsToPushIsListedAsItIsCounted() {
  using Unpushed = remote::MirrorStore::Unpushed;
  using TreeOp = remote::LocalTreeOp;
  MirrorSession session;
  WriteFile(session.host / "a.txt", "one\n");
  WriteFile(session.host / "b.txt", "bee\n");
  WriteFile(session.host / "locked" / "c.txt", "sea\n");
  session.Connect();
  session.Sync();
  Expect(session.engine->UnpushedPaths().empty(), "a settled mirror waits for nothing");
  const bool root = ::geteuid() == 0;
  std::filesystem::permissions(session.host / "locked", std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
  WriteFile(session.Tree("locked/c.txt"), "mine\n");
  session.engine->NotifyLocalWrite("locked/c.txt");
  session.engine->Flush();

  session.client->peer().Fail("the link dropped");
  WriteFile(session.Tree("a.txt"), "two\n");
  session.engine->NotifyLocalWrite("a.txt");
  std::filesystem::create_directories(session.Tree("Archive"));
  std::filesystem::rename(session.Tree("b.txt"), session.Tree("Archive/b.txt"));
  session.engine->NotifyLocalTreeOps({TreeOp{.kind = TreeOp::Kind::CreateDirectory, .path = "Archive", .new_path = {}},
                                      TreeOp{.kind = TreeOp::Kind::Rename, .path = "b.txt", .new_path = "Archive/b.txt"}});
  session.engine->Flush();

  const std::vector<Unpushed> waiting = session.engine->UnpushedPaths();
  const auto status = session.engine->status();
  Expect(waiting.size() == status.dirty + status.tree_ops_waiting,
         "the list and the status agree: " + std::to_string(waiting.size()) + " listed, " +
             std::to_string(status.dirty) + " saves and " + std::to_string(status.tree_ops_waiting) + " tree changes counted");
  const std::vector<Unpushed> expected = {
      Unpushed{.kind = Unpushed::Kind::Save, .path = "a.txt", .new_path = {}},
      Unpushed{.kind = Unpushed::Kind::CreateFolder, .path = "Archive", .new_path = {}},
      Unpushed{.kind = Unpushed::Kind::Rename, .path = "b.txt", .new_path = "Archive/b.txt"},
  };
  if (!root) {
    Expect(status.blocked == 1 && waiting == expected,
           "the save the host refused is not waiting, the rest is, saves first: " + std::to_string(waiting.size()));
    Expect(session.engine->WaitsToPush("a.txt") && !session.engine->WaitsToPush("locked/c.txt") &&
               !session.engine->WaitsToPush("never.txt"),
           "one path is asked by the same rule");
  }

  std::filesystem::permissions(session.host / "locked", std::filesystem::perms::owner_all);
  session.client = session.StartServer();
  session.connection->Replace(session.client);
  session.Sync();
  Expect(session.engine->UnpushedPaths().empty() && ReadFile(session.host / "Archive" / "b.txt") == "bee\n",
         "once the host is back nothing waits");
}

void TestMirrorARefusedSaveWhoseHostFileIsRenamedAwayIsNotLeftBehind() {
  MirrorSession session;
  WriteFile(session.host / "ok.txt", "ok\n");
  WriteFile(session.host / "unreadable.txt", "host\n");
  std::filesystem::permissions(session.host / "unreadable.txt", std::filesystem::perms::none);
  if (::access((session.host / "unreadable.txt").c_str(), R_OK) == 0) {
    return;
  }
  session.Connect();
  session.Sync();
  WriteFile(session.Tree("unreadable.txt"), "mine\n");
  session.engine->NotifyLocalWrite("unreadable.txt");
  session.engine->Flush();
  auto status = session.engine->status();
  const std::string before = "blocked=" + std::to_string(status.blocked) + " dirty=" + std::to_string(status.dirty) +
                             " conflicts=" + std::to_string(session.engine->Conflicts().size());
  std::filesystem::rename(session.host / "unreadable.txt", session.host / "unreadable.txt.renamed");
  session.Sync();
  session.engine->ResolveConflict("unreadable.txt", remote::Resolution::KeepLocal);
  session.engine->Flush();
  session.Sync();
  status = session.engine->status();
  const bool on_host = std::filesystem::exists(session.host / "unreadable.txt");
  const bool reported = status.blocked > 0 || status.dirty > 0 || !session.engine->Conflicts().empty();
  Expect(on_host || reported,
         "the user's file reaches the host or the mirror says it has not: before rename " + before +
             "; after blocked=" + std::to_string(status.blocked) + " dirty=" + std::to_string(status.dirty) +
             " conflicts=" + std::to_string(session.engine->Conflicts().size()) + " error=" + status.error);
  std::filesystem::permissions(session.host / "unreadable.txt.renamed", std::filesystem::perms::owner_all);
}

void TestMirrorAConflictThatCannotBeSettledIsNoSyncError() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "base\n");
  session.Connect();
  session.Sync();
  WriteFile(session.host / "a.txt", "theirs\n");
  WriteFile(session.Tree("a.txt"), "mine\n");
  session.engine->NotifyLocalWrite("a.txt");
  session.engine->Flush();
  Expect(session.engine->Conflicts() == std::vector<std::string>{"a.txt"}, "a conflict");
  std::filesystem::permissions(session.host / "a.txt", std::filesystem::perms::none);
  if (::access((session.host / "a.txt").c_str(), R_OK) == 0) {
    return;
  }
  std::string why;
  session.engine->ResolveConflict("a.txt", remote::Resolution::TakeRemote, std::nullopt,
                                  [&why](std::string error) { why = std::move(error); });
  session.engine->Flush();
  std::filesystem::permissions(session.host / "a.txt", std::filesystem::perms::owner_all);
  Expect(why.find("Permission denied") != std::string::npos, "who asked is told why: '" + why + "'");
  Expect(session.engine->status().error.empty(),
         "one file that cannot be settled does not fail the project's sync: " + session.engine->status().error);
  Expect(session.engine->Conflicts() == std::vector<std::string>{"a.txt"} && ReadFile(session.Tree("a.txt")) == "mine\n",
         "and the conflict stays, the local text with it");
}

void TestMirrorReplaceOnHostOfAnUnreadableFileLeavesItReadable() {
  MirrorSession session;
  WriteFile(session.host / "unreadable.txt", "host\n");
  std::filesystem::permissions(session.host / "unreadable.txt", std::filesystem::perms::none);
  if (::access((session.host / "unreadable.txt").c_str(), R_OK) == 0) {
    return;
  }
  session.Connect();
  session.Sync();
  WriteFile(session.Tree("unreadable.txt"), "mine\n");
  session.engine->NotifyLocalWrite("unreadable.txt");
  session.engine->Flush();
  Expect(session.engine->status().blocked == 1, "the save is refused: the host cannot read the file");
  session.engine->ResolveConflict("unreadable.txt", remote::Resolution::KeepLocal);
  session.engine->Flush();
  Expect(::access((session.host / "unreadable.txt").c_str(), R_OK | W_OK) == 0 &&
             ReadFile(session.host / "unreadable.txt") == "mine\n",
         "Replace on Host leaves the user's file there, readable");
  session.Sync();
  Expect(session.engine->StateOf("unreadable.txt") == remote::MirrorSyncEngine::ContentState::Current,
         "and the host lists it");
  std::filesystem::remove(session.host / "unreadable.txt");
  session.Sync();
  Expect(!std::filesystem::exists(session.Tree("unreadable.txt")),
         "the host deleting it deletes it here too");
}

void TestMirrorAReplacedFileTheHostRenamesAtOnceLeavesTheMirror() {
  for (const bool watched : {true, false}) {
    MirrorSession session;
    WriteFile(session.host / "qa-weird/keep.txt", "k\n");
    WriteFile(session.host / "qa-weird/unreadable.txt", "host\n");
    std::filesystem::permissions(session.host / "qa-weird/unreadable.txt", std::filesystem::perms::none);
    if (::access((session.host / "qa-weird/unreadable.txt").c_str(), R_OK) == 0) {
      return;
    }
    session.Connect();
    bool native = false;
    std::string error;
    if (watched) {
      Expect(session.workspace->SubscribeWatch(session.engine->WatchSink(), &native, &error),
             "subscribes: " + error);
    }
    session.Sync();
    remote::MirrorWriteGate gate(*session.store, *session.engine);
    Expect(gate.WriteText(session.Tree("qa-weird/unreadable.txt"), "mine\n", project::WriteExpectation::Anything()).ok, "a new file is saved here");
    session.engine->Flush();
    Expect(session.engine->status().blocked == 1, "the host refuses it: it cannot read its own copy");
    session.engine->ResolveConflict("qa-weird/unreadable.txt", remote::Resolution::KeepLocal);
    session.engine->Flush();
    Expect(ReadFile(session.host / "qa-weird/unreadable.txt") == "mine\n", "Replace on Host lands");
    std::filesystem::rename(session.host / "qa-weird/unreadable.txt",
                            session.host / "qa-weird/unreadable.txt.renamed");
    const auto renamed_here = [&] {
      session.engine->Flush();
      return std::filesystem::exists(session.Tree("qa-weird/unreadable.txt.renamed")) &&
             !std::filesystem::exists(session.Tree("qa-weird/unreadable.txt"));
    };
    if (watched) {
      Await(renamed_here, "watched: the mirror follows the host's rename");
    } else {
      session.Sync();
      session.engine->Flush();
    }
    const auto entry = session.store->entries().find("qa-weird/unreadable.txt");
    Expect(renamed_here(),
           std::string(watched ? "watched" : "relisted") +
               ": the host renamed the file it was given right after Replace on Host; the mirror follows "
               "the rename instead of keeping the old name as a file only it has" +
               (entry == session.store->entries().end()
                    ? std::string()
                    : " (local_only=" + std::to_string(entry->second.local_only) +
                          " has_remote=" + std::to_string(entry->second.has_remote) +
                          " pushed_manifest=" + std::to_string(entry->second.pushed_manifest) + ")"));
  }
}

void TestMirrorResolvesConflictsTheUsersWay() {
  MirrorSession session;
  WriteFile(session.host / "mine.txt", "base\n");
  WriteFile(session.host / "theirs.txt", "base\n");
  session.Connect();
  session.Sync();
  for (const char* path : {"mine.txt", "theirs.txt"}) {
    WriteFile(session.host / path, "agent\n");
    WriteFile(session.Tree(path), "human\n");
    session.engine->NotifyLocalWrite(path);
  }
  session.engine->Flush();
  Expect(session.engine->Conflicts() == std::vector<std::string>{"mine.txt", "theirs.txt"},
         "both are conflicts");

  std::optional<std::filesystem::path> copy;
  std::string copy_error;
  session.engine->FetchHostCopy("theirs.txt", [&](std::optional<std::filesystem::path> path, std::string why) {
    copy = std::move(path);
    copy_error = std::move(why);
  });
  session.engine->Flush();
  Expect(copy.has_value() && ReadFile(*copy) == "agent\n" &&
             copy->string().find("/tree/") == std::string::npos,
         "Compare's host copy holds the host's bytes, outside the tree: " + copy_error);
  session.engine->ResolveConflict("mine.txt", remote::Resolution::KeepLocal);
  session.engine->ResolveConflict("theirs.txt", remote::Resolution::TakeRemote);
  session.engine->Flush();
  Expect(ReadFile(session.host / "mine.txt") == "human\n" &&
             ReadFile(session.Tree("mine.txt")) == "human\n",
         "keep mine overwrites the host's copy");
  Expect(ReadFile(session.host / "theirs.txt") == "agent\n" &&
             ReadFile(session.Tree("theirs.txt")) == "agent\n",
         "take the host's replaces the mirror's");
  Expect(session.engine->Conflicts().empty() &&
             session.engine->StateOf("mine.txt") == ContentState::Current &&
             session.engine->StateOf("theirs.txt") == ContentState::Current,
         "both are current again");
  session.Sync();
  Expect(session.engine->Conflicts().empty(), "a sync does not reopen them");
}

void TestMirrorConflictClearsWhenTheHostAdoptsTheMirrorsBytes() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "base\n");
  WriteFile(session.host / "gone.txt", "base\n");
  session.Connect();
  session.Sync();
  WriteFile(session.host / "a.txt", "agent\n");
  WriteFile(session.Tree("a.txt"), "human\n");
  std::filesystem::remove(session.host / "gone.txt");
  WriteFile(session.Tree("gone.txt"), "kept here\n");
  session.Sync();
  Expect(session.engine->Conflicts() == std::vector<std::string>{"a.txt", "gone.txt"}, "both are conflicts");
  const std::vector<remote::MirrorStore::Conflict> details = session.engine->ConflictDetails();
  Expect(details.size() == 2 && details[0].path == "a.txt" && details[0].on_host && details[0].in_mirror &&
             details[1].path == "gone.txt" && !details[1].on_host && details[1].in_mirror,
         "the details say which side still holds each");
  Expect(ReadFile(session.Tree("a.txt")) == "human\n", "nothing was written either way");

  WriteFile(session.host / "a.txt", "human\n");
  session.Sync();
  Expect(session.engine->Conflicts() == std::vector<std::string>{"gone.txt"},
         "a conflict both sides hold the same bytes of is no conflict");
  Expect(session.engine->StateOf("a.txt") == ContentState::Current, "it is current");
  Expect(ReadFile(session.host / "a.txt") == "human\n" && ReadFile(session.Tree("a.txt")) == "human\n",
         "and neither side was written");
  WriteFile(session.host / "a.txt", "agent again\n");
  session.Sync();
  Expect(ReadFile(session.Tree("a.txt")) == "agent again\n", "the next host edit is pulled like any other");
}

void TestMirrorKeepLocalRestoresAFileTheHostMovedAway() {
  MirrorSession session;
  WriteFile(session.host / "changes/x/design.md", "base\n");
  WriteFile(session.host / "changes/x/tasks.md", "base\n");
  session.Connect();
  session.Sync();
  WriteFile(session.Tree("changes/x/design.md"), "kept here\n");
  WriteFile(session.Tree("changes/x/tasks.md"), "kept here too\n");
  std::filesystem::create_directories(session.host / "changes/archive");
  std::filesystem::rename(session.host / "changes/x", session.host / "changes/archive/2026-10-29-x");
  session.Sync();
  Expect(session.engine->Conflicts() == std::vector<std::string>{"changes/x/design.md", "changes/x/tasks.md"},
         "both are deleted-on-host conflicts");

  for (const char* path : {"changes/x/design.md", "changes/x/tasks.md"}) {
    session.engine->ResolveConflict(path, remote::Resolution::KeepLocal);
  }
  session.engine->Flush();
  const auto status = session.engine->status();
  Expect(status.error.empty(), "Keep Local raised no error: " + status.error);
  Expect(ReadFile(session.host / "changes/x/design.md") == "kept here\n" &&
             ReadFile(session.host / "changes/x/tasks.md") == "kept here too\n",
         "the host has the mirror's copies again");
  Expect(session.engine->Conflicts().empty(), "and they are no longer conflicts");
  session.Sync();
  Expect(session.engine->Conflicts().empty() && session.engine->status().error.empty(),
         "the next sync agrees: " + session.engine->status().error);
  Expect(session.engine->StateOf("changes/x/design.md") == ContentState::Current, "it is current");
}

void TestMirrorASettlementForTheHostWaitsUntilAVersionIsKept() {
  MirrorSession session;
  WriteFile(session.host / "plan.md", "base\n");
  std::atomic<bool> history_works{false};
  remote::MirrorSyncEngine::Options options;
  options.policy.settle_conflict = [](const remote::ConflictSides&) {
    return remote::Settlement{.kind = remote::Settlement::Kind::TakeHost, .merged = {}};
  };
  options.policy.before_replace = [&history_works](std::string_view, const std::filesystem::path&) {
    return history_works.load() ? std::string() : std::string("no room");
  };
  session.Connect(options);
  session.Sync();
  WriteFile(session.Tree("plan.md"), "written here\n");
  WriteFile(session.host / "plan.md", "written on the host\n");
  session.Sync();
  session.engine->Flush();
  const auto waiting = session.engine->status();
  Expect(ReadFile(session.Tree("plan.md")) == "written here\n" &&
             session.engine->Conflicts() == std::vector<std::string>{"plan.md"},
         "the text here stays, still a conflict, while no version of it can be kept");
  Expect(waiting.unkept_versions == 1 && waiting.unkept_version_error == "plan.md: no room",
         "and the failure is told: " + waiting.unkept_version_error);
  history_works = true;
  session.Sync();
  session.engine->Flush();
  Expect(ReadFile(session.Tree("plan.md")) == "written on the host\n" && session.engine->Conflicts().empty() &&
             session.engine->status().unkept_versions == 0,
         "once a version is kept the host's text is taken and nothing is left to tell");
}

void TestMirrorASettlementDoesNotReplaceAFileTheHostMadeAgain() {
  MirrorSession session;
  WriteFile(session.host / "plan.md", "base\n");
  std::atomic<int> settled{0};
  remote::MirrorSyncEngine::Options options;
  options.policy.settle_conflict = [&](const remote::ConflictSides& sides) {
    if (settled.fetch_add(1) == 0) {
      Expect(!sides.host.has_value(), "the first look finds the note gone on the host");
      WriteFile(session.host / "plan.md", "made again on the host\n");
      return remote::Settlement{.kind = remote::Settlement::Kind::KeepLocal, .merged = {}};
    }
    return remote::Settlement{};
  };
  session.Connect(options);
  session.Sync();
  WriteFile(session.Tree("plan.md"), "written here\n");
  std::filesystem::remove(session.host / "plan.md");
  session.Sync();
  session.engine->Flush();
  Expect(ReadFile(session.host / "plan.md") == "made again on the host\n",
         "keeping the text here writes no file over the one the host made since: " + ReadFile(session.host / "plan.md"));
  Expect(ReadFile(session.Tree("plan.md")) == "written here\n" && settled.load() >= 2 &&
             session.engine->Conflicts() == std::vector<std::string>{"plan.md"},
         "and the conflict is settled again with both texts");
}

void TestMirrorTakeRemoteFollowsAFileTheHostMovedAway() {
  MirrorSession session;
  WriteFile(session.host / "changes/x/design.md", "base\n");
  WriteFile(session.host / "changes/y.md", "base\n");
  session.Connect();
  session.Sync();
  WriteFile(session.Tree("changes/x/design.md"), "kept here\n");
  WriteFile(session.Tree("changes/y.md"), "kept here\n");
  std::filesystem::create_directories(session.host / "changes/archive");
  std::filesystem::rename(session.host / "changes/x", session.host / "changes/archive/2026-10-29-x");
  std::filesystem::remove(session.host / "changes/y.md");
  session.Sync();
  Expect(session.engine->Conflicts() == std::vector<std::string>{"changes/x/design.md", "changes/y.md"},
         "both are deleted-on-host conflicts");

  for (const char* path : {"changes/x/design.md", "changes/y.md"}) {
    session.engine->ResolveConflict(path, remote::Resolution::TakeRemote);
  }
  session.engine->Flush();
  const auto status = session.engine->status();
  Expect(status.error.empty(), "Take Remote raised no error: " + status.error);
  Expect(!std::filesystem::exists(session.Tree("changes/x/design.md")) &&
             !std::filesystem::exists(session.Tree("changes/y.md")),
         "the mirror's copies are gone, as on the host");
  Expect(session.engine->Conflicts().empty(), "and they are no longer conflicts");
}

void TestMirrorASaveIntoADirectoryTheHostMovedAwayIsAConflict() {
  MirrorSession session;
  WriteFile(session.host / "changes/x/design.md", "base\n");
  session.Connect();
  session.Sync();
  std::filesystem::create_directories(session.host / "changes/archive");
  std::filesystem::rename(session.host / "changes/x", session.host / "changes/archive/2026-10-29-x");
  WriteFile(session.Tree("changes/x/design.md"), "local\n");
  session.engine->NotifyLocalWrite("changes/x/design.md");
  session.engine->Flush();
  Expect(session.engine->Conflicts() == std::vector<std::string>{"changes/x/design.md"},
         "the save is a conflict: " + session.engine->status().error);
  Expect(!std::filesystem::exists(session.host / "changes/x"),
         "and the refused write left no directory on the host");
  const auto before_sync = session.engine->ConflictDetails();
  Expect(before_sync.size() == 1 && !before_sync[0].on_host,
         "the push's own answer makes it deleted on the remote");
  session.Sync();
  Expect(session.engine->Conflicts() == std::vector<std::string>{"changes/x/design.md"},
         "the next sync keeps it a conflict");
  const auto details = session.engine->ConflictDetails();
  Expect(details.size() == 1 && !details[0].on_host && details[0].in_mirror,
         "one the remote deleted and the local side changed");
}

void TestMirrorAParkedRenameRemembersWhereItCameFrom() {
  MirrorSession session;
  WriteFile(session.host / "dir/a.txt", "base\n");
  session.Connect();
  session.Sync();
  WriteFile(session.host / "dir/a.txt", "remote\n");
  {
    remote::MirrorWriteGate gate(*session.store, *session.engine);
    using TreeOp = project::FileWriteGate::TreeOp;
    const std::vector<TreeOp> ops = {TreeOp{.kind = TreeOp::Kind::Rename,
                                            .path = session.Tree("dir/a.txt"),
                                            .new_path = session.Tree("dir/r.txt")}};
    Expect(gate.ApplyTreeOps(ops).ok, "the rename applies locally");
    session.engine->Flush();
  }
  const auto details = [&] { return session.engine->ConflictDetails(); };
  Expect(details().size() == 1 && details()[0].path == "dir/r.txt" && details()[0].renamed_from == "dir/a.txt",
         "the parked copy says it was renamed from dir/a.txt");
  Expect(session.store->Find("dir/r.txt") != nullptr &&
             session.store->Find("dir/r.txt")->base == std::optional(util::HashContent("base\n")),
         "it keeps the version both sides agreed on before the rename");
  Expect(!details()[0].on_host, "and is not on the remote under its new name, so there is no remote side to merge");
  std::promise<std::string> merge_answer;
  session.engine->FetchMergeSides("dir/r.txt", [&](std::optional<remote::MergeSides> sides,
                                                   std::string error) {
    merge_answer.set_value(sides.has_value() ? std::string("three-way") : error);
  });
  const std::string answer = merge_answer.get_future().get();
  Expect(answer.find("no longer exists") != std::string::npos,
         "a merge asked of the engine finds no remote copy, as before: " + answer);
  session.Connect();
  Expect(details().size() == 1 && details()[0].renamed_from == "dir/a.txt", "and still does after a restart");
  session.engine->ResolveConflict("dir/r.txt", remote::Resolution::KeepLocal);
  session.engine->Flush();
  Expect(details().empty() && ReadFile(session.host / "dir/r.txt") == "base\n",
         "Keep Local puts the renamed copy on the host");
  Expect(session.store->Find("dir/r.txt") != nullptr && session.store->Find("dir/r.txt")->renamed_from.empty(),
         "and the settled entry forgets the rename");
}

void TestMirrorAProjectHoldsMoreThanOneHundredRemovals(std::size_t removed, bool held) {
  MirrorSession session;
  for (int i = 0; i < 200; ++i) {
    WriteFile(session.host / ("f" + std::to_string(i)), "x\n");
  }
  session.Connect();
  session.Sync();
  for (std::size_t i = 0; i < removed; ++i) {
    std::filesystem::remove(session.host / ("f" + std::to_string(i)));
  }
  session.Sync();
  Expect((session.engine->status().held_deletes != 0) == held,
         std::to_string(removed) + " of 200 removed on the remote: " +
             std::to_string(session.engine->status().held_deletes) + " held");
}

void TestMirrorEveryResolutionOfEveryConflictShape() {
  using Resolution = remote::Resolution;
  enum class Shape { BothChanged, DeletedOnRemote, MovedAwayOnRemote, DeletedLocally };
  struct Case {
    Shape shape;
    const char* name;
    const char* path;
  };
  const Case cases[] = {
      {Shape::BothChanged, "changed on both sides", "dir/a.txt"},
      {Shape::DeletedOnRemote, "deleted on remote", "dir/a.txt"},
      {Shape::MovedAwayOnRemote, "its directory moved away on remote", "dir/a.txt"},
      {Shape::DeletedLocally, "deleted locally", "dir/a.txt"},
  };
  for (const Case& c : cases) {
    for (const Resolution resolution : {Resolution::KeepLocal, Resolution::TakeRemote}) {
      const std::string label = std::string(c.name) + ", " +
                                (resolution == Resolution::KeepLocal ? "Keep Local" : "Take Remote");
      MirrorSession session;
      WriteFile(session.host / c.path, "base\n");
      session.Connect();
      session.Sync();
      switch (c.shape) {
        case Shape::BothChanged:
          WriteFile(session.host / c.path, "remote\n");
          WriteFile(session.Tree(c.path), "local\n");
          session.Sync();
          break;
        case Shape::DeletedOnRemote:
          std::filesystem::remove(session.host / c.path);
          WriteFile(session.Tree(c.path), "local\n");
          session.Sync();
          break;
        case Shape::MovedAwayOnRemote:
          std::filesystem::rename(session.host / "dir", session.host / "moved");
          WriteFile(session.Tree(c.path), "local\n");
          session.Sync();
          break;
        case Shape::DeletedLocally:
          WriteFile(session.host / c.path, "remote\n");
          WriteFile(session.Tree(c.path), "local\n");
          session.Sync();
          std::filesystem::remove(session.Tree(c.path));
          break;
      }
      Expect(session.engine->Conflicts() == std::vector<std::string>{c.path}, label + ": a conflict");
      const bool remote_has = c.shape == Shape::BothChanged || c.shape == Shape::DeletedLocally;
      const bool local_has = c.shape != Shape::DeletedLocally;

      std::optional<std::filesystem::path> copy;
      std::string copy_error;
      session.engine->FetchHostCopy(c.path, [&](std::optional<std::filesystem::path> got, std::string why) {
        copy = std::move(got);
        copy_error = std::move(why);
      });
      session.engine->Flush();
      if (remote_has) {
        Expect(copy.has_value() && ReadFile(*copy) == "remote\n", label + ": Compare fetches the remote side");
      } else {
        Expect(!copy.has_value() && copy_error.find("no longer exists") != std::string::npos,
               label + ": Compare says the remote side is gone: " + copy_error);
      }

      session.engine->ResolveConflict(c.path, resolution);
      session.engine->Flush();
      const auto status = session.engine->status();
      Expect(status.error.empty(), label + ": no error: " + status.error);
      Expect(session.engine->Conflicts().empty(), label + ": settled");
      const bool keep = resolution == Resolution::KeepLocal;
      const bool want_file = keep ? local_has : remote_has;
      const std::string want = keep ? "local\n" : "remote\n";
      Expect(std::filesystem::exists(session.host / c.path) == want_file &&
                 std::filesystem::exists(session.Tree(c.path)) == want_file,
             label + ": both sides " + (want_file ? "hold the file" : "are without it"));
      if (want_file) {
        Expect(ReadFile(session.host / c.path) == want && ReadFile(session.Tree(c.path)) == want,
               label + ": with the chosen bytes");
      }
      session.Sync();
      Expect(session.engine->Conflicts().empty() && session.engine->status().error.empty(),
             label + ": the next sync agrees: " + session.engine->status().error);
    }
  }
}

void TestMirrorMergesAConflictThreeWays() {
  MirrorSession session;
  WriteFile(session.host / "merge.txt", "one\ntwo\nthree\n");
  session.Connect();
  session.Sync();
  WriteFile(session.host / "merge.txt", "ONE\ntwo\nthree\n");
  WriteFile(session.Tree("merge.txt"), "one\ntwo\nTHREE\n");
  session.engine->NotifyLocalWrite("merge.txt");
  session.engine->Flush();
  Expect(session.engine->Conflicts() == std::vector<std::string>{"merge.txt"}, "a conflict");

  const auto fetch_sides = [&] {
    std::optional<remote::MergeSides> sides;
    std::string error;
    session.engine->FetchMergeSides("merge.txt", [&](std::optional<remote::MergeSides> got,
                                                     std::string why) {
      sides = std::move(got);
      error = std::move(why);
    });
    session.engine->Flush();
    Expect(sides.has_value(), "the merge's sides are fetched: " + error);
    return sides.value_or(remote::MergeSides{});
  };
  const remote::MergeSides sides = fetch_sides();
  Expect(ReadFile(sides.base) == "one\ntwo\nthree\n" && ReadFile(sides.host) == "ONE\ntwo\nthree\n",
         "the base and the host's version");
  Expect(sides.host_hash == util::HashContent("ONE\ntwo\nthree\n"), "and which host version that is");
  Expect(sides.base.string().find("/tree/") == std::string::npos &&
             sides.host.string().find("/tree/") == std::string::npos,
         "both outside the tree");

  WriteFile(session.Tree("merge.txt"), "ONE\ntwo\nTHREE\n");
  WriteFile(session.host / "merge.txt", "ONE!\ntwo\nthree\n");
  std::string why;
  session.engine->ResolveConflict("merge.txt", remote::Resolution::KeepLocal, sides.host_hash,
                                  [&why](std::string error) { why = std::move(error); });
  session.engine->Flush();
  Expect(ReadFile(session.host / "merge.txt") == "ONE!\ntwo\nthree\n" &&
             session.engine->Conflicts() == std::vector<std::string>{"merge.txt"},
         "a host that moved on is not overwritten: still a conflict");
  Expect(why.find("again") != std::string::npos, "and says why: " + why);

  const remote::MergeSides again = fetch_sides();
  session.engine->ResolveConflict("merge.txt", remote::Resolution::KeepLocal, again.host_hash);
  session.engine->Flush();
  Expect(ReadFile(session.host / "merge.txt") == "ONE\ntwo\nTHREE\n" && session.engine->Conflicts().empty() &&
             session.engine->StateOf("merge.txt") == ContentState::Current,
         "merged against the current version, the result reaches the host");
}

struct TrashedDeleteWatch {
  std::filesystem::path trash;
  std::filesystem::path waiting;
  std::filesystem::path image;
  std::filesystem::path trash_image;
  bool no_direct_move = false;
  std::atomic<int> set_aside{0};
  std::atomic<bool> waited_beside_the_tree{false};
  std::atomic<bool> listed_when_it_left{false};
};

TrashedDeleteWatch* g_trashed_delete = nullptr;

bool TrashHolds(const std::filesystem::path& trash, const std::filesystem::path& deleted_from) {
  const std::vector<platform::TrashedPath> items = platform::ListTrashFolder(trash);
  return items.size() == 1 && items.front().deleted_from == deleted_from &&
         items.front().trashed.filename() == deleted_from.filename();
}

int WatchATrashedDelete(const char* site, std::string_view what) {
  TrashedDeleteWatch& watch = *g_trashed_delete;
  const std::string_view name(site);
  const bool into_trash = what.starts_with(watch.trash.native());
  if (name == "tree.setting-aside") {
    return watch.no_direct_move && into_trash ? EXDEV : 0;
  }
  if (name == "tree.set-aside" && watch.set_aside.fetch_add(1) == 0) {
    watch.waited_beside_the_tree = what.starts_with(watch.waiting.native());
    watch.listed_when_it_left = !platform::ListTrashFolder(watch.trash).empty();
    std::error_code ignored;
    std::filesystem::create_directories(watch.image, ignored);
    std::filesystem::copy(watch.trash, watch.trash_image, std::filesystem::copy_options::recursive, ignored);
    std::filesystem::copy(watch.waiting, watch.image / "waiting", std::filesystem::copy_options::recursive, ignored);
  }
  return 0;
}

struct TrashedDelete {
  MirrorSession session;
  TrashedDeleteWatch watch{.trash = session.temp.path() / "trash",
                           .waiting = session.mirror_dir / "meta" / "recently-deleted",
                           .image = session.temp.path() / "image",
                           .trash_image = session.temp.path() / "image" / "trash"};

  explicit TrashedDelete(bool no_direct_move, const std::filesystem::path& trash = {}) {
    watch.no_direct_move = no_direct_move;
    if (!trash.empty()) {
      watch.trash = trash;
      watch.trash_image = trash.parent_path() / "trash-image";
    }
    WriteFile(session.host / "plan.md", "the plan\n");
    remote::MirrorSyncEngine::Options options;
    options.policy.trash_pulled_delete = [](std::string_view) { return true; };
    options.policy.trash = watch.trash;
    session.Connect(options);
    session.Sync();
    std::filesystem::remove(session.host / "plan.md");
    g_trashed_delete = &watch;
    util::SetCrashPointHook(&WatchATrashedDelete);
    session.Sync();
    util::SetCrashPointHook(nullptr);
    g_trashed_delete = nullptr;
    Expect(!std::filesystem::exists(session.Tree("plan.md")) && TrashHolds(watch.trash, session.Tree("plan.md")),
           "the file the host deleted is in the trash under its name");
  }
};

void TestMirrorADeletedFileIsInTheTrashTheMomentItLeavesTheTree() {
  TrashedDelete deleted(false);
  Expect(deleted.watch.set_aside == 1 && deleted.watch.listed_when_it_left,
         "one move takes it from the tree to the trash, where its record waited");
}

void TestMirrorADeleteCutShortOnItsWayToAnotherDiskIsFinishedUnderItsName() {
  TrashedDelete deleted(true);
  const std::filesystem::path trash = deleted.watch.trash_image;
  Expect(!TrashHolds(trash, deleted.session.Tree("plan.md")), "the cut comes before the file is in the trash");
  remote::RecentlyDeleted(deleted.watch.image / "waiting").TrashLeftovers(trash, deleted.session.mirror_dir / "tree");
  Expect(TrashHolds(trash, deleted.session.Tree("plan.md")),
         "the next start finishes the move, and the file keeps its name and where it was deleted from");
}

void TestMirrorADeleteToATrashOnAnotherFilesystemIsFinishedUnderItsName() {
  const TemporaryDirectory here;
  const std::optional<std::filesystem::path> elsewhere = DirectoryOnAnotherFilesystem(here.path());
  if (!elsewhere.has_value()) {
    SkipHere("no writable directory on a second filesystem (/dev/shm, XDG_RUNTIME_DIR)");
    return;
  }
  const RemovedAtTheEnd other{*elsewhere / here.path().filename()};
  TrashedDelete deleted(false, other.path / "trash");
  Expect(deleted.watch.waited_beside_the_tree, "the file cannot be renamed into that trash, so it waits beside the tree");
  Expect(ReadFile(platform::ListTrashFolder(deleted.watch.trash).front().trashed) == "the plan\n",
         "and is then copied there whole");
  const std::filesystem::path trash = deleted.watch.trash_image;
  Expect(!TrashHolds(trash, deleted.session.Tree("plan.md")) && Holds(deleted.watch.image / "waiting" / "to-trash" / "plan.md", "the plan\n"),
         "cut there, the file waits beside the tree and its record in the trash");
  remote::RecentlyDeleted(deleted.watch.image / "waiting").TrashLeftovers(trash, deleted.session.mirror_dir / "tree");
  Expect(TrashHolds(trash, deleted.session.Tree("plan.md")) &&
             ReadFile(platform::ListTrashFolder(trash).front().trashed) == "the plan\n" &&
             !std::filesystem::exists(deleted.watch.image / "waiting"),
         "a start after that cut finishes the move to the other filesystem under the file's name");
}

struct DeleteHeldHalfway {
  std::promise<void> reached;
  std::promise<void> released;
  std::atomic<bool> armed{true};

  bool Stop(std::string_view path) {
    if (path == "f1" && armed.exchange(false)) {
      reached.set_value();
      released.get_future().wait();
    }
    return false;
  }
};

void ExpectBusyWhileHostDeletesApply(std::size_t files, std::size_t deleted,
                                     const std::function<void(MirrorSession&, std::vector<std::string>)>& deliver) {
  DeleteHeldHalfway halfway;
  MirrorSession session;
  std::vector<std::string> gone;
  for (std::size_t i = 0; i < files; ++i) {
    WriteFile(session.host / ("f" + std::to_string(i)), "x");
    if (i < deleted) {
      gone.push_back("f" + std::to_string(i));
    }
  }
  remote::MirrorSyncEngine::Options options;
  options.policy.trash_pulled_delete = [&](std::string_view path) { return halfway.Stop(path); };
  session.Connect(options);
  session.Sync();
  Expect(!session.engine->status().Busy(), "the first sync is over");
  std::atomic<bool> last_report_busy{true};
  session.on_changed = [&]() { last_report_busy = session.engine->status().Busy(); };
  for (const std::string& path : gone) {
    std::filesystem::remove(session.host / path);
  }
  deliver(session, gone);
  halfway.reached.get_future().wait();
  const bool busy = session.engine->status().Busy();
  const bool still_here = std::filesystem::exists(session.Tree("f1"));
  last_report_busy = true;
  halfway.armed = false;
  halfway.released.set_value();
  session.engine->Flush();
  session.on_changed = {};
  Expect(still_here, "the deletes stop halfway with a deleted file still in the mirror");
  Expect(busy, "a mirror that still holds files the host deleted does not say it is settled");
  Expect(!std::filesystem::exists(session.Tree("f1")) && !session.engine->status().Busy(),
         "it is settled once they are gone");
  Expect(!last_report_busy, "and the last report says so");
}

void TestMirrorIsBusyWhileAWatchedDeleteApplies() {
  ExpectBusyWhileHostDeletesApply(20, 3, [](MirrorSession& session, std::vector<std::string> gone) {
    session.engine->ApplyWatchDelta(
        remote::RemoteWorkspace::WatchDelta{.manifest_id = 1U << 20, .deleted = std::move(gone)});
  });
}

void TestMirrorIsBusyWhileAnApprovedMassDeleteApplies() {
  ExpectBusyWhileHostDeletesApply(150, 140, [](MirrorSession& session, const std::vector<std::string>& gone) {
    session.Sync();
    Expect(session.engine->status().held_deletes == gone.size(), "the mass delete is held");
    session.engine->ApproveHeldDeletes();
  });
}

void TestMirrorHoldsAMassDelete() {
  MirrorSession session;
  for (int i = 0; i < 150; ++i) {
    WriteFile(session.host / ("f" + std::to_string(i)), "x");
  }
  session.Connect();
  session.Sync();
  for (int i = 0; i < 140; ++i) {
    std::filesystem::remove(session.host / ("f" + std::to_string(i)));
  }
  session.Sync();
  Expect(session.engine->status().held_deletes == 140, "a delete of most of the mirror is held");
  Expect(std::filesystem::exists(session.Tree("f0")), "and nothing was deleted");
  session.engine->ApproveHeldDeletes();
  session.engine->Flush();
  Expect(!std::filesystem::exists(session.Tree("f0")) && std::filesystem::exists(session.Tree("f149")),
         "approved, it applies");
}

void TestMirrorJournalSurvivesARestart() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "v1\n");
  session.Connect();
  session.Sync();
  WriteFile(session.Tree("a.txt"), "offline edit\n");
  remote::MirrorStore::Entry offline = *session.store->Find("a.txt");
  offline.push_pending = true;
  session.store->Put("a.txt", std::move(offline));
  std::string error;
  Expect(session.store->Save(&error), "journal saved");
  session.Connect();
  Expect(session.engine->StateOf("a.txt") == ContentState::Dirty, "the reopened mirror knows it");
  session.Sync();
  Expect(ReadFile(session.host / "a.txt") == "offline edit\n", "the next sync replays it");
  Expect(session.engine->StateOf("a.txt") == ContentState::Current, "and it is current");

  WriteFile(session.Tree("a.txt"), "a tool wrote this\n");
  session.Sync();
  Expect(ReadFile(session.host / "a.txt") == "a tool wrote this\n", "an outside local edit is pushed");
}

void TestMirrorACrashBeforeTheJournalLosesNothing() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "v1\n");
  WriteFile(session.host / "b.txt", "b1\n");
  session.Connect();
  session.Sync();
  Expect(session.engine->StateOf("a.txt") == ContentState::Current, "synced");
  session.engine.reset();
  const std::filesystem::path meta = session.mirror_dir / "meta";
  const std::filesystem::path snapshot = session.temp.path() / "meta-before-crash";
  std::filesystem::copy(meta, snapshot, std::filesystem::copy_options::recursive);
  WriteFile(session.Tree("a.txt"), "local edit nobody journaled\n");
  WriteFile(session.Tree("b.txt"), "local only edit\n");
  WriteFile(session.host / "a.txt", "host edit meanwhile\n");
  std::filesystem::remove_all(meta);
  std::filesystem::copy(snapshot, meta, std::filesystem::copy_options::recursive);

  session.Connect();
  session.Sync();
  Expect(session.engine->StateOf("a.txt") == ContentState::Conflict,
         "both moved: a conflict, not an overwrite");
  Expect(ReadFile(session.Tree("a.txt")) == "local edit nobody journaled\n", "the local edit is kept");
  Expect(ReadFile(session.host / "a.txt") == "host edit meanwhile\n", "the host's edit is kept");
  Expect(ReadFile(session.host / "b.txt") == "local only edit\n", "the edit only the client made reaches the host");
  Expect(session.engine->StateOf("b.txt") == ContentState::Current, "and is current");
}

void TestMirrorLocalWorkCountsWhatTheJournalMissed() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "a1\n");
  WriteFile(session.host / "b.txt", "b1\n");
  session.Connect();
  session.Sync();
  session.engine.reset();
  {
    remote::MirrorStore store(session.mirror_dir);
    std::string error;
    Expect(store.Open(&error), "reopens: " + error);
    Expect(store.LocalWorkNotOnHost().empty(), "a synced mirror holds nothing the host lacks");
  }
  WriteFile(session.Tree("a.txt"), "edited, journaled nowhere\n");
  WriteFile(session.Tree("notes/new.txt"), "made here\n");
  remote::MirrorStore store(session.mirror_dir);
  std::string error;
  Expect(store.Open(&error), "reopens: " + error);
  const remote::MirrorStore::LocalWork work = store.LocalWorkNotOnHost();
  Expect(work.unsent == 2 && work.only_here == 0,
         "the unjournaled edit and the unknown file: " + std::to_string(work.unsent) + " " + work.first);
}

void TestMirrorASyncThatFailsDoesNotWalkTheTreeAgain() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "a1\n");
  session.Connect();
  session.Sync();
  session.engine.reset();
  WriteFile(session.Tree("landed-before-its-journal.txt"), "made here\n");

  session.Connect();
  session.client->peer().Fail("the host is unreachable");
  const std::uint64_t walks = util::ReadPerformanceCounter(util::PerfCounterId::RemoteMirrorTreeWalks);
  for (int attempt = 0; attempt < 3; ++attempt) {
    session.Sync();
  }
  Expect(!session.engine->status().error.empty(), "the syncs fail");
  const std::uint64_t retried = util::ReadPerformanceCounter(util::PerfCounterId::RemoteMirrorTreeWalks) - walks;
  Expect(retried == 0, "a failed sync walks the mirror no more: " + std::to_string(retried) + " walks");

  session.client = session.StartServer();
  session.connection->Replace(session.client);
  session.Sync();
  Expect(ReadFile(session.host / "landed-before-its-journal.txt") == "made here\n",
         "the file found on disk at the open still reaches the host");
  Expect(util::ReadPerformanceCounter(util::PerfCounterId::RemoteMirrorTreeWalks) == walks,
         "and the sync that succeeds does not walk it either");
}

void TestMirrorFollowsTheHostWatch() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "one\n");
  WriteFile(session.host / "gone.txt", "x\n");
  session.Connect();
  bool native = false;
  std::string error;
  Expect(session.workspace->SubscribeWatch(session.engine->WatchSink(), &native, &error),
         "subscribes: " + error);
  session.Sync();
  Expect(ReadFile(session.Tree("a.txt")) == "one\n", "the first sync lands");

  WriteFile(session.host / "a.txt", "two\n");
  WriteFile(session.host / "sub/new.txt", "new\n");
  std::filesystem::remove(session.host / "gone.txt");
  Await(
      [&] {
        session.engine->Flush();
        return std::filesystem::exists(session.Tree("sub/new.txt")) &&
               ReadFile(session.Tree("a.txt")) == "two\n" &&
               !std::filesystem::exists(session.Tree("gone.txt"));
      },
      native ? "an edit, a new file and a delete on the host reach the mirror with no sync requested (native watch)"
             : "an edit, a new file and a delete on the host reach the mirror with no sync requested (polling watch)");

  WriteFile(session.Tree("a.txt"), "three\n");
  session.engine->NotifyLocalWrite("a.txt");
  WriteFile(session.host / "after.txt", "after\n");
  Await([&] { return std::filesystem::exists(session.Tree("after.txt")); }, "a host change made after our push reaches the mirror");
  session.Settle();
  Expect(ReadFile(session.Tree("a.txt")) == "three\n" &&
             session.engine->StateOf("a.txt") == ContentState::Current,
         "our own push echoed by the watch is current, not a change");
}

void TestMirrorRecordsWatchedPullsBeforeAQuit() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "one\n");
  WriteFile(session.host / "b.txt", "same\n");
  session.Connect();
  bool native = false;
  std::string error;
  Expect(session.workspace->SubscribeWatch(session.engine->WatchSink(), &native, &error),
         "subscribes: " + error);
  session.Sync();

  WriteFile(session.host / "a.txt", "two\n");
  Await([&] {
               session.engine->Flush();
               return ReadFile(session.Tree("a.txt")) == "two\n";
             }, "the host's edit reaches the mirror through the watch");
  session.engine->Flush();
  const std::filesystem::path snapshot = session.temp.path() / "after-quit";
  std::filesystem::copy(session.mirror_dir, snapshot, std::filesystem::copy_options::recursive);
  {
    remote::MirrorStore on_disk(snapshot);
    Expect(on_disk.Open(&error), "the snapshot opens: " + error);
    const remote::MirrorStore::Entry* entry = on_disk.Find("a.txt");
    Expect(entry != nullptr && entry->base == std::optional(util::HashContent("two\n")),
           "the state on disk records the pulled bytes as the base");
  }

  session.engine.reset();
  std::filesystem::remove_all(session.mirror_dir);
  std::filesystem::rename(snapshot, session.mirror_dir);
  WriteFile(session.host / "a.txt", "three\n");
  session.Connect();
  session.Sync();
  Expect(session.engine->Conflicts().empty(),
         "a file the user never edited is not a conflict after a restart");
  Expect(ReadFile(session.Tree("a.txt")) == "three\n", "it is pulled like any other host edit");

  session.engine->Flush();
  util::ResetPerformanceCounters();
  session.engine->PersistNow().wait();
  Expect(util::ReadPerformanceCounter(util::PerfCounterId::RemoteTreeFlushes) == 0,
         "PersistNow with nothing unrecorded does not flush the tree");
}

void TestMirrorFollowsABranchSwitchThatDeletesMostFiles() {
  MirrorSession session;
  InitializeGitRepo(session.host);
  for (int i = 0; i < 150; ++i) {
    WriteFile(session.host / ("f" + std::to_string(i)), "x" + std::to_string(i));
  }
  CommitAll(session.host, "all", "branch switch");
  RequireGitCommandSuccess(session.host, {"checkout", "-q", "-b", "small"}, "branch");
  for (int i = 0; i < 140; ++i) {
    std::filesystem::remove(session.host / ("f" + std::to_string(i)));
  }
  RequireGitCommandSuccess(session.host, {"commit", "-qam", "small"}, "commit the deletes");
  RequireGitCommandSuccess(session.host, {"checkout", "-q", "-"}, "back to all");
  session.Connect();
  bool native = false;
  std::string error;
  Expect(session.workspace->SubscribeWatch(session.engine->WatchSink(), &native, &error),
         "subscribes: " + error);
  Expect(session.client->SubscribeGitStatus([](const std::string&) {}, &error), "git subscribed: " + error);
  session.Sync();
  Expect(std::filesystem::exists(session.Tree("f0")), "the first sync lands");

  RequireGitCommandSuccess(session.host, {"checkout", "-q", "small"}, "switch to the small branch");
  Await([&] {
               session.engine->Flush();
               return !std::filesystem::exists(session.Tree("f0")) &&
                      std::filesystem::exists(session.Tree("f149"));
             }, "the mirror follows the switch");
  Expect(session.engine->status().held_deletes == 0, "and nothing is held");

  RequireGitCommandSuccess(session.host, {"checkout", "-q", "-"}, "and back");
  Await([&] {
               session.engine->Flush();
               return std::filesystem::exists(session.Tree("f0")) && ReadFile(session.Tree("f0")) == "x0";
             }, "switching back brings the files back");
}

void TestMirrorHoldsAMassDeleteTheRepositoryDidNotExplain() {
  MirrorSession session;
  InitializeGitRepo(session.host);
  for (int i = 0; i < 150; ++i) {
    WriteFile(session.host / ("f" + std::to_string(i)), "x" + std::to_string(i));
  }
  CommitAll(session.host, "all", "held delete");
  session.Connect();
  bool native = false;
  std::string error;
  Expect(session.workspace->SubscribeWatch(session.engine->WatchSink(), &native, &error),
         "subscribes: " + error);
  Expect(session.client->SubscribeGitStatus([](const std::string&) {}, &error), "git subscribed: " + error);
  session.Sync();

  for (int i = 0; i < 140; ++i) {
    std::filesystem::remove(session.host / ("f" + std::to_string(i)));
  }
  Await(
      [&] {
        session.engine->Flush();
        return session.engine->status().held_deletes == 140;
      },
      "removed with no HEAD move, the delete of 140 is held");
  WriteFile(session.host / "after.txt", "after\n");
  Await([&] { return std::filesystem::exists(session.Tree("after.txt")); }, "a host change made after the deletes reaches the mirror");
  session.Settle();
  Expect(session.engine->status().held_deletes == 140 && std::filesystem::exists(session.Tree("f0")),
         "and stays held");

  WriteFile(session.host / "f5", "back");
  Await([&] {
               session.engine->Flush();
               return session.engine->status().held_deletes == 139;
             }, "a held path the host lists again leaves the hold");
  session.engine->ApproveHeldDeletes();
  session.engine->Flush();
  Expect(!std::filesystem::exists(session.Tree("f0")), "approved, the rest apply");
  Await([&] {
               session.engine->Flush();
               return std::filesystem::exists(session.Tree("f5")) && ReadFile(session.Tree("f5")) == "back";
             }, "and the one that came back is kept, with the host's new bytes");
}

void TestMirrorHoldsAMassDeleteSplitAcrossBatches() {
  MirrorSession session;
  for (int i = 0; i < 150; ++i) {
    WriteFile(session.host / ("f" + std::to_string(i)), "x" + std::to_string(i));
  }
  session.Connect();
  bool native = false;
  std::string error;
  Expect(session.workspace->SubscribeWatch(session.engine->WatchSink(), &native, &error),
         "subscribes: " + error);
  session.Sync();
  for (int i = 0; i < 60; ++i) {
    std::filesystem::remove(session.host / ("f" + std::to_string(i)));
  }
  Await([&] {
               session.engine->Flush();
               return !std::filesystem::exists(session.Tree("f0")) &&
                      !std::filesystem::exists(session.Tree("f59"));
             }, "sixty deletes are under the threshold: applied");
  Expect(session.engine->status().held_deletes == 0, "and nothing is held");
  for (int i = 60; i < 120; ++i) {
    std::filesystem::remove(session.host / ("f" + std::to_string(i)));
  }
  Await(
      [&] {
        session.engine->Flush();
        return session.engine->status().held_deletes == 120;
      },
      "sixty more within the window make 120: all of them held");
  Expect(ReadFile(session.Tree("f0")) == "x0" && ReadFile(session.Tree("f119")) == "x119",
         "the first batch's files are back, with their bytes, and the second's were never deleted");
  Expect(session.engine->StateOf("f0") == ContentState::Current, "as the host last listed them");
  session.engine->ApproveHeldDeletes();
  session.engine->Flush();
  Expect(!std::filesystem::exists(session.Tree("f0")) && !std::filesystem::exists(session.Tree("f119")) &&
             ReadFile(session.Tree("f120")) == "x120",
         "approved, all 120 apply and the rest stays");
  Expect(session.engine->status().held_deletes == 0, "and nothing is held after the approval");
}

void TestMirrorDeletesOlderThanTheWindowDoNotCountTowardAHold() {
  MirrorSession session;
  for (int i = 0; i < 150; ++i) {
    WriteFile(session.host / ("f" + std::to_string(i)), "x" + std::to_string(i));
  }
  session.Connect();
  session.Sync();
  for (int i = 0; i < 15; ++i) {
    std::filesystem::remove(session.host / ("f" + std::to_string(i)));
  }
  session.Sync();
  Expect(!std::filesystem::exists(session.Tree("f0")) && session.engine->status().held_deletes == 0,
         "fifteen deletes are under the threshold: applied");
  session.hold_clock.Advance(remote::HeldDeletes::kSameCheckout + std::chrono::seconds(1));
  for (int i = 15; i < 140; ++i) {
    std::filesystem::remove(session.host / ("f" + std::to_string(i)));
  }
  session.Sync();
  Expect(session.engine->status().held_deletes == 125,
         [&] { return "the 125 that followed more than ten seconds later are held alone: " +
             std::to_string(session.engine->status().held_deletes); });
  Expect(!std::filesystem::exists(session.Tree("f0")) && ReadFile(session.Tree("f15")) == "x15",
         "the fifteen stay deleted and the held ones stay");
}

void TestMirrorDeletesWithinTheWindowCountTowardAHoldHoweverLongTheyTook() {
  MirrorSession session;
  for (int i = 0; i < 150; ++i) {
    WriteFile(session.host / ("f" + std::to_string(i)), "x" + std::to_string(i));
  }
  session.Connect();
  session.Sync();
  for (int i = 0; i < 15; ++i) {
    std::filesystem::remove(session.host / ("f" + std::to_string(i)));
  }
  session.Sync();
  Expect(!std::filesystem::exists(session.Tree("f0")), "fifteen deletes are under the threshold: applied");
  session.hold_clock.Advance(remote::HeldDeletes::kSameCheckout);
  for (int i = 15; i < 140; ++i) {
    std::filesystem::remove(session.host / ("f" + std::to_string(i)));
  }
  session.Sync();
  Expect(session.engine->status().held_deletes == 140 && ReadFile(session.Tree("f0")) == "x0",
         [&] { return "all 140 are held and the fifteen are back: " +
             std::to_string(session.engine->status().held_deletes); });
}

void TestMirrorAFileThatCannotBePutBackGoesToTheTrash() {
  const DesktopTrash trash;
  MirrorSession session;
  for (int i = 0; i < 150; ++i) {
    WriteFile(session.host / ("f" + std::to_string(i)), "x" + std::to_string(i));
  }
  session.Connect();
  session.Sync();
  for (int i = 0; i < 60; ++i) {
    std::filesystem::remove(session.host / ("f" + std::to_string(i)));
  }
  session.Sync();
  Expect(!std::filesystem::exists(session.Tree("f0")), "sixty deletes are under the threshold: applied");
  WriteFile(session.Tree("f0"), "another\n");
  for (int i = 60; i < 120; ++i) {
    std::filesystem::remove(session.host / ("f" + std::to_string(i)));
  }
  session.Sync();
  Expect(session.engine->status().held_deletes == 119,
         [&] { return "the deletes are held: " + std::to_string(session.engine->status().held_deletes); });
  Expect(ReadFile(session.Tree("f0")) == "another\n" && ReadFile(session.Tree("f1")) == "x1",
         "the new file keeps its name and the others are back");
  Expect(std::filesystem::exists(trash.files / "f0") && ReadFile(trash.files / "f0") == "x0",
         "the deleted file whose name was taken is in the desktop trash");
}

void TestMirrorATransferThatWaitsIsLeftUntilItMayGo() {
  MirrorSession session;
  WriteFile(session.host / "small.txt", "tiny\n");
  WriteFile(session.host / "big.bin", std::string(64, 'h'));
  std::atomic<bool> waits{true};
  remote::MirrorSyncEngine::Options options;
  options.transfer_waits = [&waits](std::uint64_t bytes) { return waits.load() && bytes > 32; };
  session.Connect(options);
  session.Sync();
  Expect(ReadFile(session.Tree("small.txt")) == "tiny\n", "a file under the limit is pulled");
  Expect(!std::filesystem::exists(session.Tree("big.bin")), "a file over the limit is not pulled while it waits");
  Expect(session.engine->status().error.empty() && !session.engine->status().Busy(),
         "a pull that waits is no error and leaves the engine idle: " + session.engine->status().error);

  WriteFile(session.Tree("small.txt"), "edited here\n");
  session.engine->NotifyLocalWrite("small.txt");
  WriteFile(session.Tree("mine.bin"), std::string(64, 'm'));
  session.engine->RescanLocalAndSync();
  session.Settle();
  Expect(ReadFile(session.host / "small.txt") == "edited here\n", "an edit under the limit is pushed");
  Expect(!std::filesystem::exists(session.host / "mine.bin"), "a file over the limit is not pushed while it waits");
  auto status = session.engine->status();
  Expect(status.pushes_held == 1 && status.dirty == 1,
         "the push that waits is counted as held: " + std::to_string(status.pushes_held) + " of " +
             std::to_string(status.dirty));
  session.Sync();
  Expect(!std::filesystem::exists(session.host / "mine.bin") && !std::filesystem::exists(session.Tree("big.bin")),
         "another sync under the same rule moves neither");
  Expect(session.engine->status().pushes_held == 1, "and counts the held push once");

  waits = false;
  session.Sync();
  session.Settle();
  Expect(ReadFile(session.Tree("big.bin")) == std::string(64, 'h'), "once it may go, the held pull arrives");
  Expect(ReadFile(session.host / "mine.bin") == std::string(64, 'm'), "and the held push reaches the host");
  status = session.engine->status();
  Expect(status.pushes_held == 0 && status.dirty == 0, "nothing is held any more");
}

void TestMirrorAPullOfAFileTheHostDeletedDropsTheRow() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "a\n");
  WriteFile(session.host / "big.txt", "more than ten bytes\n");
  remote::MirrorSyncEngine::Options options;
  options.max_file_bytes = 10;
  session.Connect(options);
  session.Sync();
  Expect(session.engine->status().absent == 1 && session.engine->StateOf("big.txt") == ContentState::Absent,
         "the large file is listed and not fetched");
  std::filesystem::remove(session.host / "big.txt");
  session.engine->Prioritize({"big.txt"});
  session.engine->Flush();
  const auto status = session.engine->status();
  Expect(status.absent == 0, "the host's answer drops it from the files to fetch: " +
                                 std::to_string(status.absent));
  Expect(session.engine->StateOf("big.txt") == ContentState::Unknown, "it is not in the mirror at all");
  Expect(status.unreadable == 0, "and it is not an unreadable file");
}

void TestAFileMadeAgainOfflineReachesTheHost() {
  MirrorSession session;
  WriteFile(session.host / "old.txt", "moving\n");
  WriteFile(session.host / "doomed.txt", "bye\n");
  WriteFile(session.host / "dir/one.txt", "one\n");
  WriteFile(session.host / "dir/two.txt", "two\n");
  session.Connect();
  session.Sync();
  {
    remote::RemoteWorkspace offline(std::make_shared<remote::RemoteConnection>(nullptr));
    remote::MirrorSyncEngine engine(offline, *session.store);
    remote::MirrorWriteGate gate(*session.store, engine);
    session.engine.reset();
    using TreeOp = project::FileWriteGate::TreeOp;
    const std::vector<TreeOp> ops = {
        TreeOp{.kind = TreeOp::Kind::Rename, .path = session.Tree("old.txt"), .new_path = session.Tree("new.txt")},
        TreeOp{.kind = TreeOp::Kind::Delete, .path = session.Tree("doomed.txt")},
        TreeOp{.kind = TreeOp::Kind::Delete, .path = session.Tree("dir"), .recursive = true},
    };
    Expect(gate.ApplyTreeOps(ops).ok, "the ops apply locally while offline");
    std::filesystem::create_directories(session.Tree("dir"));
    for (const char* path : {"old.txt", "doomed.txt", "dir/one.txt"}) {
      Expect(gate.WriteText(session.Tree(path), "again\n", project::WriteExpectation::Anything(),
                            project::FileWriteGate::Signature::Capture)
                 .ok,
             std::string("a new file takes the name ") + path);
    }
    engine.Flush();
  }
  session.Connect();
  session.Sync();
  Expect(ReadFile(session.host / "new.txt") == "moving\n", "the renamed file arrives under its new name");
  for (const char* path : {"old.txt", "doomed.txt", "dir/one.txt"}) {
    Expect(ReadFile(session.host / path) == "again\n", std::string("and the new file reaches the host at ") + path);
    Expect(ReadFile(session.Tree(path)) == "again\n", std::string("and stays here at ") + path);
  }
  Expect(!std::filesystem::exists(session.host / "dir/two.txt"), "what was deleted and not made again is gone");
  Expect(session.store->pending_tree_ops().empty(), "nothing waits any more");
}

void TestMirrorTreeOpsMadeOfflineReplay() {
  MirrorSession session;
  WriteFile(session.host / "old.txt", "moving\n");
  WriteFile(session.host / "doomed.txt", "bye\n");
  session.Connect();
  session.Sync();
  {
    remote::RemoteWorkspace offline(std::make_shared<remote::RemoteConnection>(nullptr));
    remote::MirrorSyncEngine engine(offline, *session.store);
    remote::MirrorWriteGate gate(*session.store, engine);
    session.engine.reset();
    using TreeOp = project::FileWriteGate::TreeOp;
    const std::vector<TreeOp> ops = {
        TreeOp{.kind = TreeOp::Kind::Rename, .path = session.Tree("old.txt"),
               .new_path = session.Tree("new.txt")},
        TreeOp{.kind = TreeOp::Kind::Delete, .path = session.Tree("doomed.txt")},
    };
    Expect(gate.ApplyTreeOps(ops).ok, "the ops apply locally while offline");
    engine.Flush();
    Expect(session.store->pending_tree_ops().size() == 2, "and wait in the journal");
  }
  session.Connect();
  Expect(session.store->pending_tree_ops().size() == 2, "the journal survived the restart");
  session.Sync();
  Expect(!std::filesystem::exists(session.host / "old.txt") &&
             ReadFile(session.host / "new.txt") == "moving\n",
         "the rename reached the host");
  Expect(!std::filesystem::exists(session.host / "doomed.txt"), "the delete reached the host");
  Expect(!std::filesystem::exists(session.Tree("doomed.txt")) &&
             !std::filesystem::exists(session.Tree("old.txt")),
         "and nothing was pulled back into the mirror");
  Expect(session.store->pending_tree_ops().empty(), "the journal is empty");
}

void TestMirrorWriteGateReachesTheHost() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "host\n");
  WriteFile(session.host / "dir/b.txt", "b\n");
  WriteFile(session.host / "c.txt", "c\n");
  session.Connect();
  session.Sync();
  remote::MirrorWriteGate gate(*session.store, *session.engine);

  const auto saved = gate.WriteText(session.Tree("a.txt"), "saved\n", project::WriteExpectation::Anything(), project::FileWriteGate::Signature::Capture);
  Expect(saved.ok && saved.signature.exists, "the save lands locally at once, with its signature");
  Expect(ReadFile(session.Tree("a.txt")) == "saved\n", "in the mirror");
  session.engine->Flush();
  Expect(ReadFile(session.host / "a.txt") == "saved\n", "and then on the host");

  using TreeOp = project::FileWriteGate::TreeOp;
  const std::vector<TreeOp> ops = {
      TreeOp{.kind = TreeOp::Kind::Rename, .path = session.Tree("dir/b.txt"),
             .new_path = session.Tree("moved/b.txt")},
      TreeOp{.kind = TreeOp::Kind::Delete, .path = session.Tree("c.txt")},
      TreeOp{.kind = TreeOp::Kind::CreateFile, .path = session.Tree("empty.txt")},
      TreeOp{.kind = TreeOp::Kind::CreateDirectory, .path = session.Tree("newdir")},
  };
  const auto applied = gate.ApplyTreeOps(ops);
  Expect(applied.ok, "the tree ops apply locally: " + applied.error_message);
  session.engine->Flush();
  Expect(ReadFile(session.host / "moved/b.txt") == "b\n" && !std::filesystem::exists(session.host / "dir/b.txt"),
         "a rename is replayed on the host");
  Expect(!std::filesystem::exists(session.host / "c.txt"), "a delete is replayed");
  Expect(std::filesystem::exists(session.host / "empty.txt") &&
             std::filesystem::file_size(session.host / "empty.txt") == 0,
         "a created file is created");
  Expect(std::filesystem::is_directory(session.host / "newdir"), "a created directory is created");
  Expect(session.engine->StateOf("moved/b.txt") == ContentState::Current,
         "the renamed file keeps its base under its new name");

  const auto outside = gate.WriteText(session.temp.path() / "elsewhere.txt", "x", project::WriteExpectation::Anything());
  Expect(outside.ok && !std::filesystem::exists(session.host / "elsewhere.txt"),
         "a write outside tree/ stays local");
}

void TestMirrorListsWhatItHasNotFetched() {
  MirrorSession session;
  WriteFile(session.host / "small.txt", "s\n");
  WriteFile(session.host / "logs/a.log", std::string(2 * 1024 * 1024, 'a'));
  WriteFile(session.host / "logs/deep/b.log", std::string(2 * 1024 * 1024, 'b'));
  remote::MirrorSyncEngine::Options options;
  options.max_file_bytes = 1024 * 1024;
  session.Connect(options);
  Expect(session.engine->PendingPaths() == nullptr, "nothing is pending before the manifest");
  session.Sync();
  const project::SharedPendingPaths pending = session.engine->PendingPaths();
  Expect(pending != nullptr &&
             pending->files() == std::vector<std::string>{"logs/a.log", "logs/deep/b.log"},
         "the files not fetched are listed");
  Expect(session.engine->status().pending_revision > 0, "and the status says the list changed");
  const auto root = pending->ChildrenOf("");
  const auto logs = pending->ChildrenOf("logs");
  Expect(root.size() == 1 && root[0].name == "logs" && root[0].is_directory, "the root holds a pending folder");
  Expect(logs.size() == 2 && logs[0].name == "a.log" && !logs[0].is_directory && logs[1].name == "deep" &&
             logs[1].is_directory,
         "which holds a file and a folder");
  session.engine->Prioritize({"logs/a.log", "logs/deep/b.log"});
  session.engine->Flush();
  Expect(session.engine->StateOf("logs/a.log") == ContentState::Current, "opened, it is fetched");
  Expect(session.engine->PendingPaths() == nullptr, "and nothing is pending any more");
}

class RecordingGate final : public project::FileWriteGate {
 public:
  std::vector<std::filesystem::path> written;
  std::size_t tree_batches = 0;
  Result WriteText(const std::filesystem::path& path, std::string_view, const project::WriteExpectation&, Signature) override {
    written.push_back(path);
    Result result;
    result.ok = true;
    return result;
  }
  TreeResult ApplyTreeOps(std::span<const TreeOp>) override {
    ++tree_batches;
    TreeResult result;
    result.ok = true;
    return result;
  }
  void DisposeStaged(std::span<const std::filesystem::path>) override {}
};

void TestMirrorRoutingSendsAMirrorPathToItsMirrorsGate() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path mirror = temp_dir.path() / "remote" / "app";
  const std::filesystem::path nested = mirror / "vendor" / "lib";
  const std::filesystem::path local = temp_dir.path() / "local" / "notes.txt";
  RecordingGate outer;
  RecordingGate inner;
  project::remote::MirrorRoutingWriteGate router;
  router.Register(mirror, outer);
  router.Register(nested, inner);

  Expect(router.WriteText(mirror / "main.c", "x", project::WriteExpectation::Anything()).ok && outer.written == std::vector{mirror / "main.c"},
         "a mirror file is written through the mirror's gate");
  Expect(router.WriteText(nested / "a.c", "x", project::WriteExpectation::Anything()).ok && inner.written == std::vector{nested / "a.c"},
         "the deepest mirror holding the path wins");
  std::filesystem::create_directories(local.parent_path());
  Expect(router.WriteText(local, "mine\n", project::WriteExpectation::Anything()).ok && ReadFile(local) == "mine\n" && outer.written.size() == 1,
         "a path in no mirror is written locally");
  const std::filesystem::path sibling = temp_dir.path() / "remote" / "app-other" / "x";
  std::filesystem::create_directories(sibling.parent_path());
  Expect(router.WriteText(sibling, "x", project::WriteExpectation::Anything()).ok && ReadFile(sibling) == "x" && outer.written.size() == 1,
         "a sibling whose name only starts like the mirror's is not in it");

  const project::FileWriteGate::TreeOp into_mirror{
      .kind = project::FileWriteGate::TreeOp::Kind::Rename, .path = local, .new_path = mirror / "notes.txt"};
  Expect(router.ApplyTreeOp(into_mirror).ok && outer.tree_batches == 1,
         "a batch that touches a mirror goes to that mirror's gate");

  router.Unregister(mirror)();
  std::filesystem::create_directories(mirror);
  Expect(router.WriteText(mirror / "main.c", "local", project::WriteExpectation::Anything()).ok && ReadFile(mirror / "main.c") == "local" &&
             outer.written.size() == 1,
         "an unregistered mirror is a local path again");
}

class HeldGate final : public project::FileWriteGate {
 public:
  std::promise<void> entered;
  std::promise<void> let_go;
  std::atomic_bool left{false};
  Result WriteText(const std::filesystem::path&, std::string_view, const project::WriteExpectation&, Signature) override {
    entered.set_value();
    let_go.get_future().wait();
    left.store(true);
    Result result;
    result.ok = true;
    return result;
  }
  TreeResult ApplyTreeOps(std::span<const TreeOp>) override { return {}; }
  void DisposeStaged(std::span<const std::filesystem::path>) override {}
};

void TestMirrorRoutingChangesHandsWithoutWaitingForAWriter() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path mirror = temp_dir.path() / "remote" / "app";
  HeldGate closing;
  RecordingGate reopened;
  project::remote::MirrorRoutingWriteGate router;
  router.Register(mirror, closing);
  std::future<bool> writer =
      std::async(std::launch::async, [&] { return router.WriteText(mirror / "main.c", "x", project::WriteExpectation::Anything()).ok; });
  closing.entered.get_future().wait();

  project::remote::MirrorRoutingWriteGate::AwaitWriters await_writers = router.Unregister(mirror);
  router.Register(mirror, reopened);
  const bool new_gate_writes = router.WriteText(mirror / "b.c", "x", project::WriteExpectation::Anything()).ok && reopened.written.size() == 1;
  std::promise<void> about_to_wait;
  std::future<bool> writer_had_left = std::async(std::launch::async, [&] {
    about_to_wait.set_value();
    await_writers();
    return closing.left.load();
  });
  about_to_wait.get_future().wait();
  closing.let_go.set_value();
  Expect(new_gate_writes, "the reopened project's gate takes the next write meanwhile");
  Expect(writer_had_left.get(), "the old gate is given up only once its writer has left it");
  Expect(writer.get(), "the write under way finishes through the old gate");
}

void TestMirrorAHostChangeDoesNotRewriteTheWholeState() {
  MirrorSession session;
  const auto an_hour_ago = std::filesystem::file_time_type::clock::now() - std::chrono::hours(1);
  const auto write_on_host_an_hour_ago = [&](const std::string& name, const std::string& text) {
    WriteFile(session.host / name, text);
    std::filesystem::last_write_time(session.host / name, an_hour_ago);
  };
  for (int i = 0; i < 300; ++i) {
    write_on_host_an_hour_ago("src/f" + std::to_string(i) + ".c", "int f" + std::to_string(i) + ";\n");
  }
  session.Connect();
  session.Sync();
  Expect(session.engine->status().absent == 0, "the first sync fetches all 300");
  Expect(session.store->Find("src/f0.c")->local_known && session.store->Find("src/f299.c")->local_known,
         "and trusts each at once, so no later sync has their signatures to record");
  const std::string state = ReadFile(session.store->state_path());

  write_on_host_an_hour_ago("src/f7.c", "int changed;\n");
  session.Sync();
  Expect(ReadFile(session.Tree("src/f7.c")) == "int changed;\n", "the change is pulled");
  Expect(ReadFile(session.store->state_path()) == state,
         "and recorded without rewriting the state of 300 files for one");
  const auto log_stamp = std::filesystem::last_write_time(session.store->state_log_path());
  const auto state_stamp = std::filesystem::last_write_time(session.store->state_path());

  session.Sync();
  Expect(std::filesystem::last_write_time(session.store->state_log_path()) == log_stamp &&
             std::filesystem::last_write_time(session.store->state_path()) == state_stamp,
         "a sync that changed nothing writes nothing");

  session.engine.reset();
  remote::MirrorStore reopened(session.mirror_dir);
  std::string error;
  Expect(reopened.Open(&error), "reopens: " + error);
  Expect(reopened.Find("src/f7.c")->base == util::HashContent("int changed;\n") &&
             reopened.entries().size() == 300,
         "the reopened table has the pull");
}

void TestMirrorFileCreatedHereIsNotAHostChange() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "one\n");
  session.Connect();
  session.Sync();

  WriteFile(session.Tree("made-here.txt"), "mine\n");
  session.engine->NotifyLocalWrite("made-here.txt");
  session.engine->Flush();
  Expect(ReadFile(session.host / "made-here.txt") == "mine\n", "the new file reaches the host");
  const std::uint64_t acknowledged = session.store->Find("made-here.txt")->pushed_manifest;
  session.materialized.clear();
  session.engine->WatchSink()(remote::RemoteWorkspace::WatchDelta{
      .manifest_id = acknowledged + 1,
      .deleted = {},
      .rows = {remote::ManifestRow{.path = "made-here.txt",
                                   .kind = remote::ManifestEntryKind::File,
                                   .size = 5,
                                   .mode = 0644,
                                   .mtime_ns = 0,
                                   .hash = util::HashContent("mine\n"),
                                   .link_target = {}}},
      .repository_moved = false});
  session.engine->Flush();
  Expect(session.engine->HostChanges().empty() && session.engine->status().host_changes == 0,
         "the host's watch reporting our own new file is not a host change");
  Expect(session.engine->StateOf("made-here.txt") == ContentState::Current && session.materialized.empty(),
         "the file is the host's now, and nothing was pulled for it");

  WriteFile(session.Tree("second.txt"), "also mine\n");
  session.engine->NotifyLocalWrite("second.txt");
  session.engine->Flush();
  session.Sync();
  Expect(session.engine->HostChanges().empty(), "nor is it one when a full manifest lists it");

  WriteFile(session.host / "made-there.txt", "theirs\n");
  session.Sync();
  const auto changes = session.engine->HostChanges();
  Expect(changes.size() == 1 && changes[0].path == "made-there.txt" &&
             changes[0].kind == remote::HostChange::Kind::Added,
         "a file the host made is still one");
}

void TestMirrorTableLoadsOnTheEnginesQueue() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "v1\n");
  WriteFile(session.host / "b.txt", "v1\n");
  session.Connect();
  session.Sync();
  session.engine.reset();

  remote::MirrorStore store(session.mirror_dir);
  std::string error;
  Expect(store.EnsureDirectories(&error), "the mirror's directories are there: " + error);
  remote::MirrorSyncEngine engine(*session.workspace, store, {}, {});
  std::promise<void> entered;
  std::promise<void> release;
  const std::shared_future<void> released = release.get_future().share();
  engine.Prioritize({}, [&entered, released]() {
    entered.set_value();
    released.wait();
  });
  entered.get_future().wait();
  engine.LoadStore();
  Expect(engine.loading(), "the load waits its turn on the engine's queue, not on the caller");
  Expect(engine.StateOf("a.txt") == ContentState::Unknown && engine.status().files == 0,
         "the table answers empty until it has loaded");
  release.set_value();
  engine.Flush();
  const remote::MirrorSyncEngine::Status status = engine.status();
  Expect(!engine.loading() && status.files == 2 && status.absent == 0 && status.error.empty(),
         "then it is the saved table, counted: " + std::to_string(status.files) + " " + status.error);
  Expect(engine.StateOf("a.txt") == ContentState::Current && engine.StateOf("b.txt") == ContentState::Current,
         "and answers for each file");
}

void TestMirrorWithAnUnreadableStateSyncsNothingAndKeepsIt() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "v1\n");
  session.client = session.StartServer();
  session.connection = std::make_shared<remote::RemoteConnection>(session.client);
  session.workspace = std::make_unique<remote::RemoteWorkspace>(session.connection);
  remote::MirrorStore store(session.mirror_dir);
  std::string error;
  Expect(store.EnsureDirectories(&error), "the mirror's directories are there: " + error);
  const std::string damaged = "not a mirror state";
  WriteFile(store.state_path(), damaged);
  WriteFile(session.Tree("mine.txt"), "written here\n");

  remote::MirrorSyncEngine engine(*session.workspace, store, {}, {});
  engine.LoadStore();
  engine.RequestSync();
  engine.NotifyLocalWrite("mine.txt");
  engine.Flush();
  const remote::MirrorSyncEngine::Status status = engine.status();
  Expect(status.error.find("unreadable") != std::string::npos, "the damage is reported: " + status.error);
  Expect(!status.syncing && !status.synced_once() && status.files == 0, "nothing is synced over it");
  Expect(!std::filesystem::exists(session.Tree("a.txt")), "nothing is pulled");
  Expect(!std::filesystem::exists(session.host / "mine.txt"), "nothing is pushed");
  engine.PersistNow().wait();
  Expect(ReadFile(store.state_path()) == damaged && !std::filesystem::exists(store.meta() / "journal"),
         "and the state stays as it was found, for the user to move aside");
}

void TestMirrorWithAnUnreadableStateIsNeverSyncing() {
  MirrorSession session;
  session.client = session.StartServer();
  session.connection = std::make_shared<remote::RemoteConnection>(session.client);
  session.workspace = std::make_unique<remote::RemoteWorkspace>(session.connection);
  remote::MirrorStore store(session.mirror_dir);
  std::string error;
  Expect(store.EnsureDirectories(&error), "the mirror's directories are there: " + error);
  WriteFile(store.state_path(), "not a mirror state");

  remote::MirrorSyncEngine* asked = nullptr;
  std::optional<remote::MirrorSyncEngine::Status> with_work_queued;
  remote::MirrorSyncEngine engine(*session.workspace, store, {}, {.changed = [&]() {
                                    if (with_work_queued.has_value()) {
                                      return;
                                    }
                                    asked->RequestSync();
                                    asked->ApplyWatchDelta({});
                                    with_work_queued = asked->status();
                                  }});
  asked = &engine;
  engine.LoadStore();
  engine.Flush();
  Expect(with_work_queued.has_value() && with_work_queued->error.find("unreadable") != std::string::npos,
         "the damage is known when the sync is asked for");
  Expect(!with_work_queued->Busy(), "and a sync or a host's change that will do nothing is not reported as one");
}

}

void RegisterMirrorSyncEngineTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MirrorSyncEngine/AMirrorWithAnUnreadableStateIsNeverSyncing",
          TestMirrorWithAnUnreadableStateIsNeverSyncing);
  AddTest(tests, "MirrorSyncEngine/InitialSyncAndHostChanges", TestMirrorInitialSyncAndHostChanges);
  AddTest(tests, "MirrorSyncEngine/ABatchIsSentWithoutWaitingForAnAnswer",
          TestMirrorABatchIsSentWithoutWaitingForAnAnswer);
  AddTest(tests, "MirrorSyncEngine/OneRefusalOrConflictInABatchIsItsOwn",
          TestMirrorOneRefusalOrConflictInABatchIsItsOwn);
  AddTest(tests, "MirrorSyncEngine/AnEditMadeWhileItsBatchIsOutIsPushedAgain",
          TestMirrorAnEditMadeWhileItsBatchIsOutIsPushedAgain);
  AddTest(tests, "MirrorSyncEngine/ABatchCutByALostLinkLeavesNoConflict",
          TestMirrorABatchCutByALostLinkLeavesNoConflict);
  AddTest(tests, "MirrorSyncEngine/ABatchCutByALostLinkIsNotListedAsTheHostsChange",
          TestMirrorABatchCutByALostLinkIsNotListedAsTheHostsChange);
  AddTest(tests, "MirrorSyncEngine/ABatchCostsTheSameStateWritesHoweverManyFilesItHolds",
          TestMirrorABatchCostsTheSameStateWritesHoweverManyFilesItHolds);
  AddTest(tests, "MirrorSyncEngine/PushBatchesKeepTheirBounds",
          TestMirrorPushBatchesKeepTheirBounds);
  AddTest(tests, "MirrorSyncEngine/AFileCreatedHereIsNotAHostChange", TestMirrorFileCreatedHereIsNotAHostChange);
  AddTest(tests, "MirrorSyncEngine/AHostChangeDoesNotRewriteTheWholeState",
          TestMirrorAHostChangeDoesNotRewriteTheWholeState);
  AddTest(tests, "MirrorSyncEngine/TheTableLoadsOnTheEnginesQueue", TestMirrorTableLoadsOnTheEnginesQueue);
  AddTest(tests, "MirrorSyncEngine/AnUnreadableStateSyncsNothingAndIsKept",
          TestMirrorWithAnUnreadableStateSyncsNothingAndKeepsIt);
  AddTest(tests, "MirrorSyncEngine/PushesLocalWritesUnderCompareAndSwap",
          TestMirrorPushesLocalWritesUnderCompareAndSwap);
  AddTest(tests, "MirrorSyncEngine/IgnoresAWatchRowOlderThanItsPush",
          TestMirrorIgnoresAWatchRowOlderThanItsPush);
  AddTest(tests, "MirrorSyncEngine/IgnoresAWatchRowOlderThanItsDelete", TestMirrorIgnoresAWatchRowOlderThanItsDelete);
  AddTest(tests, "MirrorSyncEngine/IgnoresAWatchRowOlderThanItsRename", TestMirrorIgnoresAWatchRowOlderThanItsRename);
  AddTest(tests, "MirrorSyncEngine/IgnoresAWatchRowOlderThanItsFolderDelete",
          TestMirrorIgnoresAWatchRowOlderThanItsFolderDelete);
  AddTest(tests, "MirrorSyncEngine/IgnoresAWatchRowOlderThanItsKeepLocal",
          TestMirrorIgnoresAWatchRowOlderThanItsKeepLocal);
  AddTest(tests, "MirrorSyncEngine/AFileMadeAgainWhileTheLinkWasDownComesWithTheReconnect",
          TestMirrorAFileMadeAgainWhileTheLinkWasDownComesWithTheReconnect);
  AddTest(tests, "MirrorSyncEngine/APushedFileDeletedWhileTheLinkWasDownGoesWithTheReconnect",
          TestMirrorAPushedFileDeletedWhileTheLinkWasDownGoesWithTheReconnect);
  AddTest(tests, "MirrorSyncEngine/AFileTheHostIgnoresIsNoRenameOfItsCopy",
          TestMirrorAFileTheHostIgnoresIsNoRenameOfItsCopy);
  AddTest(tests, "MirrorSyncEngine/AFileMadeHereThatTheHostIgnoresStaysHere",
          TestMirrorAFileMadeHereThatTheHostIgnoresStaysHere);
  AddTest(tests, "MirrorSyncEngine/ReconnectToANewServerFlushesTheJournal",
          TestMirrorReconnectToANewServerFlushesTheJournal);
  AddTest(tests, "MirrorSyncEngine/AClosedConnectionGivesAQueuedJobNoClient",
          TestMirrorAClosedConnectionGivesAQueuedJobNoClient);
  AddTest(tests, "MirrorSyncEngine/APushWhoseAnswerWasLostIsNotAConflict",
          TestMirrorAPushWhoseAnswerWasLostIsNotAConflict);
  AddTest(tests, "MirrorSyncEngine/APushWhoseAnswerWasLostIsNotAConflictOnceReopened",
          TestMirrorAPushWhoseAnswerWasLostIsNotAConflictOnceReopened);
  AddTest(tests, "MirrorSyncEngine/ParksConflictsAndNeverOverwritesLocalEdits",
          TestMirrorParksConflictsAndNeverOverwritesLocalEdits);
  AddTest(tests, "MirrorSyncEngine/AParkedConflictIsNotAPendingPull", TestMirrorAParkedConflictIsNotAPendingPull);
  AddTest(tests, "MirrorSyncEngine/HoldsAMassDelete", TestMirrorHoldsAMassDelete);
  AddTest(tests, "MirrorSyncEngine/AFileThatCannotBePutBackGoesToTheTrash",
          TestMirrorAFileThatCannotBePutBackGoesToTheTrash);
  AddTest(tests, "MirrorSyncEngine/HoldsAMassDeleteSplitAcrossBatches",
          TestMirrorHoldsAMassDeleteSplitAcrossBatches);
  AddTest(tests, "MirrorSyncEngine/APullOfAFileTheHostDeletedDropsTheRow",
          TestMirrorAPullOfAFileTheHostDeletedDropsTheRow);
  AddTest(tests, "MirrorSyncEngine/FollowsABranchSwitchThatDeletesMostFiles",
          TestMirrorFollowsABranchSwitchThatDeletesMostFiles);
  AddTest(tests, "MirrorSyncEngine/DeletesOlderThanTheWindowDoNotCountTowardAHold",
          TestMirrorDeletesOlderThanTheWindowDoNotCountTowardAHold);
  AddTest(tests, "MirrorSyncEngine/DeletesWithinTheWindowCountTowardAHoldHoweverLongTheyTook",
          TestMirrorDeletesWithinTheWindowCountTowardAHoldHoweverLongTheyTook);
  AddTest(tests, "MirrorSyncEngine/HoldsAMassDeleteTheRepositoryDidNotExplain",
          TestMirrorHoldsAMassDeleteTheRepositoryDidNotExplain);
  AddTest(tests, "MirrorSyncEngine/RecordsChangedOnHost", TestMirrorRecordsChangedOnHost);
  AddTest(tests, "MirrorSyncEngine/KeepsEveryReplacedVersionOfAFile", TestMirrorKeepsEveryReplacedVersionOfAFile);
  AddTest(tests, "MirrorSyncEngine/ListsWhatItHasNotFetched", TestMirrorListsWhatItHasNotFetched);
  AddTest(tests, "MirrorSyncEngine/CarriesNonUtf8Names", TestMirrorCarriesNonUtf8Names);
  AddTest(tests, "MirrorSyncEngine/SkipsAnUnreadableHostFile", TestMirrorSkipsAnUnreadableHostFile);
  AddTest(tests, "MirrorSyncEngine/AHostFileTurningUnreadableKeepsItsMirrorCopy",
          TestMirrorAHostFileTurningUnreadableKeepsItsMirrorCopy);
  AddTest(tests, "MirrorSyncEngine/AHostFileUnreadableFromTheStartIsListedButNotPulled",
          TestMirrorAHostFileUnreadableFromTheStartIsListedButNotPulled);
  AddTest(tests, "MirrorSyncEngine/AFileTheHostCanReadAgainIsNoLongerCountedUnreadable",
          TestMirrorAFileTheHostCanReadAgainIsNoLongerCountedUnreadable);
  AddTest(tests, "MirrorSyncEngine/AnEditToAFileTheHostCannotReadWaitsUntilItCan",
          TestMirrorAnEditToAFileTheHostCannotReadWaitsUntilItCan);
  AddTest(tests, "MirrorSyncEngine/CountsAnEditHeldUntilTheHostReadsApartFromASaveItCanSend",
          TestMirrorCountsAnEditHeldUntilTheHostReadsApartFromASaveItCanSend);
  AddTest(tests, "MirrorSyncEngine/PullsLargeFilesLast", TestMirrorPullsLargeFilesLast);
  AddTest(tests, "MirrorSyncEngine/WhatComesFromOutsideReachesTheHost", TestMirrorWhatComesFromOutsideReachesTheHost);
  AddTest(tests, "MirrorSyncEngine/ASyncFetchesWhatAnotherOneFailedToFetch",
          TestMirrorASyncFetchesWhatAnotherOneFailedToFetch);
  AddTest(tests, "MirrorSyncEngine/ASyncEndsWhenItsLastLargeFileIsGone", TestMirrorASyncEndsWhenItsLastLargeFileIsGone);
  AddTest(tests, "MirrorSyncEngine/FlushesAPullOncePerSaveNotPerFile",
          TestMirrorFlushesAPullOncePerSaveNotPerFile);
  AddTest(tests, "MirrorSyncEngine/LargePullsAtTheSameTimeEachLandTheirOwnBytes",
          TestMirrorLargePullsAtTheSameTimeEachLandTheirOwnBytes);
  AddTest(tests, "MirrorSyncEngine/PrioritizedLargeFileStreamsAtOnce",
          TestMirrorPrioritizedLargeFileStreamsAtOnce);
  AddTest(tests, "MirrorSyncEngine/PullsAnEditAsADelta", TestMirrorPullsAnEditAsADelta);
  AddTest(tests, "MirrorSyncEngine/RefillsKnownBytesFromItsObjectStore",
          TestMirrorRefillsKnownBytesFromItsObjectStore);
  AddTest(tests, "MirrorSyncEngine/PullsAFileOverSixtyFourMegabytes",
          TestMirrorPullsAFileOverSixtyFourMegabytes);
  AddTest(tests, "MirrorSyncEngine/PulledFilesAreTrustedAtOnce", TestMirrorPulledFilesAreTrustedAtOnce);
  AddTest(tests, "MirrorSyncEngine/ResolvesConflictsTheUsersWay", TestMirrorResolvesConflictsTheUsersWay);
  AddTest(tests, "MirrorSyncEngine/AConflictThatCannotBeSettledIsNoSyncError",
          TestMirrorAConflictThatCannotBeSettledIsNoSyncError);
  AddTest(tests, "MirrorSyncEngine/ANameTheHostCannotTakeIsRefused", TestMirrorANameTheHostCannotTakeIsRefused);
  AddTest(tests, "MirrorSyncEngine/CarriesNamesWithABackslash", TestMirrorCarriesNamesWithABackslash);
  AddTest(tests, "MirrorSyncEngine/ASaveThroughAFolderLinkPushesItsRealPath",
          TestMirrorASaveThroughAFolderLinkPushesItsRealPath);
  AddTest(tests, "MirrorSyncEngine/MirrorRoutingSendsAMirrorPathToItsMirrorsGate",
          TestMirrorRoutingSendsAMirrorPathToItsMirrorsGate);
  AddTest(tests, "MirrorSyncEngine/RoutingChangesHandsWithoutWaitingForAWriter",
          TestMirrorRoutingChangesHandsWithoutWaitingForAWriter);
  AddTest(tests, "MirrorSyncEngine/TreeOpsThroughAFolderLinkReachTheHost",
          TestMirrorTreeOpsThroughAFolderLinkReachTheHost);
  AddTest(tests, "MirrorSyncEngine/ACopiedFolderDoesNotSendAWritersLeftoverToTheHost",
          TestMirrorACopiedFolderDoesNotSendAWritersLeftoverToTheHost);
  AddTest(tests, "MirrorSyncEngine/ADeleteRacingASyncIsNotUndone", TestMirrorADeleteRacingASyncIsNotUndone);
  AddTest(tests, "MirrorSyncEngine/ARenameRacingASyncIsNotUndone", TestMirrorARenameRacingASyncIsNotUndone);
  AddTest(tests, "MirrorSyncEngine/ARescanDuringAPullAdoptsNoneOfThePulledFiles",
          TestMirrorARescanDuringAPullAdoptsNoneOfThePulledFiles);
  AddTest(tests, "MirrorSyncEngine/ASyncDuringAPullFetchesEachFileOnce", TestMirrorASyncDuringAPullFetchesEachFileOnce);
  AddTest(tests, "MirrorSyncEngine/AnOlderFetchLandingAfterANewerOneLeavesTheNewer",
          TestMirrorAnOlderFetchLandingAfterANewerOneLeavesTheNewer);
  AddTest(tests, "MirrorSyncEngine/AFileRewrittenBetweenTheListingAndItsFetchLandsWithoutAnotherListing",
          TestMirrorAFileRewrittenBetweenTheListingAndItsFetchLandsWithoutAnotherListing);
  AddTest(tests, "MirrorSyncEngine/AHostListingContentItDoesNotServeCostsOnePullPerSyncAsked",
          TestMirrorAHostListingContentItDoesNotServeCostsOnePullPerSyncAsked);
  AddTest(tests, "MirrorSyncEngine/AWakeFromAPulledWriteListsNothingMore", TestMirrorAWakeFromAPulledWriteListsNothingMore);
  AddTest(tests, "MirrorSyncEngine/AWakeAfterAPullOfMisreportedContentListsNoMore",
          TestMirrorAWakeAfterAPullOfMisreportedContentListsNoMore);
  AddTest(tests, "MirrorSyncEngine/AWakeSyncsWorkDoneHereAndOnlyThat", TestMirrorAWakeSyncsWorkDoneHereAndOnlyThat);
  AddTest(tests, "MirrorSyncEngine/AWakeBeforeASweepingSyncLeavesTheSweepToIt",
          TestMirrorAWakeBeforeASweepingSyncLeavesTheSweepToIt);
  AddTest(tests, "MirrorSyncEngine/AWakeLeavesASaveUnderwayToItsWriter", TestMirrorAWakeLeavesASaveUnderwayToItsWriter);
  AddTest(tests, "MirrorSyncEngine/WakesDuringASyncCostOneRescanAfterItAndKeepAnEditMadeMeanwhile",
          TestMirrorWakesDuringASyncCostOneRescanAfterItAndKeepAnEditMadeMeanwhile);
  AddTest(tests, "MirrorSyncEngine/ASyncAskedMidPullStaysSyncingUntilTheLastLanding",
          TestMirrorASyncAskedMidPullStaysSyncingUntilTheLastLanding);
  AddTest(tests, "MirrorSyncEngine/APullCutByALostLinkIsPulledAfterTheReconnect",
          TestMirrorAPullCutByALostLinkIsPulledAfterTheReconnect);
  AddTest(tests, "MirrorSyncEngine/AFileChangedOnTheHostWhileItsPullIsUnderwayIsFetchedAgain",
          TestMirrorAFileChangedOnTheHostWhileItsPullIsUnderwayIsFetchedAgain);
  AddTest(tests, "MirrorSyncEngine/AReplacedFileTheHostRenamesAtOnceLeavesTheMirror",
          TestMirrorAReplacedFileTheHostRenamesAtOnceLeavesTheMirror);
  AddTest(tests, "MirrorSyncEngine/AFileCreatedHereThenDeletedOnTheHostGoesFromTheMirror",
          TestMirrorAFileCreatedHereThenDeletedOnTheHostGoesFromTheMirror);
  AddTest(tests, "MirrorSyncEngine/ASaveThroughALinkPushesTheFileItNames",
          TestMirrorASaveThroughALinkPushesTheFileItNames);
  AddTest(tests, "MirrorSyncEngine/ASyncFollowsAPathThatBecomesAnotherKind",
          TestMirrorASyncFollowsAPathThatBecomesAnotherKind);
  AddTest(tests, "MirrorSyncEngine/TheWatchFollowsAPathThatBecomesAnotherKind",
          TestMirrorTheWatchFollowsAPathThatBecomesAnotherKind);
  AddTest(tests, "MirrorSyncEngine/ComparesAPathThatChangedBetweenFileAndFolder",
          TestMirrorComparesAPathThatChangedBetweenFileAndFolder);
  AddTest(tests, "MirrorSyncEngine/TheTextBothSidesReachedOnTheirOwnIsTheBaseOfTheNextMerge",
          TestMirrorTheTextBothSidesReachedOnTheirOwnIsTheBaseOfTheNextMerge);
  AddTest(tests, "MirrorSyncEngine/AnEditedFileTheHostMadeALinkIsKept", TestMirrorAnEditedFileTheHostMadeALinkIsKept);
  AddTest(tests, "MirrorSyncEngine/ASaveTheHostRefusesIsBlockedNotUnsent",
          TestMirrorASaveTheHostRefusesIsBlockedNotUnsent);
  AddTest(tests, "MirrorSyncEngine/WhatWaitsToPushIsListedAsItIsCounted", TestMirrorWhatWaitsToPushIsListedAsItIsCounted);
  AddTest(tests, "MirrorSyncEngine/ARefusedSaveWhoseHostFileIsRenamedAwayIsNotLeftBehind",
          TestMirrorARefusedSaveWhoseHostFileIsRenamedAwayIsNotLeftBehind);
  AddTest(tests, "MirrorSyncEngine/ReplaceOnHostOfAnUnreadableFileLeavesItReadable",
          TestMirrorReplaceOnHostOfAnUnreadableFileLeavesItReadable);
  AddTest(tests, "MirrorSyncEngine/MergesAConflictThreeWays", TestMirrorMergesAConflictThreeWays);
  AddTest(tests, "MirrorSyncEngine/JournalSurvivesARestart", TestMirrorJournalSurvivesARestart);
  AddTest(tests, "MirrorSyncEngine/ACrashBeforeTheJournalLosesNothing", TestMirrorACrashBeforeTheJournalLosesNothing);
  AddTest(tests, "MirrorSyncEngine/LocalWorkCountsWhatTheJournalMissed", TestMirrorLocalWorkCountsWhatTheJournalMissed);
  AddTest(tests, "MirrorSyncEngine/ASyncThatFailsDoesNotWalkTheTreeAgain",
          TestMirrorASyncThatFailsDoesNotWalkTheTreeAgain);
  AddTest(tests, "MirrorSyncEngine/WriteGateReachesTheHost", TestMirrorWriteGateReachesTheHost);
  AddTest(tests, "MirrorSyncEngine/ATransferThatWaitsIsLeftUntilItMayGo",
          TestMirrorATransferThatWaitsIsLeftUntilItMayGo);
  AddTest(tests, "MirrorSyncEngine/AFileMadeAgainOfflineReachesTheHost", TestAFileMadeAgainOfflineReachesTheHost);
  AddTest(tests, "MirrorSyncEngine/TreeOpsMadeOfflineReplay", TestMirrorTreeOpsMadeOfflineReplay);
  AddTest(tests, "MirrorSyncEngine/FollowsTheHostWatch", TestMirrorFollowsTheHostWatch);
  AddTest(tests, "MirrorSyncEngine/IsBusyWhileAWatchedDeleteApplies", TestMirrorIsBusyWhileAWatchedDeleteApplies);
  AddTest(tests, "MirrorSyncEngine/ADeletedFileIsInTheTrashTheMomentItLeavesTheTree",
          TestMirrorADeletedFileIsInTheTrashTheMomentItLeavesTheTree);
  AddTest(tests, "MirrorSyncEngine/ADeleteCutShortOnItsWayToAnotherDiskIsFinishedUnderItsName",
          TestMirrorADeleteCutShortOnItsWayToAnotherDiskIsFinishedUnderItsName);
  AddTest(tests, "MirrorSyncEngine/ADeleteToATrashOnAnotherFilesystemIsFinishedUnderItsName",
          TestMirrorADeleteToATrashOnAnotherFilesystemIsFinishedUnderItsName);
  AddTest(tests, "MirrorSyncEngine/IsBusyWhileAnApprovedMassDeleteApplies",
          TestMirrorIsBusyWhileAnApprovedMassDeleteApplies);
  AddTest(tests, "MirrorSyncEngine/RecordsWatchedPullsBeforeAQuit", TestMirrorRecordsWatchedPullsBeforeAQuit);
  AddTest(tests, "MirrorSyncEngine/KeepLocalRestoresAFileTheHostMovedAway",
          TestMirrorKeepLocalRestoresAFileTheHostMovedAway);
  AddTest(tests, "MirrorSyncEngine/ASettlementForTheHostWaitsUntilAVersionIsKept",
          TestMirrorASettlementForTheHostWaitsUntilAVersionIsKept);
  AddTest(tests, "MirrorSyncEngine/ASettlementDoesNotReplaceAFileTheHostMadeAgain",
          TestMirrorASettlementDoesNotReplaceAFileTheHostMadeAgain);
  AddTest(tests, "MirrorSyncEngine/TakeRemoteFollowsAFileTheHostMovedAway",
          TestMirrorTakeRemoteFollowsAFileTheHostMovedAway);
  AddTest(tests, "MirrorSyncEngine/ASaveIntoADirectoryTheHostMovedAwayIsAConflict",
          TestMirrorASaveIntoADirectoryTheHostMovedAwayIsAConflict);
  AddTest(tests, "MirrorSyncEngine/AProjectDoesNotHoldOneHundredRemovals",
          [] { TestMirrorAProjectHoldsMoreThanOneHundredRemovals(100, false); });
  AddTest(tests, "MirrorSyncEngine/AProjectHoldsOneHundredAndOneRemovals",
          [] { TestMirrorAProjectHoldsMoreThanOneHundredRemovals(101, true); });
  AddTest(tests, "MirrorSyncEngine/AParkedRenameRemembersWhereItCameFrom",
          TestMirrorAParkedRenameRemembersWhereItCameFrom);
  AddTest(tests, "MirrorSyncEngine/EveryResolutionOfEveryConflictShape",
          TestMirrorEveryResolutionOfEveryConflictShape);
  AddTest(tests, "MirrorSyncEngine/ConflictClearsWhenTheHostAdoptsTheMirrorsBytes",
          TestMirrorConflictClearsWhenTheHostAdoptsTheMirrorsBytes);
}

}

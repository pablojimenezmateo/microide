#include "TestSupport.h"
#include "RemoteServerTestSupport.h"
#include "support/DelayRelay.h"
#include "support/SocketPair.h"

#include "platform/UnixSocket.h"
#include "project/remote/RemoteServerPaths.h"

#include "project/remote/RemoteConnection.h"
#include "project/remote/RemotePeer.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteWorkspace.h"
#include "support/TestPaths.h"
#include "util/ContentHash.h"
#include "util/ByteCodec.h"
#include "util/Zstd.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <optional>
#include <memory>
#include <string>
#include <vector>

#include <sys/socket.h>

namespace microide::tests {
namespace {

namespace remote = project::remote;

struct WorkspaceSession {
  std::shared_ptr<remote::RemoteServerClient> client =
      remote::RemoteServerClient::Create();
  std::unique_ptr<remote::RemoteWorkspace> workspace;

  explicit WorkspaceSession(const std::filesystem::path& root) {
    std::string error;
    Expect(client->ConnectCommand({ServerBinary(), "serve-stdio"},
                                  remote::HelloRequest{.release = "test", .root = root.string()},
                                  &error),
           "connects: " + error);
    workspace = std::make_unique<remote::RemoteWorkspace>(
        std::make_shared<remote::RemoteConnection>(client));
  }
};

void TestManifestStreamsTheHostTree() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "host";
  InitializeGitRepo(root);
  WriteFile(root / ".gitignore", "build/\n");
  for (int i = 0; i < 1500; ++i) {
    WriteFile(root / "src" / ("module_" + std::to_string(i / 100)) /
                  ("a_rather_long_file_name_to_fill_chunks_" + std::to_string(i) + ".cpp"),
              "int v" + std::to_string(i) + ";\n");
  }
  WriteFile(root / "build/ignored.o", "x");
  CommitAll(root, "init", "remote workspace");
  WriteFile(root / "new.txt", "untracked\n");

  WorkspaceSession session(root);
  std::string error;
  const auto manifest = session.workspace->FetchManifestSync(&error);
  Expect(manifest.has_value(), "the manifest arrives: " + error);
  Expect(manifest->rows.size() == 1502 && manifest->git,
         "every tracked and untracked-not-ignored file, from git: " +
             std::to_string(manifest->rows.size()));
  const auto it = std::find_if(manifest->rows.begin(), manifest->rows.end(),
                               [](const remote::ManifestRow& row) { return row.path == "new.txt"; });
  Expect(it != manifest->rows.end() && it->hash == util::HashContent("untracked\n"),
         "rows carry the hash of the host's bytes");

  const auto again = session.workspace->FetchManifestSync(&error);
  Expect(again.has_value() && again->rows == manifest->rows && again->id > manifest->id,
         "a second manifest is equal and newer");
}

void TestManifestFailureIsAnErrorNotAnEmptyTree() {
  TemporaryDirectory temp;
  WorkspaceSession session(temp.path() / "does-not-exist");
  std::string error;
  Expect(!session.workspace->FetchManifestSync(&error).has_value() && !error.empty(),
         "a root the host cannot read fails the request: " + error);
  Expect(session.client->connected(), "and leaves the connection up");
}

void TestManifestNeedsAWorkspace() {
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(client->ConnectCommand({ServerBinary(), "serve-stdio"},
                               remote::HelloRequest{.release = "test", .root = ""}, &error),
         "connects without a root: " + error);
  remote::RemoteWorkspace workspace(std::make_shared<remote::RemoteConnection>(client));
  Expect(!workspace.FetchManifestSync(&error).has_value() &&
             error.find("no workspace") != std::string::npos,
         "a terminal-only connection has no tree: " + error);
}

void TestObjectFetchServesVerifiedBytes() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "host";
  const std::string big(300 * 1024 + 7, 'b');
  WriteFile(root / "small.txt", "small\n");
  WriteFile(root / "dir/big.bin", big);
  WorkspaceSession session(root);
  std::string error;
  const auto objects = session.workspace->FetchObjectsSync(
      {"small.txt", "dir/big.bin", "missing.txt", "../escape"}, remote::Lane::Interactive, &error);
  Expect(objects.has_value() && objects->size() == 4, "the fetch answers every object: " + error);
  Expect((*objects)[0].content == "small\n" && (*objects)[0].hash == util::HashContent("small\n"),
         "a small object arrives with its hash");
  Expect((*objects)[1].content == big && (*objects)[1].hash == util::HashContent(big),
         "a multi-chunk object is reassembled in order");
  Expect((*objects)[2].missing && !(*objects)[2].hash.has_value(), "a missing path says so");
  Expect(!(*objects)[3].error.empty() && (*objects)[3].content.empty(),
         "an unsafe path is an error, not a read");
  const auto bulk = session.workspace->FetchObjectsSync({"dir/big.bin"}, remote::Lane::Bulk, &error);
  Expect(bulk.has_value() && (*bulk)[0].content == big, "the bulk lane delivers the same bytes");
}

std::vector<remote::RemoteWorkspace::FetchedObject> FetchWithBases(
    remote::RemoteWorkspace& workspace, std::vector<std::string> paths,
    std::vector<std::optional<util::ContentHash>> bases) {
  std::promise<std::vector<remote::RemoteWorkspace::FetchedObject>> answered;
  workspace.FetchObjects(
      std::move(paths), remote::Lane::Bulk,
      [&](std::optional<std::vector<remote::RemoteWorkspace::FetchedObject>> objects, std::string error) {
        Expect(objects.has_value(), "the fetch answers: " + error);
        answered.set_value(objects.value_or(std::vector<remote::RemoteWorkspace::FetchedObject>{}));
      },
      0, std::move(bases));
  auto future = answered.get_future();
  Expect(future.wait_for(std::chrono::seconds(60)) == std::future_status::ready, "the fetch answers in time");
  return future.get();
}

std::string Reconstruct(const remote::RemoteWorkspace::FetchedObject& object, const std::string& base) {
  if (!object.delta_base.has_value()) {
    return object.content;
  }
  if (object.content.empty()) {
    return base;
  }
  return util::ZstdApplyDelta(base, object.content, 64u << 20).value_or("<delta did not apply>");
}

std::string Lines(const std::string& tag, int count) {
  std::string text;
  for (int i = 0; i < count; ++i) {
    text += tag + " line " + std::to_string(i) + " with some text to make it a real source file\n";
  }
  return text;
}

void TestAChangedFileIsADeltaWithoutKeepingTheFirstSync() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "host";
  InitializeGitRepo(root);
  const std::string big = Lines("big", 1200);
  const std::string small = Lines("small", 10);
  const std::string dirty = Lines("dirty", 1200);
  WriteFile(root / "big.txt", big);
  WriteFile(root / "small.txt", small);
  WriteFile(root / "dirty.txt", Lines("committed", 1200));
  CommitAll(root, "init", "delta bases");
  WriteFile(root / "dirty.txt", dirty);

  WorkspaceSession session(root);
  std::string error;
  const auto first = session.workspace->FetchObjectsSync({"big.txt", "small.txt", "dirty.txt"},
                                                         remote::Lane::Bulk, &error);
  Expect(first.has_value() && first->size() == 3 && (*first)[0].hash.has_value() &&
             (*first)[1].hash.has_value() && (*first)[2].hash.has_value(),
         "the first sync: " + error);

  const std::string big2 = "an agent's edit\n" + big;
  const std::string small2 = "an agent's edit\n" + small;
  const std::string dirty2 = "an agent's edit\n" + dirty;
  WriteFile(root / "big.txt", big2);
  WriteFile(root / "small.txt", small2);
  WriteFile(root / "dirty.txt", dirty2);
  auto changed = FetchWithBases(*session.workspace, {"big.txt", "small.txt", "dirty.txt"},
                                {(*first)[0].hash, (*first)[1].hash, (*first)[2].hash});
  Expect(changed.size() == 3, "every changed object answers");
  Expect(changed[0].delta_base == (*first)[0].hash && changed[0].content.size() < big2.size() / 8 &&
             Reconstruct(changed[0], big) == big2,
         "a committed file's first change is a delta against its index blob");
  Expect(!changed[1].delta_base.has_value() && changed[1].content == small2,
         "a small file is sent whole: the first sync's bytes were not kept");
  Expect(!changed[2].delta_base.has_value() && changed[2].content == dirty2,
         "a file that was dirty at the first sync has no base on the host: whole");

  const std::string big3 = big2 + "a second edit\n";
  const std::string dirty3 = dirty2 + "a second edit\n";
  WriteFile(root / "big.txt", big3);
  WriteFile(root / "dirty.txt", dirty3);
  const std::string small_hash = changed[1].hash->Hex();
  auto again = FetchWithBases(*session.workspace, {"big.txt", "dirty.txt", "small.txt"},
                              {changed[0].hash, changed[2].hash, changed[1].hash});
  Expect(again.size() == 3 && again[0].delta_base.has_value() && Reconstruct(again[0], big2) == big3,
         "the next change is a delta against what was last sent");
  Expect(again[1].delta_base.has_value() && Reconstruct(again[1], dirty2) == dirty3,
         "including for the file git could not answer for");
  Expect(again[2].delta_base.has_value() && again[2].content.empty() && again[2].hash->Hex() == small_hash,
         "an unchanged file is answered as unchanged, without its bytes");
}

void TestWriteAndTreeOpsAreCompareAndSwap() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "host";
  std::filesystem::create_directories(root);
  WorkspaceSession session(root);
  using Status = remote::RemoteWorkspace::WriteResult::Status;
  const std::string content(200 * 1024, 'w');
  const auto created = session.workspace->WriteFileSync("src/new.cpp", content,
                                                        remote::Precondition::NotThere());
  Expect(created.status == Status::Ok && created.hash == util::HashContent(content) &&
             ReadFile(root / "src/new.cpp") == content,
         "a create lands on the host with its hash: " + created.error);
  const auto again = session.workspace->WriteFileSync("src/new.cpp", "other",
                                                      remote::Precondition::NotThere());
  Expect(again.status == Status::Conflict && again.hash == util::HashContent(content),
         "a second create conflicts, naming what is there");
  const auto update = session.workspace->WriteFileSync(
      "src/new.cpp", "v2", remote::Precondition::Of(util::HashContent(content)));
  Expect(update.status == Status::Ok && ReadFile(root / "src/new.cpp") == "v2",
         "an update on its base lands");
  const auto stale = session.workspace->WriteFileSync(
      "src/new.cpp", "v3", remote::Precondition::Of(util::HashContent(content)));
  Expect(stale.status == Status::Conflict && ReadFile(root / "src/new.cpp") == "v2",
         "an update on a stale base does not");
  const auto refused = session.workspace->WriteFileSync("../outside.txt", "x",
                                                        remote::Precondition::NotThere());
  Expect(refused.status == Status::Error && !std::filesystem::exists(temp.path() / "outside.txt"),
         "a write outside the root is refused");

  using TreeOp = remote::RemoteWorkspace::TreeOp;
  Expect(session.workspace
                 ->ApplyTreeOpSync(TreeOp::Rename, "src/new.cpp", "src/moved.cpp",
                                   remote::Precondition::Of(util::HashContent("v2")))
                 .status == Status::Ok &&
             ReadFile(root / "src/moved.cpp") == "v2",
         "a rename on its base moves the file");
  Expect(session.workspace
                 ->ApplyTreeOpSync(TreeOp::MakeDirectory, "empty/dir", "",
                                   remote::Precondition::Anything())
                 .status == Status::Ok &&
             std::filesystem::is_directory(root / "empty/dir"),
         "mkdir creates the directory");
  Expect(session.workspace
                 ->ApplyTreeOpSync(TreeOp::Delete, "src/moved.cpp", "",
                                   remote::Precondition::Of(util::HashContent("v2")))
                 .status == Status::Ok &&
             !std::filesystem::exists(root / "src/moved.cpp"),
         "a delete on its base removes the file");
}

void TestWritesGoOnTheLinkThatWasReadBeforeTheyWereAnnounced() {
  TemporaryDirectory temp;
  const std::filesystem::path first_root = temp.path() / "first";
  const std::filesystem::path second_root = temp.path() / "second";
  std::filesystem::create_directories(first_root);
  std::filesystem::create_directories(second_root);
  WorkspaceSession first(first_root);
  WorkspaceSession second(second_root);
  const auto connection = std::make_shared<remote::RemoteConnection>(nullptr);
  remote::RemoteWorkspace workspace(connection);
  using FileWrite = remote::RemoteWorkspace::FileWrite;
  const std::vector<FileWrite> writes = {
      FileWrite{.path = "a.txt", .content = "a", .expect = remote::Precondition::NotThere(), .mode = std::nullopt},
      FileWrite{.path = "b.txt", .content = "b", .expect = remote::Precondition::NotThere(), .mode = std::nullopt}};
  std::size_t announced = 0;
  const auto unsent = workspace.WriteFilesSync(writes, [&] {
    ++announced;
    connection->Replace(first.client);
  });
  Expect(announced == 0 && unsent.size() == 2 && unsent[0].unreachable && !unsent[0].may_have_applied &&
             unsent[1].unreachable && !unsent[1].may_have_applied,
         "with no link nothing is announced and nothing may have been written");
  Expect(!std::filesystem::exists(first_root / "a.txt"), "and nothing was sent");
  connection->Replace(first.client);
  const auto sent = workspace.WriteFilesSync(writes, [&] {
    ++announced;
    connection->Replace(second.client);
  });
  using Status = remote::RemoteWorkspace::WriteResult::Status;
  Expect(announced == 1 && sent[0].status == Status::Ok && sent[1].status == Status::Ok &&
             ReadFile(first_root / "a.txt") == "a" && ReadFile(first_root / "b.txt") == "b" &&
             !std::filesystem::exists(second_root / "a.txt"),
         "what was announced goes on the link that was read, also when another link arrives meanwhile");
}

void TestAWriteOrTreeOpAnswerWithoutAManifestIsAnError() {
  SocketPair pair = MakeSocketPair();
  remote::RemotePeer server;
  server.OnRequest(remote::method::kServerHello, [&server](std::uint64_t id, const util::JsonValue&) {
    server.Reply(id, remote::ToJson(remote::HelloReply{.release = "test"}));
  });
  const auto answer_without_manifest = [&server](std::uint64_t id, const util::JsonValue&) {
    util::JsonObject result;
    result["hash"] = util::JsonValue(util::HashContent("x").Hex());
    server.Reply(id, util::JsonValue(std::move(result)));
  };
  server.OnRequest(remote::method::kFileWrite, answer_without_manifest);
  server.OnRequest(remote::method::kFsOp, answer_without_manifest);
  const int far = pair.far.Release();
  Expect(server.Start(far, far, {}), "the fake server starts");
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  const int near = pair.near.Release();
  Expect(client->ConnectFds(near, near, remote::HelloRequest{.release = "test", .root = "/"}, &error),
         "connects to the fake server: " + error);
  remote::RemoteWorkspace workspace(std::make_shared<remote::RemoteConnection>(client));
  using Status = remote::RemoteWorkspace::WriteResult::Status;
  const auto written = workspace.WriteFileSync("a.txt", "x", remote::Precondition::Anything());
  Expect(written.status == Status::Error && written.may_have_applied,
         "a write answered without the manifest it was taken at fails, and may have applied: " + written.error);
  const auto deleted = workspace.ApplyTreeOpSync(remote::RemoteWorkspace::TreeOp::Delete, "a.txt", "",
                                                 remote::Precondition::Anything());
  Expect(deleted.status == Status::Error && deleted.may_have_applied,
         "so does a delete: " + deleted.error);
}

void TestAnObjectStreamedPastItsLimitFailsTheConnection() {
  int fds[2];
  Expect(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0, "socketpair");
  remote::RemotePeer server;
  server.OnRequest(remote::method::kServerHello, [&server](std::uint64_t id, const util::JsonValue&) {
    server.Reply(id, remote::ToJson(remote::HelloReply{.release = "test"}));
  });
  server.OnRequest(remote::method::kObjectFetch, [&server](std::uint64_t id, const util::JsonValue&) {
    for (int chunk = 0; chunk < 2; ++chunk) {
      std::string frame;
      util::PutVarint(frame, 0);
      frame.append(1024, 'x');
      (void)server.SendContent(remote::FrameType::ObjectData, id, frame, remote::Lane::Interactive);
    }
    util::JsonObject answer;
    answer["hash"] = util::JsonValue(util::HashContent(std::string(2048, 'x')).Hex());
    util::JsonArray objects;
    objects.push_back(util::JsonValue(std::move(answer)));
    util::JsonObject result;
    result["objects"] = util::JsonValue(std::move(objects));
    server.Reply(id, util::JsonValue(std::move(result)));
  });
  Expect(server.Start(fds[1], fds[1], {}), "the fake server starts");
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(client->ConnectFds(fds[0], fds[0], remote::HelloRequest{.release = "test", .root = "/"}, &error),
         "connects to the fake server: " + error);
  remote::RemoteWorkspace workspace(std::make_shared<remote::RemoteConnection>(client));
  std::promise<std::pair<bool, std::string>> answered;
  (void)workspace.FetchObjects(
      {"big.bin"}, remote::Lane::Interactive,
      [&answered](std::optional<std::vector<remote::RemoteWorkspace::FetchedObject>> objects, std::string why) {
        answered.set_value({objects.has_value(), std::move(why)});
      },
      1024);
  auto future = answered.get_future();
  Expect(future.wait_for(std::chrono::seconds(10)) == std::future_status::ready, "the fetch is answered");
  const auto [delivered, why] = future.get();
  Expect(!delivered, "an object streamed past the fetch's limit is not delivered: " + why);
  Expect(WaitUntil([&] { return !client->connected(); }), "and the connection to that server ends");
}

void TestAFileLargerThanTheSendQueueStreamsAtTheLinksPace() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "host";
  WriteFile(root / "huge.bin", "");
  std::filesystem::resize_file(root / "huge.bin", 320ull * 1024 * 1024);
  DelayRelay relay(platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path())),
                   std::chrono::milliseconds(2), 16ull * 1024 * 1024);
  Expect(relay.ok(), "the relay is up");
  auto client = remote::RemoteServerClient::Create();
  const int fd = relay.TakeClientFd();
  std::string error;
  Expect(client->ConnectFds(fd, fd, remote::HelloRequest{.release = "test", .root = root.string()}, &error),
         "the client connects through the slow link: " + error);
  remote::RemoteWorkspace workspace(std::make_shared<remote::RemoteConnection>(client));
  std::atomic_bool answered{false};
  (void)workspace.FetchObjectToFile(
      "huge.bin", dir.scratch() / "pull.part", remote::Lane::Bulk,
      [&answered](remote::RemoteWorkspace::FetchedObject, std::string) { answered = true; });
  Expect(!WaitUntil([&] { return answered.load() || !client->connected(); }, std::chrono::milliseconds(1500)),
         "a file larger than the send queue is still streaming, on a live connection, long after the host "
         "could have read all of it");
  std::error_code ignored;
  Expect(std::filesystem::file_size(dir.scratch() / "pull.part", ignored) > 0, "and its bytes are arriving");
  std::atomic_bool refused{false};
  std::string refusal;
  (void)workspace.FetchObjectToFile(
      "huge.bin", dir.scratch() / "pull.part", remote::Lane::Bulk,
      [&](remote::RemoteWorkspace::FetchedObject, std::string said) {
        refusal = std::move(said);
        refused = true;
      });
  Expect(refused.load() && refusal.starts_with("cannot create "),
         "a second fetch into a file one is streaming into is refused, not mixed into it: " + refusal);
  Expect(std::filesystem::exists(dir.scratch() / "pull.part"), "and the first fetch keeps its file");
}

void TestAFrozenLinkHoldsUpNoOtherClientOfTheProject() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "host";
  WriteFile(root / "huge.bin", "");
  std::filesystem::resize_file(root / "huge.bin", 320ull * 1024 * 1024);
  WriteFile(root / "small.txt", "small\n");
  const auto connect = [&](int fd) {
    auto client = remote::RemoteServerClient::Create();
    std::string error;
    Expect(client->ConnectFds(fd, fd, remote::HelloRequest{.release = "test", .root = root.string()}, &error),
           "the client connects: " + error);
    return client;
  };
  DelayRelay relay(platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path())),
                   std::chrono::milliseconds(2), 16ull * 1024 * 1024);
  Expect(relay.ok(), "the relay is up");
  const auto frozen = connect(relay.TakeClientFd());
  remote::RemoteWorkspace pulling(std::make_shared<remote::RemoteConnection>(frozen));
  const std::filesystem::path part = dir.scratch() / "pull.part";
  (void)pulling.FetchObjectToFile("huge.bin", part, remote::Lane::Bulk,
                                  [](remote::RemoteWorkspace::FetchedObject, std::string) {});
  Await([&] {
    std::error_code ignored;
    return std::filesystem::exists(part, ignored) && std::filesystem::file_size(part, ignored) > 0;
  }, "the pull is under way");
  relay.SetServerStalled(true);

  const auto live = connect(platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path())));
  remote::RemoteWorkspace workspace(std::make_shared<remote::RemoteConnection>(live));
  std::string error;
  const auto fetched = workspace.FetchObjectsSync({"small.txt"}, remote::Lane::Bulk, &error, std::chrono::seconds(20));
  Expect(fetched.has_value() && fetched->size() == 1 && fetched->front().content == "small\n",
         "a client on a working link reads while another's pull waits for a link that hangs: " + error);
  const auto written = workspace.WriteFileSync("small.txt", "saved\n",
                                               remote::Precondition::Of(util::HashContent("small\n")), std::nullopt,
                                               std::chrono::seconds(20));
  Expect(written.status == remote::RemoteWorkspace::WriteResult::Status::Ok &&
             ReadFile(root / "small.txt") == "saved\n",
         "and saves: " + written.error);
}

void TestAStreamedFetchThatFailsLeavesNoFile() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "host";
  WriteFile(root / "there.txt", "t\n");
  WorkspaceSession session(root);
  remote::RemoteWorkspace& workspace = *session.workspace;
  const std::filesystem::path staging = temp.path() / "gone.part";
  std::atomic_bool answered{false};
  remote::RemoteWorkspace::FetchedObject fetched;
  (void)workspace.FetchObjectToFile("gone.txt", staging, remote::Lane::Bulk,
                                    [&](remote::RemoteWorkspace::FetchedObject object, std::string) {
                                      fetched = std::move(object);
                                      answered = true;
                                    });
  Expect(WaitUntil([&] { return answered.load(); }), "the fetch of a file the host does not have is answered");
  Expect(fetched.staged_file.empty(), "with no staged copy");
  Expect(WaitUntil([&] { return !std::filesystem::exists(staging); }), "and none left on disk");
}

}

void RegisterRemoteWorkspaceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteWorkspace/ManifestStreamsTheHostTree", TestManifestStreamsTheHostTree);
  AddTest(tests, "RemoteWorkspace/ManifestFailureIsAnErrorNotAnEmptyTree",
          TestManifestFailureIsAnErrorNotAnEmptyTree);
  AddTest(tests, "RemoteWorkspace/ManifestNeedsAWorkspace", TestManifestNeedsAWorkspace);
  AddTest(tests, "RemoteWorkspace/WritesGoOnTheLinkThatWasReadBeforeTheyWereAnnounced",
          TestWritesGoOnTheLinkThatWasReadBeforeTheyWereAnnounced);
  AddTest(tests, "RemoteWorkspace/AWriteOrTreeOpAnswerWithoutAManifestIsAnError",
          TestAWriteOrTreeOpAnswerWithoutAManifestIsAnError);
  AddTest(tests, "RemoteWorkspace/ObjectFetchServesVerifiedBytes", TestObjectFetchServesVerifiedBytes);
  AddTest(tests, "RemoteWorkspace/AnObjectStreamedPastItsLimitFailsTheConnection",
          TestAnObjectStreamedPastItsLimitFailsTheConnection);
  AddTest(tests, "RemoteWorkspace/AFileLargerThanTheSendQueueStreamsAtTheLinksPace",
          TestAFileLargerThanTheSendQueueStreamsAtTheLinksPace);
  AddTest(tests, "RemoteWorkspace/AFrozenLinkHoldsUpNoOtherClientOfTheProject",
          TestAFrozenLinkHoldsUpNoOtherClientOfTheProject);
  AddTest(tests, "RemoteWorkspace/AStreamedFetchThatFailsLeavesNoFile", TestAStreamedFetchThatFailsLeavesNoFile);
  AddTest(tests, "RemoteWorkspace/AChangedFileIsADeltaWithoutKeepingTheFirstSync",
          TestAChangedFileIsADeltaWithoutKeepingTheFirstSync);
  AddTest(tests, "RemoteWorkspace/WriteAndTreeOpsAreCompareAndSwap",
          TestWriteAndTreeOpsAreCompareAndSwap);
}

}

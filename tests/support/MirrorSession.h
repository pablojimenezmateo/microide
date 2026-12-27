#pragma once

#include "TestSupport.h"

#include "platform/Trash.h"

#include "project/remote/MirrorStore.h"
#include "project/remote/MirrorSyncEngine.h"
#include "project/remote/RemoteConnection.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteWorkspace.h"
#include "support/HoldClock.h"
#include "support/TestPaths.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace microide::tests {

namespace remote = project::remote;

struct MirrorSession {
  TemporaryDirectory temp;
  std::filesystem::path host = temp.path() / "host";
  std::filesystem::path mirror_dir = temp.path() / "mirror";
  std::shared_ptr<remote::RemoteServerClient> client;
  std::shared_ptr<remote::RemoteConnection> connection;
  std::unique_ptr<remote::RemoteWorkspace> workspace;
  std::unique_ptr<remote::MirrorStore> store;
  std::unique_ptr<remote::MirrorSyncEngine> engine;
  std::vector<std::string> materialized;
  std::function<void()> on_changed;
  std::function<void(std::size_t landed)> on_materialized;
  std::vector<std::string> server_prefix;
  HoldClock hold_clock;

  MirrorSession() { std::filesystem::create_directories(host); }

  std::shared_ptr<remote::RemoteServerClient> StartServer(const std::filesystem::path& pid_file = {}) {
    auto started = remote::RemoteServerClient::Create();
    std::string error;
    std::vector<std::string> argv = server_prefix;
    if (pid_file.empty()) {
      argv.insert(argv.end(), {ServerBinary(), "serve-stdio"});
    } else {
      argv.insert(argv.end(), {"sh", "-c",
                               "echo $$ > '" + pid_file.string() + "'; exec '" + ServerBinary() +
                                   "' serve-stdio"});
    }
    Expect(started->ConnectCommand(argv,
                                   remote::HelloRequest{.release = "test", .root = host.string()},
                                   &error),
           "connects: " + error);
    return started;
  }

  void Connect(remote::MirrorSyncEngine::Options options = {}) {
    engine.reset();
    options.hold_clock = hold_clock.Reader();
    if (options.policy.trash.empty()) {
      options.policy.trash = platform::SystemTrashFolder();
    }
    client = StartServer();
    std::string error;
    connection = std::make_shared<remote::RemoteConnection>(client);
    workspace = std::make_unique<remote::RemoteWorkspace>(connection);
    store = std::make_unique<remote::MirrorStore>(mirror_dir);
    Expect(store->Open(&error), "the mirror opens: " + error);
    engine = std::make_unique<remote::MirrorSyncEngine>(
        *workspace, *store, options,
        remote::MirrorSyncEngine::Callbacks{
            .changed =
                [this]() {
                  if (on_changed) {
                    on_changed();
                  }
                },
            .materialized =
                [this](const std::vector<std::string>& paths) {
                  materialized.insert(materialized.end(), paths.begin(), paths.end());
                  if (on_materialized) {
                    on_materialized(materialized.size());
                  }
                },
        });
  }

  void Sync() {
    engine->RequestSync();
    engine->Flush();
  }

  void Settle() {
    Expect(WaitUntil([&]() {
             engine->Flush();
             return !engine->status().Busy();
           }, std::chrono::seconds(30)),
           "the engine finishes what it was asked and what followed from it");
  }

  std::filesystem::path Tree(std::string_view path) const {
    return mirror_dir / "tree" / std::string(path);
  }
};

inline bool WaitFor(const std::function<bool()>& done, std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (done()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return done();
}

}

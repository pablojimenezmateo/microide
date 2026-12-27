#pragma once

#include "TestSupport.h"
#include "support/HoldClock.h"
#include "support/MirrorSession.h"

#include "project/remote/MirrorStore.h"
#include "project/remote/MirrorSyncEngine.h"
#include "project/remote/RemoteConnection.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteWorkspace.h"
#include "support/TestPaths.h"

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {

struct NotesHubSession {
  struct SharingHub {
    const NotesHubSession& with;
  };

  NotesHubSession() = default;
  explicit NotesHubSession(SharingHub sharing) : hub_data(sharing.with.hub_data), hub(sharing.with.hub) {}

  TemporaryDirectory temp;
  std::filesystem::path hub_data = temp.path() / "hub-data";
  std::filesystem::path hub = hub_data / "microide" / "notes";
  std::filesystem::path notes = temp.path() / "local" / "notes";
  std::optional<std::filesystem::path> served_as_project;
  std::shared_ptr<remote::RemoteServerClient> client;
  std::shared_ptr<remote::RemoteConnection> connection;
  std::unique_ptr<remote::RemoteWorkspace> workspace;
  std::unique_ptr<remote::MirrorStore> store;
  std::unique_ptr<remote::MirrorSyncEngine> engine;

  HoldClock hold_clock;

  std::vector<std::string> ServerArgv() const {
    return {"env", "XDG_DATA_HOME=" + hub_data.string(), ServerBinary(), "serve-stdio"};
  }

  std::shared_ptr<remote::RemoteServerClient> StartServer(std::string_view named_root, std::string* error) const {
    auto started = remote::RemoteServerClient::Create();
    if (!started->ConnectCommand(
            ServerArgv(), remote::HelloRequest{.release = "test", .named_root = std::string(named_root)}, error)) {
      return nullptr;
    }
    return started;
  }

  void Connect(remote::MirrorSyncEngine::Options options = {}, remote::MirrorSyncEngine::Callbacks callbacks = {}) {
    engine.reset();
    options.hold_clock = hold_clock.Reader();
    std::string error;
    if (served_as_project.has_value()) {
      client = remote::RemoteServerClient::Create();
      if (!client->ConnectCommand(ServerArgv(),
                                  remote::HelloRequest{.release = "test", .root = served_as_project->string()}, &error)) {
        client.reset();
      }
    } else {
      client = StartServer(remote::kNotesRootName, &error);
    }
    Expect(client != nullptr, "connects to the hub: " + error);
    connection = std::make_shared<remote::RemoteConnection>(client);
    workspace = std::make_unique<remote::RemoteWorkspace>(connection);
    store = std::make_unique<remote::MirrorStore>(
        remote::MirrorStore::UserTree{.tree = notes, .meta = notes / ".sync"});
    Expect(store->EnsureDirectories(&error), "the notes store opens: " + error);
    engine = std::make_unique<remote::MirrorSyncEngine>(*workspace, *store, std::move(options), std::move(callbacks));
  }

  void Disconnect() {
    engine.reset();
    store.reset();
    workspace.reset();
    connection.reset();
    client.reset();
  }

  void Link(remote::MirrorSyncEngine::Options options, remote::MirrorSyncEngine::Callbacks callbacks = {}) {
    Connect(std::move(options), std::move(callbacks));
    engine->LoadStore();
    Sync();
    engine->Flush();
  }

  std::filesystem::path Note(std::string_view relative) const { return notes / std::filesystem::path(relative); }
  std::filesystem::path HubNote(std::string_view relative) const { return hub / std::filesystem::path(relative); }

  bool Watch() {
    bool native = false;
    std::string error;
    const bool subscribed = workspace->SubscribeWatch(engine->WatchSink(), &native, &error);
    Expect(subscribed, "subscribes to the hub's watch: " + error);
    return subscribed;
  }

  void Sync() {
    engine->RequestSync();
    engine->Flush();
  }

  std::vector<std::string> HubManifestPaths() {
    std::string error;
    const std::optional<remote::RemoteWorkspace::Manifest> manifest = workspace->FetchManifestSync(&error);
    Expect(manifest.has_value(), "the hub lists its notes: " + error);
    std::vector<std::string> paths;
    if (manifest.has_value()) {
      for (const remote::ManifestRow& row : manifest->rows) {
        paths.push_back(row.path);
      }
    }
    return paths;
  }
};

}

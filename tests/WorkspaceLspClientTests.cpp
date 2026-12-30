#include "TestSupport.h"
#include "ScriptedProcessLauncher.h"

#include "project/ProjectLocality.h"
#include "util/JsonValue.h"
#include "workspace/FileUri.h"
#include "workspace/JsonRpcMessageFraming.h"
#include "workspace/lsp/WorkspaceLspClient.h"
#include "workspace/lsp/WorkspaceLspManager.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

namespace microide::tests {
namespace {

using microide::workspace::LspReadinessWord;
using microide::workspace::LspClient;
using microide::workspace::LspRequestOutcome;
using microide::workspace::LspResult;

constexpr std::chrono::seconds kServerProcessDeadline{15};

bool WaitForLspReadinessState(LspClient& client,
                              LspClient::ReadinessSnapshot::State state,
                              int timeout_ms = 1000) {
  return WaitUntil(
      [&client, state]() { return client.GetReadinessSnapshot().state == state; },
      std::chrono::milliseconds(timeout_ms), std::chrono::milliseconds(10));
}

void TestWorkspaceLspManagerReportsAServerThatDiesAtStartup() {
  workspace::LspManager manager;
  manager.RegisterServer({"qa"}, platform::SharedLocalProcessLauncher(),
                         {"/bin/sh", "-c", "echo cannot start >&2; exit 126"}, "file:///tmp", {},
                         true);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (manager.IsServerRunning("qa") && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  Expect(!manager.IsServerRunning("qa"), "the server's process exits");
  Expect(manager.FindStartedServer("qa") == nullptr, "a dead server is not a started one");
  const std::string error = manager.LastServerError("qa");
  Expect(!error.empty() && error.find("[command: sh") != std::string::npos,
         "and the manager says why, naming the command: '" + error + "'");
}

void TestWorkspaceLspManagerAnswersTheRequestsOfAServerThatDied() {
  TemporaryDirectory folder;
  const std::filesystem::path end = folder.path() / "end";
  Expect(::mkfifo(end.c_str(), 0600) == 0, "the pipe that ends the server is there");
  workspace::LspManager manager;
  manager.RegisterServer({"qa"}, platform::SharedLocalProcessLauncher(), {"/bin/sh", "-c", "read line < " + end.string()},
                         "file:///tmp", {}, false);
  LspClient* const client = manager.GetServer("qa");
  Expect(client != nullptr, "the server starts");
  int answers = 0;
  bool answered_by_the_server = true;
  client->RequestHoverAsync("file:///tmp/a.qa", LspClient::Position{0, 0}, [&](LspResult<util::JsonValue> result) {
    ++answers;
    answered_by_the_server = result.answered();
  });
  WriteFile(end, "now\n");
  Expect(WaitUntil([&] { return !manager.IsServerRunning("qa"); }, kServerProcessDeadline), "the server dies");
  Expect(manager.GetServer("qa") == nullptr, "the next look finds it dead");
  Expect(WaitUntil(
             [&] {
               manager.DrainCallbacks();
               return answers > 0;
             },
             kServerProcessDeadline),
         "whoever still waits for the dead server is told");
  Expect(answers == 1 && !answered_by_the_server, "once, and that the server did not answer");
}

void TestServerStartBudgetComesBackWithTime() {
  using workspace::ServerStartBudget;
  ServerStartBudget budget;
  const ServerStartBudget::TimePoint first{std::chrono::hours{1}};
  for (std::size_t start = 0; start < ServerStartBudget::kStarts; ++start) {
    Expect(budget.Take(first + std::chrono::seconds(start)), "a server may start a few times in a row");
  }
  Expect(!budget.Take(first + ServerStartBudget::kWindow - std::chrono::seconds(1)), "and then has to wait");
  Expect(budget.Take(first + ServerStartBudget::kWindow), "until its first start is long enough ago");
  Expect(!budget.Take(first + ServerStartBudget::kWindow), "which frees one start, not all of them");
}

void TestWorkspaceLspManagerStopsStartingAServerThatKeepsFailing() {
  ScriptedProcessLauncher launcher;
  launcher.refuses_to_start = true;
  workspace::LspManager manager;
  const auto register_server = [&](const std::string& program) {
    manager.RegisterServer({"qa"}, project::BorrowLauncher(launcher), {program}, "file:///tmp", {}, false);
  };
  const auto starts_during_many_frames = [&] {
    const std::size_t before = launcher.async_starts;
    for (int frame = 0; frame < 100; ++frame) {
      Expect(manager.GetServer("qa") == nullptr, "a server that cannot start is not there");
    }
    return launcher.async_starts - before;
  };

  register_server("missing-server");
  const std::size_t starts = starts_during_many_frames();
  Expect(starts > 0 && starts <= 10, "a hundred frames start it a few times, not " + std::to_string(starts));
  Expect(!manager.LastServerError("qa").empty(), "and the reason stays");
  Expect(starts_during_many_frames() == 0, "later frames leave it alone");

  register_server("other-server");
  Expect(starts_during_many_frames() > 0, "a changed command is tried");
  (void)manager.StopServersAndTakeClients();
  Expect(starts_during_many_frames() > 0, "and so is a server that was switched off and on");
}

struct RecordedStart {
  util::JsonValue capabilities;
  util::JsonValue workspace_folders_reply;
};

RecordedStart RecordWhatAServerIsTold() {
  TemporaryDirectory temp_dir;
  const auto capabilities_path = temp_dir.path() / "capabilities.json";
  const auto folders_path = temp_dir.path() / "folders.json";
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(server_path, std::string(R"py(import json
import pathlib
import sys

capabilities_out = pathlib.Path(sys.argv[1])
folders_out = pathlib.Path(sys.argv[2])

def read_message():
    length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            length = int(line.split(b":", 1)[1].strip())
    return json.loads(sys.stdin.buffer.read(length)) if length else None

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii") + data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    if msg.get("method") == "initialize":
        capabilities_out.write_text(json.dumps(msg["params"]["capabilities"]), encoding="utf-8")
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": {"capabilities": {"textDocumentSync": 1}}})
    elif msg.get("method") == "initialized":
        write_message({"jsonrpc": "2.0", "id": "folders", "method": "workspace/workspaceFolders"})
    elif msg.get("id") == "folders":
        folders_out.write_text(json.dumps(msg), encoding="utf-8")
    elif msg.get("method") == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif msg.get("method") == "exit":
        break
)py"));
  LspClient client;
  Expect(client.Start(platform::SharedLocalProcessLauncher(),
                      {"python3", server_path.string(), capabilities_path.string(), folders_path.string()},
                      "file:///tmp", "typescript"),
         "the capability fixture should start");
  Expect(WaitUntil([&] { return std::filesystem::exists(folders_path); }, kServerProcessDeadline),
         "the capability fixture should initialize and get its answer");
  client.Shutdown();
  return RecordedStart{
      .capabilities = util::ParseJson(ReadFile(capabilities_path)).value_or(util::JsonValue{}),
      .workspace_folders_reply = util::ParseJson(ReadFile(folders_path)).value_or(util::JsonValue{}),
  };
}

void TestWorkspaceLspClientDeclaresPublishDiagnostics() {
  const RecordedStart start = RecordWhatAServerIsTold();
  const util::JsonValue& publish = start.capabilities["textDocument"]["publishDiagnostics"];
  Expect(publish.IsObject(), "textDocument.publishDiagnostics should be declared");
  Expect(publish["versionSupport"].AsBool(), "with versionSupport: stale versions are dropped by version");
  Expect(publish["codeActionsInline"].AsBool(),
         "with codeActionsInline: a server attaches its fixes, so the gutter marks them without asking");
  Expect(start.capabilities["textDocument"]["documentSymbol"]["hierarchicalDocumentSymbolSupport"].AsBool(),
         "documentSymbol declares hierarchical support, so a server nests a method under its namespace "
         "instead of sending a flat list the Outline cannot indent");
}

void TestWorkspaceLspClientListsTheSemanticTokenTypesItColours() {
  const RecordedStart start = RecordWhatAServerIsTold();
  const util::JsonArray& types = start.capabilities["textDocument"]["semanticTokens"]["tokenTypes"].AsArray();
  for (const std::string_view coloured : {"keyword", "type", "macro", "enumMember"}) {
    Expect(std::ranges::any_of(types, [&](const util::JsonValue& type) { return type.AsString() == coloured; }),
           "a server that sends only what the client lists sends " + std::string(coloured));
  }
}

void TestWorkspaceLspClientAnswersWhichFoldersAreOpen() {
  const RecordedStart start = RecordWhatAServerIsTold();
  Expect(start.capabilities["workspace"]["workspaceFolders"].AsBool(), "the client says a server may ask");
  const util::JsonArray& folders = start.workspace_folders_reply["result"].AsArray();
  Expect(folders.size() == 1 && folders.front()["uri"].AsString() == "file:///tmp" &&
             folders.front()["name"].AsString() == "tmp",
         "and a server that asks is told the project's folder");
}

util::JsonValue ProcessIdSentToAServerStartedWith(const platform::ProcessLauncher& launcher) {
  TemporaryDirectory temp_dir;
  const auto recorded_path = temp_dir.path() / "params.json";
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(server_path, std::string(R"py(import json
import pathlib
import sys

length = 0
while (line := sys.stdin.buffer.readline()) not in (b"\r\n", b""):
    if line.lower().startswith(b"content-length:"):
        length = int(line.split(b":", 1)[1])
msg = json.loads(sys.stdin.buffer.read(length))
pathlib.Path(sys.argv[1]).write_text(json.dumps(msg["params"]), encoding="utf-8")
data = json.dumps({"jsonrpc": "2.0", "id": msg["id"], "result": {"capabilities": {}}}).encode("utf-8")
sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii") + data)
sys.stdout.buffer.flush()
sys.stdin.buffer.read()
)py"));
  LspClient client;
  Expect(client.Start(project::BorrowLauncher(launcher), {"python3", server_path.string(), recorded_path.string()}, "file:///tmp", "python"),
         "the server starts");
  Expect(WaitUntil([&] { return client.IsInitialized(); }, kServerProcessDeadline), "the server initializes");
  client.Shutdown();
  const std::optional<util::JsonValue> params = util::ParseJson(ReadFile(recorded_path));
  Expect(params.has_value() && params->HasKey("processId"), "the server is told a process id, or that it has none");
  return (*params)["processId"];
}

void TestWorkspaceLspClientNamesItsProcessOnlyToAServerOnThisMachine() {
  Expect(ProcessIdSentToAServerStartedWith(platform::LocalProcessLauncher()).AsInt() == ::getpid(),
         "a server on this machine watches microide's process");
  ScriptedProcessLauncher host;
  host.local = false;
  Expect(ProcessIdSentToAServerStartedWith(host).IsNull(),
         "a server on another host has no such process to watch, and would exit");
}

void TestWorkspaceLspClientSendsInvalidUtf8AsValidJson() {
  TemporaryDirectory temp_dir;
  const auto opened_path = temp_dir.path() / "opened.txt";
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(server_path, std::string(R"py(import json
import pathlib
import sys

out = pathlib.Path(sys.argv[1])

def read_message():
    length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            length = int(line.split(b":", 1)[1].strip())
    # Strict, as a server's parser is: invalid UTF-8 raises here.
    return json.loads(sys.stdin.buffer.read(length).decode("utf-8")) if length else None

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii") + data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": {"capabilities": {"textDocumentSync": 1}}})
    elif method == "textDocument/didOpen":
        out.write_text(msg["params"]["textDocument"]["text"], encoding="utf-8")
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));
  LspClient client;
  Expect(client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string(), opened_path.string()},
                      "file:///tmp", "cpp"),
         "the fixture server should start");
  Expect(WaitUntil([&] { return client.IsInitialized(); }, std::chrono::seconds(5)),
         "the fixture server should initialize");
  Expect(client.DidOpen("file:///tmp/latin.cpp", "cpp", std::string("// caf\xe9 au lait\nint x;\n")),
         "didOpen should queue");
  Expect(WaitUntil([&] { return std::filesystem::exists(opened_path); }, std::chrono::seconds(5)),
         "the server should receive the document");
  client.Shutdown();
  Expect(ReadFile(opened_path) == "// caf? au lait\nint x;\n",
         "the stray byte should arrive as '?', the rest as written: " + ReadFile(opened_path));
}

void TestWorkspaceLspClientShutdownDoesNotRaceInitialization() {

  for (int iteration = 0; iteration < 200; ++iteration) {
    LspClient client;
    const bool started =
        client.Start(platform::SharedLocalProcessLauncher(), {"/bin/sh", "-c", "sleep 0.01"}, "file:///tmp", "sh");
    Expect(started, "lsp lifecycle stress fixture should start");
    client.Shutdown();
  }
}

void TestWorkspaceLspClientShutdownWaitsForGracefulExit() {

  TemporaryDirectory temp_dir;
  const auto marker_path = temp_dir.path() / "graceful-exit.txt";
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(
      server_path,
      std::string(R"py(import json
import pathlib
import sys
import time

marker_path = pathlib.Path(sys.argv[1])

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {"capabilities": {"textDocumentSync": 1}},
        })
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
        time.sleep(0.15)
    elif method == "exit":
        marker_path.write_text("graceful\n", encoding="utf-8")
        break
)py"));

  LspClient client;
  const bool started = client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string(), marker_path.string()},
                                    "file:///tmp", "python");
  Expect(started, "graceful shutdown fixture should start");
  Expect(WaitUntil([&] { return client.IsInitialized(); }, kServerProcessDeadline),
         "graceful shutdown fixture should initialize before shutdown");
  client.Shutdown();

  Expect(WaitUntil([&] { return std::filesystem::exists(marker_path); }, kServerProcessDeadline),
         "lsp shutdown should allow the server to process exit before forcing termination");
}

void TestAServerThatClosedItsOutputIsEnded() {
  TemporaryDirectory folder;
  const std::filesystem::path script = folder.path() / "server.py";
  WriteFile(script, R"py(import json, os, signal, sys, time
length = 0
while (line := sys.stdin.buffer.readline()) not in (b"\r\n", b"\n"):
    if line.lower().startswith(b"content-length:"):
        length = int(line.split(b":", 1)[1])
request = json.loads(sys.stdin.buffer.read(length))
data = json.dumps({"jsonrpc": "2.0", "id": request["id"], "result": {"capabilities": {}}}).encode()
sys.stdout.buffer.write(b"Content-Length: %d\r\n\r\n" % len(data) + data)
sys.stdout.buffer.flush()
os.close(1)
while True:
    time.sleep(1)
)py");
  LspClient client;
  Expect(client.Start(platform::SharedLocalProcessLauncher(), {"python3", script.string()}, "file:///tmp", "python"),
         "the server starts");
  Await([&] { return client.IsInitialized(); }, "and answers");
  Await([&] { return !client.IsRunning(); }, "once it can say no more it is ended, so that a new one is started");
}

void TestWorkspaceLspClientBeginShutdownDoesNotBlockGracefulExit() {

  TemporaryDirectory temp_dir;
  const auto marker_path = temp_dir.path() / "async-graceful-exit.txt";
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(
      server_path,
      std::string(R"py(import json
import pathlib
import sys
import time

marker_path = pathlib.Path(sys.argv[1])

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {"capabilities": {"textDocumentSync": 1}},
        })
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
        time.sleep(0.35)
    elif method == "exit":
        marker_path.write_text("graceful\n", encoding="utf-8")
        break
)py"));

  LspClient client;
  const bool started = client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string(), marker_path.string()},
                                    "file:///tmp", "python");
  Expect(started, "async graceful shutdown fixture should start");
  Expect(WaitUntil([&] { return client.IsInitialized(); }, kServerProcessDeadline),
         "async graceful shutdown fixture should initialize before shutdown");

  const auto start = std::chrono::steady_clock::now();
  const TimingWindow start_timing;
  client.BeginShutdown();
  const auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
  Expect(start_timing.Within(elapsed, std::chrono::milliseconds(100)),
         "begin shutdown should not block on graceful server exit");

  client.Shutdown();
  Expect(std::filesystem::exists(marker_path),
         "async begin shutdown should still allow the server to process exit");
}

void TestWorkspaceLspClientShutdownClosesStdinAfterExitNotification() {

  TemporaryDirectory temp_dir;
  const auto marker_path = temp_dir.path() / "stdin-eof-exit.txt";
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(
      server_path,
      std::string(R"py(import json
import pathlib
import sys

marker_path = pathlib.Path(sys.argv[1])
shutdown_seen = False

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        if shutdown_seen:
            marker_path.write_text("eof\n", encoding="utf-8")
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {"capabilities": {"textDocumentSync": 1}},
        })
    elif method == "shutdown":
        shutdown_seen = True
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        continue
)py"));

  LspClient client;
  const bool started = client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string(), marker_path.string()},
                                    "file:///tmp", "python");
  Expect(started, "stdin close fixture should start");
  Expect(WaitUntil([&] { return client.IsInitialized(); }, kServerProcessDeadline),
         "stdin close fixture should initialize before shutdown");
  client.Shutdown();

  Expect(std::filesystem::exists(marker_path),
         "lsp shutdown should close stdin after exit so servers can finish on EOF");
}

void TestWorkspaceLspClientBeginShutdownCancelsPreInitServerImmediately() {

  TemporaryDirectory temp_dir;
  const auto marker_path = temp_dir.path() / "preinit-cancel.txt";
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(
      server_path,
      std::string(R"py(import pathlib
import sys
import time

marker_path = pathlib.Path(sys.argv[1])
marker_path.write_text("started\n", encoding="utf-8")
time.sleep(10)
)py"));

  LspClient client;
  const bool started = client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string(), marker_path.string()},
                                    "file:///tmp", "python");
  Expect(started, "preinit cancel fixture should start");
  Expect(WaitUntil([&] { return std::filesystem::exists(marker_path); }, kServerProcessDeadline),
         "preinit cancel fixture should launch");

  const auto begin = std::chrono::steady_clock::now();
  const TimingWindow begin_timing;
  client.BeginShutdown();
  const auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin);
  Expect(begin_timing.Within(elapsed, std::chrono::milliseconds(100)),
         "begin shutdown should not block for pre-init servers");

  client.Shutdown();
  Expect(client.IsShutdownComplete(), "pre-init server shutdown should complete after explicit wait");
}

void TestWorkspaceLspClientShutdownAnswersTheRequestsStillPending() {
  TemporaryDirectory temp_dir;
  const auto marker_path = temp_dir.path() / "pending.txt";
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(
      server_path,
      std::string(R"py(import pathlib
import sys
import time

pathlib.Path(sys.argv[1]).write_text("started\n", encoding="utf-8")
time.sleep(10)
)py"));

  LspClient client;
  Expect(client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string(), marker_path.string()},
                      "file:///tmp", "python"),
         "the silent server should start");
  Expect(WaitUntil([&] { return std::filesystem::exists(marker_path); }, kServerProcessDeadline),
         "the silent server should launch");
  int answers = 0;
  bool answered_by_the_server = true;
  client.RequestHoverAsync("file:///tmp/a.py", LspClient::Position{0, 0}, [&](LspResult<util::JsonValue> result) {
    ++answers;
    answered_by_the_server = result.answered();
  });
  client.Shutdown();
  Expect(client.DrainRetired(), "a client whose shutdown has completed reports it with its last drain");
  Expect(answers == 1 && !answered_by_the_server,
         "a request still pending when the session ends is told once that the server did not answer");
}

void TestWorkspaceLspClientReadinessSnapshotTracksProgress() {

  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(
      server_path,
      std::string(R"py(import json
import sys
import time

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        time.sleep(0.2)
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {"capabilities": {"textDocumentSync": 1}},
        })
    elif method == "initialized":
        write_message({
            "jsonrpc": "2.0",
            "method": "$/progress",
            "params": {
                "token": "workspace-index",
                "value": {"kind": "begin", "title": "Indexing", "message": "Indexed 42 files"},
            },
        })
    elif method == "textDocument/didOpen":
        write_message({
            "jsonrpc": "2.0",
            "method": "$/progress",
            "params": {
                "token": "workspace-index",
                "value": {"kind": "end", "message": "Done"},
            },
        })
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));

  LspClient client;
  const bool started = client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp", "python");
  Expect(started, "readiness snapshot fixture should start");
  Expect(WaitForLspReadinessState(client, LspClient::ReadinessSnapshot::State::Starting, 200),
         "readiness snapshot should report starting before initialize completes");
  Expect(WaitForLspReadinessState(client, LspClient::ReadinessSnapshot::State::Indexing, 10000),
         "readiness snapshot should report indexing during work-done progress");

  const auto indexing_snapshot = client.GetReadinessSnapshot();
  Expect(indexing_snapshot.indexed_count == 42,
         "readiness snapshot should parse the indexed count from progress messages");
  Expect(client.DidOpen("file:///tmp/a.py", "python", "x = 1\n"),
         "the open that tells the fixture to end its progress is sent");

  Expect(WaitForLspReadinessState(client, LspClient::ReadinessSnapshot::State::Ready, 10000),
         "readiness snapshot should return to ready after progress ends");
  Expect(client.GetReadinessSnapshot().message.empty(),
         "a ready readiness snapshot should carry no extra message");
  Expect(LspReadinessWord(LspClient::ReadinessSnapshot::State::Ready) == "Ready",
         "the shared vocabulary should supply the ready word");
  client.Shutdown();
}

void TestWorkspaceLspClientDidOpenQueuedBeforeInitializeStillDeliversFullText() {

  TemporaryDirectory temp_dir;
  const auto marker_path = temp_dir.path() / "did-open.txt";
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(
      server_path,
      std::string(R"py(import json
import pathlib
import sys
import time

marker_path = pathlib.Path(sys.argv[1])

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        time.sleep(0.2)
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {"capabilities": {"textDocumentSync": 1}},
        })
    elif method == "textDocument/didOpen":
        text = msg["params"]["textDocument"]["text"]
        # Write atomically: the test's poll loop breaks on marker existence, so a
        # non-atomic write would let it read an empty/partial file (create-then-fill
        # race). Fill a temp file, then os.replace onto the marker (atomic on the
        # same filesystem) so existence implies the full payload is present.
        tmp_path = marker_path.with_name(marker_path.name + ".tmp")
        tmp_path.write_text(str(len(text)) + "\n" + text[:32], encoding="utf-8")
        tmp_path.replace(marker_path)
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));

  std::string full_text;
  for (int i = 0; i < 4000; ++i) {
    full_text += "line " + std::to_string(i) + " abcdefghijklmnopqrstuvwxyz\n";
  }

  LspClient client;
  const bool started = client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string(), marker_path.string()},
                                    "file:///tmp", "python");
  Expect(started, "didOpen queue fixture should start");
  Expect(client.DidOpen("file:///tmp/sample.py", "python", full_text),
         "didOpen should enqueue even before initialize finishes");

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    if (std::filesystem::exists(marker_path)) {
      break;
    }
    if (!client.IsRunning()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  Expect(std::filesystem::exists(marker_path),
         "queued didOpen should reach the server after initialize completes");
  const std::string written = ReadFile(marker_path);
  const std::string prefix = std::to_string(full_text.size()) + "\n" + full_text.substr(0, 32);
  Expect(written == prefix, "queued didOpen should preserve the full text payload");
  client.Shutdown();
}

void TestWorkspaceLspClientWritesALargeMessageInLinearTime() {
  TemporaryDirectory temp_dir;
  const auto marker_path = temp_dir.path() / "received.txt";
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(server_path, std::string(R"py(import json
import os
import pathlib
import sys

marker_path = pathlib.Path(sys.argv[1])
data = bytearray()

def fill():
    chunk = os.read(0, 1 << 20)
    if not chunk:
        sys.exit(0)
    data.extend(chunk)

def message():
    while data.find(b"\r\n\r\n", 0, 4096) < 0:
        fill()
    end = data.find(b"\r\n\r\n", 0, 4096)
    length = int(bytes(data[:end]).split(b":", 1)[1])
    del data[:end + 4]
    while len(data) < length:
        fill()
    body = bytes(data[:length])
    del data[:length]
    return body

def reply(request, result):
    body = json.dumps({"jsonrpc": "2.0", "id": request["id"], "result": result}).encode()
    os.write(1, b"Content-Length: %d\r\n\r\n" % len(body) + body)

while True:
    body = message()
    if len(body) > (1 << 20):
        tmp_path = marker_path.with_name(marker_path.name + ".tmp")
        tmp_path.write_text(str(len(body)))
        tmp_path.replace(marker_path)
        continue
    msg = json.loads(body)
    if msg.get("method") == "initialize":
        reply(msg, {"capabilities": {"textDocumentSync": 1}})
    elif msg.get("method") == "shutdown":
        reply(msg, None)
    elif msg.get("method") == "exit":
        break
)py"));

  LspClient client;
  Expect(client.Start(platform::SharedLocalProcessLauncher(),
                      {"python3", server_path.string(), marker_path.string()}, "file:///tmp", "python"),
         "the server starts");
  Expect(WaitForLspReadinessState(client, LspClient::ReadinessSnapshot::State::Ready, 5000),
         "the server initializes");
  const std::string text(48u * 1024 * 1024, 'x');
  const TimingWindow timing;
  Expect(client.DidOpen("file:///tmp/big.py", "python", text), "the didOpen queues");
  const bool received = WaitUntil([&]() { return std::filesystem::exists(marker_path); },
                                  std::chrono::seconds(60), std::chrono::milliseconds(2));
  const auto elapsed = timing.Elapsed();
  Expect(received, "the server receives the whole didOpen");
  Expect(timing.Within(elapsed, std::chrono::milliseconds(5000)),
         "a 48 MB message reaches the server in one pass over it, not one shift of the rest per pipe write: " +
             timing.Describe());
  client.Shutdown();
}

void TestWorkspaceLspClientAnswersServerRequestsAndAdvertisesEnablers() {

  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "server.py";
  const auto init_marker = temp_dir.path() / "init.json";
  const auto config_marker = temp_dir.path() / "config.json";
  const auto error_marker = temp_dir.path() / "error.json";

  WriteFile(server_path, std::string(R"py(import json
import pathlib
import sys

init_marker = pathlib.Path(sys.argv[1])
config_marker = pathlib.Path(sys.argv[2])
error_marker = pathlib.Path(sys.argv[3])

def write_marker(path, text):
    # The test polls for marker existence, then reads + inspects its content, so a
    # plain write_text (create-then-fill) would let the reader see an empty/partial
    # file. Fill a temp then os.replace onto the marker (atomic on the same
    # filesystem) so existence implies the full payload is present.
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_text(text, encoding="utf-8")
    tmp.replace(path)

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_marker(init_marker, json.dumps(msg.get("params", {})))
        write_message({"jsonrpc": "2.0", "id": msg["id"],
                       "result": {"capabilities": {"textDocumentSync": 1}}})
        # Server -> client requests: the client must reply to both.
        write_message({"jsonrpc": "2.0", "id": 1000, "method": "workspace/configuration",
                       "params": {"items": [{"section": "clangd"}, {"section": "clangd.index.background"}]}})
        write_message({"jsonrpc": "2.0", "id": 1001, "method": "some/unknownRequest",
                       "params": {}})
    elif method is None and msg.get("id") == 1000:
        write_marker(config_marker, json.dumps(msg))
    elif method is None and msg.get("id") == 1001:
        write_marker(error_marker, json.dumps(msg))
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));

  std::optional<util::JsonValue> init_options =
      util::ParseJson(R"({"clangd":{"arguments":["--background-index"]}})");
  std::optional<util::JsonValue> settings =
      util::ParseJson(R"({"clangd":{"fallbackFlags":["-std=c++20"],"index":{"background":"Skip"}}})");
  Expect(init_options.has_value() && settings.has_value(), "fixture JSON should parse");

  LspClient client;
  const bool started = client.Start(platform::SharedLocalProcessLauncher(), 
      {"python3", server_path.string(), init_marker.string(), config_marker.string(),
       error_marker.string()},
      "file:///tmp", "cpp", {}, *init_options, *settings);
  Expect(started, "server-request fixture should start");

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    if (std::filesystem::exists(init_marker) && std::filesystem::exists(config_marker) &&
        std::filesystem::exists(error_marker)) {
      break;
    }
    if (!client.IsRunning()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  Expect(std::filesystem::exists(init_marker), "initialize params should be captured");
  const std::string init_text = ReadFile(init_marker);
  Expect(init_text.find("snippetSupport") != std::string::npos,
         "initialize should advertise completion snippetSupport");
  Expect(init_text.find("insertTextModeSupport") != std::string::npos,
         "initialize should say which insert text modes a completion may ask for");
  Expect(init_text.find("--background-index") != std::string::npos,
         "initialize should forward plugin initializationOptions");
  Expect(init_text.find("workspaceFolders") != std::string::npos,
         "initialize should send workspaceFolders");
  Expect(init_text.find("positionEncodings") != std::string::npos &&
             init_text.find("utf-8") != std::string::npos,
         "initialize should advertise the utf-8 position encoding");

  Expect(std::filesystem::exists(config_marker), "client should reply to workspace/configuration");
  const std::string config_text = ReadFile(config_marker);
  Expect(config_text.find("fallbackFlags") != std::string::npos &&
             config_text.find("-std=c++20") != std::string::npos,
         "configuration reply should return the configured settings for the requested section");
  const std::optional<util::JsonValue> config_reply = util::ParseJson(config_text);
  Expect(config_reply.has_value() && (*config_reply)["result"][1].AsString() == "Skip",
         "a dotted section is looked up level by level, as python.analysis is inside python");

  Expect(std::filesystem::exists(error_marker), "client should reply to an unknown server request");
  const std::string error_text = ReadFile(error_marker);
  Expect(error_text.find("-32601") != std::string::npos,
         "unknown server request should get a MethodNotFound error reply");

  Expect(client.ServerPositionEncoding() == "utf-16",
         "a server that reports no positionEncoding defaults to utf-16 per the LSP spec");

  client.Shutdown();
}

void TestWorkspaceLspClientCapturesNegotiatedPositionEncoding() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(server_path, std::string(R"py(import json
import sys

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    return json.loads(body.decode("utf-8")) if body else None

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({"jsonrpc": "2.0", "id": msg["id"],
                       "result": {"capabilities": {"textDocumentSync": 1,
                                                   "positionEncoding": "utf-8"}}})
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));

  LspClient client;
  const bool started = client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp", "cpp");
  Expect(started, "utf-8 negotiation fixture should start");

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline && !client.IsInitialized() &&
         client.IsRunning()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  Expect(client.IsInitialized(), "utf-8 negotiation fixture should initialize");
  Expect(client.ServerPositionEncoding() == "utf-8",
         "the client must capture the server's negotiated utf-8 position encoding");

  client.Shutdown();
}

void TestLspManagerRestartsAServerWhoseSandboxChanged() {
  microide::workspace::LspManager manager;
  const auto add_server = [&](const platform::SubprocessSandbox& sandbox) {
    manager.RegisterServer({"cpp"}, platform::SharedLocalProcessLauncher(), {"cpp-server"}, "file:///p", "/p", false,
                           util::JsonValue(), util::JsonValue(), sandbox);
  };
  add_server({});
  auto client = std::make_unique<LspClient>();
  client->EnableTestStubMode();
  LspClient* const running = client.get();
  Expect(manager.InstallTestClientIntoExistingForTesting("cpp", std::move(client)), "a running server");
  add_server({});
  Expect(manager.FindStartedServer("cpp") == running, "an unchanged server keeps running");

  platform::SubprocessSandbox stricter;
  stricter.enabled = true;
  stricter.allow_network = false;
  add_server(stricter);
  Expect(manager.FindStartedServer("cpp") == nullptr,
         "a server registered with another sandbox does not keep running in the old one");
}

void TestLspManagerGivesALanguageBackWhenItsServerIsRemoved() {
  microide::workspace::LspManager manager;
  const auto add_server = [&](const std::vector<std::string>& languages, const std::string& command) {
    manager.RegisterServer(languages, platform::SharedLocalProcessLauncher(), {command}, "file:///p", "/p", false,
                           util::JsonValue(), util::JsonValue(), {});
  };
  const auto install = [&](const std::string& language) {
    auto client = std::make_unique<LspClient>();
    client->EnableTestStubMode();
    LspClient* const raw = client.get();
    Expect(manager.InstallTestClientIntoExistingForTesting(language, std::move(client)), "a running server");
    return raw;
  };
  add_server({"c", "cpp"}, "both-server");
  add_server({"cpp"}, "cpp-server");
  LspClient* const both = install("c");
  LspClient* const only_cpp = install("cpp");
  Expect(manager.FindStartedServer("cpp") == only_cpp, "the server registered last serves the language");

  add_server({"c", "cpp"}, "both-server");
  manager.BeginShutdownServersNotIn({"c", "cpp"});
  Expect(manager.FindStartedServer("c") == both, "the server still registered keeps running");
  Expect(manager.FindStartedServer("cpp") == both, "and serves the language the removed server had taken");
}

void TestLspManagerDeliversTheLastAnswersOfARemovedServer() {
  microide::workspace::LspManager manager;
  auto client = std::make_unique<LspClient>();
  client->EnableTestStubMode();
  bool answered = false;
  client->RequestWorkspaceSymbolAsync("x", [&answered](const auto&) { answered = true; });
  client->Shutdown();
  manager.InstallTestClientForTesting("python", std::move(client));
  manager.BeginShutdownServersNotIn({});
  Expect(!answered, "removing a server runs no callback");
  manager.DrainCallbacks();
  Expect(answered, "the next drain tells whoever waits for the server");
  Expect(!manager.PendingRequestsByServer().contains("retiring"), "and then the server is gone");
}

void TestLspManagerSharesOneSubprocessAcrossLanguageIds() {
  microide::workspace::LspManager manager;

  auto client = std::make_unique<LspClient>();
  LspClient* const raw = client.get();
  manager.InstallTestClientForTesting({"c", "c++", "objective-c"}, std::move(client));

  Expect(manager.HasServer("c") && manager.HasServer("c++") && manager.HasServer("objective-c"),
         "every aliased language id should report a registered server");
  Expect(!manager.HasServer("csharp"), "unrelated language ids should not resolve");

  Expect(manager.GetServer("c") == raw && manager.GetServer("c++") == raw &&
             manager.GetServer("objective-c") == raw,
         "all aliased language ids should resolve to the same single client");

  manager.BeginShutdownServersNotIn({"c++"});
  Expect(manager.HasServer("c") && manager.HasServer("c++") && manager.HasServer("objective-c"),
         "a shared server stays alive while any of its language ids is active");

  manager.BeginShutdownServersNotIn({"csharp"});
  Expect(!manager.HasServer("c") && !manager.HasServer("c++") && !manager.HasServer("objective-c"),
         "a shared server is retired once none of its language ids is active");
}

void TestWorkspaceLspClientSemanticTokensStubRoundTrip() {
  LspClient client;
  client.EnableTestStubMode();
  client.SetTestSemanticTokenLegend({"variable", "type", "keyword"});
  client.SetTestSemanticTokensHandler(
      [](std::string uri, LspClient::SemanticTokensCallback cb) {
        (void)uri;
        cb(std::vector<LspClient::SemanticToken>{
            LspClient::SemanticToken{.line = 3, .start_char = 2, .length = 5, .token_type = 1}});
      });

  Expect(client.SupportsSemanticTokens(), "stub legend marks the server as semantic-capable");
  Expect(client.SemanticTokenLegend().size() == 3, "the stub legend is reported back");

  std::optional<std::vector<LspClient::SemanticToken>> received;
  client.RequestSemanticTokensAsync("file:///s.cpp", [&](auto tokens) { received = std::move(tokens.value); });
  client.DrainCallbacks();

  Expect(received.has_value() && received->size() == 1, "the stubbed token is delivered");
  Expect((*received)[0].line == 3 && (*received)[0].token_type == 1,
         "the delivered token preserves its fields");
}

void TestWorkspaceLspClientInlayHintStubRoundTrip() {
  LspClient client;
  client.EnableTestStubMode();
  LspClient::Range requested_range{};
  client.SetTestInlayHintHandler(
      [&](std::string uri, LspClient::Range range, LspClient::InlayHintCallback cb) {
        (void)uri;
        requested_range = range;
        cb(std::vector<LspClient::InlayHint>{
            LspClient::InlayHint{.position = LspClient::Position{4, 10},
                                 .label = ": i32",
                                 .kind = 1,
                                 .padding_left = true,
                                 .padding_right = false}});
      });

  Expect(client.SupportsInlayHints(), "the stub handler marks the server inlay-capable");

  std::optional<std::vector<LspClient::InlayHint>> received;
  client.RequestInlayHintsAsync("file:///s.cpp", LspClient::Range{{0, 0}, {20, 0}},
                                [&](auto hints) { received = std::move(hints.value); });
  client.DrainCallbacks();

  Expect(received.has_value() && received->size() == 1, "the stubbed hint is delivered");
  Expect((*received)[0].label == ": i32" && (*received)[0].position.line == 4,
         "the delivered hint preserves its fields");
  Expect(requested_range.end.line == 20, "the request forwards the whole-document range");

  client.ClearTestInlayHintHandler();
  std::optional<std::vector<LspClient::InlayHint>> after_clear;
  bool called = false;
  client.RequestInlayHintsAsync("file:///s.cpp", LspClient::Range{{0, 0}, {1, 0}},
                                [&](auto hints) { after_clear = std::move(hints.value); called = true; });
  client.DrainCallbacks();
  Expect(called && !after_clear.has_value(), "with no handler the stub reports no hints");
}

void TestWorkspaceLspClientDocumentHighlightStubRoundTrip() {
  LspClient client;
  client.EnableTestStubMode();

  Expect(!client.SupportsDocumentHighlight(),
         "a fresh client advertises no documentHighlight provider");
  bool short_circuited = false;
  std::optional<std::vector<LspClient::DocumentHighlight>> no_provider;
  client.RequestDocumentHighlightAsync("file:///s.cpp", LspClient::Position{1, 1},
                                       [&](auto result) {
                                         short_circuited = true;
                                         no_provider = std::move(result.value);
                                       });
  client.DrainCallbacks();
  Expect(short_circuited && !no_provider.has_value(),
         "with no provider the request answers nullopt without a round-trip");

  LspClient::Position requested{};
  client.SetTestDocumentHighlightHandler(
      [&](std::string uri, LspClient::Position pos, LspClient::DocumentHighlightCallback cb) {
        (void)uri;
        requested = pos;
        cb(std::vector<LspClient::DocumentHighlight>{
            LspClient::DocumentHighlight{.range = {{2, 4}, {2, 9}}, .kind = 2},
            LspClient::DocumentHighlight{.range = {{6, 0}, {6, 5}}, .kind = 3}});
      });
  Expect(client.SupportsDocumentHighlight(),
         "the stub handler marks the server documentHighlight-capable");

  std::optional<std::vector<LspClient::DocumentHighlight>> received;
  client.RequestDocumentHighlightAsync("file:///s.cpp", LspClient::Position{2, 6},
                                       [&](auto result) { received = std::move(result.value); });
  client.DrainCallbacks();
  Expect(received.has_value() && received->size() == 2, "both stubbed highlights are delivered");
  Expect((*received)[0].kind == 2 && (*received)[1].kind == 3, "read/write kinds survive");
  Expect(requested.line == 2 && requested.character == 6, "the caret position is forwarded");

  client.ClearTestDocumentHighlightHandler();
  std::optional<std::vector<LspClient::DocumentHighlight>> after_clear;
  bool called = false;
  client.RequestDocumentHighlightAsync("file:///s.cpp", LspClient::Position{0, 0},
                                       [&](auto result) {
                                         after_clear = std::move(result.value);
                                         called = true;
                                       });
  client.DrainCallbacks();
  Expect(called && !after_clear.has_value(), "with no handler the stub reports no highlights");
}

void TestWorkspaceLspClientCapabilityGatedRequestsShortCircuit() {
  LspClient client;
  client.EnableTestStubMode();
  Expect(!client.SupportsCodeLens() && !client.SupportsCodeLensResolve() &&
             !client.SupportsCallHierarchy(),
         "a fresh client advertises none of the pull providers");

  int answered = 0;
  int with_value = 0;
  const auto record = [&answered, &with_value](bool has_value) {
    ++answered;
    if (has_value) ++with_value;
  };
  client.RequestCodeLensAsync("file:///s.cpp",
                              [&](auto r) { record(r.has_value()); });
  client.ResolveCodeLensAsync(util::JsonValue{}, [&](auto r) { record(r.has_value()); });
  client.RequestPrepareCallHierarchyAsync("file:///s.cpp", LspClient::Position{1, 1},
                                          [&](auto r) { record(r.has_value()); });
  client.RequestIncomingCallsAsync(util::JsonValue{}, [&](auto r) { record(r.has_value()); });
  client.RequestOutgoingCallsAsync(util::JsonValue{}, [&](auto r) { record(r.has_value()); });
  client.DrainCallbacks();
  Expect(answered == 5, "every capability-gated request answers its callback");
  Expect(with_value == 0, "with no provider none of them produce a result");

  client.SetTestCodeLensHandler([](std::string, LspClient::CodeLensCallback cb) {
    LspClient::CodeLens lens;
    lens.range = {{2, 0}, {2, 4}};
    lens.title = "1 reference";
    lens.command = "show.refs";
    cb(std::vector<LspClient::CodeLens>{std::move(lens)});
  });
  Expect(client.SupportsCodeLens(), "the stub handler marks the server code-lens capable");
  std::optional<std::vector<LspClient::CodeLens>> lenses;
  client.RequestCodeLensAsync("file:///s.cpp", [&](auto r) { lenses = std::move(r.value); });
  client.DrainCallbacks();
  Expect(lenses.has_value() && lenses->size() == 1 && (*lenses)[0].title == "1 reference",
         "the stubbed lens is delivered");

  client.ClearTestCodeLensHandler();
  std::optional<std::vector<LspClient::CodeLens>> after_clear;
  bool called = false;
  client.RequestCodeLensAsync("file:///s.cpp", [&](auto r) {
    after_clear = std::move(r.value);
    called = true;
  });
  client.DrainCallbacks();
  Expect(called && !after_clear.has_value(), "with no handler the stub reports no lenses");
}

void TestWorkspaceLspClientFormattingReturnsAllEdits() {
  LspClient client;
  client.EnableTestStubMode();
  client.SetTestFormattingHandler([](std::string uri, bool, LspClient::FormattingCallback cb) {
    (void)uri;
    cb(std::vector<LspClient::TextEdit>{
        {LspClient::Range{{0, 0}, {0, 3}}, "one"},
        {LspClient::Range{{2, 1}, {2, 4}}, "two"},
        {LspClient::Range{{5, 0}, {5, 0}}, "three"}});
  });

  std::optional<std::vector<LspClient::TextEdit>> received;
  client.RequestFormattingAsync("file:///s.cpp", 4, true, [&](auto edits) { received = std::move(edits.value); });
  client.DrainCallbacks();

  Expect(received.has_value() && received->size() == 3,
         "formatting must return every TextEdit, not just the first");
  Expect((*received)[1].second == "two" && (*received)[2].second == "three",
         "the trailing edits must survive with their replacement text");
  Expect((*received)[0].first.start.line == 0 && (*received)[1].first.start.line == 2,
         "each edit keeps its own range");
}

void TestFileUriEncodesSpecialCharsAndRoundTrips() {
  const std::filesystem::path spaced = "/home/user/My Project/main file.cpp";
  const std::string uri = microide::workspace::FileUriForPath(spaced);
  Expect(uri.find("file://") == 0, "encoded URI keeps the file scheme");
  Expect(uri.find(' ') == std::string::npos, "spaces must be percent-encoded, not literal");
  Expect(uri.find("%20") != std::string::npos, "a space encodes as %20");
  const auto decoded = microide::workspace::PathFromFileUri(uri);
  Expect(decoded.has_value() && decoded->lexically_normal() == spaced.lexically_normal(),
         "the encoded URI must round-trip back to the original path");

  const std::filesystem::path accented = "/home/user/café/résumé.txt";
  const std::string accented_uri = microide::workspace::FileUriForPath(accented);
  const auto accented_decoded = microide::workspace::PathFromFileUri(accented_uri);
  Expect(accented_decoded.has_value() &&
             accented_decoded->lexically_normal() == accented.lexically_normal(),
         "non-ASCII paths must round-trip through the file URI");
}

void TestWorkspaceLspClientOutboundByteBudgetRefusesOversized() {
  LspClient client;
  client.SetMaxQueuedBytesForTesting(1000);
  const std::string text(600, 'x');
  Expect(client.DidOpen("file:///a", "python", text),
         "the first didOpen (600 bytes) fits within the 1000-byte budget");
  Expect(!client.DidOpen("file:///b", "python", text),
         "a second didOpen (1200 total) exceeds the aggregate byte budget and is refused");
  Expect(client.DidOpen("file:///c", "python", std::string(300, 'y')),
         "a 300-byte message still fits the remaining budget (600 + 300 <= 1000)");
  Expect(!client.DidOpen("file:///d", "python", std::string(300, 'z')),
         "a further 300-byte message (900 + 300 > 1000) is refused");
}

}

void TestWorkspaceLspClientSkipsOversizedFrameAndResyncs() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(
      server_path,
      std::string(R"py(import json
import sys

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {"capabilities": {"textDocumentSync": 1}},
        })
        # A well-formed frame that is too large to buffer (just over 64 MiB),
        # streamed in full so the client must drain and discard the whole body.
        oversized = 64 * 1024 * 1024 + 1
        sys.stdout.buffer.write(f"Content-Length: {oversized}\r\n\r\n".encode("ascii"))
        sys.stdout.buffer.write(b"x" * oversized)
        sys.stdout.buffer.flush()
        # After the skipped frame the stream must resync and deliver this push.
        write_message({
            "jsonrpc": "2.0",
            "method": "textDocument/publishDiagnostics",
            "params": {
                "uri": "file:///tmp/a.txt",
                "diagnostics": [{
                    "range": {"start": {"line": 0, "character": 0},
                              "end": {"line": 0, "character": 1}},
                    "message": "resynced",
                    "severity": 1,
                }],
            },
        })
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));

  LspClient client;
  bool got_resynced_diag = false;
  client.SetDiagnosticsCallback(
      [&](std::string , std::vector<LspClient::Diagnostic> diags) {
        if (!diags.empty() && diags.front().message == "resynced") {
          got_resynced_diag = true;
        }
      });
  const bool started =
      client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp", "python");
  Expect(started, "oversized-frame fixture should start");
  Expect(WaitForLspReadinessState(client, LspClient::ReadinessSnapshot::State::Ready, 2000) ||
             client.IsInitialized(),
         "oversized-frame fixture should initialize");

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < deadline && !got_resynced_diag) {
    client.DrainCallbacks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  Expect(got_resynced_diag,
         "client must skip the oversized frame, resync, and deliver the later diagnostic");
  client.Shutdown();
}

void TestWorkspaceLspClientDispatchesPreInitializeFrames() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(
      server_path,
      std::string(R"py(import json
import sys

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        # Push a diagnostics notification BEFORE the initialize response.
        write_message({
            "jsonrpc": "2.0",
            "method": "textDocument/publishDiagnostics",
            "params": {
                "uri": "file:///tmp/pre.txt",
                "diagnostics": [{
                    "range": {"start": {"line": 0, "character": 0},
                              "end": {"line": 0, "character": 1}},
                    "message": "preinit-hello",
                    "severity": 1,
                }],
            },
        })
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {"capabilities": {"textDocumentSync": 1}},
        })
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));

  LspClient client;
  bool got_preinit_diag = false;
  client.SetDiagnosticsCallback(
      [&](std::string , std::vector<LspClient::Diagnostic> diags) {
        if (!diags.empty() && diags.front().message == "preinit-hello") {
          got_preinit_diag = true;
        }
      });
  Expect(client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp", "python"),
         "pre-initialize fixture should start");

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < deadline && !got_preinit_diag) {
    client.DrainCallbacks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  Expect(got_preinit_diag,
         "a frame arriving before the initialize response must be dispatched, not dropped");
  client.Shutdown();
}

void TestWorkspaceLspClientInitializeErrorKeepsTheServersMessage() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(server_path, std::string(R"py(import json
import sys

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    return json.loads(sys.stdin.buffer.read(content_length).decode("utf-8"))

msg = read_message()
data = json.dumps({"jsonrpc": "2.0", "id": msg["id"],
                   "error": {"code": -32603, "message": "no tsserver.js here"}}).encode("utf-8")
sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii") + data)
sys.stdout.buffer.flush()
)py"));

  LspClient client;
  (void)client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp",
                     "typescript");
  std::string message;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < deadline) {
    const LspClient::ReadinessSnapshot snapshot = client.GetReadinessSnapshot();
    if (snapshot.state == LspClient::ReadinessSnapshot::State::Failed) {
      message = snapshot.message;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  Expect(message.find("no tsserver.js here") != std::string::npos,
         "the failure should carry the server's own message, got: " + message);
  client.Shutdown();
}

void TestWorkspaceLspClientPreInitializeNotificationFloodStillInitializes() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(
      server_path,
      std::string(R"py(import json
import sys

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        # Flood 200 pre-initialize notifications (> the 60-attempt budget), THEN respond.
        for i in range(200):
            write_message({
                "jsonrpc": "2.0",
                "method": "window/logMessage",
                "params": {"type": 3, "message": "pre-init " + str(i)},
            })
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {"capabilities": {"textDocumentSync": 1}},
        })
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));

  LspClient client;
  Expect(client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp", "python"),
         "pre-initialize flood fixture should start");

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < deadline && !client.IsInitialized()) {
    client.DrainCallbacks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  Expect(client.IsInitialized(),
         "a burst of pre-initialize notifications must not exhaust the init budget and kill "
         "a healthy server");
  client.Shutdown();
}

void TestWorkspaceLspClientDropsStaleDiagnosticsVersion() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(
      server_path,
      std::string(R"py(import json
import sys

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

def diag(version, message):
    write_message({
        "jsonrpc": "2.0",
        "method": "textDocument/publishDiagnostics",
        "params": {
            "uri": "file:///tmp/stale.py",
            "version": version,
            "diagnostics": [{
                "range": {"start": {"line": 0, "character": 0},
                          "end": {"line": 0, "character": 1}},
                "message": message,
                "severity": 1,
            }],
        },
    })

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {"capabilities": {"textDocumentSync": 1}},
        })
    elif method == "textDocument/didChange":
        version = msg["params"]["textDocument"]["version"]
        if version == 2:
            diag(1, "stale-v1")   # superseded — must be dropped by the client
            diag(2, "fresh-v2")   # current — must be delivered
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));

  LspClient client;
  std::vector<std::string> received;
  client.SetDiagnosticsCallback(
      [&](std::string , std::vector<LspClient::Diagnostic> diags) {
        if (!diags.empty()) {
          received.push_back(diags.front().message);
        }
      });
  Expect(client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp", "python"),
         "stale-diagnostics fixture should start");
  Expect(WaitForLspReadinessState(client, LspClient::ReadinessSnapshot::State::Ready, 2000) ||
             client.IsInitialized(),
         "stale-diagnostics fixture should initialize");

  const std::string uri = "file:///tmp/stale.py";
  Expect(client.DidOpen(uri, "python", "first"), "didOpen should enqueue (version 1)");
  Expect(client.DidChange(uri, "second"), "didChange should enqueue (version 2)");

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < deadline &&
         std::find(received.begin(), received.end(), "fresh-v2") == received.end()) {
    client.DrainCallbacks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  client.DrainCallbacks();
  Expect(std::find(received.begin(), received.end(), "fresh-v2") != received.end(),
         "current-version diagnostics must be delivered");
  Expect(std::find(received.begin(), received.end(), "stale-v1") == received.end(),
         "superseded-version diagnostics must be dropped");
  client.Shutdown();
}

void TestWorkspaceLspClientDropsStaleDiagnosticsFloatVersion() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(
      server_path,
      std::string(R"py(import json
import sys

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

def diag(version, message):
    write_message({
        "jsonrpc": "2.0",
        "method": "textDocument/publishDiagnostics",
        "params": {
            "uri": "file:///tmp/stalef.py",
            "version": float(version),  # emit the version as a JSON float
            "diagnostics": [{
                "range": {"start": {"line": 0, "character": 0},
                          "end": {"line": 0, "character": 1}},
                "message": message,
                "severity": 1,
            }],
        },
    })

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {"capabilities": {"textDocumentSync": 1}},
        })
    elif method == "textDocument/didChange":
        version = msg["params"]["textDocument"]["version"]
        if version == 2:
            diag(1, "stale-v1")   # superseded — must be dropped even as a float
            diag(2, "fresh-v2")   # current — must be delivered
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));

  LspClient client;
  std::vector<std::string> received;
  client.SetDiagnosticsCallback(
      [&](std::string , std::vector<LspClient::Diagnostic> diags) {
        if (!diags.empty()) {
          received.push_back(diags.front().message);
        }
      });
  Expect(client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp", "python"),
         "float-version stale-diagnostics fixture should start");
  Expect(WaitForLspReadinessState(client, LspClient::ReadinessSnapshot::State::Ready, 2000) ||
             client.IsInitialized(),
         "float-version stale-diagnostics fixture should initialize");

  const std::string uri = "file:///tmp/stalef.py";
  Expect(client.DidOpen(uri, "python", "first"), "didOpen should enqueue (version 1)");
  Expect(client.DidChange(uri, "second"), "didChange should enqueue (version 2)");

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < deadline &&
         std::find(received.begin(), received.end(), "fresh-v2") == received.end()) {
    client.DrainCallbacks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  client.DrainCallbacks();
  Expect(std::find(received.begin(), received.end(), "fresh-v2") != received.end(),
         "current-version diagnostics must be delivered (float version)");
  Expect(std::find(received.begin(), received.end(), "stale-v1") == received.end(),
         "superseded-version diagnostics must be dropped even when the version is a float");
  client.Shutdown();
}

void TestWorkspaceLspClientDropsDiagnosticsSupersededBeforeDelivery() {
  for (const bool float_version : {false, true}) {
    LspClient client;
    client.EnableTestStubMode();
    std::vector<std::string> received;
    client.SetDiagnosticsCallback(
        [&](std::string, std::vector<LspClient::Diagnostic> diags) {
          for (const auto& diagnostic : diags) {
            received.push_back(diagnostic.message);
          }
        });
    const std::string uri = "file:///tmp/queued-diagnostics.py";
    Expect(client.DidOpen(uri, "python", "first"), "open must establish version one");
    const auto publish = [&](int version, const std::string& message, bool versioned = true) {
      const auto parsed = util::ParseJson(
          R"({"uri":"file:///tmp/queued-diagnostics.py","diagnostics":[{"range":{)"
          R"("start":{"line":0,"character":0},"end":{"line":0,"character":1}},)"
          R"("message":"fixture","severity":1}]})");
      Expect(parsed.has_value(), "queued diagnostic fixture must parse");
      util::JsonObject params = parsed->AsObject();
      auto& diagnostic = params["diagnostics"].MutableArray()->front();
      (*diagnostic.MutableObject())["message"] = util::JsonValue(message);
      if (versioned) {
        params["version"] = float_version ? util::JsonValue(static_cast<double>(version))
                                          : util::JsonValue(static_cast<std::int64_t>(version));
      }
      client.SimulateServerNotificationForTesting("textDocument/publishDiagnostics",
                                                  util::JsonValue(std::move(params)));
    };
    publish(1, "queued-v1");
    Expect(client.DidChange(uri, "second"), "change must advance to version two");
    client.DrainCallbacks();
    Expect(received.empty(), "diagnostics superseded between ingestion and delivery must be dropped");
    publish(2, "current-v2");
    client.DrainCallbacks();
    Expect(received == std::vector<std::string>{"current-v2"},
           "the current version must still be delivered");
    received.clear();
    publish(2, "previous-open");
    Expect(client.DidClose(uri), "close must retire version two");
    Expect(client.DidOpen(uri, "python", "reopened"), "reopen must advance past the retired version");
    client.DrainCallbacks();
    Expect(received.empty(), "queued diagnostics from a previous open must be dropped at delivery");
    publish(0, "unversioned", false);
    Expect(client.DidChange(uri, "another edit"), "change after reopen must enqueue");
    client.DrainCallbacks();
    Expect(received == std::vector<std::string>{"unversioned"},
           "unversioned workspace diagnostics retain their delivery behavior");
    received.clear();
    publish(4, "before-rejected-change");
    client.SetMaxQueuedBytesForTesting(0);
    Expect(!client.DidChange(uri, "rejected edit"), "a full outbound budget must reject the edit");
    client.DrainCallbacks();
    Expect(received == std::vector<std::string>{"before-rejected-change"},
           "a refused enqueue must not supersede diagnostics for the server's current version");
  }
}

void TestWorkspaceLspClientDropsDiagnosticsFromAPreviousOpen() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(
      server_path,
      std::string(R"py(import json
import sys

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

def diag(version, message):
    write_message({
        "jsonrpc": "2.0",
        "method": "textDocument/publishDiagnostics",
        "params": {
            "uri": "file:///tmp/reopen.py",
            "version": version,
            "diagnostics": [{
                "range": {"start": {"line": 0, "character": 0},
                          "end": {"line": 0, "character": 1}},
                "message": message,
                "severity": 1,
            }],
        },
    })

opens = 0
while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {"capabilities": {"textDocumentSync": 1}},
        })
    elif method == "textDocument/didOpen":
        opens += 1
        if opens == 2:
            # A slow analysis of the FIRST open landing after the reopen. Version 3
            # was the document's last version before it closed.
            diag(3, "stale-from-previous-open")
            # Then the reopened document's own diagnostics, at whatever version the
            # client actually opened it with.
            diag(msg["params"]["textDocument"]["version"], "fresh-after-reopen")
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));

  LspClient client;
  std::vector<std::string> received;
  client.SetDiagnosticsCallback(
      [&](std::string , std::vector<LspClient::Diagnostic> diags) {
        if (!diags.empty()) {
          received.push_back(diags.front().message);
        }
      });
  Expect(client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp", "python"),
         "reopen-diagnostics fixture should start");
  Expect(WaitForLspReadinessState(client, LspClient::ReadinessSnapshot::State::Ready, 2000) ||
             client.IsInitialized(),
         "reopen-diagnostics fixture should initialize");

  const std::string uri = "file:///tmp/reopen.py";
  Expect(client.DidOpen(uri, "python", "first"), "didOpen should enqueue (version 1)");
  Expect(client.DidChange(uri, "second"), "didChange should enqueue (version 2)");
  Expect(client.DidChange(uri, "third"), "didChange should enqueue (version 3)");
  Expect(client.TrackedDocumentVersion(uri) == 3, "the document should be tracked at version 3");
  Expect(client.DidClose(uri), "didClose should enqueue");
  Expect(!client.TrackedDocumentVersion(uri).has_value(),
         "a closed document is no longer tracked as open");

  Expect(client.DidOpen(uri, "python", "reopened"), "the reopen should enqueue");
  Expect(client.TrackedDocumentVersion(uri) == 4,
         "a reopen must resume above the version the document retired at, not restart at 1");

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < deadline &&
         std::find(received.begin(), received.end(), "fresh-after-reopen") == received.end()) {
    client.DrainCallbacks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  client.DrainCallbacks();
  Expect(std::find(received.begin(), received.end(), "fresh-after-reopen") != received.end(),
         "the reopened document's own diagnostics must be delivered");
  Expect(std::find(received.begin(), received.end(), "stale-from-previous-open") == received.end(),
         "diagnostics computed for the previous open must not paint on the reopened buffer");
  client.Shutdown();
}

namespace {

std::string LspFrame(std::string_view body, bool crlf = true) {
  const std::string eol = crlf ? "\r\n" : "\n";
  return "Content-Length: " + std::to_string(body.size()) + eol + eol + std::string(body);
}

}

void TestLspClientRejectsChangeAndSaveForUnopenedDocument() {
  workspace::LspClient client;
  client.EnableTestStubMode();
  const std::string uri = "file:///tmp/never-opened.py";
  Expect(!client.DidChange(uri, "x"), "didChange for an unopened document is rejected");
  Expect(!client.DidSave(uri, [] { return std::string{}; }), "didSave for an unopened document is rejected");

  Expect(client.DidOpen(uri, "python", "x"), "didOpen enqueues");
  Expect(client.DidChange(uri, "y"), "didChange after didOpen is accepted");
  Expect(client.DidSave(uri, [] { return std::string{}; }), "didSave after didOpen is accepted");
}

void TestLspClientDidOpenCloseCommitAfterSuccess() {
  workspace::LspClient client;
  const std::string open_uri = "file:///tmp/commit-after-success.py";

  Expect(client.DidOpen(open_uri, "python", "hello"), "first didOpen enqueues");
  Expect(client.HasOpenDocument(open_uri), "the document is marked open after didOpen");

  bool reached_cap = false;
  for (int i = 0; i < 200000; ++i) {
    if (!client.DidOpen(open_uri, "python", "hello")) {
      reached_cap = true;
      break;
    }
  }
  Expect(reached_cap, "the deferred outbound queue reaches its OOM backstop cap");

  const std::string other_uri = "file:///tmp/never-delivered.py";
  Expect(!client.DidOpen(other_uri, "python", "x"),
         "didOpen is rejected once the outbound queue is full");
  Expect(!client.HasOpenDocument(other_uri),
         "a rejected didOpen must not leave the document marked open");

  Expect(!client.DidClose(open_uri),
         "didClose is rejected once the outbound queue is full");
  Expect(client.HasOpenDocument(open_uri),
         "a rejected didClose must not erase the open-document state");
}

void TestLspManagerReRegistrationDropsStaleAliases() {
  workspace::LspManager manager;
  manager.RegisterServer({"cpp", "c"}, platform::SharedLocalProcessLauncher(), {"true"}, "file:///tmp", {},
                         false);
  Expect(manager.HasServer("cpp"), "the C++ server registers under its primary id");
  Expect(manager.HasServer("c"), "the secondary language id also resolves");

  manager.RegisterServer({"cpp"}, platform::SharedLocalProcessLauncher(), {"true"}, "file:///tmp", {},
                         false);
  Expect(manager.HasServer("cpp"), "the C++ server still resolves under cpp");
  Expect(!manager.HasServer("c"),
         "the dropped language id must no longer resolve after re-registration");
}

void TestJsonRpcMessageFramerSplitFrameAcrossChunks() {
  workspace::JsonRpcMessageFramer framer;
  const std::string frame = LspFrame(R"({"jsonrpc":"2.0","method":"a"})");
  const std::size_t split = frame.size() / 2;
  framer.Append(std::string_view(frame).substr(0, split));
  Expect(!framer.Next().has_value(), "a partial frame yields no message");
  framer.Append(std::string_view(frame).substr(split));
  auto msg = framer.Next();
  Expect(msg.has_value(), "the completed frame yields a message");
  Expect(msg->HasKey("method") && (*msg)["method"].AsString() == "a", "method field parses");
  Expect(!framer.Next().has_value(), "no trailing message remains");
}

void TestJsonRpcMessageFramerMultipleFramesInOneChunk() {
  workspace::JsonRpcMessageFramer framer;
  framer.Append(LspFrame(R"({"method":"one"})") + LspFrame(R"({"method":"two"})"));
  auto a = framer.Next();
  auto b = framer.Next();
  Expect(a.has_value() && (*a)["method"].AsString() == "one", "first coalesced frame parses");
  Expect(b.has_value() && (*b)["method"].AsString() == "two", "second coalesced frame parses");
  Expect(!framer.Next().has_value(), "only two frames were present");
}

void TestJsonRpcMessageFramerBareNewlineHeaders() {
  workspace::JsonRpcMessageFramer framer;
  framer.Append(LspFrame(R"({"method":"lf"})", false));
  auto msg = framer.Next();
  Expect(msg.has_value() && (*msg)["method"].AsString() == "lf",
         "bare-\\n headers (no \\r) still frame a message");
}

void TestJsonRpcMessageFramerToleratesHeaderCasingAndSpacing() {
  const std::string body = R"({"method":"tolerant"})";
  const auto expect_frames = [&](const std::string& header) {
    workspace::JsonRpcMessageFramer framer;
    framer.Append(header + std::to_string(body.size()) + "\r\n\r\n" + body);
    auto msg = framer.Next();
    Expect(msg.has_value() && (*msg)["method"].AsString() == "tolerant",
           "header variant should frame the message: " + header);
  };
  expect_frames("content-length: ");
  expect_frames("CONTENT-LENGTH: ");
  expect_frames("Content-Length:");
  expect_frames("Content-Length:   ");
  expect_frames("Content-Length \t: ");
}

void TestJsonRpcMessageFramerMalformedLengthResyncs() {
  workspace::JsonRpcMessageFramer framer;
  framer.Append("Content-Length: notanumber\r\n\r\n" + LspFrame(R"({"method":"ok"})"));
  std::optional<util::JsonValue> got;
  for (int i = 0; i < 8 && !got.has_value(); ++i) {
    got = framer.Next();
  }
  Expect(got.has_value() && (*got)["method"].AsString() == "ok",
         "a malformed Content-Length header is dropped and the stream resyncs to the next frame");
}

void TestJsonRpcMessageFramerOversizedFrameSkips() {
  workspace::JsonRpcMessageFramer framer;
  const std::size_t oversized = 64ull * 1024 * 1024 + 1;
  framer.Append("Content-Length: " + std::to_string(oversized) + "\r\n\r\n");
  Expect(!framer.Next().has_value(), "an oversized header frames no message");
  Expect(framer.skip_body_bytes == oversized, "the oversized body is queued for skipping whole");
  framer.Append(std::string(1000, 'x'));
  Expect(!framer.Next().has_value(), "skipped body bytes never frame a message");
  Expect(framer.skip_body_bytes == oversized - 1000, "the skip counter decrements as body drains");
  Expect(framer.BufferedBytes() == 0, "drained skip bytes leave the buffer empty");
}

void TestJsonRpcMessageFramerOversizedFrameSplitOnHeaderNewlineDoesNotDesync() {
  workspace::JsonRpcMessageFramer framer;
  const std::size_t oversized = 64ull * 1024 * 1024 + 1;
  framer.Append("Content-Length: " + std::to_string(oversized) + "\r\n");
  Expect(!framer.Next().has_value(), "an incomplete header block frames no message");
  Expect(framer.skip_body_bytes == 0,
         "the skip must NOT be committed before the header terminator is seen");
  Expect(framer.BufferedBytes() > 0,
         "the header line must stay buffered until the block terminates");
  framer.Append("\r\n");
  Expect(!framer.Next().has_value(), "the oversized frame still frames no message");
  Expect(framer.skip_body_bytes == oversized,
         "the whole body is queued for skipping once the header block terminates");
  Expect(framer.BufferedBytes() == 0,
         "the header block (and only it) is consumed before the body drain begins");
}

void TestWorkspaceLspClientDidChangePreservesOrderAndPayload() {
  TemporaryDirectory temp_dir;
  const auto log_path = temp_dir.path() / "didchange.log";
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(server_path, std::string(R"py(import json
import pathlib
import sys

log_path = pathlib.Path(sys.argv[1])

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({"jsonrpc": "2.0", "id": msg["id"],
                       "result": {"capabilities": {"textDocumentSync": 1}}})
    elif method == "textDocument/didChange":
        version = msg["params"]["textDocument"]["version"]
        text = msg["params"]["contentChanges"][0]["text"]
        with log_path.open("a", encoding="utf-8") as handle:
            handle.write(f"{version}:{len(text)}:{text[:24]}\n")
            handle.flush()
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));

  LspClient client;
  const bool started = client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string(), log_path.string()},
                                    "file:///tmp", "python");
  Expect(started, "didChange order fixture should start");

  Expect(client.DidOpen("file:///tmp/s.py", "python", ""), "didOpen should enqueue");

  constexpr int kChanges = 6;
  std::vector<std::string> texts;
  for (int i = 1; i <= kChanges; ++i) {
    texts.push_back("CHANGE_" + std::to_string(i) + "_" + std::string(2000, 'x'));
    Expect(client.DidChange("file:///tmp/s.py", texts.back()), "didChange should enqueue");
  }

  std::string expected;
  for (int i = 0; i < kChanges; ++i) {
    expected += std::to_string(i + 2) + ":" + std::to_string(texts[static_cast<std::size_t>(i)].size()) +
                ":" + texts[static_cast<std::size_t>(i)].substr(0, 24) + "\n";
  }

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  std::string contents;
  while (std::chrono::steady_clock::now() < deadline) {
    if (std::filesystem::exists(log_path)) {
      contents = ReadFile(log_path);
      const auto newlines = static_cast<std::size_t>(std::count(contents.begin(), contents.end(), '\n'));
      if (newlines >= static_cast<std::size_t>(kChanges)) {
        break;
      }
    }
    if (!client.IsRunning()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  Expect(contents == expected,
         "didChange order + full payload must survive deferred serialization");
  client.Shutdown();
}

void TestWorkspaceLspClientCompletionParsesJsonResult() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(server_path, std::string(R"py(import json
import sys

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({"jsonrpc": "2.0", "id": msg["id"],
                       "result": {"capabilities": {"completionProvider": {}}}})
    elif method == "textDocument/completion":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": {"items": [
            {"label": "alpha", "detail": "int", "insertText": "alpha", "kind": 6, "insertTextMode": 1},
            {"label": "beta", "textEdit": {
                "range": {"start": {"line": 1, "character": 2},
                          "end": {"line": 1, "character": 5}},
                "newText": "beta_x"},
             "additionalTextEdits": [{
                "range": {"start": {"line": 0, "character": 0},
                          "end": {"line": 0, "character": 0}},
                "newText": "import beta\n"}]},
            {"label": "remove it", "insertText": "unused", "textEdit": {
                "range": {"start": {"line": 1, "character": 2},
                          "end": {"line": 1, "character": 5}},
                "newText": ""}},
            {"label": "zeta", "insertText": ""},
        ]}})
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));

  LspClient client;
  const bool started =
      client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp", "python");
  Expect(started, "completion fixture should start");

  std::optional<std::vector<LspClient::CompletionItem>> received;
  client.RequestCompletionAsync("file:///tmp/s.py", LspClient::Position{0, 0}, [&](auto list) {
    if (list.has_value()) received = std::move(list->items);
  });

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline && !received.has_value()) {
    client.DrainCallbacks();
    if (!client.IsRunning()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  Expect(received.has_value(), "completion result should be delivered");
  Expect(received->size() == 4, "every completion item should parse");
  Expect((*received)[0].label == "alpha" && (*received)[0].insert_text == "alpha" &&
             (*received)[0].detail == "int",
         "plain item fields parse (moved out of the JSON)");
  Expect((*received)[1].label == "beta" && (*received)[1].insert_text == "beta_x",
         "textEdit.newText wins over insertText and is moved out");
  Expect((*received)[1].replace_range.has_value() &&
             (*received)[1].replace_range->start.character == 2 &&
             (*received)[1].replace_range->end.character == 5,
         "textEdit.range becomes the authoritative replace range");
  Expect((*received)[0].additional_text_edits.empty(), "no additionalTextEdits parses as none");
  Expect((*received)[0].keeps_own_indentation && !(*received)[1].keeps_own_indentation,
         "insertTextMode asIs keeps the text as the server wrote it, no mode indents it");
  Expect((*received)[1].additional_text_edits.size() == 1 &&
             (*received)[1].additional_text_edits[0].first.start.line == 0 &&
             (*received)[1].additional_text_edits[0].second == "import beta\n",
         "additionalTextEdits parse with their range and text");
  Expect((*received)[2].label == "remove it" && (*received)[2].insert_text.empty(),
         "an empty textEdit.newText deletes its range, it does not insert " + (*received)[2].insert_text);
  Expect((*received)[3].insert_text == "zeta", "an item that says nothing of its text inserts its label");
  client.Shutdown();
}

void TestWorkspaceLspClientAcceptsFloatEchoedResponseId() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "float-id-server.py";
  WriteFile(server_path, std::string(R"py(import json
import sys

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        # Echo the id as a float on the init handshake AND on feature responses, so
        # both the init-response gate and the steady-state dispatch gate are exercised.
        write_message({"jsonrpc": "2.0", "id": float(msg["id"]),
                       "result": {"capabilities": {"completionProvider": {}}}})
    elif method == "textDocument/completion":
        write_message({"jsonrpc": "2.0", "id": float(msg["id"]),
                       "result": {"items": [{"label": "gamma", "insertText": "gamma"}]}})
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": float(msg["id"]), "result": None})
    elif method == "exit":
        break
)py"));

  LspClient client;
  const bool started =
      client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp", "python");
  Expect(started, "float-id fixture should start");

  std::optional<std::vector<LspClient::CompletionItem>> received;
  client.RequestCompletionAsync("file:///tmp/s.py", LspClient::Position{0, 0}, [&](auto list) {
    if (list.has_value()) received = std::move(list->items);
  });

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline && !received.has_value()) {
    client.DrainCallbacks();
    if (!client.IsRunning()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  Expect(received.has_value(),
         "a completion response with a float-echoed id must still be delivered");
  Expect(received.has_value() && received->size() == 1 && (*received)[0].label == "gamma",
         "the float-id response body parses normally");
  client.Shutdown();
}

void TestWorkspaceLspClientInitFailureFailsPendingRequest() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "stall-server.py";
  WriteFile(server_path, std::string(R"py(import sys
import time

content_length = None
while True:
    line = sys.stdin.buffer.readline()
    if not line:
        break
    if line in (b"\r\n", b"\n"):
        break
    if line.lower().startswith(b"content-length:"):
        content_length = int(line.split(b":", 1)[1].strip())
if content_length:
    sys.stdin.buffer.read(content_length)
time.sleep(0.3)
)py"));

  LspClient client;
  const bool started = client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp", "python");
  Expect(started, "init-failure fixture should start");

  std::atomic<bool> hover_called{false};
  std::atomic<int> hover_outcome{-1};
  std::atomic<bool> hover_answered{true};
  client.RequestHoverAsync("file:///tmp/a.py", LspClient::Position{0, 0},
                           [&](LspResult<util::JsonValue> r) {
                             hover_outcome.store(static_cast<int>(r.outcome),
                                                 std::memory_order_release);
                             hover_answered.store(r.answered(), std::memory_order_release);
                             hover_called.store(true, std::memory_order_release);
                           });

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::chrono::steady_clock::now() < deadline &&
         !hover_called.load(std::memory_order_acquire)) {
    client.DrainCallbacks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  client.DrainCallbacks();
  Expect(!client.IsInitialized(), "init should have failed (server never responded)");
  Expect(hover_called.load(std::memory_order_acquire),
         "a request registered during a failed init must have its callback failed, not dropped");
  Expect(hover_outcome.load(std::memory_order_acquire) ==
             static_cast<int>(LspRequestOutcome::kUnavailable),
         "a failed-init pending request reports the Unavailable outcome");
  Expect(!hover_answered.load(std::memory_order_acquire),
         "an unavailable request is not an authoritative answer");
  client.Shutdown();
}

constexpr const char* kOutcomeFixtureServer = R"py(import json
import sys

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": {"capabilities": {
            "hoverProvider": True, "definitionProvider": True,
            "signatureHelpProvider": {}}}})
    elif method == "textDocument/hover":
        pass  # deliberately never answer -> the client's deadline sweep must fire
    elif method == "textDocument/signatureHelp":
        write_message({"jsonrpc": "2.0", "id": msg["id"],
                       "error": {"code": -32603, "message": "boom"}})
    elif method == "textDocument/definition":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": []})
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py";

template <typename Request>
void PumpUntilOutcomeDelivered(LspClient& client, const std::atomic<bool>& done,
                              std::chrono::milliseconds budget) {
  const auto deadline = std::chrono::steady_clock::now() + budget;
  while (std::chrono::steady_clock::now() < deadline && !done.load(std::memory_order_acquire)) {
    client.DrainCallbacks();
    if (!client.IsRunning()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  client.DrainCallbacks();
}

void TestWorkspaceLspClientTimeoutReportsTimeoutOutcome() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "silent-hover.py";
  WriteFile(server_path, std::string(kOutcomeFixtureServer));

  LspClient client;
  client.SetRequestTimeoutForTesting(std::chrono::milliseconds(150));
  Expect(client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp", "python"),
         "outcome fixture should start");

  std::atomic<bool> done{false};
  std::atomic<int> outcome{-1};
  std::atomic<bool> answered{true};
  client.RequestHoverAsync("file:///tmp/a.py", LspClient::Position{0, 0},
                           [&](LspResult<util::JsonValue> r) {
                             outcome.store(static_cast<int>(r.outcome), std::memory_order_release);
                             answered.store(r.answered(), std::memory_order_release);
                             done.store(true, std::memory_order_release);
                           });
  PumpUntilOutcomeDelivered<int>(client, done, std::chrono::seconds(5));

  Expect(done.load(std::memory_order_acquire), "the silent hover request must be resolved, not stranded");
  Expect(outcome.load(std::memory_order_acquire) == static_cast<int>(LspRequestOutcome::kTimeout),
         "a request the server never answers reports the Timeout outcome");
  Expect(!answered.load(std::memory_order_acquire),
         "a timed-out request is not an authoritative empty answer");
  client.Shutdown();
}

void TestWorkspaceLspClientOutcomeTaxonomy() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "outcome.py";
  WriteFile(server_path, std::string(kOutcomeFixtureServer));

  LspClient client;
  Expect(client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string()}, "file:///tmp", "python"),
         "outcome fixture should start");

  std::atomic<bool> sig_done{false};
  std::atomic<int> sig_outcome{-1};
  std::atomic<bool> sig_answered{true};
  client.RequestSignatureHelpAsync("file:///tmp/a.py", LspClient::Position{0, 0},
                                   [&](LspResult<LspClient::SignatureHelp> r) {
                                     sig_outcome.store(static_cast<int>(r.outcome),
                                                       std::memory_order_release);
                                     sig_answered.store(r.answered(), std::memory_order_release);
                                     sig_done.store(true, std::memory_order_release);
                                   });
  PumpUntilOutcomeDelivered<int>(client, sig_done, std::chrono::seconds(5));
  Expect(sig_outcome.load(std::memory_order_acquire) ==
             static_cast<int>(LspRequestOutcome::kProtocolError),
         "a server error response reports the ProtocolError outcome");
  Expect(!sig_answered.load(std::memory_order_acquire),
         "a protocol error is not an authoritative answer");

  std::atomic<bool> def_done{false};
  std::atomic<bool> def_answered{false};
  std::atomic<bool> def_empty{false};
  client.RequestGoToDefinitionAsync("file:///tmp/a.py", LspClient::Position{0, 0},
                                    [&](LspResult<std::vector<LspClient::Location>> r) {
                                      def_answered.store(r.answered(), std::memory_order_release);
                                      def_empty.store(r.has_value() && r->empty(),
                                                      std::memory_order_release);
                                      def_done.store(true, std::memory_order_release);
                                    });
  PumpUntilOutcomeDelivered<int>(client, def_done, std::chrono::seconds(5));
  Expect(def_answered.load(std::memory_order_acquire),
         "an authoritative empty [] result is answered (not a transport failure)");
  Expect(def_empty.load(std::memory_order_acquire),
         "the empty result carries a present-but-empty location list");
  client.Shutdown();
}

void TestLspCompletionSortsByServerRank() {
  const auto make = [](std::string label, std::string sort_text, int kind = 1) {
    LspClient::CompletionItem item;
    item.label = std::move(label);
    item.sort_text = std::move(sort_text);
    item.kind = kind;
    return item;
  };
  const auto labels = [](const std::vector<LspClient::CompletionItem>& items) {
    std::string joined;
    for (const auto& item : items) {
      if (!joined.empty()) joined += ",";
      joined += item.label;
    }
    return joined;
  };

  std::vector<LspClient::CompletionItem> items = {
      make("zebra", "00"), make("apple", "01"), make("mango", "02")};
  LspClient::SortCompletionItemsByServerRank(items);
  Expect(labels(items) == "zebra,apple,mango", "sortText must outrank array and label order");

  items = {make("upper", "B1"), make("lower", "a1"), make("mid", "A2")};
  LspClient::SortCompletionItemsByServerRank(items);
  Expect(labels(items) == "lower,mid,upper", "sortText comparison is case-insensitive");

  items = {make("delta", ""), make("bravo", ""), make("alpha", "")};
  LspClient::SortCompletionItemsByServerRank(items);
  Expect(labels(items) == "alpha,bravo,delta", "missing sortText falls back to label order");

  items = {make("alpha", "zz"), make("bravo", ""), make("charlie", "aa")};
  LspClient::SortCompletionItemsByServerRank(items);
  Expect(labels(items) == "charlie,bravo,alpha", "an item without sortText ranks by its label among those with one");

  items = {make("same", "10", 3), make("same", "10", 3), make("other", "10", 3)};
  items[0].detail = "first";
  items[1].detail = "second";
  LspClient::SortCompletionItemsByServerRank(items);
  Expect(items[0].label == "other", "label breaks a sortText tie");
  Expect(items[1].detail == "first" && items[2].detail == "second",
         "a full tie preserves the server's array order");

  items = {make("dup", "10", 7), make("dup", "10", 2)};
  LspClient::SortCompletionItemsByServerRank(items);
  Expect(items[0].kind == 2 && items[1].kind == 7, "kind is the final tie-break");
}

void TestWorkspaceLspClientAnswersEveryRequestOnceWhateverOrderTheServerReplies() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "server.py";
  WriteFile(server_path, std::string(R"py(import json
import random
import sys
import threading
import time

rng = random.Random(int(sys.argv[1]))
pending = []
lock = threading.Lock()

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    return json.loads(body.decode("utf-8")) if body else None

def write_message(message):
    data = json.dumps(message).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()

def late_answers():
    while True:
        time.sleep(0.03)
        with lock:
            flush_some(everything=True)

def answer(msg):
    method = msg["method"]
    if method == "textDocument/hover":
        result = {"contents": {"kind": "plaintext", "value": "hover " + str(msg["id"])}}
    elif method == "textDocument/completion":
        result = {"isIncomplete": False, "items": [{"label": "item" + str(msg["id"])}]}
    else:
        result = [{"uri": msg["params"]["textDocument"]["uri"],
                   "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 1}}}]
    write_message({"jsonrpc": "2.0", "id": msg["id"], "result": result})
    if rng.random() < 0.1:
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": result})

def flush_some(everything=False):
    rng.shuffle(pending)
    take = len(pending) if everything else rng.randint(0, len(pending))
    for _ in range(take):
        if rng.random() < 0.2:
            time.sleep(rng.random() * 0.02)
        answer(pending.pop())

threading.Thread(target=late_answers, daemon=True).start()
version = 0
while True:
    msg = read_message()
    if msg is None:
        break
    lock.acquire()
    method = msg.get("method")
    if method == "initialize":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": {"capabilities": {
            "textDocumentSync": 1, "hoverProvider": True, "definitionProvider": True,
            "completionProvider": {"triggerCharacters": ["."]}}}})
    elif method == "textDocument/didChange":
        version = msg["params"]["textDocument"].get("version", version)
        uri = msg["params"]["textDocument"]["uri"]
        stale = max(0, version - rng.randint(0, 3))
        write_message({"jsonrpc": "2.0", "method": "textDocument/publishDiagnostics", "params": {
            "uri": uri, "version": stale, "diagnostics": [{"range": {"start": {"line": 0, "character": 0},
            "end": {"line": 0, "character": 1}}, "message": "stale " + str(stale), "severity": 1}]}})
        if rng.random() < 0.1:
            write_message({"jsonrpc": "2.0", "id": 900000 + version, "result": None})
        flush_some()
    elif method in ("textDocument/hover", "textDocument/completion", "textDocument/definition"):
        pending.append(msg)
        flush_some()
    elif method == "shutdown":
        flush_some(everything=True)
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
    elif "id" in msg and "method" in msg:
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    if method not in ("shutdown", "exit") and rng.random() < 0.3:
        flush_some(everything=True)
    lock.release()
)py"));
  for (const int seed : {1, 2, 3, 4}) {
    LspClient client;
    Expect(client.Start(platform::SharedLocalProcessLauncher(), {"python3", server_path.string(), std::to_string(seed)},
                        "file:///tmp", "cpp"),
           "the scripted server starts");
    Expect(WaitUntil([&] { return client.IsInitialized(); }, std::chrono::seconds(5)), "the server initializes");
    const std::string uri = "file:///tmp/seq.cpp";
    std::string text = "int main() { return 0; }\n";
    Expect(client.DidOpen(uri, "cpp", text), "the document opens");
    std::vector<int> answers;
    std::size_t issued = 0;
    std::uint64_t state = static_cast<std::uint64_t>(seed) * 6364136223846793005ull + 1442695040888963407ull;
    const auto next = [&state](std::uint64_t bound) {
      state = state * 6364136223846793005ull + 1442695040888963407ull;
      return (state >> 33) % bound;
    };
    for (int step = 0; step < 150; ++step) {
      const std::uint64_t pick = next(4);
      const LspClient::Position position{0, static_cast<int>(next(10))};
      if (pick == 0) {
        text.insert(text.size() - 1, std::string(1, static_cast<char>('a' + next(26))));
        (void)client.DidChange(uri, text);
        continue;
      }
      const std::size_t slot = issued++;
      answers.push_back(0);
      if (pick == 1) {
        client.RequestHoverAsync(uri, position, [&answers, slot](auto) { ++answers[slot]; });
      } else if (pick == 2) {
        client.RequestCompletionAsync(uri, position, [&answers, slot](auto) { ++answers[slot]; });
      } else {
        client.RequestGoToDefinitionAsync(uri, position, [&answers, slot](auto) { ++answers[slot]; });
      }
      client.DrainCallbacks();
    }
    const bool settled = WaitUntil(
        [&] {
          client.DrainCallbacks();
          return std::all_of(answers.begin(), answers.end(), [](int count) { return count >= 1; });
        },
        std::chrono::seconds(30), std::chrono::milliseconds(5));
    client.DrainCallbacks();
    std::size_t unanswered = 0;
    std::size_t twice = 0;
    for (const int count : answers) {
      unanswered += count == 0 ? 1 : 0;
      twice += count > 1 ? 1 : 0;
    }
    Expect(settled && unanswered == 0, "seed " + std::to_string(seed) + ": every request is answered, " +
                                           std::to_string(unanswered) + " of " + std::to_string(issued) + " were not");
    Expect(twice == 0, "seed " + std::to_string(seed) + ": no request is answered twice, " + std::to_string(twice) +
                           " were (the server repeats some replies)");
    Expect(client.IsRunning(), "seed " + std::to_string(seed) + ": the client survives stale versions and stray ids");
    client.Shutdown();
  }
}

void RegisterWorkspaceLspClientTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WorkspaceLspClient/NamesItsProcessOnlyToAServerOnThisMachine",
          TestWorkspaceLspClientNamesItsProcessOnlyToAServerOnThisMachine);
  AddTest(tests, "WorkspaceLspClient/SendsInvalidUtf8AsValidJson",
          TestWorkspaceLspClientSendsInvalidUtf8AsValidJson);
  AddTest(tests, "WorkspaceLspClient/DeclaresPublishDiagnostics",
          TestWorkspaceLspClientDeclaresPublishDiagnostics);
  AddTest(tests, "WorkspaceLspClient/ListsTheSemanticTokenTypesItColours",
          TestWorkspaceLspClientListsTheSemanticTokenTypesItColours);
  AddTest(tests, "WorkspaceLspClient/AnswersWhichFoldersAreOpen", TestWorkspaceLspClientAnswersWhichFoldersAreOpen);
  AddTest(tests, "WorkspaceLspManager/AnswersTheRequestsOfAServerThatDied",
          TestWorkspaceLspManagerAnswersTheRequestsOfAServerThatDied);
  AddTest(tests, "WorkspaceLspManager/ServerStartBudgetComesBackWithTime", TestServerStartBudgetComesBackWithTime);
  AddTest(tests, "WorkspaceLspManager/StopsStartingAServerThatKeepsFailing",
          TestWorkspaceLspManagerStopsStartingAServerThatKeepsFailing);
  AddTest(tests, "WorkspaceLspManager/ReportsAServerThatDiesAtStartup",
          TestWorkspaceLspManagerReportsAServerThatDiesAtStartup);
  AddTest(tests, "WorkspaceLspClient/TimeoutReportsTimeoutOutcome",
          TestWorkspaceLspClientTimeoutReportsTimeoutOutcome);
  AddTest(tests, "WorkspaceLspClient/OutcomeTaxonomy",
          TestWorkspaceLspClientOutcomeTaxonomy);
  AddTest(tests, "WorkspaceLspClient/InitFailureFailsPendingRequest",
          TestWorkspaceLspClientInitFailureFailsPendingRequest);
  AddTest(tests, "WorkspaceLspClient/AcceptsFloatEchoedResponseId",
          TestWorkspaceLspClientAcceptsFloatEchoedResponseId);
  AddTest(tests, "WorkspaceLspClient/DidChangePreservesOrderAndPayload",
          TestWorkspaceLspClientDidChangePreservesOrderAndPayload);
  AddTest(tests, "WorkspaceLspClient/OutboundByteBudgetRefusesOversized",
          TestWorkspaceLspClientOutboundByteBudgetRefusesOversized);
  AddTest(tests, "WorkspaceLspClient/CompletionParsesJsonResult",
          TestWorkspaceLspClientCompletionParsesJsonResult);
  AddTest(tests, "WorkspaceLspClient/FileUriEncodesSpecialCharsAndRoundTrips",
          TestFileUriEncodesSpecialCharsAndRoundTrips);
  AddTest(tests, "WorkspaceLspClient/SemanticTokensStubRoundTrip",
          TestWorkspaceLspClientSemanticTokensStubRoundTrip);
  AddTest(tests, "WorkspaceLspClient/InlayHintStubRoundTrip",
          TestWorkspaceLspClientInlayHintStubRoundTrip);
  AddTest(tests, "WorkspaceLspClient/DocumentHighlightStubRoundTrip",
          TestWorkspaceLspClientDocumentHighlightStubRoundTrip);
  AddTest(tests, "WorkspaceLspClient/CapabilityGatedRequestsShortCircuit",
          TestWorkspaceLspClientCapabilityGatedRequestsShortCircuit);
  AddTest(tests, "WorkspaceLspClient/FormattingReturnsAllEdits",
          TestWorkspaceLspClientFormattingReturnsAllEdits);
  AddTest(tests, "WorkspaceLspClient/ShutdownDoesNotRaceInitialization",
          TestWorkspaceLspClientShutdownDoesNotRaceInitialization);
  AddTest(tests, "WorkspaceLspClient/ShutdownWaitsForGracefulExit",
          TestWorkspaceLspClientShutdownWaitsForGracefulExit);
  AddTest(tests, "WorkspaceLspClient/AServerThatClosedItsOutputIsEnded", TestAServerThatClosedItsOutputIsEnded);
  AddTest(tests, "WorkspaceLspClient/BeginShutdownDoesNotBlockGracefulExit",
          TestWorkspaceLspClientBeginShutdownDoesNotBlockGracefulExit);
  AddTest(tests, "WorkspaceLspClient/ShutdownClosesStdinAfterExitNotification",
          TestWorkspaceLspClientShutdownClosesStdinAfterExitNotification);
  AddTest(tests, "WorkspaceLspClient/BeginShutdownCancelsPreInitServerImmediately",
          TestWorkspaceLspClientBeginShutdownCancelsPreInitServerImmediately);
  AddTest(tests, "WorkspaceLspClient/ShutdownAnswersTheRequestsStillPending",
          TestWorkspaceLspClientShutdownAnswersTheRequestsStillPending);
  AddTest(tests, "WorkspaceLspClient/ReadinessSnapshotTracksProgress",
          TestWorkspaceLspClientReadinessSnapshotTracksProgress);
  AddTest(tests, "WorkspaceLspClient/DidOpenQueuedBeforeInitializeStillDeliversFullText",
          TestWorkspaceLspClientDidOpenQueuedBeforeInitializeStillDeliversFullText);
  AddTest(tests, "WorkspaceLspClient/WritesALargeMessageInLinearTime",
          TestWorkspaceLspClientWritesALargeMessageInLinearTime);
  AddTest(tests, "WorkspaceLspClient/CapturesNegotiatedPositionEncoding",
          TestWorkspaceLspClientCapturesNegotiatedPositionEncoding);
  AddTest(tests, "WorkspaceLspClient/AnswersEveryRequestOnceWhateverOrderTheServerReplies",
          TestWorkspaceLspClientAnswersEveryRequestOnceWhateverOrderTheServerReplies);
  AddTest(tests, "WorkspaceLspClient/AnswersServerRequestsAndAdvertisesEnablers",
          TestWorkspaceLspClientAnswersServerRequestsAndAdvertisesEnablers);
  AddTest(tests, "WorkspaceLspClient/LspManagerSharesOneSubprocessAcrossLanguageIds",
          TestLspManagerSharesOneSubprocessAcrossLanguageIds);
  AddTest(tests, "WorkspaceLspClient/LspManagerRestartsAServerWhoseSandboxChanged",
          TestLspManagerRestartsAServerWhoseSandboxChanged);
  AddTest(tests, "WorkspaceLspClient/LspManagerGivesALanguageBackWhenItsServerIsRemoved",
          TestLspManagerGivesALanguageBackWhenItsServerIsRemoved);
  AddTest(tests, "WorkspaceLspClient/LspManagerDeliversTheLastAnswersOfARemovedServer",
          TestLspManagerDeliversTheLastAnswersOfARemovedServer);
  AddTest(tests, "WorkspaceLspClient/SkipsOversizedFrameAndResyncs",
          TestWorkspaceLspClientSkipsOversizedFrameAndResyncs);
  AddTest(tests, "WorkspaceLspClient/DispatchesPreInitializeFrames",
          TestWorkspaceLspClientDispatchesPreInitializeFrames);
  AddTest(tests, "WorkspaceLspClient/InitializeErrorKeepsTheServersMessage",
          TestWorkspaceLspClientInitializeErrorKeepsTheServersMessage);
  AddTest(tests, "WorkspaceLspClient/PreInitializeNotificationFloodStillInitializes",
          TestWorkspaceLspClientPreInitializeNotificationFloodStillInitializes);
  AddTest(tests, "WorkspaceLspClient/DropsStaleDiagnosticsVersion",
          TestWorkspaceLspClientDropsStaleDiagnosticsVersion);
  AddTest(tests, "WorkspaceLspClient/DropsStaleDiagnosticsFloatVersion",
          TestWorkspaceLspClientDropsStaleDiagnosticsFloatVersion);
  AddTest(tests, "WorkspaceLspClient/DropsDiagnosticsSupersededBeforeDelivery",
          TestWorkspaceLspClientDropsDiagnosticsSupersededBeforeDelivery);
  AddTest(tests, "WorkspaceLspClient/DropsDiagnosticsFromAPreviousOpen",
          TestWorkspaceLspClientDropsDiagnosticsFromAPreviousOpen);
  AddTest(tests, "WorkspaceLspClient/FramerSplitFrameAcrossChunks",
          TestJsonRpcMessageFramerSplitFrameAcrossChunks);
  AddTest(tests, "WorkspaceLspClient/FramerMultipleFramesInOneChunk",
          TestJsonRpcMessageFramerMultipleFramesInOneChunk);
  AddTest(tests, "WorkspaceLspClient/FramerBareNewlineHeaders",
          TestJsonRpcMessageFramerBareNewlineHeaders);
  AddTest(tests, "WorkspaceLspClient/FramerMalformedLengthResyncs",
          TestJsonRpcMessageFramerMalformedLengthResyncs);
  AddTest(tests, "WorkspaceLspClient/FramerToleratesHeaderCasingAndSpacing",
          TestJsonRpcMessageFramerToleratesHeaderCasingAndSpacing);
  AddTest(tests, "WorkspaceLspClient/ManagerReRegistrationDropsStaleAliases",
          TestLspManagerReRegistrationDropsStaleAliases);
  AddTest(tests, "WorkspaceLspClient/RejectsChangeAndSaveForUnopenedDocument",
          TestLspClientRejectsChangeAndSaveForUnopenedDocument);
  AddTest(tests, "WorkspaceLspClient/DidOpenCloseCommitAfterSuccess",
          TestLspClientDidOpenCloseCommitAfterSuccess);
  AddTest(tests, "WorkspaceLspClient/FramerOversizedFrameSkips",
          TestJsonRpcMessageFramerOversizedFrameSkips);
  AddTest(tests, "WorkspaceLspClient/FramerOversizedFrameSplitOnHeaderNewlineDoesNotDesync",
          TestJsonRpcMessageFramerOversizedFrameSplitOnHeaderNewlineDoesNotDesync);
  AddTest(tests, "WorkspaceLspClient/CompletionSortsByServerRank",
          TestLspCompletionSortsByServerRank);
}

}

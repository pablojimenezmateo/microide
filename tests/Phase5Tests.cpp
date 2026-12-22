#include "TestSupport.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include "editor/TextViewport.h"
#include "workspace/lsp/WorkspaceLspClient.h"
#include "workspace/lsp/WorkspaceLspManager.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>
#include <vector>
#include "WorkspaceShellEventHelpers.h"
#include "support/ProjectSearchWait.h"

namespace microide::tests {
namespace {

using microide::workspace::WorkspaceShell;
using WorkspaceShellTestAccess = microide::workspace::WorkspaceShell::TestAccess;

template <typename Predicate>
bool WaitForLspCondition(WorkspaceShell& shell, Predicate&& ready, int timeout_ms = 2000) {
  return WaitUntil([&ready]() { return ready(); },
                   std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 0),
                   std::chrono::milliseconds(1),
                   [&shell]() { WorkspaceShellTestAccess::ConsumeLspCallbacks(shell); });
}

void TestPhase5EmptyAnswersPostAMessageAndOpenNothing() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "empty-answers";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "Task runs once\n");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 2);
  const auto message = [&] {
    WorkspaceShellTestAccess::RefreshStatusBar(shell);
    return WorkspaceShellTestAccess::StatusBarSegmentText(shell, microide::workspace::StatusBarSegmentId::Message);
  };
  const std::size_t panel_tabs = WorkspaceShellTestAccess::BottomPanelTabDisplayTitles(shell).size();
  for (const auto& [command, expected] : {std::pair<std::string, std::string>{"completion", "No completions"},
                                          {"code-actions", "No code actions"},
                                          {"find-references", "No references to Task"}}) {
    WorkspaceShellTestAccess::PostStatusMessage(shell, "", microide::workspace::StatusTone::Default, 0);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, command), command + " is accepted");
    Expect(WaitForLspCondition(shell, [&] { return message() == expected; }),
           command + ": the empty answer is the status message '" + expected + "', not '" + message() + "'");
    Expect(!WorkspaceShellTestAccess::OverlayVisible(shell), command + ": no popup opens");
  }
  const std::vector<std::string> titles = WorkspaceShellTestAccess::BottomPanelTabDisplayTitles(shell);
  std::string shown;
  for (const std::string& title : titles) {
    shown += " [" + title + "]";
  }
  const auto* references = WorkspaceShellTestAccess::OutputChannelEntries(shell, "lsp.references");
  Expect(titles.size() == panel_tabs && (references == nullptr || references->empty()),
         "no LSP References tab or channel is created for no references:" + shown + " entries " +
             std::to_string(references == nullptr ? 0 : references->size()));
}

void TestPhase3CommandSurfaceDrivesCompletionTasksAndTests() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path plugins_root = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "README.md";
  WriteFile(source, "alpha\n");

  WritePluginInit(
      plugins_root, "phase-runtime",
      R"lua(local ide = require("microide")
return ide.plugin({
  id = "phase-runtime",
  setup = function(ctx)
    ctx.commands.add("phase-runtime.echo", function(ctx, args)
      ctx.log("code-action:" .. table.concat(args, ":"))
    end)

    ctx.completion.add({
      id = "markdown",
      language_id = "markdown",
      provide = function(buffer, position, trigger)
        return {
          {
            label = "ALPHA",
            detail = buffer.relative_path,
            documentation = "phase3",
            insert_text = "ALPHA()"
          }
        }
      end
    })

    ctx.code_actions.add({
      id = "markdown",
      language_id = "markdown",
      provide = function(buffer, range)
        return {
          {
            title = "Echo action",
            command = "phase-runtime.echo",
            arguments = { buffer.relative_path, tostring(range.start.line) }
          }
        }
      end
    })

  end
})
)lua");

  ScopedPluginConfigHomeEnv config_env(config_home);

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project_root, false, false),
         "phase3 command fixture should open the project");
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 5);

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "completion"),
         "completion command should execute");
  Expect(WorkspaceShellTestAccess::OverlayVisible(shell) &&
             WorkspaceShellTestAccess::ActiveOverlayMode(shell) ==
                 WorkspaceShell::OverlayMode::Completion,
         "completion command should open the completion overlay");
  Expect(WorkspaceShellTestAccess::CompletionSession(shell).items.size() == 1 &&
             WorkspaceShellTestAccess::CompletionSession(shell).items.front().insert_text ==
                 "ALPHA()",
         "completion command should populate overlay items from runtime providers");
  Expect(WorkspaceShellTestAccess::ApplySelectedCompletion(shell),
         "selected completion should apply through the shell");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).lines().front() == "ALPHA()",
         "applying the selected completion should edit the active buffer");

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "code-actions"),
         "code-actions command should execute");
  Expect(WorkspaceShellTestAccess::OverlayVisible(shell) &&
             WorkspaceShellTestAccess::ActiveOverlayMode(shell) ==
                 WorkspaceShell::OverlayMode::CodeActions,
         "code-actions command should open the action overlay");
  Expect(WorkspaceShellTestAccess::OverlayCaretAnchor(shell).has_value(),
         "code actions hang from the caret, like completion");
  Expect(WorkspaceShellTestAccess::ExecuteSelectedCodeAction(shell),
         "selected code action should execute");
  Expect(!WorkspaceShellTestAccess::PluginMessages(shell).empty() &&
             WorkspaceShellTestAccess::PluginMessages(shell).back() ==
                 "phase-runtime: code-action:README.md:1",
         "executing a code action from the overlay should dispatch the returned command");

}

void TestPhase5LspCommandsDriveDiagnosticsNavigationAndActions() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path plugins_root = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path server_path = project_root / "fake_lsp.py";
  const std::filesystem::path source = project_root / "README.md";
  const std::filesystem::path refs = project_root / "refs.md";
  WriteFile(source, "alpha\nusage\nafter\n");
  WriteFile(refs, "before-def\ndefinition\n\xf0\x9f\x98\x80x-after-def\n");
  WriteFile(
      server_path,
      R"py(#!/usr/bin/env python3
import json
import pathlib
import sys
from urllib.parse import quote, unquote

project_root = None

def write_message(payload):
    body = json.dumps(payload).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(body)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(body)
    sys.stdout.buffer.flush()

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        line = line.decode("utf-8").strip()
        if not line:
            break
        if line.startswith("Content-Length:"):
            content_length = int(line.split(":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

def file_uri(path):
    return "file://" + quote(str(path).replace("\\", "/"), safe="/-._~")

while True:
    msg = read_message()
    if msg is None:
      break
    method = msg.get("method")
    if method == "initialize":
        root_uri = msg.get("params", {}).get("rootUri", "")
        if root_uri.startswith("file://"):
            decoded_root = unquote(root_uri[len("file://"):])
            if len(decoded_root) >= 3 and decoded_root[0] == "/" and decoded_root[2] == ":":
                decoded_root = decoded_root[1:]
            project_root = pathlib.Path(decoded_root)
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {
                "capabilities": {
                    "textDocumentSync": 2,
                    "completionProvider": {},
                    "codeActionProvider": True,
                    "definitionProvider": True,
                    "typeDefinitionProvider": True,
                    "implementationProvider": True,
                    "declarationProvider": True,
                    "referencesProvider": True,
                    "workspaceSymbolProvider": True,
                }
            },
        })
    elif method == "initialized":
        pass
    elif method == "textDocument/didOpen":
        uri = msg["params"]["textDocument"]["uri"]
        write_message({
            "jsonrpc": "2.0",
            "method": "textDocument/publishDiagnostics",
            "params": {
                "uri": uri,
                "diagnostics": [
                    {
                        "range": {
                            "start": {"line": 0, "character": 0},
                            "end": {"line": 0, "character": 5},
                        },
                        "severity": 2,
                        "message": "LSP warning",
                    }
                ],
            },
        })
    elif method == "textDocument/completion":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": [
                {
                    # Matches the word at the caret (`alpha`): the list is
                    # filtered by the word being completed, as VS Code's is.
                    "label": "alpha-item",
                    "detail": "detail",
                    "documentation": "docs",
                    "insertText": "lsp_insert()",
                }
            ],
        })
    elif method == "textDocument/codeAction":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": [
                {
                    "title": "Echo action",
                    "command": {
                        "command": "phase5-lsp.echo",
                        "arguments": ["README.md", "action"]
                    }
                }
            ],
        })
    elif method == "textDocument/definition":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {
                "uri": file_uri(project_root / "refs.md"),
                "range": {
                    "start": {"line": 0, "character": 0},
                    "end": {"line": 0, "character": 10},
                },
            },
        })
    elif method == "textDocument/typeDefinition":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {
                "uri": file_uri(project_root / "refs.md"),
                "range": {
                    "start": {"line": 2, "character": 0},
                    "end": {"line": 2, "character": 9},
                },
            },
        })
    elif method == "textDocument/implementation":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": [
                {
                    "uri": file_uri(project_root / "refs.md"),
                    "range": {
                        "start": {"line": 1, "character": 0},
                        "end": {"line": 1, "character": 10},
                    },
                }
            ],
        })
    elif method == "textDocument/declaration":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {
                "uri": file_uri(project_root / "refs.md"),
                "range": {
                    "start": {"line": 0, "character": 3},
                    "end": {"line": 0, "character": 9},
                },
            },
        })
    elif method == "textDocument/references":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": [
                {
                    "uri": file_uri(project_root / "README.md"),
                    "range": {
                        "start": {"line": 1, "character": 0},
                        "end": {"line": 1, "character": 5},
                    },
                },
                {
                    "uri": file_uri(project_root / "refs.md"),
                    "range": {
                        "start": {"line": 1, "character": 0},
                        "end": {"line": 1, "character": 10},
                    },
                },
                {
                    "uri": file_uri(project_root / "refs.md"),
                    "range": {
                        "start": {"line": 2, "character": 2},
                        "end": {"line": 2, "character": 3},
                    },
                },
            ],
        })
    elif method == "workspace/symbol":
        query = msg.get("params", {}).get("query", "")
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": [
                {
                    "name": "Widget" + query,
                    "kind": 5,
                    "containerName": "ui",
                    "location": {
                        "uri": file_uri(project_root / "refs.md"),
                        "range": {
                            "start": {"line": 1, "character": 0},
                            "end": {"line": 1, "character": 10},
                        },
                    },
                }
            ],
        })
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py");

  WritePluginInit(
      plugins_root, "phase5-lsp",
      std::string(R"lua(local ide = require("microide")
return ide.plugin({
  id = "phase5-lsp",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.commands.add("phase5-lsp.echo", function(ctx, args)
      ctx.log("lsp-action:" .. table.concat(args, ":"))
    end)
    ctx.lsp.add({
      id = "markdown",
      language_id = "markdown",
      command = { "python3", ")lua") +
          server_path.generic_string() +
          std::string(R"lua(" }
    })
  end
})
)lua"));

  ScopedPluginConfigHomeEnv config_env(config_home);

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project_root, false, false),
         "phase5 lsp fixture should open the project");
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 5);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "find-references"),
         "find-references should execute before LSP initialization completes");
  Expect(
      WaitForLspCondition(shell, [&] {
        const auto* channel =
            WorkspaceShellTestAccess::OutputChannelEntries(shell, "lsp.references");
        return channel != nullptr &&
               std::find(channel->begin(), channel->end(), "README.md:2:1") != channel->end();
      }),
      "find-references should complete after asynchronous initialization and document open");
  Expect(
      WaitForLspCondition(shell, [&] {
        const auto* diagnostics = WorkspaceShellTestAccess::DiagnosticsForPath(shell, source);
        return diagnostics != nullptr && diagnostics->size() == 1;
      }),
      "didOpen diagnostics should flow into the host diagnostics store");

  const auto* diagnostics = WorkspaceShellTestAccess::DiagnosticsForPath(shell, source);
  Expect(diagnostics != nullptr && diagnostics->size() == 1 &&
             diagnostics->front().message == "LSP warning",
         "didOpen diagnostics should flow into the host diagnostics store");

  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 5);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "completion"),
         "completion should execute with an LSP-backed provider");
  Expect(
      WaitForLspCondition(shell, [&] {
        return !WorkspaceShellTestAccess::CompletionSession(shell).items.empty();
      }),
      "completion should populate overlay items from the language server");
  Expect(WorkspaceShellTestAccess::CompletionSession(shell).items.size() == 1 &&
             WorkspaceShellTestAccess::CompletionSession(shell).items.front().insert_text ==
                 "lsp_insert()",
         "completion should populate overlay items from the language server");
  Expect(WorkspaceShellTestAccess::ApplySelectedCompletion(shell),
         "LSP completion should apply through the existing completion overlay");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).lines().front() == "lsp_insert()",
         "applying an LSP completion should edit the active buffer");

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "code-actions"),
         "code-actions should execute with an LSP-backed provider");
  Expect(
      WaitForLspCondition(shell, [&] {
        return !WorkspaceShellTestAccess::CodeActionSession(shell).items.empty();
      }),
      "code actions should parse nested LSP command payloads");
  Expect(WorkspaceShellTestAccess::CodeActionSession(shell).items.size() == 1 &&
             WorkspaceShellTestAccess::CodeActionSession(shell).items.front().server_command ==
                 "phase5-lsp.echo",
         "code actions should parse nested LSP command payloads");
  Expect(WorkspaceShellTestAccess::ExecuteSelectedCodeAction(shell),
         "selected LSP code action should dispatch through the normal command surface");
  Expect(!WorkspaceShellTestAccess::PluginMessages(shell).empty() &&
             WorkspaceShellTestAccess::PluginMessages(shell).back() ==
                 "phase5-lsp: lsp-action:README.md:action",
         "executing an LSP code action should invoke the returned command");

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "find-references"),
         "find-references should execute");
  Expect(
      WaitForLspCondition(shell, [&] {
        const auto* channel =
            WorkspaceShellTestAccess::OutputChannelEntries(shell, "lsp.references");
        return channel != nullptr && !channel->empty();
      }),
      "find-references should publish host-owned output lines with local context");
  const auto* references_channel =
      WorkspaceShellTestAccess::OutputChannelEntries(shell, "lsp.references");
  Expect(references_channel != nullptr &&
             std::find(references_channel->begin(), references_channel->end(), "README.md:2:1") !=
                 references_channel->end() &&
             std::find(references_channel->begin(), references_channel->end(), "refs.md:2:1") !=
                 references_channel->end() &&
             std::find(references_channel->begin(), references_channel->end(), "refs.md:3:2") !=
                 references_channel->end() &&
             std::find(references_channel->begin(), references_channel->end(), "refs.md:3:3") ==
                 references_channel->end() &&
             std::find(references_channel->begin(), references_channel->end(), "") !=
                 references_channel->end() &&
             std::find(references_channel->begin(), references_channel->end(),
                       " > 2 | definition") != references_channel->end() &&
             std::find(references_channel->begin(), references_channel->end(),
                       " > 2 | usage") != references_channel->end(),
         "find-references should publish host-owned output lines with local context");

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "goto-definition"),
         "goto-definition should execute");
  Expect(
      WaitForLspCondition(shell, [&] {
        return WorkspaceShellTestAccess::ActiveEditor(shell).path().lexically_normal() == refs &&
               WorkspaceShellTestAccess::ActiveEditor(shell).cursor_line() == 0 &&
               WorkspaceShellTestAccess::ActiveEditor(shell).cursor_column() == 0;
      }),
      "goto-definition should open the returned location and move the caret");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).path().lexically_normal() == refs &&
             WorkspaceShellTestAccess::ActiveEditor(shell).cursor_line() == 0 &&
             WorkspaceShellTestAccess::ActiveEditor(shell).cursor_column() == 0,
         "goto-definition should open the returned location and move the caret");

  const auto expect_nav_to = [&](const char* command, std::size_t line, std::size_t column) {
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, command),
           std::string(command) + " should execute");
    Expect(WaitForLspCondition(shell, [&] {
             const auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
             return editor.path().lexically_normal() == refs && editor.cursor_line() == line &&
                    editor.cursor_column() == column;
           }),
           std::string(command) + " should navigate to its returned location");
  };
  expect_nav_to("goto-type-definition", 2, 0);
  expect_nav_to("goto-implementation", 1, 0);
  expect_nav_to("goto-declaration", 0, 3);

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "workspace-symbol Wid"),
         "workspace-symbol should execute with a query");
  Expect(WaitForLspCondition(shell, [&] {
           const std::vector<std::string> labels = WorkspaceShellTestAccess::QuickPickMatchLabels(shell);
           return std::find(labels.begin(), labels.end(), "WidgetWid") != labels.end();
         }),
         "workspace-symbol should list the returned symbol in its pick");
}

void TestPhase5WorkspaceSymbolDropsSupersededResponse() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path project = temp_dir.path() / "project";
  const std::filesystem::path file = project / "main.py";
  WriteFile(file, "value = 1\n");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project, false, false),
         "fixture project should open");
  WorkspaceShellTestAccess::OpenFile(shell, file);

  auto stub = std::make_unique<workspace::LspClient>();
  stub->EnableTestStubMode();
  std::vector<workspace::LspClient::WorkspaceSymbolCallback> captured;
  stub->SetTestWorkspaceSymbolHandler(
      [&captured](std::string , workspace::LspClient::WorkspaceSymbolCallback cb) {
        captured.push_back(std::move(cb));
      });
  WorkspaceShellTestAccess::LspManagerForTesting(shell).InstallTestClientForTesting(
      "python", std::move(stub));

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "workspace-symbol AAA"),
         "first workspace-symbol query should dispatch");
  WorkspaceShellTestAccess::ConsumeLspCallbacks(shell);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "workspace-symbol BBB"),
         "second workspace-symbol query should dispatch");
  WorkspaceShellTestAccess::ConsumeLspCallbacks(shell);
  Expect(captured.size() == 2, "both workspace-symbol requests should capture a callback");

  const auto symbol = [](std::string name) {
    workspace::LspClient::WorkspaceSymbol found;
    found.name = std::move(name);
    found.location.uri = "file:///tmp/x.py";
    return std::vector<workspace::LspClient::WorkspaceSymbol>{found};
  };
  const auto listed = [&](std::string_view name) {
    const std::vector<std::string> labels = WorkspaceShellTestAccess::QuickPickMatchLabels(shell);
    return std::find(labels.begin(), labels.end(), std::string(name)) != labels.end();
  };

  captured[0](symbol("Older"));
  Expect(!listed("Older"), "a superseded workspace-symbol response must not replace the newer query's");

  captured[1](symbol("Newer"));
  Expect(listed("Newer"), "the current workspace-symbol response should list its result");
}

void TestPhase5SignatureHelpDropsSupersededResponse() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path project = temp_dir.path() / "project";
  const std::filesystem::path file = project / "main.py";
  WriteFile(file, "value = 1\n");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project, false, false),
         "fixture project should open");
  WorkspaceShellTestAccess::OpenFile(shell, file);

  auto stub = std::make_unique<workspace::LspClient>();
  stub->EnableTestStubMode();
  std::vector<workspace::LspClient::SignatureHelpCallback> captured;
  stub->SetTestSignatureHelpHandler(
      [&captured](std::string , workspace::LspClient::Position ,
                  workspace::LspClient::SignatureHelpCallback cb) {
        captured.push_back(std::move(cb));
      });
  WorkspaceShellTestAccess::LspManagerForTesting(shell).InstallTestClientForTesting(
      "python", std::move(stub));

  const auto make_help = [](std::string label) {
    workspace::LspClient::SignatureHelp help;
    workspace::LspClient::SignatureInformation info;
    info.label = std::move(label);
    help.signatures.push_back(std::move(info));
    return help;
  };

  Expect(WorkspaceShellTestAccess::ShowSignatureHelp(shell), "first signature help dispatches");
  WorkspaceShellTestAccess::ConsumeLspCallbacks(shell);
  Expect(WorkspaceShellTestAccess::ShowSignatureHelp(shell), "second signature help dispatches");
  WorkspaceShellTestAccess::ConsumeLspCallbacks(shell);
  Expect(captured.size() == 2, "both signature-help requests capture a callback");

  captured[0](make_help("OLD_SIG"));
  {
    const auto popup = WorkspaceShellTestAccess::SignatureHelpPopup(shell);
    Expect(!popup.has_value() || popup->view.label != "OLD_SIG",
           "a superseded signature-help response must not open its popup");
  }

  captured[1](make_help("NEW_SIG"));
  {
    const auto popup = WorkspaceShellTestAccess::SignatureHelpPopup(shell);
    Expect(popup.has_value() && popup->view.label == "NEW_SIG",
           "the current signature-help response opens its popup");
  }
}

void TestPhase5LspMergeBuffersPublishDiagnosticsAndBufferHooks() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path plugins_root = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path server_path = project_root / "fake_lsp.py";
  const std::filesystem::path readme = project_root / "README.md";
  const std::filesystem::path merge_base = project_root / "merge-base.md";
  const std::filesystem::path merge_incoming = project_root / "merge-incoming.md";
  const std::filesystem::path merge_current = project_root / "merge-current.md";
  const std::filesystem::path merge_output = project_root / "merge.md";
  WriteFile(readme, "readme\n");
  WriteFile(merge_base, "base\n");
  WriteFile(merge_incoming, "incoming\n");
  WriteFile(merge_current, "current\n");
  WriteFile(merge_output, "result\n");
  WriteFile(
      server_path,
      R"py(#!/usr/bin/env python3
import json
import sys

def write_message(payload):
    body = json.dumps(payload).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(body)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(body)
    sys.stdout.buffer.flush()

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        line = line.decode("utf-8").strip()
        if not line:
            break
        if line.startswith("Content-Length:"):
            content_length = int(line.split(":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {
                "capabilities": {
                    "textDocumentSync": 2
                }
            },
        })
    elif method == "textDocument/didOpen":
        uri = msg["params"]["textDocument"]["uri"]
        write_message({
            "jsonrpc": "2.0",
            "method": "textDocument/publishDiagnostics",
            "params": {
                "uri": uri,
                "diagnostics": [
                    {
                        "range": {
                            "start": {"line": 0, "character": 0},
                            "end": {"line": 0, "character": 6},
                        },
                        "severity": 2,
                        "message": "merge warning",
                    }
                ],
            },
        })
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py");

  WritePluginInit(
      plugins_root, "phase5-lsp-merge",
      std::string(R"lua(local ide = require("microide")
return ide.plugin({
  id = "phase5-lsp-merge",
  capabilities = { process = { exec = true } },
  on_buffer_open = function(ctx, buffer)
    ctx.log("buffer-open:" .. buffer.relative_path)
  end,
  setup = function(ctx)
    ctx.lsp.add({
      id = "markdown",
      language_id = "markdown",
      command = { "python3", ")lua") +
          server_path.generic_string() +
          std::string(R"lua(" }
    })
  end
})
)lua"));

  ScopedPluginConfigHomeEnv config_env(config_home);

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project_root, false, false),
         "phase5 merge lsp fixture should open the project");
  WorkspaceShellTestAccess::ClearPluginMessages(shell);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, merge_base, merge_incoming,
                                                   merge_current, merge_output),
         "merge editor should open for LSP lifecycle validation");
  Expect(!WorkspaceShellTestAccess::PluginMessages(shell).empty() &&
             WorkspaceShellTestAccess::PluginMessages(shell).back() ==
                 "phase5-lsp-merge: buffer-open:merge.md",
         "opening an editable merge buffer should trigger the normal plugin buffer-open hook");
}

void WriteMirrorLspServer(const std::filesystem::path& plugins_root, const std::filesystem::path& server_path,
                          const std::filesystem::path& mirror_path, std::string_view encoding = "utf-8") {
  WriteFile(server_path, std::string(R"py(#!/usr/bin/env python3
import json, os, sys
mirror_path = sys.argv[1]
encoding = sys.argv[2]

def write_message(payload):
    body = json.dumps(payload).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(body)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(body)
    sys.stdout.buffer.flush()

def read_message():
    length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        line = line.strip()
        if not line:
            break
        if line.lower().startswith(b"content-length:"):
            length = int(line.split(b":", 1)[1])
    return json.loads(sys.stdin.buffer.read(length)) if length else None

def column_bytes(line, character):
    if encoding == "utf-8":
        return character
    text = line.decode("utf-8")
    if encoding == "utf-32":
        return len(text[:character].encode("utf-8"))
    return len(text.encode("utf-16-le")[:2 * character].decode("utf-16-le").encode("utf-8"))

def offset(text, pos):
    lines = text.split(b"\n")
    line = lines[pos["line"]] if pos["line"] < len(lines) else b""
    return sum(len(l) + 1 for l in lines[:pos["line"]]) + column_bytes(line, pos["character"])

doc = b""
def publish():
    tmp = mirror_path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(doc)
    os.replace(tmp, mirror_path)

while True:
    msg = read_message()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": {"capabilities": {
            "textDocumentSync": 2, "positionEncoding": encoding}}})
    elif method == "textDocument/didOpen":
        doc = msg["params"]["textDocument"]["text"].encode("utf-8")
        publish()
    elif method == "textDocument/didChange":
        for change in msg["params"]["contentChanges"]:
            text = change["text"].encode("utf-8")
            if "range" in change:
                a = offset(doc, change["range"]["start"])
                b = offset(doc, change["range"]["end"])
                doc = doc[:a] + text + doc[b:]
            else:
                doc = text
                with open(mirror_path + ".full", "a") as full:
                    full.write("full\n")
        publish()
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py"));
  WritePluginInit(plugins_root, "mirror-lsp",
                  std::string(R"lua(local ide = require("microide")
return ide.plugin({
  id = "mirror-lsp",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.lsp.add({ id = "markdown", language_id = "markdown",
                  command = { "python3", ")lua") +
                      server_path.generic_string() + "\", \"" + mirror_path.generic_string() + "\", \"" +
                      std::string(encoding) + std::string(R"lua(" } })
  end
})
)lua"));
}

std::string WaitForMirrorLspText(WorkspaceShell& shell, const std::filesystem::path& mirror_path,
                                 const std::string& expected) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  std::string seen;
  while (std::chrono::steady_clock::now() < deadline) {
    WorkspaceShellTestAccess::ConsumeLspCallbacks(shell);
    if (std::filesystem::exists(mirror_path)) {
      seen = ReadFile(mirror_path);
      if (seen == expected) {
        return std::string();
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return seen;
}

void TestPhase5IncrementalSyncCarriesEverySnippetMirrorEdit() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path plugins_root = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path server_path = temp_dir.path() / "mirror_lsp.py";
  const std::filesystem::path mirror_path = temp_dir.path() / "mirror.txt";
  const std::filesystem::path notes = project_root / "notes.md";
  WriteFile(notes, "head\n");
  WriteMirrorLspServer(plugins_root, server_path, mirror_path);
  ScopedPluginConfigHomeEnv config_env(config_home);

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project_root, false, false), "the project opens");
  WorkspaceShellTestAccess::OpenFile(shell, notes);
  const auto server_has = [&](const std::string& expected) {
    return WaitForMirrorLspText(shell, mirror_path, expected);
  };
  editor::TextViewport& viewport = WorkspaceShellTestAccess::ActiveEditor(shell);
  viewport.MoveCursorTo(1, 0, false);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "x"), "a keystroke");
  const std::string opened = server_has(viewport.SerializeText());
  Expect(opened.empty(), "the server has the buffer after a keystroke (it has '" + opened + "')");

  Expect(WorkspaceShellTestAccess::PerfExpandSnippetAtCaret(shell, " ${1:ab}=${1:ab}+${1:ab}"),
         "the snippet expands");
  Expect(WorkspaceShellTestAccess::SnippetSessionActive(shell), "its session is live");
  WorkspaceShellTestAccess::SyncLspForActiveEditableLastChange(shell);
  const std::string expanded = server_has(viewport.SerializeText());
  Expect(expanded.empty(), "the server has the expansion (it has '" + expanded + "')");
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "Q"), "a keystroke into the placeholder");
  Expect(viewport.SerializeText() == "head\nx Q=Q+Q", "every mirror took it: " + viewport.SerializeText());
  const std::string typed = server_has(viewport.SerializeText());
  Expect(typed.empty(), "the server's copy has every mirror's edit (it has '" + typed + "')");
}

void TestPhase5AUtf16ServerTakesEachKeystrokeAsAnIncrementalChange() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path plugins_root = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path server_path = temp_dir.path() / "mirror_lsp.py";
  const std::filesystem::path mirror_path = temp_dir.path() / "mirror.txt";
  const std::filesystem::path full_syncs = temp_dir.path() / "mirror.txt.full";
  const std::filesystem::path notes = project_root / "notes.md";
  WriteFile(notes, "a\xF0\x9F\x98\x80\xC3\xA9 b\nnext\n");
  WriteMirrorLspServer(plugins_root, server_path, mirror_path, "utf-16");
  ScopedPluginConfigHomeEnv config_env(config_home);

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project_root, false, false), "the project opens");
  WorkspaceShellTestAccess::OpenFile(shell, notes);
  editor::TextViewport& viewport = WorkspaceShellTestAccess::ActiveEditor(shell);
  viewport.MoveCursorTo(1, 0, false);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "x"), "a first keystroke");
  const std::string opened = WaitForMirrorLspText(shell, mirror_path, viewport.SerializeText());
  Expect(opened.empty(), "the server has the buffer (it has '" + opened + "')");
  std::error_code error;
  std::filesystem::remove(full_syncs, error);

  viewport.MoveCursorTo(0, 7, false);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "\xE2\x82\xAC"), "a keystroke after a surrogate pair");
  WorkspaceShellTestAccess::SyncLspForActiveEditableLastChange(shell);
  const std::string typed = WaitForMirrorLspText(shell, mirror_path, viewport.SerializeText());
  Expect(typed.empty(), "the server's copy has the keystroke (it has '" + typed + "')");
  for (int i = 0; i < 2; ++i) {
    Expect(WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_BACKSPACE, SDL_KMOD_NONE), "a backspace");
    WorkspaceShellTestAccess::SyncLspForActiveEditableLastChange(shell);
    const std::string erased = WaitForMirrorLspText(shell, mirror_path, viewport.SerializeText());
    Expect(erased.empty(), "the server's copy has the backspace (it has '" + erased + "')");
  }
  viewport.MoveCursorTo(1, 0, false);
  Expect(WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_BACKSPACE, SDL_KMOD_NONE), "a backspace joining lines");
  WorkspaceShellTestAccess::SyncLspForActiveEditableLastChange(shell);
  const std::string joined = WaitForMirrorLspText(shell, mirror_path, viewport.SerializeText());
  Expect(joined.empty(), "the server's copy has the joined line (it has '" + joined + "')");
  Expect(viewport.SerializeText() == "a\xF0\x9F\x98\x80 bxnext\n", "the buffer: " + viewport.SerializeText());
  Expect(!std::filesystem::exists(full_syncs),
         "no keystroke sent the whole document to a server that counts in UTF-16");
}

void TestPhase5ReplaceAllInADirtyBufferReachesTheServer() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path plugins_root = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path server_path = temp_dir.path() / "mirror_lsp.py";
  const std::filesystem::path mirror_path = temp_dir.path() / "mirror.txt";
  const std::filesystem::path notes = project_root / "notes.md";
  WriteFile(notes, "needle one\nneedle two\n");
  WriteMirrorLspServer(plugins_root, server_path, mirror_path);
  ScopedPluginConfigHomeEnv config_env(config_home);

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project_root, false, false), "the project opens");
  Expect(WaitForFileIndexSize(shell, 1, std::chrono::milliseconds(3000)), "the file is indexed");
  WorkspaceShellTestAccess::ShowSearchSidebar(shell, "needle", false);
  Expect(WaitForProjectSearchCompletion(shell, std::chrono::milliseconds(3000)), "the search completes");
  WorkspaceShellTestAccess::SetProjectSearchReplaceText(shell, "pin");
  WorkspaceShellTestAccess::OpenFile(shell, notes);
  editor::TextViewport& viewport = WorkspaceShellTestAccess::ActiveEditor(shell);
  viewport.MoveCursorTo(2, 0, false);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "x"), "an unsaved keystroke");
  const std::string opened = WaitForMirrorLspText(shell, mirror_path, viewport.SerializeText());
  Expect(opened.empty(), "the server has the dirty buffer (it has '" + opened + "')");

  WorkspaceShellTestAccess::ReplaceAllProjectSearchMatches(shell);
  Expect(viewport.SerializeText() == "pin one\npin two\nx", "the buffer is replaced: " + viewport.SerializeText());
  const std::string replaced = WaitForMirrorLspText(shell, mirror_path, viewport.SerializeText());
  Expect(replaced.empty(), "and so is the server's copy (it has '" + replaced + "')");
}

void TestPhase5DeferredTabHydrationCompletesBeforeDidOpenDiagnostics() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path plugins_root = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path alpha = project_root / "alpha.md";
  const std::filesystem::path beta = project_root / "beta.md";
  WriteFile(alpha, "alpha\n");
  WriteFile(beta, "beta\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedEnvVar scoped_xdg_state_home("XDG_STATE_HOME", xdg_state_home.string());
  ScopedEnvVar scoped_localappdata("LOCALAPPDATA", xdg_state_home.string());
  ScopedEnvVar scoped_xdg_config_home("XDG_CONFIG_HOME", config_home.string());
  ScopedEnvVar scoped_appdata("APPDATA", config_home.string());

  const std::filesystem::path server_path = project_root / "phase5_delayed_didopen_lsp.py";
  WriteFile(server_path, R"py(#!/usr/bin/env python3
import json
import sys
import time

def write_message(payload):
    body = json.dumps(payload).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(body)}\r\n\r\n".encode("ascii"))
    sys.stdout.buffer.write(body)
    sys.stdout.buffer.flush()

def read_message():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        line = line.decode("utf-8").strip()
        if not line:
            break
        if line.startswith("Content-Length:"):
            content_length = int(line.split(":", 1)[1].strip())
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))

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
    elif method == "initialized":
        pass
    elif method == "textDocument/didOpen":
        uri = msg["params"]["textDocument"]["uri"]
        time.sleep(0.35)
        write_message({
            "jsonrpc": "2.0",
            "method": "textDocument/publishDiagnostics",
            "params": {
                "uri": uri,
                "diagnostics": [{
                    "range": {
                        "start": {"line": 0, "character": 0},
                        "end": {"line": 0, "character": 1},
                    },
                    "severity": 2,
                    "message": "delayed didOpen diagnostic",
                }],
            },
        })
    elif method == "shutdown":
        write_message({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    elif method == "exit":
        break
)py");

  WritePluginInit(
      plugins_root, "phase5-delayed-didopen",
      std::string(R"lua(local ide = require("microide")
return ide.plugin({
  id = "phase5-delayed-didopen",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.lsp.add({
      id = "markdown",
      language_id = "markdown",
      command = { "python3", ")lua") +
          server_path.generic_string() +
          std::string(R"lua(" }
    })
  end
})
)lua"));

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project_root, false, false),
         "delayed-didOpen fixture should open the project");
  WorkspaceShellTestAccess::OpenFile(shell, alpha);
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, beta),
         "delayed-didOpen fixture should open deferred candidate tab");
  WorkspaceShellTestAccess::ActivateTab(shell, 0);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, project_root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "delayed-didOpen fixture should restore saved session");
  const auto& before_tabs = WorkspaceShellTestAccess::OpenTabs(restored);
  Expect(before_tabs.size() == 2 && before_tabs[1].deferred_handle.has_value(),
         "restored inactive tab should remain deferred before activation");

  const Uint64 start = SDL_GetTicks();
  const TimingWindow start_timing;
  WorkspaceShellTestAccess::ActivateTab(restored, 1);
  const Uint64 elapsed = SDL_GetTicks() - start;
  const auto& after_tabs = WorkspaceShellTestAccess::OpenTabs(restored);
  Expect(after_tabs[1].editor_state.has_value() && !after_tabs[1].deferred_handle.has_value(),
         "activating deferred tab should hydrate immediately");
  Expect(WorkspaceShellTestAccess::ActiveEditor(restored).path() == beta.lexically_normal(),
         "activating deferred tab should switch active editor before delayed didOpen diagnostics");
  Expect(start_timing.Within(std::chrono::milliseconds(elapsed), std::chrono::milliseconds(250)),
         "activating deferred tab should not block on delayed didOpen diagnostics");

  const auto* immediate_diagnostics = WorkspaceShellTestAccess::DiagnosticsForPath(restored, beta);
  const bool immediate_has_diagnostic =
      immediate_diagnostics != nullptr && !immediate_diagnostics->empty();
  Expect(!immediate_has_diagnostic,
         "delayed didOpen diagnostics should not be required for deferred tab hydration");

  Expect(WorkspaceShellTestAccess::HandleTextInput(restored, "x"),
         "post-hydration edit should trigger LSP didOpen/didChange for the activated tab");

}

}

void TestCompletionWordStartsAtALongIdentifierOnAnEditedLine() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path plugins_root = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "README.md";
  WriteFile(source, "x = \n");
  WritePluginInit(plugins_root, "long-word",
                  R"lua(local ide = require("microide")
return ide.plugin({
  id = "long-word",
  setup = function(ctx)
    ctx.completion.add({
      id = "markdown",
      language_id = "markdown",
      provide = function() return { { label = "WORD", insert_text = "WORD" } } end
    })
  end
})
)lua");
  ScopedPluginConfigHomeEnv config_env(config_home);

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project_root, false, false), "open the project");
  WorkspaceShellTestAccess::OpenFile(shell, source);
  auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  editor.MoveCursorTo(0, 4);
  const std::string identifier = std::string(300, 'a') + "\xc3\xa9" + std::string(255, 'b');
  editor.InsertText(identifier);
  Expect(editor.cursor_column() == 4 + identifier.size(), "the caret ends the identifier");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "completion"), "completion runs");
  const auto& range = WorkspaceShellTestAccess::CompletionSession(shell).replacement_range;
  Expect(range.start.line == 0 && range.start.column == 4,
         "the word starts after `x = `, at column " + std::to_string(range.start.column));
  Expect(range.end.column == 4 + identifier.size(), "and ends at the caret");
}

void TestCompletionAcceptingTheWordAlreadyTypedClosesTheList() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path plugins_root = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "README.md";
  WriteFile(source, "WORD\n");
  WritePluginInit(plugins_root, "same-word",
                  R"lua(local ide = require("microide")
return ide.plugin({
  id = "same-word",
  setup = function(ctx)
    ctx.completion.add({
      id = "markdown",
      language_id = "markdown",
      provide = function() return { { label = "WORD", insert_text = "WORD" } } end
    })
  end
})
)lua");
  ScopedPluginConfigHomeEnv config_env(config_home);

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project_root, false, false), "open the project");
  WorkspaceShellTestAccess::OpenFile(shell, source);
  auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  editor.MoveCursorTo(0, 4);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "completion"), "completion runs");
  Expect(WorkspaceShellTestAccess::CompletionSession(shell).VisibleCount() == 1,
         "the list offers the word already typed");
  const std::uint64_t revision = editor.content_revision();
  Expect(WorkspaceShellTestAccess::ApplySelectedCompletion(shell),
         "accepting the word already in place is an accept, not a failure");
  Expect(!WorkspaceShellTestAccess::OverlayVisible(shell), "and it closes the list");
  Expect(editor.lines().front() == "WORD" && editor.content_revision() == revision,
         "without editing the buffer");
  Expect(editor.cursor_line() == 0 && editor.cursor_column() == 4, "the caret ends the word");
}

void TestACompletionListDoesNotOutliveTheEditorsFocus() {
  using microide::workspace::FocusTarget;
  using microide::workspace::OverlayMode;
  for (const OverlayMode mode : {OverlayMode::Completion, OverlayMode::CodeActions}) {
    microide::workspace::ProjectWorkspaceState state;
    state.overlay.visible = true;
    state.overlay.mode = mode;
    for (const FocusTarget kept : {FocusTarget::Overlay, FocusTarget::Editor}) {
      state.surface.focus = kept;
      Expect(!microide::workspace::ModalOverlayLostFocus(state),
             "a list over the editor stays while the editor or the list has the keys");
    }
    for (const FocusTarget elsewhere : {FocusTarget::Sidebar, FocusTarget::Panel, FocusTarget::DebugPane}) {
      state.surface.focus = elsewhere;
      Expect(microide::workspace::ModalOverlayLostFocus(state),
             "and goes when they move off it: typed text would land in the buffer behind the sidebar");
    }
  }
}

void RegisterPhase5Tests(std::vector<TestCase>& tests) {
  AddTest(tests, "Phase5.ACompletionListDoesNotOutliveTheEditorsFocus", TestACompletionListDoesNotOutliveTheEditorsFocus);
  AddTest(tests, "Completion/WordStartsAtALongIdentifierOnAnEditedLine",
          TestCompletionWordStartsAtALongIdentifierOnAnEditedLine);
  AddTest(tests, "Completion/AcceptingTheWordAlreadyTypedClosesTheList",
          TestCompletionAcceptingTheWordAlreadyTypedClosesTheList);
  AddTest(tests, "Phase5.CommandSurfaceDrivesPhase3Runtime",
          TestPhase3CommandSurfaceDrivesCompletionTasksAndTests);
  AddTest(tests, "Phase5.LspCommandsDriveDiagnosticsNavigationAndActions",
          TestPhase5LspCommandsDriveDiagnosticsNavigationAndActions);
  AddTest(tests, "Phase5.IncrementalSyncCarriesEverySnippetMirrorEdit",
          TestPhase5IncrementalSyncCarriesEverySnippetMirrorEdit);
  AddTest(tests, "Phase5.AUtf16ServerTakesEachKeystrokeAsAnIncrementalChange",
          TestPhase5AUtf16ServerTakesEachKeystrokeAsAnIncrementalChange);
  AddTest(tests, "Phase5.ReplaceAllInADirtyBufferReachesTheServer",
          TestPhase5ReplaceAllInADirtyBufferReachesTheServer);
  AddTest(tests, "Phase5.LspMergeBuffersPublishDiagnosticsAndBufferHooks",
          TestPhase5LspMergeBuffersPublishDiagnosticsAndBufferHooks);
  AddTest(tests, "Phase5.DeferredTabHydrationCompletesBeforeDidOpenDiagnostics",
          TestPhase5DeferredTabHydrationCompletesBeforeDidOpenDiagnostics);
  AddTest(tests, "Phase5.WorkspaceSymbolDropsSupersededResponse",
          TestPhase5WorkspaceSymbolDropsSupersededResponse);
  AddTest(tests, "Phase5.SignatureHelpDropsSupersededResponse",
          TestPhase5SignatureHelpDropsSupersededResponse);
  AddTest(tests, "Phase5.EmptyAnswersPostAMessageAndOpenNothing", TestPhase5EmptyAnswersPostAMessageAndOpenNothing);
}

}

-- QA-only: the theme gallery's fixed content (tools/qa/theme-gallery.py): a toast
-- of each tone, a diagnostic of each severity, and a scripted language server whose
-- one answer is a markdown hover card, so every theme is shot over the same marks
-- without clangd. The server is Python, inline, as in qa-lsp.
local ide = require("microide")

local SERVER = [==[
import json, sys

HOVER = "\n".join([
    "```cpp",
    "void Scheduler::add(std::string name, int priority, int cost);",
    "```",
    "Queues a task. A higher **priority** runs first; `cost` is added to the",
    "running total. See [the README](README.md) for the trace format.",
])

def send(payload):
    body = json.dumps(payload).encode("utf-8")
    sys.stdout.buffer.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
    sys.stdout.buffer.flush()

def read():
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

while True:
    message = read()
    if message is None:
        break
    method = message.get("method")
    if method == "initialize":
        send({"jsonrpc": "2.0", "id": message["id"], "result": {"capabilities": {
            "textDocumentSync": 1, "hoverProvider": True}}})
    elif method == "textDocument/hover":
        position = message["params"]["position"]
        result = None
        if position["line"] == 7:
            result = {"contents": {"kind": "markdown", "value": HOVER}}
        send({"jsonrpc": "2.0", "id": message["id"], "result": result})
    elif method == "exit":
        break
    elif "id" in message and method is not None:
        send({"jsonrpc": "2.0", "id": message["id"], "result": None})
]==]

return ide.plugin({
  id = "qa-gallery",
  capabilities = { process = { exec = true } },

  setup = function(ctx)
    ctx.commands.add("qa.gallery.toasts", function(cmd_ctx, args)
      ctx.notify("info", "Gallery: an info toast")
      ctx.notify("warning", "Gallery: a warning toast")
      ctx.notify("error", "Gallery: an error toast")
    end)
    ctx.commands.add("qa.gallery.problems", function(cmd_ctx, args)
      ctx.diagnostics.publish("src/scheduler.cpp", {
        { message = "gallery error: 'ran' is never read", severity = "error", line = 17, column = 9 },
        { message = "gallery warning: narrowing conversion", severity = "warning", line = 13, column = 5 },
        { message = "gallery info: the loop can be a std::accumulate", severity = "info", line = 18, column = 5 },
      })
    end)
    ctx.lsp.add({
      id = "qa-gallery",
      language_ids = { "c++" },
      command = { "python3", "-c", SERVER },
    })
  end,
})

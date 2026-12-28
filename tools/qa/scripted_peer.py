"""A language server or a debug adapter whose every answer is the flow's: it
reads its answers from a file at each request, so a flow changes one between two
steps, sends what `say` gives it, and keeps what the app sent for `received`.

clangd and gdb answer what they answer; what the host makes of an answer they
never give needs a peer that gives it. `scripted_lsp` and `scripted_dap` start
one each."""

from __future__ import annotations

import json
import os
import signal
from pathlib import Path
from typing import Any

import microide_qa as q

SERVER = r"""
import json, os, sys, threading, time

PROTOCOL, FOLDER = sys.argv[1:3]
ANSWERS, LOG, SAY = (os.path.join(FOLDER, name) for name in ("answers.json", "received.jsonl", "say.jsonl"))
lock = threading.Lock()

sent = 0

def send(payload):
    global sent
    with lock:
        sent += 1
        body = json.dumps(dict(payload, jsonrpc="2.0") if PROTOCOL == "lsp" else dict(payload, seq=sent)).encode("utf-8")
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

def speak():
    said = 0
    while True:
        lines = open(SAY, encoding="utf-8").read().split("\n")[:-1]
        for line in lines[said:]:
            send(json.loads(line))
        said = len(lines)
        time.sleep(0.02)

def answers():
    with open(ANSWERS, encoding="utf-8") as handle:
        return json.load(handle)

with open(os.path.join(FOLDER, "pid"), "w", encoding="utf-8") as own:
    own.write(str(os.getpid()))
threading.Thread(target=speak, daemon=True).start()
while True:
    message = read()
    if message is None:
        break
    with open(LOG, "a", encoding="utf-8") as log:
        log.write(json.dumps(message) + "\n")
    method = message.get("method") or message.get("command")
    if method == "exit":
        break
    if method is None or (PROTOCOL == "lsp" and "id" not in message):
        continue
    answer = answers().get(method)
    if isinstance(answer, dict) and "by" in answer:
        asked = message.get("arguments") or message.get("params") or {}
        answer = answer["cases"].get(",".join(str(asked.get(name, "")) for name in answer["by"]))
    if isinstance(answer, dict) and "exit" in answer:
        sys.exit(answer["exit"])
    error = answer.get("error") if isinstance(answer, dict) else None
    if PROTOCOL == "dap":
        send({"type": "response", "request_seq": message["seq"], "command": method, "success": error is None,
              **({"message": error} if error else {"body": answer or {}})})
    elif error is not None:
        send({"id": message["id"], "error": error})
    else:
        send({"id": message["id"], "result": answer})
"""


class ScriptedPeer:
    """The peer's files, in the instance's own folder."""

    PROTOCOL = ""

    def __init__(self, app: q.App, answers: dict[str, Any]) -> None:
        self.app = app
        self.folder: Path = app.work / f"scripted-{self.PROTOCOL}"
        self.folder.mkdir(exist_ok=True)
        (self.folder / "server.py").write_text(SERVER)
        for name in ("say.jsonl", "received.jsonl"):
            (self.folder / name).write_text("")
        self._answers = answers
        self._write()

    def command(self) -> list[str]:
        return ["python3", str(self.folder / "server.py"), self.PROTOCOL, str(self.folder)]

    def _write(self) -> None:
        pending = self.folder / "answers.json.new"
        pending.write_text(json.dumps(self._answers))
        pending.replace(self.folder / "answers.json")

    def answer(self, method: str, result: Any) -> None:
        """From now on `method` is answered with `result`; `{"error": ...}` is
        answered as an error, `{"exit": status}` by ending the peer, and `{"by":
        [argument, ...], "cases": {"7,0": ...}}` by the case its arguments name."""
        self._answers[method] = result
        self._write()

    def kill(self) -> None:
        """The peer that runs now is gone, as after a crash of its own."""
        os.kill(int((self.folder / "pid").read_text()), signal.SIGKILL)

    def _send(self, message: dict[str, Any]) -> None:
        with (self.folder / "say.jsonl").open("a") as handle:
            handle.write(json.dumps(message) + "\n")

    def received(self, method: str | None = None) -> list[dict[str, Any]]:
        """What the app sent, in order: all of it, or one method's messages."""
        lines = (self.folder / "received.jsonl").read_text().split("\n")[:-1]
        messages = [json.loads(line) for line in lines]
        return messages if method is None else [m for m in messages if method in (m.get("method"), m.get("command"))]

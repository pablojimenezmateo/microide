"""A client of the host server that is not the app -- a phone, an older editor, a
program that sends nonsense -- speaking `server_wire` over a command's pipes."""

from __future__ import annotations

import json
import queue
import subprocess
import threading
from pathlib import Path
from typing import Any

import microide_qa as q
import server_wire as wire

ANSWER_SECONDS = 15.0


class ServerClient:
    """One connection to a host server over a command's pipes (`attach`,
    `serve-stdio`). A request waits for its answer; what the server sends of its
    own accord is kept in `heard`."""

    def __init__(self, command: list[str], env: dict[str, str]):
        self.process = subprocess.Popen(command, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE)
        self.heard: list[wire.Frame] = []
        self._answers: "queue.Queue[wire.Frame | None]" = queue.Queue()
        self._next = 0
        self._bulk_received = 0
        self._reader = threading.Thread(target=self._read, daemon=True)
        self._reader.start()

    def _read(self) -> None:
        assert self.process.stdout is not None
        decoder = wire.Decoder()
        while data := self.process.stdout.read1(65536):
            for frame in decoder.feed(data):
                if frame.lane == wire.BULK:
                    self._bulk_received += len(frame.payload)
                    self.write(wire.acknowledge(self._bulk_received))
                if frame.type == wire.RESPONSE:
                    self._answers.put(frame)
                else:
                    self.heard.append(frame)
        self._answers.put(None)

    def write(self, data: bytes) -> None:
        assert self.process.stdin is not None
        try:
            self.process.stdin.write(data)
            self.process.stdin.flush()
        except (BrokenPipeError, ValueError):
            pass  # the server ended the connection: the next answer says so

    def send(self, kind: int, ident: int, payload: bytes, lane: int = wire.INTERACTIVE) -> None:
        self.write(wire.encode(kind, ident, payload, lane))

    def ask(self, method: str, params: Any = None) -> int:
        """Sends a request without waiting for its answer; its id."""
        self._next += 1
        self.send(wire.REQUEST, self._next, json.dumps({"method": method, "params": params}).encode())
        return self._next

    def write_file(self, path: Any, content: bytes, expect: Any = "any", **more: Any) -> dict[str, Any]:
        """`file/write`: the content goes ahead of the request that names it."""
        self.send(wire.WRITE_DATA, self._next + 1, content)
        return self.request("file/write", {"path": path, "expect": expect, **more})

    def notify(self, method: str, params: Any = None) -> None:
        self.send(wire.NOTIFICATION, 0, json.dumps({"method": method, "params": params}).encode())

    def answer(self, ident: int, seconds: float = ANSWER_SECONDS) -> dict[str, Any]:
        """The answer to request `ident`: {"result": ...} or {"error": {...}}, or
        {"closed": True} once the connection is over."""
        while True:
            try:
                frame = self._answers.get(timeout=seconds * q.SLOW_FACTOR)
            except queue.Empty:
                return {"unanswered": True}
            if frame is None:
                self._answers.put(None)
                return {"closed": True}
            if frame.id == ident:
                return frame.body()

    def request(self, method: str, params: Any = None) -> dict[str, Any]:
        return self.answer(self.ask(method, params))

    def refusal(self, method: str, params: Any = None) -> str:
        """The message `method` is refused with; "" when it is not refused."""
        return str((self.request(method, params).get("error") or {}).get("message", ""))

    def result(self, method: str, params: Any = None) -> Any:
        answer = self.request(method, params)
        if "result" not in answer:
            raise q.QaFailure(f"{method} {params} was answered {answer}")
        return answer["result"]

    def hello(self, **fields: Any) -> dict[str, Any]:
        spoken = {"protocol": wire.PROTOCOL, "min_protocol": wire.PROTOCOL, "release": "qa"}
        return self.request("server/hello", {**spoken, **fields})

    def close(self, seconds: float = 10.0) -> int:
        """Hangs up as an editor that quits does; the command's exit code."""
        assert self.process.stdin is not None
        try:
            self.process.stdin.close()
        except BrokenPipeError:
            pass
        try:
            return self.process.wait(timeout=seconds * q.SLOW_FACTOR)
        except subprocess.TimeoutExpired:
            self.process.kill()
            return self.process.wait()

    def __enter__(self) -> "ServerClient":
        return self

    def __exit__(self, *exc: object) -> None:
        self.close()


def server_beside(app: q.App) -> str:
    """The microide-server built with the app under test."""
    named = app.env.get("MICROIDE_SERVER_BINARY")
    return str(Path(named) if named else Path(app.binary).resolve().parent / "microide-server")

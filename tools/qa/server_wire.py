"""The wire between an editor and its host server, spoken from Python: the frames
of src/project/remote/RemoteFrame.h, and a client that is not the app -- a phone,
an older editor, a program that sends nonsense."""

from __future__ import annotations

import json
import queue
import struct
import subprocess
import threading
from pathlib import Path
from typing import Any, Iterator, NamedTuple

import microide_qa as q

PROTOCOL = 9
REQUEST, RESPONSE, NOTIFICATION, ACK = 1, 2, 3, 4
PROC_STDIN, PROC_STDOUT, PROC_STDERR, TERM_INPUT, TERM_FRAME = 16, 17, 18, 19, 20
TREE_ROWS, OBJECT_DATA, WRITE_DATA, WATCH_DELTA = 21, 22, 23, 24
INTERACTIVE, BULK = 0, 1
HEADER = struct.Struct("<IHBQ")
ANSWER_SECONDS = 15.0


class Frame(NamedTuple):
    type: int
    lane: int
    id: int
    payload: bytes

    def body(self) -> dict[str, Any]:
        return json.loads(self.payload)


def encode(kind: int, ident: int, payload: bytes, lane: int = INTERACTIVE) -> bytes:
    """
    >>> encode(REQUEST, 7, b"{}").hex()
    '0200000001000007000000000000007b7d'
    """
    return HEADER.pack(len(payload), kind, lane, ident) + payload


def acknowledge(received: int) -> bytes:
    """What a receiver says of the BULK bytes it has taken in all."""
    return encode(ACK, 0, struct.pack("<QQ", received, 0))


class Decoder:
    """Frames out of a byte stream cut anywhere.

    >>> decoder, wire = Decoder(), encode(REQUEST, 7, b"{}") + encode(ACK, 0, b"x" * 16, BULK)
    >>> [list(decoder.feed(piece)) for piece in (wire[:9], wire[9:20], wire[20:])]
    [[], [Frame(type=1, lane=0, id=7, payload=b'{}')], [Frame(type=4, lane=1, id=0, payload=b'xxxxxxxxxxxxxxxx')]]
    """

    def __init__(self) -> None:
        self._held = b""

    def feed(self, data: bytes) -> Iterator[Frame]:
        self._held += data
        while len(self._held) >= HEADER.size:
            length, kind, lane, ident = HEADER.unpack_from(self._held)
            end = HEADER.size + length
            if len(self._held) < end:
                return
            payload, self._held = self._held[HEADER.size:end], self._held[end:]
            yield Frame(kind, lane, ident, payload)


class Row(NamedTuple):
    """A file of a project as the server lists it (ManifestRow)."""
    kind: str
    size: int
    mode: int
    link_target: str = ""


ROW_KINDS = ("file", "symlink", "submodule", "unreadable")
HASH_BYTES = 32


class Rows:
    """The rows of TREE_ROWS and WATCH_DELTA payloads (RemoteManifest.cpp), read front to back."""

    def __init__(self, payload: bytes):
        self._bytes, self._at = payload, 0

    def number(self) -> int:
        """
        >>> Rows(bytes((0xac, 0x02))).number()
        300
        """
        value = shift = 0
        while True:
            byte = self._bytes[self._at]
            self._at += 1
            value |= (byte & 0x7F) << shift
            shift += 7
            if byte < 0x80:
                return value

    def _raw(self, count: int) -> bytes:
        self._at += count
        return self._bytes[self._at - count:self._at]

    def text(self) -> str:
        return self._raw(self.number()).decode("utf-8", "surrogateescape")

    def rows(self) -> dict[str, Row]:
        listed: dict[str, Row] = {}
        previous = b""
        for _ in range(self.number()):
            shared = self.number()
            previous = previous[:shared] + self._raw(self.number())
            kind = ROW_KINDS[self._raw(1)[0]]
            size, mode, _mtime = self.number(), self.number(), self.number()
            target = ""
            if kind == "file":
                self._raw(HASH_BYTES)
            elif kind == "symlink":
                target = self.text()
            listed[previous.decode("utf-8", "surrogateescape")] = Row(kind, size, mode, target)
        return listed


class ServerClient:
    """One connection to a host server over a command's pipes (`attach`,
    `serve-stdio`). A request waits for its answer; what the server sends of its
    own accord is kept in `heard`."""

    def __init__(self, command: list[str], env: dict[str, str]):
        self.process = subprocess.Popen(command, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE)
        self.heard: list[Frame] = []
        self._answers: "queue.Queue[Frame | None]" = queue.Queue()
        self._next = 0
        self._bulk_received = 0
        self._reader = threading.Thread(target=self._read, daemon=True)
        self._reader.start()

    def _read(self) -> None:
        assert self.process.stdout is not None
        decoder = Decoder()
        while data := self.process.stdout.read1(65536):
            for frame in decoder.feed(data):
                if frame.lane == BULK:
                    self._bulk_received += len(frame.payload)
                    self.write(acknowledge(self._bulk_received))
                if frame.type == RESPONSE:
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

    def send(self, kind: int, ident: int, payload: bytes, lane: int = INTERACTIVE) -> None:
        self.write(encode(kind, ident, payload, lane))

    def ask(self, method: str, params: Any = None) -> int:
        """Sends a request without waiting for its answer; its id."""
        self._next += 1
        self.send(REQUEST, self._next, json.dumps({"method": method, "params": params}).encode())
        return self._next

    def write_file(self, path: Any, content: bytes, expect: Any = "any", **more: Any) -> dict[str, Any]:
        """`file/write`: the content goes ahead of the request that names it."""
        self.send(WRITE_DATA, self._next + 1, content)
        return self.request("file/write", {"path": path, "expect": expect, **more})

    def notify(self, method: str, params: Any = None) -> None:
        self.send(NOTIFICATION, 0, json.dumps({"method": method, "params": params}).encode())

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
        return self.request("server/hello", {"protocol": PROTOCOL, "min_protocol": PROTOCOL, "release": "qa", **fields})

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

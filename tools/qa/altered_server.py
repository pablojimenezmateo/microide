#!/usr/bin/env python3
"""altered_server.py RULES SERVER VERB [ARGUMENT...]: the host's `microide-server`,
with some of its answers replaced -- the server of a release that never shipped, or
one gone wrong. Everything but `attach` is the server's own.

RULES is a JSON list, read again for each answer, of
  {"method": "tree/manifest", ...}   the answer to that request, a notification, or
                                     the frames of a "watch/delta" or "term/frame"
and what becomes of it:
  "set": {...}        these fields of the result (of the params) replaced
  "result": ...       the whole result replaced
  "error": "..."      a refusal instead
  "raw": "..."        these bytes as the answer's body
  "rows": "<hex>"     the content frames hold these bytes
  "silent": true      no answer at all
  "hang_up": true     the connection ends instead
"""
from __future__ import annotations

import contextlib
import json
import os
import subprocess
import sys
import threading
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import server_wire as wire  # noqa: E402


def rule_for(rules: Path, method: str) -> dict | None:
    return next((rule for rule in json.loads(rules.read_text()) if rule["method"] == method), None)


def method_of(frame: wire.Frame, asked: dict[int, str]) -> str:
    """What `frame` is about, as a rule names it: a content frame that answers no
    request by its own name."""
    if frame.type == wire.NOTIFICATION:
        return frame.body().get("method", "")
    if frame.type in (wire.RESPONSE, wire.TREE_ROWS, wire.OBJECT_DATA):
        return asked.get(frame.id, "")
    return {wire.WATCH_DELTA: "watch/delta", wire.TERM_FRAME: "term/frame"}.get(frame.type, "")


def altered(frame: wire.Frame, rule: dict) -> bytes | None:
    """The bytes sent in place of `frame`; None for none.

    >>> frame = wire.Frame(wire.RESPONSE, 0, 4, b'{"result":{"rows":2,"git":true}}')
    >>> altered(frame, {"method": "m", "set": {"rows": "two"}})[wire.HEADER.size:]
    b'{"result": {"rows": "two", "git": true}}'
    >>> altered(frame, {"method": "m", "error": "no"})[wire.HEADER.size:]
    b'{"error": {"code": -32000, "message": "no"}}'
    >>> altered(frame, {"method": "m", "silent": True}) is None
    True
    """
    if frame.type not in (wire.RESPONSE, wire.NOTIFICATION):
        payload = bytes.fromhex(rule["rows"]) if "rows" in rule else frame.payload
        return wire.encode(frame.type, frame.id, payload, frame.lane)
    if rule.get("silent"):
        return None
    body = json.loads(frame.payload)
    key = "result" if frame.type == wire.RESPONSE else "params"
    if "error" in rule:
        body = {"error": {"code": -32000, "message": rule["error"]}}
    elif "result" in rule:
        body[key] = rule["result"]
    elif "set" in rule:
        body[key] = {**(body.get(key) or {}), **rule["set"]}
    payload = rule["raw"].encode() if "raw" in rule else json.dumps(body).encode()
    return wire.encode(frame.type, frame.id, payload, frame.lane)


def relay(rules: Path, command: list[str]) -> int:
    server = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    assert server.stdin is not None and server.stdout is not None
    asked: dict[int, str] = {}
    to_server = threading.Lock()

    def send_server(data: bytes) -> None:
        with to_server, contextlib.suppress(BrokenPipeError, ValueError):
            server.stdin.write(data)
            server.stdin.flush()

    def requests() -> None:
        decoder = wire.Decoder()
        while data := os.read(0, 65536):
            for frame in decoder.feed(data):
                if frame.type == wire.REQUEST:
                    asked[frame.id] = frame.body()["method"]
                if frame.type != wire.ACK:  # it counts the bytes sent here, not the server's
                    send_server(wire.encode(frame.type, frame.id, frame.payload, frame.lane))
        server.stdin.close()

    threading.Thread(target=requests, daemon=True).start()
    decoder = wire.Decoder()
    received = 0
    while data := server.stdout.read1(65536):
        for frame in decoder.feed(data):
            if frame.lane == wire.BULK:
                received += len(frame.payload)
                send_server(wire.acknowledge(received))
            method = method_of(frame, asked)
            rule = rule_for(rules, method) if method else None
            if rule is not None and rule.get("hang_up"):
                return 0
            sent = altered(frame, rule) if rule is not None else wire.encode(frame.type, frame.id, frame.payload, frame.lane)
            if sent is not None:
                sys.stdout.buffer.write(sent)
        sys.stdout.buffer.flush()
    return server.wait()


if __name__ == "__main__":
    rules_file, binary, verb = Path(sys.argv[1]), sys.argv[2], sys.argv[3]
    if verb != "attach":
        os.execv(binary, [binary, *sys.argv[3:]])
    os._exit(relay(rules_file, [binary, *sys.argv[3:]]))

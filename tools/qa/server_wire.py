"""The wire between an editor and its host server, spoken from Python: the frames
of src/project/remote/RemoteFrame.h and the rows they carry. It needs the standard
library alone: `altered_server.py` runs on it wherever the C++ tests do."""

from __future__ import annotations

import json
import struct
from typing import Any, Iterator, NamedTuple

PROTOCOL = 9
REQUEST, RESPONSE, NOTIFICATION, ACK = 1, 2, 3, 4
PROC_STDIN, PROC_STDOUT, PROC_STDERR, TERM_INPUT, TERM_FRAME = 16, 17, 18, 19, 20
TREE_ROWS, OBJECT_DATA, WRITE_DATA, WATCH_DELTA = 21, 22, 23, 24
INTERACTIVE, BULK = 0, 1
HEADER = struct.Struct("<IHBQ")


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

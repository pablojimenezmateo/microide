"""The app's stored records as bytes: a header (`MIDE`, version, kind, CRC-32C of the
rest) and a stream of `tag, length, payload`, some payloads being such streams again.
What a damaged disk or a build of another day leaves is made here with a right checksum,
so the decoder and not the checksum has to notice."""

from __future__ import annotations

import struct
from pathlib import Path
from typing import Iterator

HEADER = struct.Struct("<4sIII")
RECORD = struct.Struct("<HI")
MAGIC = b"MIDE"

_TABLE = []
for _byte in range(256):
    for _ in range(8):
        _byte = (_byte >> 1) ^ (0x82F63B78 if _byte & 1 else 0)
    _TABLE.append(_byte)


def crc32c(data: bytes) -> int:
    """
    >>> hex(crc32c(b"123456789"))
    '0xe3069283'
    """
    value = 0xFFFFFFFF
    for byte in data:
        value = _TABLE[(value ^ byte) & 0xFF] ^ (value >> 8)
    return value ^ 0xFFFFFFFF


def split(stream: bytes) -> list[tuple[int, bytes]] | None:
    """The records of `stream`, None when it is not a whole stream of them.

    >>> split(RECORD.pack(3, 2) + b"ab" + RECORD.pack(4, 0)), split(b"abc")
    ([(3, b'ab'), (4, b'')], None)
    """
    records, at = [], 0
    while at < len(stream):
        if at + RECORD.size > len(stream):
            return None
        tag, length = RECORD.unpack_from(stream, at)
        at += RECORD.size
        if not 0 < tag < 64 or at + length > len(stream):
            return None
        records.append((tag, stream[at:at + length]))
        at += length
    return records


def join(records: list[tuple[int, bytes]]) -> bytes:
    return b"".join(RECORD.pack(tag, len(payload)) + payload for tag, payload in records)


def damaged(stream: bytes, seen: set[tuple[int, ...]] | None = None, above: tuple[int, ...] = ()) -> Iterator[tuple[str, bytes]]:
    """`stream` with one record of each kind, at every depth, cut short, emptied or too long.

    >>> [name for name, _ in damaged(join([(3, join([(1, b"x")])), (3, join([(1, b"y")]))]))]
    ['3.1 cut', '3.1 empty', '3.1 long', '3 cut', '3 empty', '3 long']
    """
    seen = set() if seen is None else seen
    records = split(stream) or []
    for index, (tag, payload) in enumerate(records):
        path = (*above, tag)

        def with_payload(new: bytes) -> bytes:
            return join([*records[:index], (tag, new), *records[index + 1:]])

        if split(payload):
            for name, inner in damaged(payload, seen, path):
                yield name, with_payload(inner)
        if path in seen:
            continue
        seen.add(path)
        name = ".".join(map(str, path))
        yield f"{name} cut", with_payload(payload[:-1])
        yield f"{name} empty", with_payload(b"")
        yield f"{name} long", with_payload(payload + b"\x07")


def read(path: Path) -> tuple[int, bytes] | None:
    """The kind and body of a stored record, None for any other file."""
    data = path.read_bytes()
    if len(data) < HEADER.size or data[:4] != MAGIC:
        return None
    return HEADER.unpack_from(data)[2], data[HEADER.size:]


def write(path: Path, kind: int, body: bytes) -> None:
    path.write_bytes(HEADER.pack(MAGIC, 1, kind, crc32c(body)) + body)


def stored(root: Path) -> list[Path]:
    """The records under `root`, without the copies kept beside them."""
    return sorted(path for path in root.rglob("*") if path.is_file() and not path.name.endswith(".bak")
                  and ".damaged-" not in path.name and read(path) is not None)

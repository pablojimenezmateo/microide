#!/usr/bin/env python3
"""A contact sheet of the soak's recent stale-paint sightings.

A QA-STALE finding keeps the frame as a full render painted it (reference) and
as the partial frames left it (retained). The ledger files one stale frame
under several signatures, and one signature holds unrelated bugs, so the
count of open paint entries says little: what there is to fix is the distinct
stale regions of the last day. This lays them out side by side, reference
above retained, each cropped around its region.

    python3 tools/soak/stale_sheet.py --hours 30 --out /path/sheet.png
"""

from __future__ import annotations

import argparse
import os
import re
import sys
import time
from dataclasses import dataclass
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
FINDINGS = Path(os.environ.get("MICROIDE_SOAK_DIR", REPO / "build" / "soak")) / "findings"
_KEPT_AT = re.compile(r"^\d{8}-\d{6}-")
_STALE = re.compile(r"QA-STALE frame=(\d+) reason=\S+ pixels=(\d+) bbox=(\d+),(\d+),(\d+),(\d+)")


@dataclass(frozen=True)
class Stale:
    """One stale region: where its evidence is, which frame, and its box."""
    directory: str
    frame: int
    pixels: int
    box: tuple[int, int, int, int]

    @property
    def signature(self) -> str:
        return Path(self.directory).parts[-3] if "sightings" in Path(self.directory).parts else \
            Path(self.directory).parts[-2]

    @property
    def run(self) -> str:
        """The sighting's directory name: date, time, commit, cell."""
        return Path(self.directory).name

    @property
    def job(self) -> str:
        """The job the sighting came from: its name without the time it was
        kept at, which differs by a second between the signatures one frame
        was filed under."""
        return _KEPT_AT.sub("", self.run)


def parse(directory: str, findings_text: str) -> Stale | None:
    """The first stale frame a sighting's findings.txt reports, or None."""
    match = _STALE.search(findings_text)
    if match is None:
        return None
    frame, pixels, x, y, w, h = (int(group) for group in match.groups())
    return Stale(directory, frame, pixels, (x, y, w, h))


def distinct(sightings: list[Stale]) -> list[tuple[Stale, list[str]]]:
    """The sightings with one entry per stale region of one job: the same
    frame and box filed under several signatures is one event. Each comes
    with every signature it was filed under, in the order given."""
    events: dict[tuple[str, int, tuple[int, int, int, int]], tuple[Stale, list[str]]] = {}
    for sighting in sightings:
        key = (sighting.job, sighting.frame, sighting.box)
        if key not in events:
            events[key] = (sighting, [])
        if sighting.signature not in events[key][1]:
            events[key][1].append(sighting.signature)
    return list(events.values())


def recent(hours: float, findings: Path = FINDINGS, now: float | None = None) -> list[Stale]:
    """The stale sightings whose evidence was written in the last `hours`, newest first."""
    now = time.time() if now is None else now
    found: list[tuple[float, Stale]] = []
    for directory in findings.glob("*/sightings/*"):
        try:
            written = directory.stat().st_mtime
            text = (directory / "findings.txt").read_text(errors="replace")
        except OSError:
            continue
        if now - written > hours * 3600:
            continue
        sighting = parse(str(directory), text)
        if sighting is not None:
            found.append((written, sighting))
    return [sighting for _, sighting in sorted(found, key=lambda pair: -pair[0])]


def sheet(events: list[tuple[Stale, list[str]]], out: Path, columns: int = 4, most: int = 24) -> int:
    """Writes the sheet; returns how many events it shows."""
    from PIL import Image, ImageDraw  # the driver's dependency; not needed to list

    tiles = []
    for index, (stale, signatures) in enumerate(events[:most]):
        try:
            frames = [Image.open(Path(stale.directory) / f"frame-{stale.frame}-{kind}.png").convert("RGB")
                      for kind in ("reference", "retained")]
        except OSError:
            continue
        x, y, w, h = stale.box
        pad = 44
        box = (max(0, x - pad), max(0, y - pad), min(frames[0].width, x + w + pad), min(frames[0].height, y + h + pad))
        width, height = box[2] - box[0], box[3] - box[1]
        zoom = max(1, min(4, 300 // max(width, 1), 150 // max(height, 1)))
        tile = Image.new("RGB", (320, 340), (40, 0, 0))
        for frame, top in zip(frames, (16, 180)):
            crop = frame.crop(box).resize((width * zoom, height * zoom), Image.NEAREST)
            tile.paste(crop.crop((0, 0, min(crop.width, 316), min(crop.height, 150))), (2, top))
        draw = ImageDraw.Draw(tile)
        draw.text((2, 2), f"{index} {signatures[0][:8]} {w}x{h}@{x},{y} px{stale.pixels}", fill=(255, 255, 0))
        draw.text((2, 168), "retained:", fill=(255, 255, 0))
        tiles.append(tile)
    if not tiles:
        return 0
    page = Image.new("RGB", (320 * columns, 340 * ((len(tiles) + columns - 1) // columns)), (0, 0, 0))
    for index, tile in enumerate(tiles):
        page.paste(tile, ((index % columns) * 320, (index // columns) * 340))
    page.save(out)
    return len(tiles)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--hours", type=float, default=30.0)
    parser.add_argument("--out", type=Path, help="write the sheet here (a PNG); without it only the list is printed")
    args = parser.parse_args(argv)
    events = distinct(recent(args.hours))
    for index, (stale, signatures) in enumerate(events):
        x, y, w, h = stale.box
        print(f"{index:3d}  {w}x{h}@{x},{y}  {stale.pixels} px  {stale.run[:44]}  {' '.join(signatures)}")
    if args.out is not None:
        print(f"{sheet(events, args.out)} of {len(events)} on {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

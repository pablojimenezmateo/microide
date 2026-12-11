"""What the monkey knows about where it has been: state signatures, coverage and
the corpus of prefixes that reach rare states (safety-plan W1.2, W1.6, W1.7).

* A **state signature** is a short string read from answers the oracles already
  asked for (the `ui`, `buffer` and `editor` queries a check makes): focus,
  overlay, sidebar, panel, menu, modal, split count, active tab kind, soft wrap,
  selection kind, popups. Coarse on purpose: a few hundred states, so "unseen"
  means something.
* **Coverage** counts states, transitions (state, action, state'), state x action
  pairs and commands run. The monkey steers by it: an action already tried in this
  state is drawn less often, and a source whose actions keep reaching new states is
  drawn more. A coverage file is the soak runner's memory across runs; it is merged
  under a lock, since several jobs finish at once.
* The **corpus** keeps, per state signature first reached by a run, the action
  prefix that reached it. A later run may replay one (rarest states first) and
  explore from there, so a deep state is widened rather than found once by luck.
"""

from __future__ import annotations

import bisect
import contextlib
import fcntl
import hashlib
import json
import mmap
import os
import random
import struct
import tempfile
from array import array
from collections import Counter
from pathlib import Path
from typing import Any


def state_signature(ui: dict[str, Any] | None, buffer: dict[str, Any] | None,
                    editor: dict[str, Any] | None) -> str:
    """The coarse state the app is in, from answers already in hand."""
    if not ui:
        return "dead"
    overlay = ui.get("overlay") or {}
    sidebar = ui.get("sidebar") or {}
    panel = ui.get("panel") or {}
    menu = ui.get("menu") or {}
    modal = ui.get("modal")
    popups = ui.get("popups") or {}
    surfaces = ui.get("surfaces") or {}
    parts = [
        f"f={ui.get('focus')}",
        f"o={overlay.get('mode') if overlay.get('visible') else '-'}",
        f"s={sidebar.get('view') if sidebar.get('visible') else '-'}",
        f"p={(panel.get('content') or '?') + ('+max' if panel.get('maximized') else '') if panel.get('visible') else '-'}",
        f"m={'ctx' if menu.get('contextMenu') else ('sub' if menu.get('submenu') else 'open') if menu.get('open') or menu.get('contextMenu') else '-'}",
        f"d={(modal.get('kind') or modal.get('title') or 'modal') if isinstance(modal, dict) else ('modal' if modal else '-')}",
        f"g={len(ui.get('editors') or [])}",
        f"r={'1' if surfaces.get('rightPane') else '0'}",
        f"h={'hover' if popups.get('hover') else ''}{'sig' if popups.get('signatureHelp') else ''}",
    ]
    tab_kind = "-"
    for group in (editor or {}).get("groups", []):
        if group.get("focused"):
            tab_kind = next((t.get("kind", "?") for t in group.get("tabs", []) if t.get("active")), "none")
    parts.append(f"t={tab_kind}")
    if buffer and buffer.get("available"):
        cursors = buffer.get("cursors") or []
        if len(cursors) > 1:
            selection = "multi"
        elif cursors and not cursors[0].get("empty", True):
            selection = "lines" if cursors[0].get("line") != cursors[0].get("anchorLine") else "chars"
        else:
            selection = "caret"
        parts.append(f"b={buffer.get('kind')}:{'w' if buffer.get('softWrap') else ''}"
                     f"{'d' if buffer.get('dirty') else ''}{'ro' if buffer.get('readOnly') else ''}:{selection}")
    else:
        parts.append("b=-")
    return " ".join(parts)


# In an action row's "s": the state after it is the one the row before said.
SAME_STATE = "="


DETAIL_PARTS = " | "


def _sidebar_detail(ui: dict[str, Any] | None) -> str:
    """The shown sidebar view's first visible row and its selected one: a click on
    a row lands on whatever the list scrolled or filtered to (soak 85a0389530e6,
    type-ahead in the file tree just before a click that opened another file)."""
    sidebar = (ui or {}).get("sidebar") or {}
    if not sidebar.get("visible"):
        return ""
    rows = [e for e in (ui or {}).get("elements") or [] if e.get("kind") == "row"]
    if not rows:
        return ""
    top = min(rows, key=lambda e: (list(e.get("rect") or [0, 0])[1], list(e.get("rect") or [0])[0]))
    selected = next((e for e in rows if e.get("selected")), None)
    return (f"{sidebar.get('view')} top {top.get('label', '?')} "
            f"sel {selected.get('label', '?') if selected else '-'}")


def path_detail(buffer: dict[str, Any] | None, ui: dict[str, Any] | None = None) -> str:
    """What the coarse state leaves out and a replay most often parts on: the
    focused buffer's file, length, caret and scroll -- a double-click that
    selected a word in the replay and nothing in the run (soak 366b10a6ddab)
    had an identical state signature and input log up to it, the difference
    being what text lay under the pointer. Kept beside the state (an action's
    "d"), not in it: the coverage model's states stay as coarse as they are."""
    if not buffer or not buffer.get("available"):
        focused = "-"
    else:
        caret = (buffer.get("cursors") or [{}])[0]
        name = str(buffer.get("path") or "").rsplit("/", 1)[-1] or "untitled"
        focused = (f"{name}:{buffer.get('lineCount', '?')} caret {caret.get('line', '?')}:"
                   f"{caret.get('column', '?')} top {buffer.get('scrollLine', '?')}")
    sidebar = _sidebar_detail(ui)
    return focused + DETAIL_PARTS + sidebar if sidebar else focused


class StateTrail:
    """The run's side of a replay's path check: stamps the state the app was in
    after each step onto the last action the step recorded (its "s"), as the
    signature when it changed and SAME_STATE when it did not."""

    def __init__(self) -> None:
        self.last: str | None = None
        self.last_detail: str | None = None

    def stamp(self, actions: list[dict[str, Any]], state: str, detail: str | None = None) -> None:
        if not actions or "s" in actions[-1]:
            return  # the step recorded nothing: its state stays on the row it is on
        actions[-1]["s"] = SAME_STATE if state == self.last else state
        self.last = state
        if detail is not None:
            actions[-1]["d"] = SAME_STATE if detail == self.last_detail else detail
            self.last_detail = detail


class Divergence:
    """Where a replay left the path of the run it replays.

    A replay that does not show its finding has one of two stories. Either it
    went where the run went and the symptom did not come -- timing, a race --
    or it went somewhere else: a file the record names that is gone, a fixture
    that differs, an input the record lacks. The second is the harness's fault
    and looked exactly like the first ("0 of 12 replays"). The run stamps its
    state after every step (StateTrail); a replay compares its own at the same
    points (microide_qa.replay `follow`), and this keeps the count and the
    first place they part.

    `h=` (a hover popup, which follows the pointer's timing) is left out of the
    comparison: it flickers between a run and a faithful replay of it."""

    def __init__(self) -> None:
        self.expected: str | None = None
        self.expected_detail: str | None = None
        self.compared = 0
        self.differed = 0
        self.first: dict[str, Any] | None = None
        self.first_detail: dict[str, Any] | None = None

    @staticmethod
    def _stable(state: str) -> str:
        return " ".join(part for part in state.split(" ") if not part.startswith("h="))

    def see(self, index: int, recorded: str, actual: str, action: dict[str, Any] | None = None,
            actual_detail: str | None = None) -> None:
        recorded_detail = (action or {}).get("d")
        if recorded_detail is not None and recorded_detail != SAME_STATE:
            self.expected_detail = recorded_detail
        if actual_detail is not None and self.expected_detail is not None and DETAIL_PARTS not in self.expected_detail:
            actual_detail = actual_detail.split(DETAIL_PARTS)[0]
        if (self.first_detail is None and recorded_detail is not None and actual_detail is not None
                and self.expected_detail is not None and actual_detail != self.expected_detail):
            brief = {k: v for k, v in (action or {}).items() if k not in ("s", "d", "t")}
            self.first_detail = {"action": index, "run": self.expected_detail, "replay": actual_detail,
                                 "after": json.dumps(brief)[:160]}
        if recorded != SAME_STATE:
            self.expected = recorded
        if self.expected is None:
            return  # a prefix cut before the first full stamp: nothing to hold it against
        self.compared += 1
        if self._stable(actual) != self._stable(self.expected):
            self.differed += 1
            if self.first is None:
                brief = {k: v for k, v in (action or {}).items() if k not in ("s", "d", "t")}
                self.first = {"action": index, "run": self.expected, "replay": actual,
                              "after": json.dumps(brief)[:160]}

    def verdict(self) -> str:
        """`followed`: every compared state matched. `wobbled`: under a tenth
        differed (a transient: a popup, a frame's lag). `diverged`: the replay
        is somewhere the run never was. `unknown`: nothing to compare (a
        record from before the run stamped its states)."""
        if not self.compared:
            return "unknown"
        if not self.differed:
            return "followed"
        return "wobbled" if self.differed * 10 < self.compared else "diverged"

    def summary(self) -> dict[str, Any]:
        return {"verdict": self.verdict(), "compared": self.compared, "differed": self.differed,
                **({"first": self.first} if self.first else {}),
                **({"first_detail": self.first_detail} if self.first_detail else {})}


def action_key(action: dict[str, Any], element: dict[str, Any] | None = None) -> str:
    """A coarse name for an action, for state x action coverage: what was done
    and to which kind of thing, not where."""
    if element is not None:
        name = element.get("name", "")
        kind = element.get("kind", "?")
        head, _, rest = name.partition("/")
        if kind in ("menu", "menu-item", "button", "sidebar-view", "panel-tab", "status", "debug-section",
                    "setting", "settings-category"):
            target = name
        else:
            target = head  # rows, tabs, fields: one key per surface
        return f"{action.get('how', 'click')}:{target}"
    for key in ("line", "key", "type", "burst", "setting", "drag", "wheel", "resize", "external", "kill9",
                "drop", "focus-out", "corpus"):
        if key in action:
            value = action[key]
            if key == "line":
                return f"cmd:{str(value).split(' ', 1)[0]}"
            if key == "type":
                return f"type:{action.get('class', 'text')}"
            if key == "setting":
                return f"set:{value}"
            if key == "external":
                return f"ext:{value}"
            return f"{key}:{value if key in ('key', 'burst') else ''}"
    return "other"


class DigestTable:
    """Sorted 64-bit digests and their counts in one file (a header, the keys,
    the counts), mapped rather than parsed: every soak job shares the page
    cache's one copy, and a lookup is a binary search."""

    MAGIC = b"MQDIGST1"
    HEADER = struct.Struct("<8sQ")
    MAX_COUNT = 2**32 - 1

    def __init__(self, keys: Any = None, counts: Any = None, mapping: mmap.mmap | None = None) -> None:
        self.keys = keys if keys is not None else memoryview(b"").cast("Q")
        self.counts = counts if counts is not None else memoryview(b"").cast("I")
        self._mapping = mapping

    @classmethod
    def open(cls, path: Path) -> "DigestTable":
        try:
            with open(path, "rb") as source:
                mapping = mmap.mmap(source.fileno(), 0, access=mmap.ACCESS_READ)
        except (OSError, ValueError):
            return cls()
        if len(mapping) < cls.HEADER.size:
            return cls()
        magic, size = cls.HEADER.unpack_from(mapping)
        keys_end = cls.HEADER.size + 8 * size
        if magic != cls.MAGIC or len(mapping) != keys_end + 4 * size:
            return cls()
        view = memoryview(mapping)
        return cls(view[cls.HEADER.size:keys_end].cast("Q"), view[keys_end:].cast("I"), mapping)

    def __len__(self) -> int:
        return len(self.keys)

    def get(self, key: int) -> int:
        at = bisect.bisect_left(self.keys, key)
        return self.counts[at] if at < len(self.keys) and self.keys[at] == key else 0

    def write_merged(self, added: Counter[int], path: Path) -> None:
        """Writes this table plus `added` to `path`, atomically: the keys
        stream from the mapping, only the counts are copied."""
        counts = array("I")
        counts.frombytes(self.counts.cast("B"))
        fresh = []
        for key, count in added.items():
            at = bisect.bisect_left(self.keys, key)
            if at < len(self.keys) and self.keys[at] == key:
                counts[at] = min(self.MAX_COUNT, counts[at] + count)
            else:
                fresh.append((at, key, min(self.MAX_COUNT, count)))
        fresh.sort()
        fd, temp = tempfile.mkstemp(dir=path.parent, prefix=".digests-")
        with os.fdopen(fd, "wb") as out:
            out.write(self.HEADER.pack(self.MAGIC, len(self.keys) + len(fresh)))
            for column, item, width in ((self.keys, 1, "Q"), (memoryview(counts), 2, "I")):
                start = 0
                for entry in fresh:
                    out.write(column[start:entry[0]])
                    out.write(struct.pack("<" + width, entry[item]))
                    start = entry[0]
                out.write(column[start:])
        os.replace(temp, path)


class DigestCounts:
    """A digested table as one run sees it: the file's counts plus this run's."""

    def __init__(self, table: DigestTable, added: Counter[int]) -> None:
        self.table = table
        self.added = added

    def get(self, key: int, default: int = 0) -> int:
        return self.table.get(key) + self.added.get(key, 0) or default

    def __contains__(self, key: int) -> bool:
        return self.get(key) > 0


class Coverage:
    """States, transitions, state x action pairs and commands, with a persistent
    form the soak runner merges across runs.

    Transitions and pairs are only ever counted and looked up, never listed, so
    they are kept under a 64-bit digest of their text. As text, then as hex
    digests in the JSON, they were nearly all of a file every soak job parsed
    at start and rewrote at its end: 414 MB and 19 million keys after a month,
    1.8 GB of private memory in each of six drivers beside a 40 GB VM. They now
    live in DigestTable files beside the JSON (FORMAT 3), mapped, not parsed.
    At 20 million keys a 64-bit collision has odds of about one in fifty
    thousand, and its whole cost is one novelty misjudged.
    """

    FORMAT = 3
    # `keys`: chords pressed, by the focus that took them (the keybinding
    # inventory's coverage); `crashpoints`: durable-write boundaries killed at.
    NAMES = ("states", "transitions", "pairs", "commands", "elements", "settings", "keys", "crashpoints")
    DIGESTED = ("transitions", "pairs")

    def __init__(self) -> None:
        self.states: Counter[str] = Counter()
        self.commands: Counter[str] = Counter()
        self.elements: Counter[str] = Counter()
        self.settings: Counter[str] = Counter()
        self.keys: Counter[str] = Counter()
        self.crashpoints: Counter[str] = Counter()
        self.baseline_states: set[str] = set()  # what the loaded file had seen
        # What THIS run added, which is all merge_into writes back: no second
        # copy of the loaded file to subtract.
        self.added: dict[str, Counter[Any]] = {name: Counter() for name in self.NAMES}
        # Digested counts a JSON from before FORMAT 3 still carries; the next
        # merge moves them into the tables.
        self.legacy: dict[str, Counter[int]] = {name: Counter() for name in self.DIGESTED}
        self.transitions = DigestCounts(DigestTable(), self.added["transitions"])
        self.pairs = DigestCounts(DigestTable(), self.added["pairs"])

    @staticmethod
    def digest(text: str) -> int:
        return int.from_bytes(hashlib.blake2b(text.encode(), digest_size=8).digest(), "little")

    @staticmethod
    def table_path(path: Path, name: str) -> Path:
        return path.with_name(f"{path.stem}.{name}.bin")

    # ---- recording ---------------------------------------------------------

    def note(self, name: str, key: Any, count: int = 1) -> None:
        if name not in self.DIGESTED:
            getattr(self, name)[key] += count
        self.added[name][key] += count

    def pair_count(self, state: str, key: str) -> int:
        digest = self.digest(f"{state}\t{key}")
        return self.pairs.get(digest) + self.legacy["pairs"].get(digest, 0)

    def record(self, before: str, key: str, after: str) -> tuple[bool, bool]:
        """Records one step; returns (new state, new transition) -- new to this
        run and everything loaded before it."""
        new_state = after not in self.states and after not in self.baseline_states
        transition = self.digest(f"{before}\t{key}\t{after}")
        new_transition = transition not in self.transitions and transition not in self.legacy["transitions"]
        self.note("states", after)
        self.note("transitions", transition)
        self.note("pairs", self.digest(f"{before}\t{key}"))
        return new_state, new_transition

    # ---- persistence -------------------------------------------------------

    def to_json(self) -> dict[str, Any]:
        return {"format": self.FORMAT,
                **{name: dict(getattr(self, name)) for name in self.NAMES if name not in self.DIGESTED}}

    @classmethod
    def legacy_key(cls, key: str) -> int:
        """A digested key as a JSON before FORMAT 3 held it: text (it has a
        tab) or a 16-digit hex digest."""
        if "\t" in key:
            return cls.digest(key)
        return int.from_bytes(bytes.fromhex(key), "little")

    def absorb(self, data: dict[str, Any]) -> None:
        for name in self.NAMES:
            counts = data.get(name) or {}
            if name in self.DIGESTED:
                for key, count in counts.items():
                    self.legacy[name][self.legacy_key(key)] += count
            else:
                getattr(self, name).update(counts)

    @classmethod
    def load(cls, path: Path | None) -> "Coverage":
        coverage = cls()
        if path is not None:
            if path.exists():
                with contextlib.suppress(OSError, ValueError):
                    coverage.absorb(json.loads(path.read_text()))
            coverage.transitions.table = DigestTable.open(cls.table_path(path, "transitions"))
            coverage.pairs.table = DigestTable.open(cls.table_path(path, "pairs"))
        coverage.baseline_states = set(coverage.states)
        return coverage

    def merge_into(self, path: Path) -> None:
        """Adds what THIS run saw to the file and its tables, under an
        exclusive lock; each replaced atomically."""
        path.parent.mkdir(parents=True, exist_ok=True)
        lock_path = path.with_suffix(path.suffix + ".lock")
        with open(lock_path, "a+") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            current = Coverage()
            if path.exists():
                with contextlib.suppress(OSError, ValueError):
                    current.absorb(json.loads(path.read_text()))
            for name in self.DIGESTED:
                added = current.legacy[name] + self.added[name]
                if added:
                    table_path = self.table_path(path, name)
                    DigestTable.open(table_path).write_merged(added, table_path)
            for name in self.NAMES:
                if name not in self.DIGESTED:
                    getattr(current, name).update(self.added[name])
            fd, temp = tempfile.mkstemp(dir=path.parent, prefix=".coverage-")
            with os.fdopen(fd, "w") as out:
                json.dump(current.to_json(), out, separators=(",", ":"))
            os.replace(temp, path)


# The longest prefix a run starts from. `pick` skips longer ones, so `save`
# refuses them: before it did, 92% of the soak's corpus (4.2 GB, 29.7k files)
# was prefixes no run could use, each read and parsed by every run's pick.
MAX_PREFIX_ACTIONS = 400


class Corpus:
    """Action prefixes that reached a state first, one file per state signature
    (`<sha1>.json`: the replay header, the state, and the actions)."""

    def __init__(self, directory: Path | None):
        self.directory = directory
        if directory is not None:
            directory.mkdir(parents=True, exist_ok=True)

    @staticmethod
    def _name(state: str) -> str:
        return hashlib.sha1(state.encode()).hexdigest()[:16] + ".json"

    def save(self, state: str, header: dict[str, Any], actions: list[dict[str, Any]]) -> bool:
        """Keeps the shortest prefix per state. True when written."""
        kept = [a for a in actions if "check" not in a]
        if self.directory is None or not kept or len(kept) > MAX_PREFIX_ACTIONS:
            return False
        path = self.directory / self._name(state)
        if path.exists():
            with contextlib.suppress(OSError, ValueError):
                if len(json.loads(path.read_text()).get("actions", [])) <= len(kept):
                    return False
        record = {**header, "state": state, "actions": kept}
        fd, temp = tempfile.mkstemp(dir=self.directory, prefix=".corpus-")
        with os.fdopen(fd, "w") as out:
            json.dump(record, out)
        os.replace(temp, path)
        return True

    def prune(self) -> tuple[int, int]:
        """Deletes the prefixes no run can start from: longer than
        MAX_PREFIX_ACTIONS, or unreadable. Returns (files removed, bytes freed)."""
        removed = freed = 0
        if self.directory is None:
            return removed, freed
        for path in self.directory.glob("*.json"):
            try:
                usable = len(json.loads(path.read_text()).get("actions", [])) <= MAX_PREFIX_ACTIONS
            except (OSError, ValueError, AttributeError):
                usable = False
            if not usable:
                with contextlib.suppress(OSError):
                    size = path.stat().st_size
                    path.unlink()
                    removed, freed = removed + 1, freed + size
        return removed, freed

    def pick(self, rng: random.Random, coverage: Coverage, header: dict[str, Any],
             max_actions: int = MAX_PREFIX_ACTIONS) -> dict[str, Any] | None:
        """A prefix for this run's fixture and window size, the rarest states
        most likely (weight 1 / (1 + times the state was seen))."""
        if self.directory is None:
            return None
        entries: list[tuple[float, dict[str, Any]]] = []
        for path in sorted(self.directory.glob("*.json")):
            with contextlib.suppress(OSError, ValueError):
                record = json.loads(path.read_text())
                if record.get("fixture") != header.get("fixture") or \
                        list(record.get("size", [])) != list(header.get("size", [])) or \
                        len(record.get("actions", [])) > max_actions:
                    continue
                weight = 1.0 / (1 + coverage.states.get(record.get("state", ""), 0))
                entries.append((weight, record))
        if not entries:
            return None
        total = sum(weight for weight, _ in entries)
        pick = rng.uniform(0, total)
        for weight, record in entries:
            pick -= weight
            if pick <= 0:
                return record
        return entries[-1][1]

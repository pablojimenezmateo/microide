"""What the host server says a project holds: the list of its files, and each change
to it as it happens, in the shapes a folder on somebody's machine takes."""

from __future__ import annotations

import contextlib
import os
import shutil
import subprocess
from pathlib import Path
from typing import Callable, Iterator

import microide_qa as q
import server_wire as wire
from server_client import ServerClient
from flows_common import step
from flows_server import HostServer


class Mirror:
    """An editor's list of a host folder: the manifest, then the deltas applied to it."""

    def __init__(self, app: q.App, client: ServerClient):
        self.app, self.client = app, client
        self.listed: dict[str, wire.Row] = {}
        self._read = 0
        client.result("git/subscribe")
        client.result("watch/subscribe")
        self.whole = client.result("tree/manifest")
        self.follow()

    def follow(self) -> dict[str, wire.Row]:
        while self._read < len(self.client.heard):
            frame = self.client.heard[self._read]
            self._read += 1
            rows = wire.Rows(frame.payload)
            if frame.type == wire.TREE_ROWS:
                self.listed.update(rows.rows())
            elif frame.type == wire.WATCH_DELTA:
                for path in [rows.text() for _ in range(rows.number())]:
                    self.listed.pop(path, None)
                self.listed.update(rows.rows())
        return self.listed

    def until(self, condition: Callable[[dict[str, wire.Row]], bool], what: str) -> None:
        self.app.wait_until(lambda: condition(self.follow()), 10.0, what)
        self.app.expect(condition(self.listed), what, f"{sorted(self.listed)[:30]}")


@contextlib.contextmanager
def _folder(app: q.App, name: str) -> Iterator[Path]:
    """A folder of this flow's own; readable again at the end, whatever was denied in it."""
    root = app.work / name
    root.mkdir()
    try:
        yield root
    finally:
        for folder, _, files in os.walk(root):
            for entry in (folder, *(os.path.join(folder, file) for file in files)):
                if not os.path.islink(entry):
                    os.chmod(entry, 0o700)


def _put(path: Path, content: str) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content)
    return path


def _dead_pid() -> int:
    process = subprocess.Popen(["true"])
    process.wait()
    return process.pid


def flow_server_tree_plain_folder(app: q.App) -> None:
    """A folder that is no repository: links inside it, out of it and by absolute
    name, a file nobody may read, one that is no file, the half-written files of a
    server that died, and new files under its ignore rules."""
    with _folder(app, "plain") as root, HostServer(app) as host:
        outside = app.work / "outside.txt"
        outside.write_text("outside\n")
        _put(root / ".gitignore", "*.log\nbuilt/\n")
        _put(root / "src/a.txt", "one\n")
        _put(root / "built/out.txt", "out\n")
        _put(root / "secret.txt", "secret\n").chmod(0)
        for name, target in (("near", "src/a.txt"), ("absolute", str(root / "src/a.txt")), ("chain", str(root / "near")),
                             ("away", str(outside)), ("folder-away", str(app.work)), ("dangling", str(root / "none")),
                             ("up", "../outside.txt"), ("loop", str(root / "loop"))):
            (root / name).symlink_to(target)
        os.mkfifo(root / "pipe")
        left = root / f".a.txt.microide-{_dead_pid()}-1.tmp"
        ours = root / f".a.txt.microide-{os.getpid()}-1.tmp"
        _put(left, "half\n")
        _put(ours, "half\n")
        with host.editor(root=str(root)) as client:
            mirror = Mirror(app, client)
            rows = mirror.listed
            app.expect(mirror.whole["git"] is False and mirror.whole["rows"] == len(rows), "the list is whole", f"{mirror.whole}")
            app.expect(sorted(rows) == sorted([".gitignore", "absolute", "away", "chain", "near", "secret.txt", "src/a.txt", "up"]),
                       "it holds the files and the links to files", f"{sorted(rows)}")
            app.expect(rows["near"] == wire.Row("symlink", 0, rows["near"].mode, "src/a.txt"), "a link inside is a link")
            app.expect(rows["away"].kind == rows["absolute"].kind == "file" and rows["away"].size == len("outside\n"),
                       "a link by absolute name is the file it names")
            app.expect(rows["secret.txt"].kind == "unreadable", "a file nobody may read says so", f"{rows['secret.txt']}")
            app.expect(not left.exists() and ours.exists(), "a dead server's half-written file is removed, a live one's not")

            _put(root / "src/a.txt", "one and two\n")
            size = len("one and two\n")
            mirror.until(lambda now: now["src/a.txt"].size == now["absolute"].size == now["chain"].size == size,
                         "a change to reach the file and the links that name it")
            _put(root / "src/new/deep.txt", "deep\n")
            _put(root / "src/noise.log", "noise\n")
            _put(root / "built/more.txt", "more\n")
            mirror.until(lambda now: "src/new/deep.txt" in now, "a new file to be listed")
            (root / "secret.txt").chmod(0o600)
            mirror.until(lambda now: now["secret.txt"].kind == "file", "a file made readable to be read")
            shutil.rmtree(root / "src/new")
            mirror.until(lambda now: "src/new/deep.txt" not in now, "a removed folder's files to go")
            _put(root / ".gitignore", "built/\n")
            mirror.until(lambda now: "src/noise.log" in now, "a file no longer ignored to be listed")
            app.expect(not any(path.startswith("built/") for path in mirror.listed), "an ignored folder never was")

            root.rename(app.work / "elsewhere")
            app.expect("is not a readable directory" in client.refusal("tree/manifest"), "a folder that is gone is reported")
            (app.work / "elsewhere").rename(root)
            app.expect(client.result("tree/manifest")["rows"] == len(mirror.follow()), "and is served again when it is back")
    step(app, "a plain folder")


def flow_server_tree_limits(app: q.App) -> None:
    """A project over the limit of files: refused with the setting that raises it,
    when it opens and when it grows past it; a folder that cannot be read says so."""
    with _folder(app, "many") as root, _folder(app, "locked") as locked, HostServer(app) as host:
        for number in range(12):
            _put(root / f"f{number:02}.txt", f"{number}\n")
        with host.editor(root=str(root), settings={"max_manifest_files": 10}) as client:
            for attempt in ("at first", "again"):
                said = client.refusal("tree/manifest")
                app.expect("has over 10 files; raise Max Host Project Files" in said, f"twelve files are refused {attempt}", said)
            (root / "f10.txt").unlink()
            (root / "f11.txt").unlink()
            mirror = Mirror(app, client)
            app.expect(len(mirror.listed) == 10, "ten are listed")
            _put(root / "f10.txt", "one more\n")
            app.wait_until(lambda: "has over 10 files" in host.log(), 10.0, "the log to say the project grew past the limit")
            (root / "f10.txt").unlink()
            (root / "f00.txt").unlink()
            mirror.until(lambda now: "f00.txt" not in now and len(now) == 9, "the list to follow again once it fits")
        _put(locked / "a.txt", "a\n")
        locked.chmod(0o300)
        with host.editor(root=str(locked)) as client:
            said = client.refusal("tree/manifest")
            app.expect("cannot read" in said, "a folder that cannot be listed is reported", said)
    step(app, "the limits of a project")


def flow_server_tree_submodules(app: q.App) -> None:
    """A repository with submodules: their files are the project's, one checked out
    while the project is open appears, and a commit made elsewhere moves the list."""
    def git(folder: Path, *arguments: str) -> None:
        subprocess.run(["git", "-c", "protocol.file.allow=always", "-c", "user.name=qa", "-c", "user.email=qa@example.org",
                        *arguments], cwd=folder, env=app.tool_env, check=True, capture_output=True)

    with _folder(app, "library") as library, _folder(app, "whole") as whole, HostServer(app) as host:
        git(library, "init", "-q")
        _put(library / "lib.c", "int lib;\n")
        git(library, "add", ".")
        git(library, "commit", "-qm", "library")
        git(whole, "init", "-q")
        _put(whole / ".gitignore", "*.o\n")
        _put(whole / "main.c", "int main;\n")
        for name in ("one", "two"):
            git(whole, "submodule", "add", "-q", str(library), f"deps/{name}")
        git(whole, "add", ".")
        git(whole, "commit", "-qm", "whole")
        git(whole, "submodule", "deinit", "-q", "-f", "deps/two")
        with host.editor(root=str(whole)) as client:
            mirror = Mirror(app, client)
            app.expect(mirror.whole["git"] is True and mirror.listed["deps/one"].kind == "submodule"
                       and "deps/one/lib.c" in mirror.listed and "deps/two/lib.c" not in mirror.listed,
                       "the checked out submodule's files are listed", f"{sorted(mirror.listed)}")
            _put(whole / "deps/one/new.c", "int added;\n")
            _put(whole / "deps/one/new.o", "object\n")
            _put(whole / "main.o", "object\n")
            mirror.until(lambda now: "deps/one/new.c" in now, "a new file in a submodule to be listed")
            git(whole, "submodule", "update", "-q", "--init", "deps/two")
            mirror.until(lambda now: "deps/two/lib.c" in now, "a submodule checked out now to be listed")
            _put(whole / ".git/info/exclude", "main.c\n")
            git(whole, "rm", "-q", "--cached", "main.c")
            mirror.until(lambda now: "main.c" not in now, "a file that is no longer the repository's to go")
            app.expect("main.o" not in mirror.listed, "an object file never was", f"{sorted(mirror.listed)}")
            git(whole, "commit", "-qm", "without main")
            app.wait_until(lambda: any(frame.type == wire.NOTIFICATION and frame.body()["method"] == "watch/moved"
                                       for frame in client.heard), 10.0, "the editor to hear of the commit")
            (whole / ".git/index").write_bytes(b"DIRC broken")
            said = client.refusal("tree/manifest")
            app.expect("git ls-files failed in" in said and "index" in said, "a broken index is reported in git's words", said)
    step(app, "submodules")


def flow_server_tree_writes(app: q.App) -> None:
    """Writes, renames and deletes in a project on the host: each happens only to what
    the editor last saw, never outside the project, and one that fails says why and
    leaves neither half a file nor a temporary one."""
    with _folder(app, "written") as root, _folder(app, "elsewhere") as elsewhere, HostServer(app) as host:
        _put(root / "a.txt", "one\n")
        _put(root / "script.sh", "#!/bin/sh\n").chmod(0o750)
        _put(root / "dir/inside.txt", "inside\n")
        _put(root / "denied/kept.txt", "kept\n")
        _put(elsewhere / "secret.txt", "secret\n")
        (root / "out").symlink_to(elsewhere)
        (root / "link.txt").symlink_to("a.txt")
        os.mkfifo(root / "pipe")
        with host.editor(root=str(root)) as client:
            def read(path: str) -> dict:
                return client.result("file/read", {"path": path})["objects"][0]

            def hashed(text: str) -> str:
                return read(str(_put(elsewhere / "text", text)))["hash"]

            def write(path: Any, text: str, expect: Any = "any", **more: Any) -> dict:
                return client.write_file(path, text.encode(), expect, **more)

            def conflict(answer: dict, current: str | None, what: str) -> None:
                result = answer.get("result") or {}
                app.expect(result.get("conflict") is True and result.get("current") == (hashed(current) if current is not None else None),
                           f"{what} is a conflict that says what is there", f"{answer}")

            def refused(answer: dict, why: str, what: str) -> None:
                app.expect(why in str((answer.get("error") or {}).get("message", "")), f"{what} is refused: {why}", f"{answer}")

            app.expect((write("a.txt", "two\n", hashed("one\n")).get("result") or {}).get("hash") == hashed("two\n")
                       and (root / "a.txt").read_text() == "two\n", "a write over what was seen is done")
            conflict(write("a.txt", "three\n", hashed("one\n")), "two\n", "a write over an older text")
            conflict(write("a.txt", "three\n", "absent"), "two\n", "a new file where one is")
            conflict(write("gone.txt", "x\n", hashed("x\n")), None, "a write to a file that is gone")
            write("script.sh", "#!/bin/sh\ntrue\n", hashed("#!/bin/sh\n"))
            app.expect((root / "script.sh").stat().st_mode & 0o777 == 0o750, "a program stays one")
            write("new/deep/file.txt", "deep\n", "absent", mode=0o600)
            app.expect((root / "new/deep/file.txt").read_text() == "deep\n"
                       and (root / "new/deep/file.txt").stat().st_mode & 0o777 == 0o600, "folders on the way are made")
            refused(write("a.txt/x", "x\n"), "is not a directory on the host", "a file under a file")
            refused(write("out/secret.txt", "mine\n"), "is not a directory on the host", "a file through a link that leaves")
            refused(write("pipe", "x\n"), "is not a regular file on the host", "a write into a pipe")
            refused(write("dir", "x\n"), "is not a regular file on the host", "a write over a folder")
            for path in ("../elsewhere/secret.txt", "/etc/passwd", "", "a//b", "./a.txt"):
                app.expect("error" in write(path, "x\n"), f"{path!r} is no path in the project")
            refused(write(7, "x\n"), "needs a path", "a number for a path")
            refused(write("a.txt", "x\n", "whatever"), "needs a path and an expect", "an unknown expectation")

            def op(name: str, path: str, **more: Any) -> dict:
                return client.request("fs/op", {"op": name, "path": path, **more})

            app.expect("result" in op("rename", "a.txt", to="moved/b.txt", expect=hashed("two\n"))
                       and (root / "moved/b.txt").read_text() == "two\n" and not (root / "a.txt").exists(), "a file is renamed")
            conflict(op("rename", "moved/b.txt", to="script.sh"), "#!/bin/sh\ntrue\n", "a rename onto a file")
            conflict(op("rename", "moved/b.txt", to="c.txt", expect=hashed("older\n")), "two\n", "a rename of another text")
            conflict(op("rename", "a.txt", to="c.txt"), None, "a rename of nothing")
            refused(op("rename", "moved/b.txt", to="script.sh/c"), "is not a directory", "a rename under a file")
            app.expect("result" in op("mkdir", "made/deep") and (root / "made/deep").is_dir()
                       and "result" in op("mkdir", "made/deep"), "a folder is made, and made again")
            refused(op("mkdir", "script.sh"), "script.sh", "a folder where a file is")
            refused(op("mkdir", "script.sh/x"), "is not a directory", "a folder under a file")
            conflict(op("delete", "dir"), None, "deleting a folder that holds something")
            conflict(op("delete", "moved/b.txt", expect=hashed("older\n")), "two\n", "deleting another text")
            app.expect("result" in op("delete", "moved/b.txt", expect=hashed("two\n")) and "result" in op("delete", "made/deep")
                       and not (root / "made/deep").exists(), "a file and an empty folder are deleted")
            app.expect("result" in op("delete", "a.txt"), "deleting nothing is done already")
            conflict(op("delete", "a.txt", expect=hashed("x")), None, "deleting a text that is gone")
            app.expect("result" in op("delete", "link.txt") and not (root / "link.txt").is_symlink()
                       and (root / "script.sh").exists(), "a link is deleted, not what it names")
            refused(op("chmod", "script.sh"), "needs a known op", "an unknown operation")

            (root / "denied").chmod(0o500)
            refused(write("denied/kept.txt", "x\n"), "Permission denied", "a write in a folder that is read-only")
            refused(op("delete", "denied/kept.txt"), "Permission denied", "a delete there")
            refused(op("rename", "denied/kept.txt", to="kept.txt"), "Permission denied", "a rename out of there")
            refused(op("mkdir", "denied/sub"), "Permission denied", "a new folder there")
            (root / "denied").chmod(0)
            refused(write("denied/kept.txt", "x\n"), "Permission denied", "a write in a folder that is closed")
            (root / "denied").chmod(0o700)

            app.expect(read(str(elsewhere / "secret.txt")).get("hash") == hashed("secret\n"), "a file outside is read by its whole path")
            app.expect(read(str(root / "nothing")).get("missing") is True, "one that is gone is missing")
            app.expect("is not a regular file" in read(str(root / "pipe")).get("error", "")
                       and "is not a regular file" in read("/dev/zero").get("error", ""), "a device is not read")
            (elsewhere / "secret.txt").chmod(0)
            app.expect("cannot open" in read(str(elsewhere / "secret.txt")).get("error", ""), "one that is closed says so")
            refused(client.request("file/read", {"path": "a.txt"}), "needs an absolute path", "half a path")
        left = sorted(str(path.relative_to(root)) for path in root.rglob("*"))
        app.expect(left == ["denied", "denied/kept.txt", "dir", "dir/inside.txt", "made", "moved", "new", "new/deep",
                            "new/deep/file.txt", "out", "pipe", "script.sh"], "nothing else is left", f"{left}")
        app.expect((root / "denied/kept.txt").read_text() == "kept\n", "what was refused changed nothing")
    step(app, "writes in a project on the host")


FLOWS: dict[str, Callable[[q.App], None]] = {
    "server-tree-plain-folder": flow_server_tree_plain_folder,
    "server-tree-writes": flow_server_tree_writes,
    "server-tree-limits": flow_server_tree_limits,
    "server-tree-submodules": flow_server_tree_submodules,
}

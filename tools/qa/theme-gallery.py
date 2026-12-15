#!/usr/bin/env python3
"""Every colour theme over a fixed set of scenes, as contact sheets.

    tools/qa/theme-gallery.py [--out DIR] [--theme ID]... [--theme-file FILE]...
                              [--scene NAME]... [--binary PATH]

Each scene starts a fresh microide (its own Xvfb, config and HOME) on
capture-media's taskflow fixture, puts it in the scene's state and shoots it
under every theme. A --theme-file is copied into that app's themes folder and
loaded with theme-reload, the user's own path, so a palette is tried without a
rebuild; its id is the file's name without .theme, and a refused file stops the
run with the app's reason. With no --theme, every theme the app lists is shot.

Writes <out>/<scene>/<theme>.png, one sheet per theme (<out>/theme-<id>.png)
and one per scene (<out>/scene-<name>.png). The default out is build/theme-gallery.
"""
from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools" / "qa"))

import microide_qa as q  # noqa: E402
from PIL import Image, ImageDraw, ImageFont  # noqa: E402

FIXTURE_DATE = "2026-06-14T10:00:00"
THUMB_SCALE = 0.5
LABEL_HEIGHT = 30
GAP = 12
SHEET_COLUMNS = 2

GALLERY_NOTE = """# Gallery

A paragraph with **bold**, *emphasis*, `inline code` and [a link](README.md).

## A list and a quote

- the first item
- the second, with `code`
  1. a nested ordered item

> A quoted line, as a note would cite it.

```cpp
int Scheduler::run() {
    return 42;  // a comment
}
```

| Role | Use |
| --- | --- |
| accent | the selected one of a set |
| muted | text that steps back |
"""

COLOUR_TEST = r'''import sys
w = sys.stdout.write
w("16 colours, foreground (normal, then bright):\n")
for base in (30, 90):
    w(" ".join(f"\x1b[{base + i}m{base + i:>3} Ab\x1b[0m" for i in range(8)) + "\n")
w("16 colours, background:\n")
for base in (40, 100):
    w(" ".join(f"\x1b[{base + i}m {base + i:>3} \x1b[0m" for i in range(8)) + "\n")
w("text over each background:\n")
for i in range(8):
    w(f"\x1b[4{i}m\x1b[3{7 - i}m fg {7 - i} on bg {i} \x1b[0m ")
w("\n")
w("\x1b[1mbold\x1b[0m \x1b[2mdim\x1b[0m \x1b[3mitalic\x1b[0m \x1b[4munderline\x1b[0m "
  "\x1b[7minverse\x1b[0m \x1b[9mstrike\x1b[0m \x1b[1;31mbold red\x1b[0m \x1b[2;32mdim green\x1b[0m "
  "\x1b[7;34minverse blue\x1b[0m\n")
w("256 colours:\n")
for row in range(6):
    w("".join(f"\x1b[48;5;{16 + row * 36 + col}m  " for col in range(36)) + "\x1b[0m\n")
w("".join(f"\x1b[48;5;{232 + i}m  " for i in range(24)) + "\x1b[0m\n")
w("true colour:\n")
w("".join(f"\x1b[48;2;{i * 4};{255 - i * 4};128m " for i in range(64)) + "\x1b[0m\n")
w("COLOUR-TEST-DONE\n")
'''

DIFF_EDIT = (
    "void Scheduler::add(std::string name, int priority, int cost) {\n"
    "    queue_.push_back(Task{std::move(name), priority, cost});\n"
    "}",
    "void Scheduler::add(std::string name, int priority, int cost) {\n"
    "    if (name.empty()) {\n"
    "        return;\n"
    "    }\n"
    "    queue_.push_back(Task{std::move(name), priority, std::max(0, cost)});\n"
    "}",
)


def theme_ids(app: q.App) -> list[str]:
    """The theme setting's choices, in the picker's order: a query, so no reply
    toast lands in the shots."""
    for row in app.query("settings"):
        if row["id"] == "editor.colorscheme":
            return list(row.get("enumValues", []))
    raise SystemExit("theme-gallery: the app lists no editor.colorscheme setting")


def sheet_layout(count: int, cell: tuple[int, int], columns: int = SHEET_COLUMNS) -> tuple[tuple[int, int], list[tuple[int, int]]]:
    """The size of a sheet of `count` labelled cells and each cell's top left."""
    columns = max(1, min(columns, count))
    rows = (count + columns - 1) // columns
    width, height = cell
    pitch_x, pitch_y = width + GAP, height + LABEL_HEIGHT + GAP
    origins = [(GAP + (i % columns) * pitch_x, GAP + (i // columns) * pitch_y) for i in range(count)]
    return (GAP + columns * pitch_x, GAP + rows * pitch_y), origins


def label_font() -> ImageFont.ImageFont:
    try:
        return ImageFont.load_default(size=18)
    except TypeError:
        return ImageFont.load_default()


def write_sheet(path: Path, cells: list[tuple[str, Path]]) -> None:
    thumbs = []
    for label, shot in cells:
        with Image.open(shot) as image:
            size = (int(image.width * THUMB_SCALE), int(image.height * THUMB_SCALE))
            thumbs.append((label, image.convert("RGB").resize(size, Image.LANCZOS)))
    if not thumbs:
        return
    cell = (max(t.width for _, t in thumbs), max(t.height for _, t in thumbs))
    size, origins = sheet_layout(len(thumbs), cell)
    sheet = Image.new("RGB", size, (40, 40, 40))
    draw = ImageDraw.Draw(sheet)
    font = label_font()
    for (label, thumb), (x, y) in zip(thumbs, origins):
        draw.text((x, y + 4), label, fill=(235, 235, 235), font=font)
        sheet.paste(thumb, (x, y + LABEL_HEIGHT))
    sheet.save(path)


def build_fixture(dest: Path) -> None:
    subprocess.run(["bash", str(REPO / "tools" / "capture-media" / "make-fixture.sh"), str(dest)],
                   check=True, stdout=subprocess.DEVNULL)
    (dest / "GALLERY.md").write_text(GALLERY_NOTE)
    (dest / "colours.py").write_text(COLOUR_TEST)
    env = {"GIT_AUTHOR_DATE": FIXTURE_DATE, "GIT_COMMITTER_DATE": FIXTURE_DATE, "PATH": "/usr/bin:/bin"}
    subprocess.run(["git", "-C", str(dest), "add", "GALLERY.md", "colours.py"], check=True)
    subprocess.run(["git", "-C", str(dest), "commit", "-q", "-m", "Add the gallery's note and colour test"],
                   check=True, env=env)


def git(root: Path, *args: str) -> None:
    subprocess.run(["git", "-C", str(root), *args], check=False,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def edit_scheduler(root: Path) -> None:
    path = root / "src" / "scheduler.cpp"
    old, new = DIFF_EDIT
    path.write_text(path.read_text().replace(old, new))


def need(app: q.App, predicate: Callable[[], bool], timeout: float, what: str) -> None:
    """Waits for `what`, or stops the run: a shot without it would pass for one."""
    if not app.wait_until(predicate, timeout, what):
        raise SystemExit(f"theme-gallery: timed out waiting for {what}")


def park_pointer(app: q.App) -> None:
    app.move(8, 8)


def dismiss(app: q.App) -> None:
    app.key("Escape")
    app.key("Escape")


def open_source(app: q.App) -> None:
    app.send("open", "src/scheduler.cpp")
    app.send("sidebar-show", "tree")
    app.send("focus", "editor")


def prepare_source(app: q.App, root: Path) -> None:
    open_source(app)


def prepare_editor(app: q.App, root: Path) -> None:
    open_source(app)
    app.send("qa.gallery.problems")
    app.key("ctrl+f")
    app.type("total")


def prepare_diff(app: q.App, root: Path) -> None:
    edit_scheduler(root)
    app.send("review-branch")


def prepare_merge(app: q.App, root: Path) -> None:
    git(root, "merge", "--no-edit", "feature/stable-sort")
    app.send("review-conflicts")


def prepare_changes(app: q.App, root: Path) -> None:
    edit_scheduler(root)
    (root / "NOTES.txt").write_text("an untracked file\n")
    open_source(app)
    app.send("sidebar-show", "git")
    app.send("git-refresh")
    app.wait_git_settled()


def show_palette(app: q.App) -> None:
    dismiss(app)
    app.send("command-palette")
    app.type("the")


def show_menu(app: q.App) -> None:
    dismiss(app)
    app.click_named("menu:View")
    items = app.elements("menu-item")
    if len(items) > 2:
        app.hover_named(items[2]["name"])


def show_toasts(app: q.App) -> None:
    app.send("qa.gallery.toasts")


def show_hover(app: q.App) -> None:
    park_pointer(app)
    need(app, lambda: app.ui()["popups"]["hover"] is None, 4.0, "the last card to go")
    need(app, app.lsp_ready, 15.0, "the gallery's language server")
    app.move(*app.text_point(8, 18))
    need(app, lambda: bool((app.ui()["popups"]["hover"] or {}).get("text")), 15.0, "the gallery's hover card")


def prepare_settings(app: q.App, root: Path) -> None:
    app.send("settings")


def prepare_markdown(app: q.App, root: Path) -> None:
    app.send("open", "GALLERY.md")
    app.send("focus", "editor")
    app.send("markdown-view-toggle")


def prepare_terminal(app: q.App, root: Path) -> None:
    app.send("term")
    app.send("panel-maximize")
    app.settle(1.0)
    app.send("type", "PS1='$ '; clear; python3 colours.py")
    app.send("key", "enter")
    need(app, lambda: "COLOUR-TEST-DONE" in terminal_text(app), 15.0, "the colour test")


def terminal_text(app: q.App) -> str:
    tabs = app.query("terminals")
    return app.query("terminal-output", {"tab": len(tabs) - 1, "pane": 0, "lines": 60}).get("text", "")


def nothing(app: q.App) -> None:
    return None


@dataclass(frozen=True)
class Scene:
    name: str
    prepare: Callable[[q.App, Path], None]
    show: Callable[[q.App], None] = nothing


SCENES = (
    Scene("editor", prepare_editor),
    Scene("diff", prepare_diff),
    Scene("merge", prepare_merge),
    Scene("changes", prepare_changes),
    Scene("palette", prepare_source, show_palette),
    Scene("menu", prepare_source, show_menu),
    Scene("toasts", prepare_source, show_toasts),
    Scene("hover", prepare_source, show_hover),
    Scene("settings", prepare_settings),
    Scene("markdown", prepare_markdown),
    Scene("terminal", prepare_terminal),
)


def load_theme_files(app: q.App, files: list[Path]) -> None:
    if not files:
        return
    folder = app.work / "config" / "microide" / "themes"
    folder.mkdir(parents=True, exist_ok=True)
    for file in files:
        shutil.copyfile(file, folder / file.name)
    app.send("theme-reload")
    listed = set(theme_ids(app))
    refused = [file.name for file in files if file.stem not in listed]
    if refused:
        reasons = [n.get("message", "") for n in app.query("notifications")]
        raise SystemExit(f"theme-gallery: not loaded: {', '.join(refused)}\n  " + "\n  ".join(reasons))


def shoot_scene(scene: Scene, fixture: Path, out: Path, args: argparse.Namespace,
                wanted: list[str]) -> list[tuple[str, Path]]:
    root = out / "work" / scene.name
    shutil.rmtree(root, ignore_errors=True)
    shutil.copytree(fixture, root, symlinks=True)
    shots = []
    with q.App.launch(project=root, binary=args.binary, plugins=("qa-gallery",)) as app:
        load_theme_files(app, args.theme_file)
        themes = theme_ids(app)
        missing = sorted(set(wanted) - set(themes))
        if missing:
            raise SystemExit(f"theme-gallery: no theme {', '.join(missing)}; the app lists {', '.join(themes)}")
        park_pointer(app)
        if app.ui()["panel"]["visible"]:
            app.send("panel-toggle")
        scene.prepare(app, root)
        app.settle(1.0)
        for theme_id in (t for t in themes if not wanted or t in wanted):
            app.send("colorscheme", theme_id)
            scene.show(app)
            app.settle(0.4)
            app.settle_quiet(most=2.0)
            path = out / scene.name / f"{theme_id}.png"
            path.parent.mkdir(parents=True, exist_ok=True)
            app.grab().save(path)
            shots.append((theme_id, path))
        print(f"theme-gallery: {scene.name}: {len(shots)} shots", flush=True)
    return shots


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=Path, default=REPO / "build" / "theme-gallery")
    parser.add_argument("--theme", action="append", default=[], help="a theme id to shoot (default: every one)")
    parser.add_argument("--theme-file", action="append", default=[], type=Path,
                        help="a .theme file to load first, as a user theme")
    parser.add_argument("--scene", action="append", default=[], choices=[s.name for s in SCENES])
    parser.add_argument("--binary", type=Path, default=None)
    args = parser.parse_args()
    for file in args.theme_file:
        if file.suffix != ".theme" or not file.is_file():
            parser.error(f"--theme-file {file}: not a .theme file")
    args.theme_file = [file.resolve() for file in args.theme_file]

    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    fixture = out / "work" / "fixture"
    build_fixture(fixture)
    scenes = [s for s in SCENES if not args.scene or s.name in args.scene]
    started = time.monotonic()
    by_scene: dict[str, list[tuple[str, Path]]] = {}
    for scene in scenes:
        by_scene[scene.name] = shoot_scene(scene, fixture, out, args, args.theme)

    by_theme: dict[str, list[tuple[str, Path]]] = {}
    for scene_name, shots in by_scene.items():
        write_sheet(out / f"scene-{scene_name}.png", shots)
        for theme_id, path in shots:
            by_theme.setdefault(theme_id, []).append((scene_name, path))
    for theme_id, cells in by_theme.items():
        write_sheet(out / f"theme-{theme_id}.png", cells)
    shutil.rmtree(out / "work", ignore_errors=True)
    print(f"theme-gallery: {len(by_theme)} themes x {len(by_scene)} scenes in {time.monotonic() - started:.0f}s; "
          f"sheets in {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

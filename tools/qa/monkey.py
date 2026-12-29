"""The seeded monkey: coverage-steered random actions over the running window.

Each step draws an action, runs it through the App (which records it for the
replay file), settles until the app's log is quiet, and checks every oracle: the
App's always-on ones (crash, the redraw verifier's QA-STALE, sanitizer and
allocator reports, focus/bounds/overlap, the chrome-vs-buffer state oracle) and
the monkey's own (monkey_oracles: bytes on disk around saves and kill -9s, undo
algebra, leaks, control latency). See dev-docs/project/safety-plan.md W1.

**Reach.** Actions come from weighted sources (a profile sets the weights):

  element   a named on-screen element: click, hover, double/triple, right,
            middle and modifier clicks
  text      clicks and drags inside the editor's text: shift/alt/ctrl clicks,
            word/line selection, drag-select, column select, text drag and drop
  chord     the app's own keybindings (`keybindings` query) and navigation keys
  command   control commands from the live catalogue with hostile arguments
  type      typing: words, code, Unicode (CJK, emoji, combining marks, RTL),
            tabs; long lines and pastes go through the paste path
  burst     key repeat (the same key 5-40 times) or several actions with no
            settle and no check between (timing stress)
  drag      dividers, tabs and panel tabs
  wheel     scrolling, with Ctrl (zoom) and Shift (horizontal)
  point     a free click anywhere safe
  setting   `set-setting` over the live catalogue (ui.scale, theme, wrap, ...)
  window    resize from tiny to the screen, focus loss
  terminal  shell commands in the panel's terminal (output floods, alternate
            screen, titles, a pager, Ctrl+C), bells and desktop notifications
            (OSC 9/777) -- some while another application has the focus -- and
            an image on the clipboard pasted in
  file      open or drop the odd files seeded under qa-weird/ (CRLF, mixed,
            Latin-1, binary, a long line, Unicode names)
  external  the outside world: rewrites, creates, renames, deletes, chmods,
            symlinks (loops, dangling) and git (commit, branch switch, stash,
            a conflicting merge, working trees added, locked and deleted),
            recorded so a replay redoes them
  kill9     SIGKILL and relaunch on the same profile (the data-loss oracle)

**Steering.** A state signature per step (monkey_model.state_signature) feeds a
coverage model: within a source, an action already tried in this state is drawn
less often; a source whose actions keep reaching unseen states or transitions is
drawn more. With `--coverage` the model is the soak runner's, merged across
runs; with `--corpus` a run may start by replaying a saved prefix that reached a
rare state, and saves the prefixes of the states it reaches first.

**Findings.** A finding is recorded and exploration continues; a crash is
recorded and the app relaunched on the same profile (which exercises session
restore). Findings are deduplicated per run by signature (findings.py) and
listed in `findings.json` beside the evidence directories.

The `commands` and `editor` profiles are the former command fuzzer's, kept as
they were: TD-2026-09-07-291 and its seeds are referenced from the TD ledger.
"""

from __future__ import annotations

import contextlib
import json
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import threading
import time
import zlib
from pathlib import Path
from typing import Any, Callable

import findings as fnd
import microide_qa as q
import monkey_model as mm
import diff_variants as dv
import monkey_oracles as mo
import remote_host as rh
import scaling as sc
import x_clipboard as xc

# Every command name the palette registers, so the sweep cannot silently stop
# covering a verb that was added after it was written. Regenerate with:
#   grep -oE 'ActionId::[A-Za-z]+, "[a-z0-9-]+"' \
#       src/workspace/registries/WorkspaceCommandRegistry.cpp | sed 's/.*, "//;s/"//'
# Deliberately excluded: `quit` (ends the run), `project-open`/`project-close`
# (re-roots the session away from the scratch copy; the `project` source opens
# and closes a second scratch copy instead), and the `debug-`/`tests-`
# verbs that launch external processes. The default profile reads the live
# catalogue instead (the `commands` query) and excludes FORBIDDEN_COMMANDS.
MIXED_VERBS = """
about add-cursor-all-matches add-cursor-next-match branch-review-comment breakpoint-clear
close-group code-actions colorscheme command-palette compare compare-clipboard compare-files
completion copy copy-line-down copy-line-up cut delete-line files find find-next find-previous
find-references focus focus-group-down focus-group-left focus-group-right focus-group-up
focus-other-group fold fold-all format-document format-json git-refresh goto goto-declaration
goto-definition goto-implementation goto-type-definition indent-lines indent-width
insert-line-above insert-line-below insert-snippet jump jump-to-matching-bracket
keyboard-shortcuts layout-mode-toggle mark-branch-file-reviewed mark-branch-hunk-reviewed merge
move-group-down move-group-left move-group-right move-group-up move-line-down move-line-up
next-diagnostic open outdent-lines paste plugins-reload previous-diagnostic project-search redo
rename-symbol reopen reveal-in-tree review-branch review-commit review-conflicts save search
select-all settings sidebar-close sidebar-hide sidebar-show sidebar-toggle signature-help
soft-tabs sort-lines-ascending sort-lines-descending split-down split-right status-bar-toggle
tab tabmove tab-size tabswitch term term-close term-select-all terminal-find toggle-block-comment
toggle-editor-add-cursor-at-match toggle-editor-auto-close toggle-editor-folding
toggle-editor-indent-guides toggle-editor-line-ops toggle-editor-render-whitespace
toggle-editor-save-trim toggle-editor-smart-indent toggle-editor-snippets
toggle-editor-sticky-scroll toggle-editor-surround toggle-fold toggle-line-comment toggle-theme
tree tree-refresh type undo unfold unfold-all unmark-branch-file-reviewed
unmark-branch-hunk-reviewed workspace-symbol wrap
""".split()

# Arguments chosen to hit the parse and clamp paths: empty, out of range, wrong
# type, whitespace-only, quoted, traversal, and a format specifier.
MIXED_ARGS = ["", "0", "-1", "1", "999999", "abc", "on", "off", "HEAD", "HEAD~2", "list",
              "  ", "a b", '"q"', "..", "/etc/passwd", "%s", "\\n"]

# Text that has broken layout before: wide glyphs, combining marks, a long line.
EDITOR_TEXT = ["alpha", "b", "  ", "é", "你好", "\U0001F600", "x" * 200, "\t", "}", "//"]

# What the monkey types, by class (the class is part of the action key, so the
# steering spreads over classes per state).
TEXT_CLASSES: dict[str, list[str]] = {
    "word": ["alpha", "b", "foo bar", "  ", "x" * 40, "}", "{", "//", "\n", "(", "\"", "'", "<", ">",
             "#include", "int main() {\n", "return 0;", "\n\n", "    ", ";", "[]", "TODO",
             # What the notes the outside world writes hold (apply_note_external):
             # typed into the Notes filter, it matches by content, in every scope.
             "qa-needle-1"],
    "unicode": ["é", "ñandú", "Grüße", "你好世界", "日本語のテキスト", "\U0001F600", "👍🏽", "👨‍👩‍👧",
                "e\u0301", "a\u0308\u0304", "مرحبا بالعالم", "שלום", "\u200b", "Ω≈ç√∫", "ﬁ", "𝔘𝔫𝔦"],
    "control": ["\t", "\t\t", "\n", "\n\n\n"],
}
# Pasted through the control channel's `type` (the paste path): too long to type
# a key at a time, or carrying characters no key does (a CR).
# A review comment left on the branch review a `review-branch` just opened, as
# the next command step. Drawn independently, the comment's command found a
# branch review open too seldom to leave one, so the rows that copy or send
# the comments (Git menu, a Source Control entry's and the review scope's
# context menus) were never enabled, and never reached.
REVIEW_NOTES = ["looks right", "why the extra copy here?", "nit: rename", "ünïcødé 注释 note", "x" * 300]

PASTE_TEXTS = [
    "x" * 3000,
    "word " * 800,
    "".join(f"line {i}\n" for i in range(400)),
    "one\r\ntwo\r\nthree\r\n",
    "mixed\r\nends\nhere\r",
    "\t".join(["col"] * 60),
    "你好" * 500,
    "a\u0300" * 300,
    "\U0001F600" * 200,
]
# What only another application leaves on the clipboard: what the app's own copy
# never produces (App.foreign_clipboard; surface-extra.toml).
FOREIGN_CLIPBOARD_TEXTS = [
    "",
    "\r\n",
    "a\rb\rc",
    "x" * 200_000,
    "path/with spaces/and\ttab.txt\n",
    "\u00a0non-breaking\u00a0spaces\u00a0",
    "trailing whitespace   \n\t\n",
    "\ufeffbom at the start",
    "line\u2028separator\u2029paragraph",
]

# What the pointer must never press: it ends the run or opens a native dialog that
# blocks the event loop on a portal nobody answers under Xvfb.
# Maximize too: the harness, not a window manager, owns the window's size, and
# Maximize sits beside Close -- a press aimed at it from a layout read before a
# resize or a scale change settled landed on Close and ended the run.
# Layout units kept clear around a forbidden element (Monkey._inside).
FORBIDDEN_MARGIN = 2
FORBIDDEN_ELEMENTS = ("button:window/close", "button:window/minimize", "button:window/maximize")
FORBIDDEN_LABELS = ("Quit", "Exit", "Open File…", "Open Folder", "Save As", "Close Window",
                    "Open Font", "Choose Font", "qa-worktree")
# The directories of the working trees the external source adds beside the
# project (apply_external "git-worktree"). Git: Switch Worktree… lists them, and
# choosing one opens it as a project: the run would leave its scratch copy, as
# `project-open` would. The rows are listed, filtered and painted; they are never
# chosen (FORBIDDEN_LABELS for the pointer, _activation_chooses_forbidden for the
# keys). The row of the project itself is. qa scenario git-worktree-switch opens one.
WORKTREE_PREFIX = "qa-worktree"
FORBIDDEN_BINDINGS = ("quit", "open-file", "open-folder", "project-open", "save-as")
# Commands the default profile's command source never sends: they end the run,
# re-root the session away from the scratch copy, open a native dialog, or start
# an external debugger/test process the fixture has no adapter for.
FORBIDDEN_COMMANDS = {"quit", "project-open", "project-close", "open-file", "open-folder", "save-as",
                      "set-setting", "key", "pointer", "restart"}
FORBIDDEN_COMMAND_PREFIXES = ("debug-", "tests-", "remote-", "breakpoint-")
# `set-setting` never touches these: the session restore the
# kill -9 oracle relies on, and the remote settings that say how a host is
# reached -- a command or a socket directory of the monkey's choosing would
# point the app at whatever is there (this user's own server, once: the session
# runs inside one). The remote tunables (credits, budgets, prediction) are set
# like any other setting: nothing reached them while every `remote.` was barred.
FORBIDDEN_SETTING_PREFIXES = ("session.restore_on_launch", "remote.ssh_command",
                              "remote.server_command", "remote.server_install", "remote.server_socket_dir")
# Settings drawn more often: the ones whose changes reshape layout and painting.
INTERESTING_SETTINGS = ("ui.scale", "editor.wrap", "editor.font_size", "editor.colorscheme",
                        "editor.fold.sticky_scroll.enabled", "editor.tab_size", "ui.layout_mode",
                        "editor.line_numbers", "editor.view.render_whitespace", "plugins.code_lens_above",
                        "ui.show_status_bar", "terminal.font_size", "editor.inlay_hints.enabled",
                        "editor.autosave", "editor.save.trim_trailing_whitespace",
                        "editor.save.ensure_final_newline", "editor.line_endings")
STRING_VALUES = ["", "x", "  ", "/nonexistent", "monospace", "DejaVu Sans Mono", "*.md", "src", "%s", "a,b"]
SCALE_VALUES = ["1", "1.25", "1.5", "1.75", "2", "0.5", "3", "1.1"]

# Readings an input method composes, and what each converts to on commit.
IME_READINGS = ["\u304b\u3093\u3058", "\u306b\u307b\u3093\u3054", "ni hao", "\u3142\u314f\u3131", "\u0627\u0644"]
IME_CONVERSIONS = {"\u304b\u3093\u3058": ["\u6f22\u5b57", "\u611f\u3058"],
                   "\u306b\u307b\u3093\u3054": ["\u65e5\u672c\u8a9e"], "ni hao": ["\u4f60\u597d"],
                   "\u3142\u314f\u3131": ["\ubc15"]}

# Shell lines for the terminal source.
TERMINAL_LINES = [
    "ls -la\n", "echo héllo wörld 你好\n", "printf '\\033[31mred\\033[0m \\033[1mbold\\033[0m\\n'\n",
    "seq 1 400\n", "cat README.md\n", "yes | head -n 3000\n", "clear\n", "tput cols; tput lines\n",
    "printf '\\033]0;title-%s\\007' $RANDOM\n", "printf '\\033[?1049h\\033[2J alt screen'; sleep 0.4; "
    "printf '\\033[?1049l'\n", "less README.md\n", "q", "printf '%0.s-' $(seq 1 500); echo\n",
    "printf 'no newline at the end'\n", "for i in $(seq 1 30); do echo $i; sleep 0.01; done\n",
    "git status\n", "git log --oneline | head\n", "printf '\\t|\\ttabs\\n'\n", "echo $COLUMNS\n",
]
# What a program rings or announces (BEL, OSC 9, OSC 777): a tab mark and a toast
# inside the window, the window flagged and a desktop notification (the
# notify-send stand-in, microide_qa.DESKTOPBIN) when another application has the
# focus. Markup, a body past the length cap, text past ASCII, empty fields and a
# loop faster than the one-a-second limit. And OSC 7501 program status (the Agents
# view, the needs-you tab marks): a blocked agent with a question, a nested child
# and its clear, a result, a prompt (OSC 133 A) dropping the transient records,
# malformed and over-long reports, more records than the per-terminal cap, and a
# loop of state changes.
TERMINAL_ALERTS = [
    "printf '\\a'",
    "printf '\\033]9;qa: the build finished\\007'",
    "printf '\\033]777;notify;qa title;qa body\\007'",
    "printf '\\033]777;notify;<b>bold & co</b>;%s\\007' \"$(printf 'x%.0s' $(seq 1 700))\"",
    "printf '\\033]9;h\\303\\251llo \\344\\275\\240\\345\\245\\275 \\360\\237\\230\\200\\007'",
    "printf '\\033]777;notify;;\\007'",
    "for i in 1 2 3 4 5 6; do printf '\\033]9;loop %s\\007' $i; sleep 0.05; done",
    "printf '\\033]7501;state=blocked:kind=question:app=qa-agent:msg=V2hpY2ggYnJhbmNoPw\\007'",
    "printf '\\033]7501;state=working:id=sub/task:progress=40:title=U3RlcA\\007'",
    "printf '\\033]7501;state=clear:id=sub\\007'",
    "printf '\\033]7501;state=done:app=qa-job:msg=YnVpbGQgb2s\\033\\\\'",
    "printf '\\033]7501;state=error:id=deploy:msg=w6kgZmFpbGVk\\007'",
    "printf '\\033]133;A\\007'",
    "printf '\\033]7501;?\\007'",
    "printf '\\033]7501;state=sleeping\\007\\033]7501;state=done:msg=A\\007\\033]7501;state=done:id=a//b\\007'",
    "printf '\\033]7501;state=done:title=%s\\007' \"$(head -c 600 /dev/zero | base64 -w0)\"",
    "for i in $(seq 1 300); do printf '\\033]7501;state=working:id=r%s\\007' $i; done",
    "for s in working blocked done error idle; do printf '\\033]7501;state=%s:app=qa-loop\\007' $s; sleep 0.03; done",
    "printf '\\033]7501;state=clear\\007'",
]
TERMINAL_LINES += [alert + "\n" for alert in TERMINAL_ALERTS]
# What a full-screen program does to the screen, which no shell line above does:
# lines inserted and deleted inside scroll margins, the screen scrolled both
# ways, characters erased, inserted, deleted and repeated, the caret's shape,
# the cursor position asked for (the answer read, or it would be typed at the
# prompt), a tab stop set and cleared, the pointer's shape named (OSC 22), and
# the 256-colour palette beside direct colour.
# Not one of these handlers had run in 637 coverage jobs.
TERMINAL_SCREEN = [
    "printf '\\033[2;8r\\033[5;1Hmargins\\033[3L\\033[2M\\033[2S\\033[1T\\033[r\\033[9;1H'",
    "printf 'abcdef\\033[4D\\033[2X\\033[2@\\033[1P\\n=\\033[30b\\n'",
    "for s in 1 2 3 4 5 6 0; do printf '\\033[%s q' $s; sleep 0.05; done",
    "printf '\\033[6n'; read -rs -t 1 -d R at; printf '\\033[?6n'; read -rs -t 1 -d R at; echo",
    "printf '\\033[3g\\033[1;9H\\033H\\033[1;1H\\tx\\033[g\\n'",
    "printf '\\033[5;40r\\033[?6h\\033[1;1Horigin\\033[?6l\\033[r\\n'",
    "for n in pointer text wait nosuch ''; do printf '\\033]22;%s\\007' \"$n\"; sleep 0.05; done",
    "printf '\\033[?25l'; sleep 0.2; printf '\\033[?25h\\033[?7l%0.sx' $(seq 1 300); printf '\\033[?7h\\n'",
    "for i in 0 9 16 100 231 232 255 256; do printf '\\033[38;5;%sm#\\033[48;5;%sm \\033[0m' $i $i; done; "
    "printf '\\033[38;2;10;200;30mtrue colour\\033[0m\\n'",
    # The kitty keyboard protocol as a full-screen program uses it: flags
    # pushed, asked for (the answer read), set, added to and taken from, and
    # popped -- once more than were pushed, and 20 pushes against the stack's
    # depth. The keys the run types meanwhile are encoded by those flags.
    "printf '\\033[>1u\\033[?u'; read -rs -t 1 -d u at; printf '\\033[=5;1u\\033[=2;2u\\033[=1;3u'; "
    "sleep 0.3; printf '\\033[<u\\033[<3u\\n'",
    "for i in $(seq 1 20); do printf '\\033[>%su' $i; done; sleep 0.3; printf '\\033[<20u\\033[?u'; "
    "read -rs -t 1 -d u at; echo",
]
TERMINAL_LINES += [line + "\n" for line in TERMINAL_SCREEN]
# A program in a host's terminal that asks for the user's editor or browser: the
# host's server sets EDITOR and BROWSER to its own helpers, which hand the file
# (as a tab that the program waits on) and the address to the app on this
# machine. In a terminal of this machine neither is the helper, and the line
# does nothing: a run never starts whatever editor the machine has.
TERMINAL_HOST_HELPERS = [
    'case "$EDITOR" in */microide-edit) "$EDITOR" +3 README.md;; esac',
    'case "$EDITOR" in */microide-edit) "$EDITOR" --wait qa-host-edit-$RANDOM.txt;; esac',
    'case "$BROWSER" in */microide-browser) "$BROWSER" http://127.0.0.1:9/qa;; esac',
    # Every way a program names its own machine (ParseLoopbackUrl): forwarded and
    # opened here; the last has no port, so it is opened as it is.
    'case "$BROWSER" in */microide-browser) for u in "http://localhost:9/a?b=1" "https://[::1]:9/#c" '
    '"http://0.0.0.0:9" "http://localhost/none"; do "$BROWSER" "$u"; done;; esac',
]
TERMINAL_LINES += [line + "\n" for line in TERMINAL_HOST_HELPERS]
# A program that asks for the mouse: each reporting mode with each encoding, held
# for as long as `cat` reads (MOUSE_HOLD_S), then given back. What the pointer
# does over the terminal meanwhile goes to the program as escape sequences
# (TerminalMouseEncoder) and not to the selection -- terminal_action sends some.
MOUSE_HOLD_S = 2
TERMINAL_MOUSE_MODES = ["1000", "1002", "1003", "1000;1006", "1002;1006", "1003;1006", "1003;1015", "1000;1005", "9"]


def project_files(root: Path) -> list[str]:
    """A handful of real files plus paths that do not resolve."""
    tracked = [
        "README.md", "CHANGELOG.md", "AGENTS.md", "CLAUDE.md",
        "src/util/Parse.h", "src/editor/TextLayoutCache.cpp",
        "src/terminal/TerminalSession.cpp", "tests/TextViewportTests.cpp",
        # The taskflow fixture's files, when that is the project.
        "src/scheduler.cpp", "src/main.cpp", "include/scheduler.h", "CMakeLists.txt",
    ]
    present = [name for name in tracked if (root / name).exists()]
    # A directory, a missing file and an empty argument are all reachable from the
    # tree and the palette, so they belong in the stream.
    return present + ["src", "does/not/exist.txt", ""]


def mixed_command(rng: random.Random, files: list[str], verbs: list[str] | None = None) -> str:
    parts = [rng.choice(verbs or MIXED_VERBS)]
    for _ in range(rng.choice([0, 0, 1, 1, 2])):
        parts.append(rng.choice(MIXED_ARGS + files) if rng.random() < 0.6 else rng.choice(files))
    return " ".join(part for part in parts if part)


def make_editor_generator() -> Callable[[random.Random, list[str]], str]:
    """Editor/pane commands, with the split-and-close BURST emitted as a unit.

    Purely independent draws do not reach the interesting states often enough.
    Splitting a pane copies the viewport (and its caches) into the new group and
    closing a group destroys viewports, so "split, populate both panes, close one,
    keep drawing the other" is the sequence that exercises copied-cache lifetime --
    and it was the sequence that crashed. At one command per draw a run rarely
    lands the five in order; emitted as a burst it happens several times a run.
    """
    pending: list[str] = []

    def next_command(rng: random.Random, files: list[str]) -> str:
        if pending:
            return pending.pop(0)
        real = [name for name in files if name and ("/" in name or name.endswith(".md"))]
        target = rng.choice(real) if real else "README.md"
        choice = rng.randrange(24)
        if choice < 4:
            return f"open {target}"
        if choice in (4, 5):
            other = rng.choice(real) if real else "README.md"
            pending.extend([
                f"open {other}",                    # populate the new pane's caches
                f"goto {rng.randrange(1, 2000)}",   # ...and lay its visible rows out
                "focus-other-group",
                "close-group",                      # destroy one side's viewports
                f"goto {rng.randrange(1, 2000)}",   # the survivor draws again
            ])
            return "split-right" if choice == 4 else "split-down"
        return {
            6: "close-group", 7: "focus-other-group",
            8: f"tabmove {rng.randrange(-3, 4)}", 9: f"tabswitch {rng.randrange(-3, 4)}",
            10: "reopen", 11: f"goto {rng.randrange(1, 3000)}",
            12: f"type {rng.choice(EDITOR_TEXT)}", 13: "select-all", 14: "undo", 15: "redo",
            16: "wrap", 17: f"tab-size {rng.randrange(1, 17)}", 18: "toggle-editor-folding",
            19: "fold-all", 20: "unfold-all", 21: f"compare {target}",
            22: "add-cursor-all-matches",
        }.get(choice, f"search {rng.choice(['a', 'the', 'void', 'zzz'])}")

    return next_command


def git_env(project: Path | None = None) -> dict[str, str]:
    """The environment for git run against a scratch project: never one a hook or
    bisect exported (GIT_DIR and friends would point every call at the source
    repository).

    With `project`, git is also fenced to it: a ceiling at its parent stops git's
    upward search at the project, and only local transports are allowed. Scratch
    projects live under build/, inside the microide checkout, so a project whose
    `.git` the run broke (the app deletes it, a stash directory is created in its
    place) otherwise resolves to the CHECKOUT -- which is how a soak run once
    committed "qa commit 29" to main, switched the checkout's branch and pushed a
    qa-branch to GitHub."""
    env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
    env.update({"GIT_AUTHOR_NAME": "QA Monkey", "GIT_AUTHOR_EMAIL": "qa@example.com",
                "GIT_COMMITTER_NAME": "QA Monkey", "GIT_COMMITTER_EMAIL": "qa@example.com",
                "GIT_TERMINAL_PROMPT": "0"})
    if project is not None:
        env.update(q.git_fence_env(project))
    return env


def project_git(project: Path) -> Callable[..., str]:
    """git run in a scratch project, fenced to it: its output, stripped."""
    def git(*args: str) -> str:
        return subprocess.run(["git", "-C", str(project), *args], capture_output=True, env=git_env(project),
                              timeout=30, text=True).stdout.strip()
    return git


def copy_project(source: Path, destination: Path) -> None:
    """A throwaway copy of a project to drive.

    The command stream saves, sorts, comments and deletes lines in whatever it
    opens, so it must never be pointed at a tree anyone cares about. For a git
    worktree this is a local clone, which is both fast and exactly the right
    filter -- it carries the tracked files and a real `.git` (the git verbs need
    one) and leaves the ignored build output behind. `--no-hardlinks` so nothing
    the run does can reach the source repository's objects.
    """
    if (source / ".git").exists():
        result = subprocess.run(
            ["git", "clone", "--local", "--no-hardlinks", "--quiet", str(source),
             str(destination)], capture_output=True, text=True, env=git_env())
        if result.returncode == 0:
            detach_from_source(destination)
            settle_index(destination)
            return
        print(f"git clone of {source} failed, falling back to a full copy: "
              f"{result.stderr.strip()}", file=sys.stderr)
    shutil.copytree(source, destination, symlinks=True, ignore_dangling_symlinks=True)


def settle_index(clone: Path) -> None:
    """Makes the clone's files older than its index, as in a project in use.

    git takes a file changed in the second its index was written, or later, for
    one that may have changed since, and reads it on every status. A clone is done
    within that second, and the app's git (`--no-optional-locks`) never writes the
    index anew: 435 statuses of one run read this whole repository each time, and
    its rr recording, which holds what was read, grew to 28 GB."""
    env = git_env(clone)
    names = subprocess.run(["git", "-C", str(clone), "ls-files", "-z"], check=True, capture_output=True, env=env).stdout
    before = time.time() - 3600
    for name in filter(None, names.split(b"\0")):
        os.utime(os.path.join(os.fsencode(clone), name), (before, before), follow_symlinks=False)
    subprocess.run(["git", "-C", str(clone), "update-index", "-q", "--refresh"], check=True, capture_output=True, env=env)


def detach_from_source(clone: Path) -> None:
    """Point the clone's `origin` at an empty bare repository beside it.

    A clone's origin is the repository it came from, and for the commands profile
    that is the microide checkout: the app's Push from the scratch project would
    write refs straight into it (and a worktree's refs are the main checkout's).
    The bare stand-in keeps push, fetch and upstream tracking exercisable."""
    remote = clone.parent / (clone.name + "-origin.git")
    env = git_env(clone)
    subprocess.run(["git", "init", "-q", "--bare", str(remote)], check=True,
                   capture_output=True, env=env)
    subprocess.run(["git", "-C", str(clone), "remote", "set-url", "origin", str(remote)],
                   check=True, capture_output=True, env=env)


# ---- the odd files under qa-weird/ ---------------------------------------------

WEIRD_DIR = "qa-weird"
WEIRD_OPENABLE = ["crlf.txt", "mixed.txt", "latin1.txt", "bom.txt", "binary.bin", "nul-in-text.txt",
                  "long-line.txt", "no-final-newline.txt", "empty.txt", "many-lines.txt", "wide-chars.txt",
                  "rtl.txt", "tabs.txt", "trailing-ws.txt", "ünï cødé/文件夹/名前 with spaces.txt",
                  "code.py", "data.json", "link-to-crlf.txt", "unreadable.txt", "dangling", "loop"]


def seed_weird_files(project: Path) -> list[str]:
    """Files no fixture has: line-ending and encoding cases, a binary, a long
    line, Unicode names, a deep tree, symlinks (one a loop, one dangling) and an
    unreadable file. Deterministic, so a corpus prefix means the same thing on
    every fixture. Returns the openable paths, relative to the project."""
    root = project / WEIRD_DIR
    if not root.exists():
        root.mkdir()
        (root / "crlf.txt").write_bytes(b"first line\r\nsecond line\r\n\tindented\r\n")
        (root / "mixed.txt").write_bytes(b"unix\nwindows\r\nold mac\rend\n")
        (root / "latin1.txt").write_bytes("caf\xe9 na\xefve r\xe9sum\xe9\n".encode("latin-1"))
        (root / "bom.txt").write_bytes(b"\xef\xbb\xbfwith a byte order mark\n")
        (root / "binary.bin").write_bytes(bytes(range(256)) * 8)
        (root / "nul-in-text.txt").write_bytes(b"text\x00with a nul\nsecond\n")
        (root / "long-line.txt").write_text("y" * 300_000 + "\n")
        (root / "no-final-newline.txt").write_text("no newline at the end")
        (root / "empty.txt").write_text("")
        (root / "many-lines.txt").write_text("".join(f"{i:06d} the quick brown fox\n" for i in range(60_000)))
        (root / "wide-chars.txt").write_text("你好世界 " * 40 + "\n" + "\U0001F600" * 80 + "\n" + "e\u0301" * 50 + "\n")
        (root / "rtl.txt").write_text("مرحبا بالعالم\nשלום עולם\nmixed English عربي text\n")
        (root / "tabs.txt").write_text("\tone\n\t\ttwo\n  \t mixed\n")
        (root / "trailing-ws.txt").write_text("trailing   \nspaces \t\n")
        unicode_dir = root / "ünï cødé" / "文件夹"
        unicode_dir.mkdir(parents=True)
        (unicode_dir / "名前 with spaces.txt").write_text("unicode path\n")
        deep = root
        for depth in range(14):
            deep = deep / f"d{depth}"
        deep.mkdir(parents=True)
        (deep / "deep.txt").write_text("deep\n")
        (root / "code.py").write_text("def f(x):\n    if x:\n        return [i for i in range(x)]\n    return None\n")
        (root / "data.json").write_text('{"a": [1, 2, {"b": null}], "c": "\\u00e9"}\n')
        for target, link in (("crlf.txt", "link-to-crlf.txt"), (".", "loop"), ("does-not-exist", "dangling")):
            try:
                os.symlink(target, root / link)
            except OSError:
                pass
        unreadable = root / "unreadable.txt"
        unreadable.write_text("secret\n")
        try:
            os.chmod(unreadable, 0)
        except OSError:
            pass
    return [f"{WEIRD_DIR}/{name}" for name in WEIRD_OPENABLE]


# ---- content a parser of the app reads, under qa-content/ ---------------------------

_HEX_COLOUR = re.compile(r"#[0-9a-fA-F]{6,8}\b")

CONTENT_DIR = "qa-content"
EDITORCONFIG = """\
# Read for every file under this folder (project/EditorConfig.cpp).
root = true

[*]
charset = utf-8
end_of_line = lf
insert_final_newline = true
trim_trailing_whitespace = true
indent_style = space
indent_size = 4
max_line_length = 100

[*.{md,markdown}]
trim_trailing_whitespace = false
max_line_length = off

[ec-tabs.txt]
indent_style = tab
indent_size = tab
tab_width = 8

[ec-{1..3}.txt]
indent_size = 2
end_of_line = crlf

[ec-{08..11}.txt]
indent_size = 3
insert_final_newline = false

[ec-{-2..1}.txt]
indent_size = 7

[{Makefile,*.mk,ec-[!a-m]*.txt}]
indent_style = tab

[sub/**.txt]
indent_size = 6
charset = latin1
end_of_line = cr

[ec-bad.txt]
indent_size = many
tab_width = -3
insert_final_newline = perhaps
end_of_line = sideways
unknown_property = 1
= no key
no equals sign
"""
EDITORCONFIG_NESTED = """\
; Not a root: merged over the folder above (EditorConfigProperties::MergeOver).
[*.txt]
indent_size = 5
trim_trailing_whitespace = false

[ec-{a,b,{c,d}}.txt]
indent_style = tab

[unclosed-{a,b.txt]
indent_size = 9
"""
MARKDOWN_BLOCKS = """\
---
title: every block the markdown view lays out
tags: [qa, soak]
---

# Heading one

Setext heading
--------------

A paragraph with *emphasis*, **strong**, `code with [a link](x) inside`, ~~struck~~ text,
a [relative link](../README.md), an [anchor](#heading-one), a [missing one](nowhere.md),
a [folder](../src), a [program](../taskflow), <https://example.com/auto>, a bare
https://example.com/path_(with)_parens. and src/main.cpp:12 beside ../include/scheduler.hpp:3:4.

- [ ] an open task
- [x] a done task
  - [ ] a nested one
- a plain item
  continued on the next line

1. first
2. second
   1. nested ordered
10) another marker

> a quote
> > nested, with `code`
> - and a list

| left | centre | right |
|:-----|:------:|------:|
| a    | **b**  | `c`   |
| a longer cell | | 3 |
| a row | with | too | many | cells |

```cpp
int main() { return 0; }
```

~~~
a tilde fence
```
still inside
~~~

    an indented code block

***

![an image](missing.png "title")

![a picture that is there](picture.png) and ![one in a folder](sub/wide.png "wide") beside
![a file cut short](cut-short.png), ![a header with no picture](header-only.png),
![one too large to draw](huge.png), ![text named as a picture](ec-tabs.txt) and
![one on the web](https://example.com/badge.svg).

<details><summary>html</summary>raw</details>

Term
: a definition-looking line

[reference]: https://example.com "a reference definition"

```
an unclosed fence
"""
MARKDOWN_FILE = "blocks.md"
CONTENT_OPENABLE = [MARKDOWN_FILE, "ec-tabs.txt", "ec-2.txt", "ec-09.txt", "ec-0.txt", "ec-zed.txt", "ec-bad.txt",
                    "sub/ec-a.txt", "sub/ec-d.txt", "sub/deeper/plain.txt", "Makefile"]


def png_bytes(width: int, height: int, declared: tuple[int, int] | None = None) -> bytes:
    """A PNG of one colour, `width` x `height`; `declared` is the size its
    header claims when that is not the truth.

    >>> data = png_bytes(3, 2)
    >>> data[1:4], struct.unpack(">II", data[16:24]), data[-8:-4]
    (b'PNG', (3, 2), b'IEND')
    >>> struct.unpack(">II", png_bytes(1, 1, declared=(70000, 9))[16:24])
    (70000, 9)
    """
    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    rows = b"".join(b"\x00" + bytes([40, 120, 200]) * width for _ in range(height))
    header = struct.pack(">IIBBBBB", *(declared or (width, height)), 8, 2, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def seed_markdown_images(root: Path) -> None:
    """The pictures MARKDOWN_BLOCKS names: two that draw, one cut short in its
    pixels, one that is a header and nothing else, and one whose header claims
    a size no texture has."""
    whole = png_bytes(320, 120)
    (root / "picture.png").write_bytes(whole)
    (root / "sub" / "wide.png").write_bytes(png_bytes(1600, 40))
    (root / "cut-short.png").write_bytes(whole[:len(whole) // 2])
    (root / "header-only.png").write_bytes(whole[:33])
    (root / "huge.png").write_bytes(png_bytes(1, 1, declared=(70000, 70000)))


def seed_content_files(project: Path) -> None:
    """The files of CONTENT_OPENABLE with the two .editorconfig files that govern
    them: every glob form a section may have (braces, nested braces, numeric
    ranges with and without leading zeros and below zero, a negated class, `**`),
    every property with a value it takes and one it refuses, and a markdown file
    with each block and link kind. Confined to their own folder, so the project's
    other files keep the settings every earlier run had."""
    root = project / CONTENT_DIR
    (root / "sub" / "deeper").mkdir(parents=True, exist_ok=True)
    (root / ".editorconfig").write_text(EDITORCONFIG)
    (root / "sub" / ".editorconfig").write_text(EDITORCONFIG_NESTED)
    (root / MARKDOWN_FILE).write_text(MARKDOWN_BLOCKS)
    seed_markdown_images(root)
    for name in CONTENT_OPENABLE:
        path = root / name
        if not path.exists():
            path.write_bytes(b"first   \n\tsecond\n        third \t\nno newline at the end")


# What tools/qa/plugins' QA plugins act on (PROFILE_PLUGINS): a language each
# claims by extension, and C++ for the snippets.
PLUGIN_FILES = {
    "notes.qaapi": "line one\nline two\nline three\nline four\n",
    "other.qaapi": "other one\nother two\n",
    "qa-plugins/pipe.qasave": "keep qa-todo here\nand qa-todo there\n",
    "qa-plugins/main.qalsp": "qa_name = 1\nuse qa_name\n",
    "qa-plugins/other.qalsp": "use qa_name\nuse qa_name\n",
    "qa-plugins/old.qalsp": "old\n",
    "qa-plugins/paint.qalang": "begin\n<one>\n%% two\n%[ three\nfour ]%\n",
    "qa-plugins/snip.cpp": "#include <vector>\n\nint snip() {\n\n\n\n  return 0;\n}\n",
}
SNIPPET_FILE = "qa-plugins/snip.cpp"
# tools/qa/plugins/qa-snippets: a prefix each, and one no snippet has.
SNIPPET_PREFIXES = ("fori", "mirr", "pick", "nest", "vars", "qs_", "zzz")
# What a hand does inside a snippet session, as key presses ("type:" is typed).
SNIPPET_STEPS: dict[str, tuple[str, ...]] = {
    "next": ("Tab",), "previous": ("shift+Tab",), "through": ("Tab", "Tab", "Tab", "Tab"),
    "type": ("type:total",), "erase": ("BackSpace",), "erase-forward": ("Delete",),
    "retype": ("type:ab", "BackSpace", "BackSpace", "BackSpace"), "choice": ("Down", "Return"),
    "choice-back": ("shift+Tab", "Up"), "leave": ("Escape",), "caret-out": ("Home",), "caret-in": ("Left", "Right"),
    "line-away": ("Up", "Up"), "undo": ("ctrl+z",), "redo": ("ctrl+shift+z",), "newline": ("Return",),
    "nested": ("Tab", "type:x", "shift+Tab", "type:y"),
}
# What a person answers "Remind me about this note" with (project/NoteReminders.cpp
# ParseReminderWhen): relative, a day and a time, repeating, and what is refused
# -- empty, unreadable, a date that does not exist, a time already past.
REMINDER_WHENS = ("in 1 minute", "in 2 minutes", "in 3 hours", "tomorrow", "tomorrow at 9", "today at 23:59",
                  "friday 8:30", "every day at 9", "daily", "weekdays", "every weekday at 7:15", "every monday",
                  "every 2 days", "2031-02-28 10:00", "2031-02-30", "2001-01-01", "in 0 minutes", "25:61",
                  "", "soon", "every", "in minutes")


USER_THEMES = ("qa-fine", "qa-low", "qa-half", "qa-bad")


def seed_user_themes(folder: Path) -> None:
    """Theme files of the user's own, in the app's themes folder: one that passes
    the contrast check (render/ThemeGate.cpp runs on a user's file only), one
    whose every colour is the same grey and fails each pair, one cut short and
    one that is no theme. Made from the bundled files, so they follow the format."""
    bundled = q.REPO / "assets" / "themes"
    folder.mkdir(parents=True, exist_ok=True)
    fine = (bundled / "dark-contrast.theme").read_text()
    light = (bundled / "light.theme").read_text()
    grey = "".join(line if line.startswith("#") else _HEX_COLOUR.sub("#7f7f7f", line)
                   for line in light.splitlines(keepends=True))
    (folder / "qa-fine.theme").write_text(fine)
    (folder / "qa-low.theme").write_text(grey)
    (folder / "qa-half.theme").write_text("".join(fine.splitlines(keepends=True)[:24]))
    (folder / "qa-bad.theme").write_text("qa-bad Sideways\nwindow_background #zzzzzz\nno_such_role #000000\n")


# A three-way merge to work through (merge_action): the base, the two sides and
# the output with its conflict markers, as a merge tool is handed them. Enough
# rows to scroll, one line wider than a pane, and between two and five conflicts
# -- one of them a side that deleted what the other changed.
MERGE_DIR = "qa-merge"
MERGE_NAMES = ("base.txt", "remote.txt", "local.txt", "out.txt")


def merge_set(counter: int) -> dict[str, str]:
    r"""The four files of merge number `counter`, by name.

    >>> files = merge_set(3)
    >>> sorted(files) == sorted(MERGE_NAMES), files["out.txt"].count("<<<<<<< ours"), files["out.txt"].count(">>>>>>> theirs")
    (True, 5, 5)
    >>> merge_set(4)["out.txt"].count("=======\n"), merge_set(3) == merge_set(3), merge_set(3) == merge_set(9)
    (2, True, False)
    >>> "local 3.0\n" in files["local.txt"], "remote 3.0\n" in files["remote.txt"], "local 3.1" in files["local.txt"]
    (True, True, False)
    """
    conflicts = 2 + counter % 4
    base, remote, local, out = [], [], [], []
    for block in range(conflicts):
        shared = [f"shared {counter}.{block}.{row}" + (" wide" * 60 if row == 3 else "") for row in range(24)]
        for side in (base, remote, local, out):
            side += shared
        base.append(f"base {counter}.{block}")
        remote.append(f"remote {counter}.{block}")
        ours = [] if block == 1 else [f"local {counter}.{block}"]
        local += ours
        out += ["<<<<<<< ours", *ours, "=======", f"remote {counter}.{block}", ">>>>>>> theirs"]
    return {name: "\n".join(lines) + "\n"
            for name, lines in zip(MERGE_NAMES, (base, remote, local, out))}


# What a person does in a merge (WorkspaceKeyInputCoordinatorEditor's merge keys
# and the merge commands): walk the conflicts, take a side, both in either
# order or the base, undo a choice, hide the base, reload, type in the result,
# and mark it resolved -- with conflicts open (it asks) and with none.
MERGE_STEPS: dict[str, tuple[str, ...]] = {
    "next": ("key:alt+bracketright",),
    "previous": ("key:alt+bracketleft",),
    "take-remote": ("key:alt+i",),
    "take-local": ("key:alt+c",),
    "take-base": ("key:alt+b",),
    "both": ("key:alt+m",),
    "both-local-first": ("key:alt+1",),
    "both-remote-first": ("key:alt+2",),
    "reset": ("key:alt+r",),
    "next-unresolved": ("line:merge-next-unresolved",),
    "copy-remote": ("line:merge-copy-remote",),
    "copy-local": ("line:merge-copy-local",),
    "toggle-base": ("line:merge-toggle-base",),
    "reload": ("line:merge-reload",),
    "keep-my-edits": ("line:merge-keep-my-edits",),
    "type": ("type:merged by hand\n",),
    "save": ("line:save",),
    "mark-with-conflicts-open": ("line:merge-mark-resolved", "key:Return"),
    "resolve-all-and-mark": (*("key:alt+i", "line:merge-next-unresolved") * 5, "line:merge-mark-resolved"),
    "open-result": ("key:alt+o",),
}

# The find widget worked as a search (find_action): needles that match the
# fixture's sources, among them patterns that match the empty string and a
# class, the four toggles, the walk through the matches, every match selected
# at once, and the replace field with Replace and Replace All pressed.
FIND_NEEDLES = ("the", "int", "e", "return", "a", "x*", "^", "$", "[a-z]+", "\\bint\\b", "(", "std::", "no such text")
FIND_TOGGLES = ("alt+c", "alt+w", "alt+r", "alt+l")
FIND_KEYS = ("Return", "Return", "shift+Return", "Down", "Up", "alt+Return", "Escape")
FIND_BUTTONS = ("find/replace-all", "find/replace", "find/next", "find/previous", "find/toggle-replace")


# What is typed into the command palette before Tab (complete_action): a
# command's name cut short, and each argument the palette completes -- a theme,
# a focus target, a path (files, folders, one with a space, one in quotes), an
# open tab by number or name, a sidebar, a host, a toggle, a scale -- with a
# prefix, with none, and with one nothing starts with. And a line that ends in
# an escape, which completion must refuse rather than guess at.
PALETTE_PREFIXES = (
    "sav", "colorscheme d", "colorscheme l", "colorscheme ", "focus ", "focus e", "focus zz", "open src/",
    "open READ", "open qa-con", "open \"src/sch", "tab src/s", "compare src/m", "term sr", "split-right in",
    "split-down ", "tabswitch ", "tabswitch 1", "tabswitch sch", "tree s", "files ", "project-open ",
    "sidebar-show ", "sidebar-show g", "sidebar-show tree s", "sidebar-toggle n", "remote-open q", "remote-open u@",
    "remote-open host:", "soft-tabs o", "wrap ", "ui-scale ", "ui-scale r", "open nosuch", "open a\\", "")


def seed_plugin_files(project: Path) -> None:
    for name, text in PLUGIN_FILES.items():
        path = project / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if not path.exists():
            path.write_text(text)


# ---- the outside world ----------------------------------------------------------

class ExternalChurn:
    """Rewrites files under the project while the run goes on.

    Not decoration: this is what the fuzzer's first real find needed. The
    layout-cache use-after-free lives on the viewport COPY path, and the ordinary
    way a viewport gets copied is a reload -- the file watcher noticing that a file
    changed under an open buffer. A checkout being rewritten under the editor (a
    branch switch, a formatter, a build tree) is the normal case, so the run
    generates it rather than depending on the operator's background noise.
    """

    def __init__(self, project: Path, rng: random.Random,
                 record: Callable[[dict[str, Any]], None] | None = None):
        self._project = project
        self._rng = rng
        # Each rewrite goes into the run's action list as well, so a replay
        # makes the same change between the same two commands: a finding that
        # needs a reload under it does not reproduce from the commands alone.
        self._record = record
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True)
        candidates = ("README.md", "CHANGELOG.md", "AGENTS.md", "CLAUDE.md",
                      "src/scheduler.cpp", "src/main.cpp")
        self._targets = [project / name for name in candidates if (project / name).exists()]

    def __enter__(self) -> "ExternalChurn":
        if self._targets:
            self._thread.start()
        return self

    def __exit__(self, *unused: Any) -> None:
        self._stop.set()
        if self._thread.is_alive():
            self._thread.join(timeout=10)

    def _run(self) -> None:
        counter = 0
        while not self._stop.wait(0.25):
            counter += 1
            target = self._rng.choice(self._targets)
            relative = str(target.relative_to(self._project))
            # The row goes in before the write, so an oracle that reads the
            # buffer after the rewrite always finds the row that explains it
            # (UndoAlgebra). A replay applies it at this same point either way.
            if self._record is not None:
                self._record({"churn": relative, "counter": counter})
            apply_churn(self._project, relative, counter)


def apply_churn(project: Path, relative: str, counter: int) -> None:
    """One step of ExternalChurn, and what a replay does for its `churn` rows."""
    churn_dir = project / "churn"
    churn_dir.mkdir(exist_ok=True)
    try:
        target = project / relative
        text = target.read_text(errors="replace")
        # A whole-file rewrite, which is what a checkout or a formatter does; an
        # open buffer over it reloads.
        target.write_text(f"churn {counter}\n" + text)
        # New and removed paths as well, so the index watcher is doing more than
        # noticing one mtime.
        (churn_dir / f"file{counter % 32}.txt").write_text(f"{counter}\n")
        stale = churn_dir / f"file{(counter + 16) % 32}.txt"
        if stale.exists():
            stale.unlink()
    except OSError:
        pass


EXTERNAL_OPS = ("rewrite", "append", "truncate", "crlf", "create-tree", "delete-tree", "rename-file",
                "rename-back", "chmod-ro", "chmod-none", "chmod-restore", "symlink", "symlink-loop",
                "binary", "git-commit", "git-switch", "git-switch-back", "git-stash", "git-stash-pop",
                "git-merge-conflict", "git-merge-abort", "git-checkout-file", "delete-file", "restore-file",
                "git-worktree", "huge-file", "empty-folder", "submodule", "long-history", "wide-tree",
                "note-write", "note-append", "note-rename", "note-delete", "note-folder")
# The outside world's changes to the notes folder under the app's data home
# (XDG_DATA_HOME/microide/notes), not to the project: another program writing,
# appending to, renaming and deleting notes the place lists and a tab may hold,
# at the root, in a folder and in a nested one, and making, renaming and
# removing whole folders of notes.
NOTE_EXTERNAL_OPS = frozenset(op for op in EXTERNAL_OPS if op.startswith("note-"))
NOTE_SLOTS = 4
# The project shapes the taskflow fixture lacks, made by the ops of the same
# names: a file this big (two slots, qa-big/), a submodule whose repository sits
# beside the project, a history this many commits deeper (once a project), and
# a tree a hundred times the fixture's (once a project, committed, each file
# its own content). Work that grows faster than the tree hides on the fixture's
# few hundred files and shows at this size. Wider is not affordable: /tmp is a
# tmpfs of 1,048,576 inodes shared by every cell, and a remote run holds the
# tree four times (the host, its clone, the mirror, a kill's copy of the state).
BIG_FILE_BYTES = 50 * 1024 * 1024
WIDE_TREE_DIR = "qa-wide"
WIDE_TREE_FANOUT = (10, 8)
WIDE_TREE_FILES_PER_FOLDER = 250
# `git add` and the commit of the whole tree, on a loaded machine.
WIDE_TREE_GIT_TIMEOUT_S = 300


def wide_tree_folders() -> list[str]:
    """The wide tree's leaf folders, relative to it: WIDE_TREE_FANOUT deep.

    >>> folders = wide_tree_folders()
    >>> len(folders), folders[0], folders[-1]
    (80, 'd00/e00', 'd09/e07')
    """
    outer, inner = WIDE_TREE_FANOUT
    return [f"d{a:02d}/e{b:02d}" for a in range(outer) for b in range(inner)]
# How long the read of such a file is held when the monkey plays a slow disk
# under its open (the app's `delay=` crash-point rule at `read.opening`).
SLOW_READ_MS = (400, 1200, 2500)
SUBMODULE_SOURCE = "qa-submodule-src"
LONG_HISTORY_COMMITS = 3000
# The `project` source's second project: a clone of the run's own beside it, so
# opening, switching to and closing a project never leaves the scratch copies.
SECOND_PROJECT = "qa-second-project"


def second_project_closable(projects: list[dict[str, Any]], second: Path) -> bool:
    """Whether `project-close` would close the second project and leave another
    open: it is in front (the `projects` query's active row), and not alone."""
    active = [row for row in projects if row.get("active")]
    return len(projects) > 1 and len(active) == 1 and Path(str(active[0].get("root"))) == second


def chaos_file(counter: int) -> str:
    return f"c{counter % CHAOS_FILES}.qachaos"


NOTE_FOLDERS = ("", "General", "Work/Clients")
NOTE_FOLDER_SLOTS = 2


def notes_folder(notes_root: Path, counter: int) -> Path:
    """The notes folder a note op acts in: the root, a folder or a nested one, by counter."""
    folder = NOTE_FOLDERS[counter % len(NOTE_FOLDERS)]
    return notes_root / folder if folder else notes_root


def apply_note_folder_external(notes_root: Path, counter: int) -> None:
    """Another program makes a folder of notes, renames it, then removes the
    renamed one, in that order as the counter climbs."""
    slot = (counter // 3) % NOTE_FOLDER_SLOTS
    made = notes_root / f"Outside{slot}"
    moved = notes_root / f"Moved{slot}"
    step = counter % 3
    if step == 0:
        (made / "inner").mkdir(parents=True, exist_ok=True)
        (made / f"note{slot}.md").write_text(f"qa-needle-{counter % 3} in a folder {counter}\n")
        (made / "inner" / "deep.md").write_text(f"deep {counter}\n")
    elif step == 1 and made.is_dir() and not moved.exists():
        made.rename(moved)
    elif step == 2 and moved.is_dir():
        shutil.rmtree(moved)


def apply_note_external(notes_root: Path, op: str, counter: int) -> None:
    """One outside change to the notes folder, deterministic in (op, counter)
    and the folder as the run left it, so a replay redoes it."""
    if op == "note-folder":
        try:
            apply_note_folder_external(notes_root, counter)
        except OSError:
            pass
        return
    folder = notes_folder(notes_root, counter)
    notes = sorted(folder.glob("*.md")) if folder.is_dir() else []
    slot = folder / f"outside{counter % NOTE_SLOTS}.md"
    try:
        if op == "note-write":
            folder.mkdir(parents=True, exist_ok=True)
            slot.write_text(f"# Written outside {counter}\n\nqa-needle-{counter % 3} in a note\n")
        elif op == "note-append" and notes:
            with open(notes[counter % len(notes)], "a") as out:
                out.write(f"appended outside {counter} qa-needle-{counter % 3}\n")
        elif op == "note-rename" and notes:
            source = notes[counter % len(notes)]
            renamed = source.with_name(f"renamed{counter % NOTE_SLOTS}.md")
            if not renamed.exists():
                source.rename(renamed)
        elif op == "note-delete" and notes:
            notes[counter % len(notes)].unlink()
    except OSError:
        pass


def apply_external(project: Path, op: str, target: str, counter: int) -> None:
    """One outside-world change, deterministic in (op, target, counter) so a
    replay redoes it. `target` is a project-relative file path."""
    path = project / target
    env = git_env(project)
    stash = project / ".git" / "qa-deleted"

    def git(*args: str, cwd: Path = project, timeout: float = 30) -> str:
        return subprocess.run(["git", "-C", str(cwd), *args], capture_output=True, env=env, timeout=timeout,
                              text=True).stdout

    try:
        if op == "compile-flags":
            # What clangd needs to resolve the fixture's includes (flows_lsp_debug._lsp_ready).
            (project / "compile_flags.txt").write_text("-Iinclude\n-std=c++17\n")
        elif op == "qa-content":
            seed_content_files(project)
        elif op == "plugin-files":
            seed_plugin_files(project)
        elif op == "chaos-file":
            # A file for tools/qa/plugins/qa-chaos-lsp's server (CHAOS_FILES slots).
            folder = project / "qa-chaos"
            folder.mkdir(parents=True, exist_ok=True)
            (folder / chaos_file(counter)).write_text(
                "".join(f"def chaos_{counter}_{row}(a, b)\n    use chaos_{counter}_{row - 1}\n" for row in range(12)))
        elif op == "merge-set":
            folder = project / MERGE_DIR
            folder.mkdir(parents=True, exist_ok=True)
            for name, text in merge_set(counter).items():
                (folder / name).write_text(text)
        elif op == "diff-variant":
            # Two versions of one generated source, for compare-files: the
            # structural diff's paths (diff_variants.py). Six slots, reused.
            language, left, right = dv.variant_pair(counter)
            folder = project / "qa-diff"
            folder.mkdir(parents=True, exist_ok=True)
            (folder / f"v{counter % 6}.left.{language}").write_text(left)
            (folder / f"v{counter % 6}.right.{language}").write_text(right)
        elif op == "rewrite" and path.is_file():
            path.write_text(f"rewritten {counter}\n" + path.read_text(errors="replace"))
        elif op == "append" and path.is_file():
            with open(path, "a") as out:
                out.write(f"appended {counter}\n")
        elif op == "truncate" and path.is_file():
            path.write_text("")
        elif op == "crlf" and path.is_file():
            path.write_bytes(path.read_bytes().replace(b"\r\n", b"\n").replace(b"\n", b"\r\n"))
        elif op == "binary" and path.parent.is_dir():
            path.write_bytes(bytes((counter * 7 + i) % 256 for i in range(4096)))
        elif op == "create-tree":
            tree = project / "qa-ext" / f"t{counter % 8}"
            for depth in range(counter % 5 + 1):
                tree = tree / f"n{depth}"
            tree.mkdir(parents=True, exist_ok=True)
            (tree / f"file{counter}.txt").write_text(f"{counter}\n")
        elif op == "delete-tree":
            shutil.rmtree(project / "qa-ext" / f"t{counter % 8}", ignore_errors=True)
        elif op == "rename-file" and path.is_file():
            path.rename(path.with_name(path.name + ".renamed"))
        elif op == "rename-back":
            renamed = path.with_name(path.name + ".renamed")
            if renamed.is_file() and not path.exists():
                renamed.rename(path)
        elif op == "delete-file" and path.is_file():
            stash.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, stash / path.name)
            path.unlink()
        elif op == "restore-file":
            if (stash / path.name).is_file() and not path.exists():
                shutil.copy2(stash / path.name, path)
        elif op == "chmod-ro" and path.is_file():
            os.chmod(path, 0o444)
        elif op == "chmod-none" and path.is_file():
            os.chmod(path, 0)
        elif op == "chmod-restore" and path.exists():
            os.chmod(path, 0o644)
        elif op == "symlink":
            link = project / "qa-ext" / f"link{counter % 4}"
            link.parent.mkdir(parents=True, exist_ok=True)
            if not link.is_symlink():
                os.symlink(path, link)
        elif op == "symlink-loop":
            loop = project / "qa-ext" / f"loop{counter % 3}"
            loop.parent.mkdir(parents=True, exist_ok=True)
            if not loop.is_symlink():
                os.symlink("..", loop)
        elif op == "git-commit":
            git("add", "-A")
            git("commit", "-q", "-m", f"qa commit {counter}", "--no-verify")
        elif op == "git-switch":
            git("switch", "-q", "-c", f"qa-branch-{counter % 4}")
            git("switch", "-q", f"qa-branch-{counter % 4}")
        elif op == "git-switch-back":
            git("switch", "-q", "main")
        elif op == "git-stash":
            git("stash", "-q", "-u")
        elif op == "git-stash-pop":
            git("stash", "pop", "-q")
        elif op == "git-merge-conflict":
            # The taskflow fixture's branch rewrites the same lines as main.
            git("merge", "-q", "--no-edit", "feature/stable-sort")
        elif op == "git-merge-abort":
            git("merge", "--abort")
        elif op == "git-checkout-file" and path.is_file():
            git("checkout", "-q", "--", target)
        elif op == "second-project" and not (project.parent / SECOND_PROJECT).exists():
            git("clone", "-q", "--no-hardlinks", str(project), str(project.parent / SECOND_PROJECT),
                cwd=project.parent)
        elif op == "huge-file":
            folder = project / "qa-big"
            folder.mkdir(parents=True, exist_ok=True)
            line = f"{counter:08d} " + "lorem ipsum dolor sit amet, consectetur adipiscing elit " * 2 + "\n"
            (folder / f"huge{counter % 2}.txt").write_text(line * (BIG_FILE_BYTES // len(line)))
        elif op == "empty-folder":
            (project / "qa-ext" / f"empty{counter % 4}" / ("inner" if counter % 2 else "")).mkdir(
                parents=True, exist_ok=True)
        elif op == "submodule":
            # Added and committed, then by the counter: a commit inside (the
            # pointer moves), a dirty file inside, deinit (an empty folder git
            # still lists), and update --init bringing it back.
            source = project.parent / SUBMODULE_SOURCE
            sub = project / "qa-sub"
            if not (source / ".git").exists():
                source.mkdir(parents=True, exist_ok=True)
                (source / "sub.txt").write_text("in the submodule\n")
                for args in (("init", "-q", "-b", "main"), ("add", "-A"), ("commit", "-q", "-m", "sub")):
                    git(*args, cwd=source)
            file_transport = ("-c", "protocol.file.allow=always")
            if not (project / ".gitmodules").exists():
                git(*file_transport, "submodule", "add", "-q", str(source), "qa-sub")
                git("commit", "-q", "-m", "qa submodule", "--no-verify")
            elif not (sub / ".git").exists():
                git(*file_transport, "submodule", "update", "-q", "--init", "qa-sub")
            elif counter % 4 == 1:
                (sub / "sub.txt").write_text(f"moved {counter}\n")
                git("commit", "-q", "-am", f"sub {counter}", "--no-verify", cwd=sub)
            elif counter % 4 == 2:
                (sub / "dirty.txt").write_text(f"dirty {counter}\n")
            elif counter % 4 == 3:
                git("submodule", "deinit", "-q", "-f", "qa-sub")
        elif op == "long-history" and not (project / "qa-history.txt").exists():
            # LONG_HISTORY_COMMITS on the current branch through fast-import, each
            # adding then changing one file, which is then checked out of the new head.
            branch = git("symbolic-ref", "-q", "HEAD").strip()
            head = git("rev-parse", "-q", "--verify", "HEAD").strip()
            if branch and head:
                stream = []
                for n in range(LONG_HISTORY_COMMITS):
                    body = f"change {n}\n"
                    stream.append(f"commit {branch}\ncommitter QA Monkey <qa@example.com> {1700000000 + n} +0000\n"
                                  f"data {len(f'qa history {n}')}\nqa history {n}\n"
                                  + (f"from {head}\n" if n == 0 else "")
                                  + f"M 644 inline qa-history.txt\ndata {len(body)}\n{body}\n")
                subprocess.run(["git", "-C", str(project), "fast-import", "--quiet"], input="".join(stream),
                               capture_output=True, env=env, timeout=120, text=True)
                git("checkout", "-q", "HEAD", "--", "qa-history.txt")
        elif op == "wide-tree" and not (project / WIDE_TREE_DIR).exists():
            # Built beside the project and moved in whole, as a checkout lands: the
            # tree is either all there or not at all, and a replay makes the same.
            staging = project.parent / f".{project.name}-{WIDE_TREE_DIR}"
            shutil.rmtree(staging, ignore_errors=True)
            for folder in wide_tree_folders():
                (staging / folder).mkdir(parents=True)
                for name in range(WIDE_TREE_FILES_PER_FOLDER):
                    (staging / folder / f"f{name:03d}.txt").write_text(f"{folder}/f{name:03d}\n")
            staging.rename(project / WIDE_TREE_DIR)
            git("add", "--", WIDE_TREE_DIR, timeout=WIDE_TREE_GIT_TIMEOUT_S)
            git("commit", "-q", "-m", "qa wide tree", "--no-verify", timeout=WIDE_TREE_GIT_TIMEOUT_S)
        elif op == "git-worktree":
            # Another working tree of the repository, beside the project: three
            # slots, each added (on a branch of its own or detached), then locked,
            # then its directory deleted under git (a prunable entry, which the
            # next add prunes) -- every kind `git worktree list` reports. Unlocked
            # before it is deleted: git never prunes a locked tree, and the slot
            # could not be added again.
            tree = project.parent / f"{WORKTREE_PREFIX}-{counter % 3}"
            stage = (counter // 3) % 3
            if not tree.exists():
                git("worktree", "prune")
                if stage == 0:
                    git("worktree", "add", "-q", "--detach", str(tree))
                else:
                    git("worktree", "add", "-q", "-B", f"qa-wt-{counter % 3}", str(tree))
            elif stage == 1:
                git("worktree", "lock", str(tree))
            else:
                git("worktree", "unlock", str(tree))
                shutil.rmtree(tree, ignore_errors=True)
    except (OSError, subprocess.SubprocessError, ValueError):
        pass


# xdotool key names for the characters and keys SDL names differently.
_XDOTOOL_KEYS = {
    "`": "grave", "=": "equal", "-": "minus", "[": "bracketleft", "]": "bracketright",
    "/": "slash", "\\": "backslash", ";": "semicolon", "'": "apostrophe", ",": "comma",
    ".": "period", "Enter": "Return", "PageUp": "Prior", "PageDown": "Next",
    "Backspace": "BackSpace", "Space": "space", "Keypad +": "KP_Add", "Keypad -": "KP_Subtract",
}


def xdotool_sequence(chord: str) -> list[str] | None:
    """A binding's chord as the xdotool chords to press in order: one for
    `Ctrl+Shift+F`, two for a sequence like `Ctrl+K Ctrl+O`. None when a stroke
    has no xdotool spelling.

    The app spells a sequence with a space, which xdotool_chord read as one
    stroke with an unknown key: no two-stroke binding was ever pressed (22 of
    them on 2026-11-16 -- the whole Ctrl+K family).

    >>> xdotool_sequence("Ctrl+K Ctrl+O"), xdotool_sequence("Ctrl+K S"), xdotool_sequence("Ctrl+Shift+F")
    (['ctrl+k', 'ctrl+o'], ['ctrl+k', 's'], ['ctrl+shift+f'])
    >>> xdotool_sequence("Ctrl++"), xdotool_sequence("Hyper+X")
    (['ctrl+plus'], None)
    """
    strokes = [xdotool_chord(stroke) for stroke in chord.split(" ") if stroke]
    return strokes if strokes and all(strokes) else None


def binding_applies(context: str, ui: dict[str, Any] | None, skips_terminal: bool = False) -> bool:
    """Whether a binding of `context` (`global`, `editor`, `sidebar`,
    `terminal`: the keybindings query's) is live with the `ui` answer's focus
    -- pressed elsewhere, its chord is another binding's or nobody's. A global
    binding that `skips_terminal` is the shell's in a focused terminal.

    >>> binding_applies("global", None), binding_applies("editor", {"focus": "panel"})
    (True, False)
    >>> term = {"focus": "panel", "panel": {"visible": True, "content": "terminal"}}
    >>> binding_applies("terminal", term), binding_applies("global", term, skips_terminal=True)
    (True, False)
    >>> binding_applies("sidebar", {"focus": "sidebar"}), binding_applies("sidebar", {"focus": "editor"})
    (True, False)
    """
    ui = ui or {}
    if context in ("editor", "sidebar"):
        return ui.get("focus") == context
    if context == "terminal":
        return terminal_focused(ui)
    return not (skips_terminal and terminal_focused(ui))


def terminal_focused(ui: dict[str, Any] | None) -> bool:
    """Keyboard focus is in a terminal: the `ui` answer's focus is the panel
    (there is no "terminal" focus) and the panel shows one."""
    ui = ui or {}
    panel = ui.get("panel") or {}
    return ui.get("focus") == "panel" and bool(panel.get("visible", True)) and panel.get("content") == "terminal"


def xdotool_chord(chord: str) -> str | None:
    """`Ctrl+Shift+F` (the app's spelling) as an xdotool chord, or None."""
    parts = chord.split("+")
    # "Ctrl++" splits into a trailing empty pair.
    if chord.endswith("++"):
        parts = parts[:-2] + ["+"]
    *mods, key = parts
    if not key:
        return None
    names = {"Ctrl": "ctrl", "Shift": "shift", "Alt": "alt", "Super": "super"}
    out = [names[m] for m in mods if m in names]
    if len(out) != len(mods):
        return None
    if key == "+":
        key = "plus"
    key = _XDOTOOL_KEYS.get(key, key)
    if len(key) == 1:
        key = key.lower()
    return "+".join(out + [key])


# ---- profiles --------------------------------------------------------------------

# Base weights per source. A profile is a focus, not a filter: a focused run
# still wanders through every source it lists.
PROFILES: dict[str, dict[str, float]] = {
    "default": {"element": 28, "text": 8, "chord": 12, "command": 7, "type": 10, "burst": 5, "drag": 4,
                "wheel": 4, "point": 3, "setting": 3, "window": 2, "terminal": 2, "file": 3,
                "external": 2, "kill9": 0.4, "ime": 1.5, "project": 0.6, "content": 1.5},
    # Editing: text, keys, typing and saves; the data-loss oracles get the most to check.
    "editing": {"element": 8, "text": 20, "chord": 20, "type": 22, "burst": 10, "command": 6, "file": 4,
                "wheel": 3, "external": 3, "kill9": 0.6, "setting": 2, "ime": 4, "content": 3, "find": 6,
                "complete": 3},
    # Layout and painting: splits, drags, resizes, zoom and fractional scales (W7).
    "layout": {"element": 20, "drag": 12, "window": 8, "setting": 10, "wheel": 8, "command": 8,
               "chord": 8, "text": 6, "type": 4, "point": 4, "burst": 4},
    # The outside world: git, renames, permissions, churn under open buffers.
    "world": {"element": 16, "external": 18, "file": 8, "command": 8, "chord": 8, "type": 8, "text": 6,
              "kill9": 1.0, "terminal": 3, "project": 3, "refusal": 0.7},
    "terminal": {"terminal": 30, "element": 14, "chord": 12, "type": 10, "burst": 6, "window": 4,
                 "command": 6, "wheel": 6, "setting": 2},
    "settings": {"setting": 25, "element": 25, "chord": 10, "type": 8, "text": 6, "window": 4, "command": 6},
    # Language servers and the debugger, through their plugins (PROFILE_PLUGINS):
    # clangd answering at random positions, gdb running the fixture's program.
    "tooling": {"tooling": 18, "type": 12, "text": 8, "chord": 12, "element": 16, "burst": 4, "wheel": 4,
                "command": 6, "point": 4, "file": 3},
    # A remote project over a loopback ssh host of the run's own (remote_host.py):
    # editing the mirror while the host's files change, the link is cut and the
    # host's server killed; the convergence oracle compares the two trees. A
    # local project beside it is switched to and from, as people work.
    "remote": {"remote": 8, "external": 8, "type": 14, "text": 8, "chord": 12, "element": 14, "burst": 4,
               "wheel": 4, "command": 6, "file": 6, "terminal": 3, "project": 1.5},
    # Crash safety: unsaved work, then a kill -- a dozen a run, half of them at
    # a named durable-write boundary (DataOracle.choose_point). The other
    # profiles kill three times in 1500 steps; the restore that loses a buffer
    # was the soak's largest severe family on a budget of a few kills a day.
    "crash": {"type": 22, "text": 8, "chord": 12, "file": 8, "command": 5, "element": 8, "burst": 4,
              "external": 3, "setting": 2, "kill9": 8, "diskfull": 3, "statefault": 2, "coldstart": 1},
    # The Lua plugin host: the bundled data-only plugins loaded, their commands
    # run, their surfaces (a panel tab, inline insets, lenses, highlights) under
    # the pointer and the keys, and the host reloaded under all of it.
    "plugins": {"plugin": 14, "snippet": 8, "element": 18, "type": 10, "text": 8, "chord": 10, "command": 6,
                "wheel": 4, "setting": 4, "window": 3, "burst": 3, "file": 3, "kill9": 0.4},
    # Diffs: structural refinement over generated code, typed into on the editable side
    # -- and killed there: text typed only into a diff was staged nowhere, and no
    # profile both typed into one and killed (TD-2026-11-19-453).
    "diff": {"diff": 14, "merge": 12, "type": 16, "text": 10, "chord": 12, "element": 14, "burst": 6, "wheel": 6,
             "drag": 4, "command": 4, "setting": 2, "window": 2, "kill9": 1.5},
    # The scaling oracle alone (scaling.py): each step times one operation at N
    # and 2N. A dozen steps is every probe once and then some.
    "scaling": {"scale": 1},
}
# Plugins a profile's runs load (tools/qa/microide_qa.py App.launch copies them
# in; the replay header records them, so a replay loads the same). Every other
# profile runs with none -- which is why no soak run had ever had a language
# server, a debug adapter or the Lua plugin host behind its commands.
PROFILE_PLUGINS: dict[str, tuple[str, ...]] = {
    "tooling": ("cpp-lsp", "gdb-dap", "todo-highlight", "eol-annotations", "language-tools", "qa-tests",
                "qa-chaos-lsp", "qa-chaos-dap"),
    # Self-contained: no network, no tool to install (prettier and eslint run npx).
    # And tools/qa's own: every provider and event (qa-api), snippets, the save
    # pipeline, a scripted language server whose edits reach other files (qa-lsp), a
    # language only a plugin describes, with decorations and an image (qa-language),
    # and registrations the host refuses (qa-broken).
    "plugins": ("surface-preview", "presentation-demo", "todo-highlight", "eol-annotations", "language-tools",
                "qa-api", "qa-snippets", "qa-save", "qa-lsp", "qa-language", "qa-broken"),
}
# Settings the plugin source flips: what plugin content is laid out and where.
PLUGIN_SETTINGS = ("plugins.inline_surfaces", "plugins.code_lens_above")
# Where the taskflow fixture's code is, for language-server and debugger actions:
# (file, lines it has) -- breakpoints land on real lines, positions inside them.
TOOLING_FILES = (("src/scheduler.cpp", 26), ("src/main.cpp", 16), ("include/scheduler.hpp", 26))
TOOLING_FUNCTIONS = ("taskflow::Scheduler::run", "taskflow::Scheduler::add", "main", "nosuchfunction")
# Files the chaos language server's actions write and open (apply_external's
# `chaos-file`), and the share of them RequestsSettle checks afterwards: it waits out
# the server's latest reply, so not after every one.
CHAOS_FILES = 3
CHAOS_SETTLE_SHARE = 0.25
LSP_COMMANDS = ("goto-definition", "goto-declaration", "goto-type-definition", "goto-implementation",
                "find-references", "completion", "signature-help", "show-hover", "code-actions",
                "format-document", "next-problem", "goto-symbol", "call-hierarchy incoming",
                "call-hierarchy outgoing")
DEBUG_COMMANDS = ("debug-continue", "debug-step-over", "debug-step-in", "debug-step-out", "debug-pause",
                  "debug-stop", "debug-restart", "debug-step-back", "debug-reverse-continue",
                  "debug-switch-session", "debug-stop-all", "debug-pane-callstack", "debug-pane-variables",
                  "debug-pane-watch", "debug-repl", "debug-show-output", "debug-start-or-continue")
# The remote profile's commands, with arguments that resolve (`qa-local` is the
# run's host; a path argument is added from the project's files).
REMOTE_COMMANDS = ("remote-conflicts", "remote-resolve-all local", "remote-resolve-all remote",
                   "remote-show-log", "remote-status", "remote-disconnect", "remote-reconnect",
                   "remote-reconnect qa-local", "remote-changes", "remote-clear-changes",
                   "remote-apply-deletes", "remote-local-terminal", "remote-forward-port 18080",
                   "remote-stop-server", "remote-file-history", "remote-file-history 0",
                   "remote-open-session",
                   # Without their argument: the pick of a host, a port, a mirror.
                   "remote-forward-port", "remote-unforward-port", "remote-remove-mirror",
                   "remote-copy-command", "remote-open-folder")
# The share of the kill -9s made at a named crash point (the rest land wherever
# the signal does: both kinds of crash happen).
POINT_KILL_SHARE = 0.5
# Steps between two asks of the app's own invariants.
INVARIANT_EVERY = 5
# How many times a run may kill or relaunch the app (a kill costs seconds: the
# wait for the flush, the relaunch, the restore); three unless the profile is
# about that.
PROFILE_RELAUNCHES = {"crash": 12}
# The remote faults with an oracle of their own, beside remote_host.FAULTS: the
# host stops answering (mo.HostStall), the host refuses a save (mo.PushRefused),
# a pull is cut inside one file's transfer (mo.PullCut), a file is changed on
# both sides while apart and settled in the Host Conflicts section (mo.ConflictRows),
# a host terminal is attached again and its history paged back (mo.HostHistory),
# a second folder of the host is opened, closed and its mirror removed
# (mo.MirrorRemoval), a second app is linked to the notes hub and both change the
# notes apart (mo.SecondNotesClient).
JUDGED_REMOTE_FAULTS = ("stall", "refuse", "pullcut", "conflict", "history", "mirror", "notesclient")
# The outside refusals with an oracle of their own (Monkey.refusal_action): the
# control socket's file deleted (mo.ControlSocketGone), and a commit the
# repository's hook refuses (mo.RefusedCommit).
REFUSALS = ("control-socket", "commit-hook")
# What follows a reminder the run set: the note clock moved to it (mo.ReminderClock).
NOTE_CLOCK_FOLLOW_UP = "@note-clock"
# Where a machine keeps its notes, under its home: the hub's, on the run's host.
NOTES_UNDER_HOME = Path(".local") / "share" / "microide" / "notes"
DEFAULT_RELAUNCHES = 3
COMMAND_PROFILES = ("commands", "editor")
ALL_PROFILES = tuple(PROFILES) + COMMAND_PROFILES


def step_budget(time_budget: float | None, job_left: float, reserve: float) -> float | None:
    """The seconds a run's steps may take: the caller's `time_budget`, and no
    more than what the job has left before it is killed less the `reserve` the
    end of the run needs.

    >>> step_budget(1440.0, 1790.0, 625.0), step_budget(300.0, 1790.0, 625.0), step_budget(None, 1790.0, 625.0)
    (1165.0, 300.0, 1165.0)
    """
    inside = job_left - reserve
    return inside if time_budget is None else min(time_budget, inside)


class Monkey:
    # What each outside-world step did to a remote project's host; None for a
    # local project.
    host_journal: rh.HostJournal | None = None
    notes_converge: mo.NotesConvergence | None = None

    def __init__(self, app: q.App, seed: int, profile: str = "default", project: Path | None = None,
                 coverage: mm.Coverage | None = None, corpus: mm.Corpus | None = None,
                 weird: bool = True, max_findings: int = 25, keep_going: bool = True,
                 min_logical: tuple[int, int] | None = None, host: rh.LoopbackHost | None = None):
        self.app = app
        # A remote project's run: `project` is the mirror the editor edits and the
        # host's directory is the outside world -- external changes, churn and the
        # weird files go there and reach the editor through the connection.
        self.host = host
        self.world = host.root if host is not None else project
        if host is not None:
            self.host_journal = rh.HostJournal(host.root)
        # The smallest window, in layout units (pixels / ui.scale), the run may
        # leave the app at; None: any. A resize, a ui.scale or a `ui-scale 999999`
        # that went under it is undone after the step (_keep_window_usable).
        self.min_logical = min_logical
        self.rng = random.Random(seed)
        self.seed = seed
        self.profile = profile
        self.project = project
        self.files = project_files(project) if project is not None else []
        self.weird = seed_weird_files(self.world) if (weird and self.world is not None
                                                      and profile not in COMMAND_PROFILES) else []
        self.editor_generator = make_editor_generator()
        self._command_follow_up: str | None = None
        self.coverage = coverage or mm.Coverage()
        self.corpus = corpus or mm.Corpus(None)
        self.max_findings = max_findings
        self.keep_going = keep_going
        self._chords: list[tuple[str, list[str], str, str, bool]] | None = None
        self._commands: list[str] | None = None
        self._settings: list[dict[str, Any]] | None = None
        self.counter = 0
        self.state = "start"
        self.signatures: dict[str, dict[str, Any]] = {}
        self.relaunches = 0
        self.max_relaunches = PROFILE_RELAUNCHES.get(profile, DEFAULT_RELAUNCHES)
        self.step_index = 0
        self.weights = dict(PROFILES.get(profile, PROFILES["default"]))
        self.reward: dict[str, float] = {name: 0.5 for name in self.weights}
        self.sources: dict[str, Callable[[], str]] = {
            "element": self.element_action, "text": self.text_action, "chord": self.chord_action,
            "command": self.command_action, "type": self.type_action, "burst": self.burst_action,
            "drag": self.drag_action, "wheel": self.wheel_action, "point": self.point_action,
            "setting": self.setting_action, "window": self.window_action,
            "terminal": self.terminal_action, "file": self.file_action,
            "external": self.external_action, "kill9": self.kill9_action, "diff": self.diff_action,
            "tooling": self.tooling_action, "remote": self.remote_action, "plugin": self.plugin_action,
            "scale": self.scale_action, "diskfull": self.diskfull_action, "ime": self.ime_action,
            "project": self.project_action, "content": self.content_action, "snippet": self.snippet_action,
            "statefault": self.statefault_action, "coldstart": self.coldstart_action,
            "refusal": self.refusal_action,
            "merge": self.merge_action, "find": self.find_action, "complete": self.complete_action,
        }
        self._plugin_commands: list[str] | None = None
        self._content_ready = False
        self._plugin_files_ready = False
        self._tooling_ready = False
        self.data = mo.DataOracle(app)
        self.undo = mo.UndoAlgebra(app, random.Random(seed ^ 0x0DD))
        self._ime_buffer: dict[str, Any] | None = None
        self.state_faults = mo.StateLoadFault(app)
        self.self_account = mo.SelfAccount(app)
        self.reminder_clock = mo.ReminderClock(app)
        self.cold_start = mo.ColdStartSpec(app)
        self.control_socket_gone = mo.ControlSocketGone(app)
        self.refused_commit = mo.RefusedCommit(app, project, project_git(project)) if project is not None else None
        self.resources = mo.ResourceOracle(app)
        self.liveness = mo.Liveness(app)
        self.frames = mo.FrameLatency(app)
        self.invariants = mo.InvariantOracle(app)
        self.idle = mo.IdleOracle(app)
        self.structural = mo.StructuralDiffOracle(app)
        self.lsp_settle = mo.lsp_settle(app)
        self.dap_settle = mo.dap_settle(app)
        self.converge = mo.RemoteConvergence(app, project, host.root, host.open_line()) \
            if host is not None and project is not None else None
        remote = host is not None and project is not None
        self.host_stall = mo.HostStall(app, host, project) if remote else None
        self.push_refused = mo.PushRefused(app, project, host.root) if remote else None
        self.pull_cut = mo.PullCut(app, host, project, host.root) if remote else None
        self.conflict_rows = mo.ConflictRows(app, project, host.root) if remote else None
        self.mirror_removal = mo.MirrorRemoval(app, project, host.root, host.name) if remote else None
        self.host_history = mo.HostHistory(app, project, self.data.wait_staged) if remote else None
        self.notes_converge = None
        self.second_notes_client = None
        self.notes_hub_steps: list[str] = []
        if remote:
            # The app's notes linked to the run's host as their hub: the second
            # client's changes arrive there (remote_action), and both folders
            # are compared whenever the project's trees are.
            self.notes_converge = mo.NotesConvergence(app, host.home / NOTES_UNDER_HOME,
                                                      Path(app.work) / "data" / "microide" / "notes")
            self.second_notes_client = mo.SecondNotesClient(
                app, self.notes_converge.hub, self.notes_converge.local, host.name, self._second_app)
            app.send_line(f"set-setting notes.sync_host {host.name}", record=False)
        self.new_states = 0
        self.new_transitions = 0
        # The state after each step, stamped on the run's actions: what a replay
        # checks its own path against (mm.Divergence).
        self.trail = mm.StateTrail()

    # ---- choosing -----------------------------------------------------------

    def _pick(self, candidates: list[tuple[str, Any]]) -> tuple[str, Any]:
        """One of (key, payload), an action less tried in this state more likely:
        weight 1 / (1 + times (state, key) was tried)."""
        weights = [1.0 / (1 + self.coverage.pair_count(self.state, key)) for key, _ in candidates]
        total = sum(weights)
        pick = self.rng.uniform(0, total)
        for weight, candidate in zip(weights, candidates):
            pick -= weight
            if pick <= 0:
                return candidate
        return candidates[-1]

    def _menu_open(self) -> bool:
        menu = (self.app.last_ui or {}).get("menu") or {}
        return bool(menu.get("open") or menu.get("contextMenu") or menu.get("overflow"))

    def _choose_source(self) -> str:
        """A source by its profile weight times how well it has paid lately
        (0.5 + 2 x its reward average: never zero, so nothing starves). With a
        menu open the element source is drawn four times as often: a menu the
        next action closes is a menu whose rows are never pressed (a 12-run hunt
        pressed 23 of 167 menu rows)."""
        names = list(self.weights)
        menu_open = self._menu_open()
        weights = [self.weights[name] * (0.5 + 2 * self.reward.get(name, 0.5))
                   * (4.0 if menu_open and name == "element" else 1.0) for name in names]
        total = sum(weights)
        pick = self.rng.uniform(0, total)
        for weight, name in zip(weights, names):
            pick -= weight
            if pick <= 0:
                return name
        return names[-1]

    # ---- action sources -----------------------------------------------------

    @staticmethod
    def _forbidden(element: dict[str, Any]) -> bool:
        name = element.get("name", "")
        label = element.get("label", "") or name.rsplit("/", 1)[-1]
        return name in FORBIDDEN_ELEMENTS or any(label.startswith(bad) for bad in FORBIDDEN_LABELS)

    @classmethod
    def _forbidden_rects(cls, ui: dict[str, Any]) -> list[list[float]]:
        return [element["rect"] for element in ui.get("elements", [])
                if element.get("rect") and cls._forbidden(element)]

    @staticmethod
    def _inside(rects: list[list[float]], x: float, y: float) -> bool:
        """Within FORBIDDEN_MARGIN of one of the forbidden `rects`: a press goes to
        the app in whole device pixels, and at a fractional ui.scale the point the
        app takes can be a unit inside a rect the press was on the edge of -- the
        File menu's Quit row at 1.25 took a press at its right edge (soak
        7ab9a5476905), and the app quit."""
        m = FORBIDDEN_MARGIN
        return any(rx - m <= x < rx + rw + m and ry - m <= y < ry + rh + m for rx, ry, rw, rh in rects)

    def _press_lands_on_forbidden(self, x: float, y: float) -> bool:
        """App.press_guard while the monkey runs. Every source aims from SOME read
        of the layout -- the text source from the last check's, the element source
        from one taken before it chose -- and the layout can move in between (a
        resize or ui.scale still settling). Read it again at the press, so no
        source can land on Close, whatever it aimed at."""
        try:
            ui = self.app.ui()
        except q.QaFailure:
            return False
        return self._inside(self._forbidden_rects(ui), x, y)

    def _activation_chooses_forbidden(self) -> bool:
        """App.activation_guard while the monkey runs: an open menu (the menu bar's,
        a context menu, the overflow popup) whose keyboard selection is a row the
        run must not choose, or a pick -- the command palette, the worktree pick --
        whose selected row is one (FORBIDDEN_LABELS: Quit, another working tree,
        which would leave the scratch project). No setting is barred: the driver's
        channel is forced (`--control=socket`), so `control.enabled` is the run's to
        switch like any other (soak e02c374fd3ee, five guards each of which the
        monkey found a way past)."""
        try:
            ui = self.app.ui()
        except q.QaFailure:
            return False
        # A pick's selected row (the command palette's, the worktree pick's): `q`
        # typed into the palette left Quit selected, and the newlines typed next
        # chose it (soak 7ab9a5476905). WORKTREE_PREFIX is one of FORBIDDEN_LABELS.
        if any(element.get("kind") == "overlay-row" and element.get("selected")
               and str(element.get("label", "")).startswith(FORBIDDEN_LABELS)
               for element in ui.get("elements", [])):
            return True
        menu = ui.get("menu") or {}
        if not (menu.get("open") or menu.get("contextMenu") or menu.get("overflow")):
            return False
        return any(element.get("kind") == "menu-item" and element.get("active") and self._forbidden(element)
                   for element in ui.get("elements", []))

    def _ui(self) -> dict[str, Any]:
        # The check after the last action read it, and nothing has been sent since:
        # the same screen. A second `ui` query per step was ~5 ms of each
        # (profiled 2026-11-13). The press and activation guards still read afresh.
        if self.app.last_ui is not None and self.app.last_ui_actions == len(self.app.actions):
            return self.app.last_ui
        ui = self.app.ui()
        self.app.last_ui = ui
        self.app.last_ui_actions = len(self.app.actions)
        return ui

    def _safe_elements(self) -> list[dict[str, Any]]:
        out = []
        for element in self._ui().get("elements", []):
            if self._forbidden(element) or element.get("enabled") is False:
                continue
            if element["rect"][2] <= 0 or element["rect"][3] <= 0:
                continue
            out.append(element)
        return out

    def element_action(self) -> str:
        elements = self._safe_elements()
        if not elements:
            return self.point_action()
        if self._menu_open() and self.rng.random() < 0.75:
            rows = [e for e in elements if e.get("kind") == "menu-item"]
            elements = rows or elements
        key, element = self._pick([(mm.action_key({"how": "el"}, e), e) for e in elements])
        x, y = self.app.center(element)
        how = self.rng.random()
        self.coverage.note("elements", element.get("name", ""))
        if how < 0.2:
            self.app.move(x, y)
            return f"hover:{key}"
        if how < 0.27:
            self.app.click(x, y, button=3)
            return f"right:{key}"
        if how < 0.32:
            self.app.click(x, y, clicks=2)
            return f"double:{key}"
        if how < 0.34:
            self.app.click(x, y, clicks=3)
            return f"triple:{key}"
        if how < 0.35:
            self.app.click(x, y, button=2)
            return f"middle:{key}"
        if how < 0.40:
            modifier = self.rng.choice(["shift", "ctrl", "alt"])
            self.app.click(x, y, modifiers=(modifier,))
            return f"{modifier}:{key}"
        self.app.click(x, y)
        return f"click:{key}"

    def _text_point(self) -> tuple[float, float] | None:
        """A point on a visible text row of a random editor pane."""
        ui = self.app.last_ui or self._ui()
        panes = ui.get("editors") or []
        if not panes:
            return None
        pane = self.rng.choice(panes)
        rows = pane.get("rows") or []
        if not rows:
            return None
        row = self.rng.choice(rows)
        x = pane["textX"] + self.rng.uniform(0, 60) * pane.get("charWidth", 8)
        rect = pane.get("rect") or [0, 0, 1e9, 1e9]
        x = min(x, rect[0] + rect[2] - 4)
        return x, row["y"] + pane.get("lineHeight", 18) / 2

    def text_action(self) -> str:
        start = self._text_point()
        if start is None:
            return self.chord_action()
        x, y = start
        how = self.rng.choice(["click", "shift", "alt", "ctrl", "double", "triple", "drag", "drag",
                               "alt-drag", "double-drag", "drop-text", "right"])
        if how == "click":
            self.app.click(x, y)
        elif how in ("shift", "alt", "ctrl"):
            self.app.click(x, y, modifiers=(how,))
        elif how == "double":
            self.app.click(x, y, clicks=2)
        elif how == "triple":
            self.app.click(x, y, clicks=3)
        elif how == "right":
            self.app.click(x, y, button=3)
        else:
            end = self._text_point() or (x + 80, y + 40)
            if how == "drop-text":
                # Select a word, then drag the selection elsewhere (text drag and drop).
                self.app.click(x, y, clicks=2)
                self.app.settle_quiet(0.2)
                self.app.drag(x, y, *end)
            else:
                self.app.drag(x, y, *end, modifiers=("alt",) if how == "alt-drag" else (),
                              clicks=2 if how == "double-drag" else 1)
        return f"text:{how}"

    def _chord_list(self) -> list[tuple[str, list[str], str, str, bool]]:
        """What the chord source presses: (action key, strokes, binding id,
        binding context, whether a focused terminal takes the chord instead) --
        the app's own bindings, sequences included, and the navigation keys (no
        binding id)."""
        if self._chords is None:
            self._chords = []
            for binding in self.app.keybindings():
                if binding.get("id") in FORBIDDEN_BINDINGS or binding.get("plugin"):
                    continue
                strokes = xdotool_sequence(binding.get("chord", ""))
                if strokes:
                    self._chords.append((f"key:{' '.join(strokes)}", strokes, str(binding.get("id", "")),
                                         str(binding.get("context", "global")),
                                         bool(binding.get("skipsTerminal", False))))
            self._chords += [(f"key:{c}", [c], "", "global", False) for c in (
                "Escape", "Return", "Tab", "shift+Tab", "Up", "Down", "Left", "Right",
                "Home", "End", "Prior", "Next", "BackSpace", "Delete", "shift+Up", "shift+Down",
                "shift+Left", "shift+Right", "ctrl+Left", "ctrl+Right", "shift+End", "shift+Home",
                "ctrl+shift+Left", "ctrl+shift+Right", "ctrl+Home", "ctrl+End", "F2", "F3",
                "shift+F10", "Menu", "alt+Left", "alt+Right")]
        return self._chords

    def chord_action(self) -> str:
        key, (_, strokes, binding, context, skips_terminal) = self._pick(
            [(entry[0], entry) for entry in self._chord_list()])
        if binding and binding_applies(context, self.app.last_ui, skips_terminal):
            # The binding was pressed where it is live: what the keybinding
            # inventory's coverage counts (tools/soak/surface.py).
            self.coverage.note("keys", binding)
        for stroke in strokes:
            self.app.key(stroke)
        return key

    def _command_list(self) -> list[str]:
        if self._commands is None:
            try:
                catalogue = [c["command"] for c in self.app.query("commands")
                             if c.get("command") and not c.get("plugin")]
            except (q.QaFailure, TypeError):
                catalogue = []
            self._commands = [c for c in catalogue if c not in FORBIDDEN_COMMANDS
                              and not c.startswith(FORBIDDEN_COMMAND_PREFIXES)] or list(MIXED_VERBS)
        return self._commands

    def command_action(self) -> str:
        if self.profile == "editor":
            command = self.editor_generator(self.rng, self.files)
        elif self.profile == "commands":
            command = mixed_command(self.rng, self.files)
        elif follow_up := self._command_follow_up:
            self._command_follow_up = None
            if follow_up == NOTE_CLOCK_FOLLOW_UP:
                self.app.record_external({"external": "note-clock"})
                self._report(f"the note clock moved at step {self.step_index}", self.reminder_clock.run())
                return "cmd:note-clock"
            if follow_up.startswith("notes-remind"):
                # Its time comes next, by the clock moved to it rather than waited for.
                self._command_follow_up = NOTE_CLOCK_FOLLOW_UP
            command = follow_up
        else:
            _, verb = self._pick([(f"cmd:{v}", v) for v in self._command_list()])
            command = mixed_command(self.rng, self.files + self.weird, [verb])
            if verb == "review-branch":
                self._command_follow_up = "branch-review-comment " + q.quote_arg(self.rng.choice(REVIEW_NOTES))
            elif verb == "notes-remind":
                # A random argument is refused before a time is read; a note in
                # front first, or there is nothing to be reminded about.
                command = "quick-note"
                self._command_follow_up = ("notes-remind " + self.rng.choice(REMINDER_WHENS)).strip()
        self.app.send_line(command)
        return f"cmd:{command.split(' ', 1)[0]}"

    def type_action(self) -> str:
        if self.rng.random() < 0.12:
            self.app.send_line("type " + q.quote_arg(self.rng.choice(PASTE_TEXTS)))
            return "type:paste"
        _, (name, texts) = self._pick([(f"type:{name}", (name, texts)) for name, texts in TEXT_CLASSES.items()])
        self.app.type(self.rng.choice(texts))
        return f"type:{name}"

    def ime_action(self) -> str:
        """An input method at work (the control channel's compose command, which
        sends SDL's text-editing events): a few composition updates, a key the
        composition takes in between (once the app holds one: before that, or
        where no text input takes it, a key is typing), then a commit, a cancel, or the composition left in flight
        for whatever comes next. Nothing may reach the buffer before the
        commit."""
        self.app.record_external({"oracle": "ime-begin"})
        self._ime_begin()
        reading = self.rng.choice(IME_READINGS)
        composing = False
        for end in range(1, len(reading) + 1):
            if self.rng.random() < 0.6 or end == len(reading):
                start = self.rng.randint(0, end - 1)
                reply = self.app.send_line(f"compose edit {start} {self.rng.randint(0, end - start)} {reading[:end]}")
                # Refused where no text input is active (a code-actions list up,
                # the keyboard on the tree): no input method composes there, and
                # a key sent then is the editor's own, not the composition's.
                composing = bool(reply.get("ok", False))
            if composing and self.rng.random() < 0.15:
                self.app.key(self.rng.choice(["Left", "Right", "BackSpace", "space", "Down"]))
        self.app.record_external({"oracle": "ime-end"})
        self._ime_check(f"ime at step {self.step_index}")
        ending = self.rng.choices(["commit", "cancel", "leave"], weights=[6, 2, 2])[0]
        if ending == "commit":
            self.app.send_line("compose commit " + self.rng.choice(IME_CONVERSIONS.get(reading, [reading])))
        elif ending == "cancel":
            self.app.send_line("compose cancel")
        return f"ime:{ending}"

    def _ime_begin(self) -> None:
        buffer = self.app.query("buffer")
        self._ime_buffer = buffer if buffer.get("kind") == "editor" and buffer.get("revision") is not None else None

    def _ime_check(self, label: str) -> None:
        before, self._ime_buffer = self._ime_buffer, None
        if before is None:
            return
        # The commit or cancel comes after this check, so a composition the app
        # took is still in flight here. With none, the keys in between were
        # ordinary keys (a replay of a run recorded before `compose edit` could
        # be refused sends them whatever the app answered).
        if not self.app.query("ui").get("composing", True):
            return
        now = self.app.query("buffer")
        # An edit leaves the buffer modified. A revision that moved under a
        # buffer still clean is the file arriving from disk: a load that
        # finished or a reload after an external write (soak ea7db6f5327a, a
        # 50 MB file opened 175 ms before the composition).
        if now.get("kind") == "editor" and now.get("path") == before.get("path") \
                and now.get("revision") != before.get("revision") and now.get("dirty", True):
            self._report(label, [("state", f"an IME composition changed {Path(before.get('path') or '').name} "
                                           "before it was committed")])

    def burst_action(self) -> str:
        """Key repeat or several actions back to back, with no settle and no
        check between: input faster than frames."""
        self.app.in_burst = True
        try:
            if self.rng.random() < 0.6:
                chord = self.rng.choice(["Down", "Up", "BackSpace", "Delete", "Return", "Tab", "Next", "Prior",
                                         "ctrl+z", "ctrl+y", "ctrl+shift+z", "ctrl+d", "alt+Up", "alt+Down",
                                         "shift+Down", "ctrl+Right", "Right", "Left", "ctrl+slash",
                                         "ctrl+shift+bracketleft", "ctrl+shift+bracketright", "ctrl+equal",
                                         "ctrl+minus", "Escape", "ctrl+Tab"])
                for _ in range(self.rng.randint(5, 40)):
                    self.app.key(chord)
                return f"burst:{chord}"
            names = ("element", "text", "chord", "type", "wheel", "command")
            for _ in range(self.rng.randint(3, 8)):
                self.sources[self.rng.choice(names)]()
            return "burst:mixed"
        finally:
            self.app.in_burst = False

    def drag_action(self) -> str:
        handles = [e for e in self._safe_elements()
                   if e["kind"] in ("divider", "tab", "panel-tab") or (e["kind"] == "scrollbar" and e.get("thumb"))]
        if not handles:
            return self.wheel_action()
        _, element = self._pick([(f"drag:{e['kind']}", e) for e in handles])
        if element["kind"] == "scrollbar":
            return self._drag_thumb(element)
        x0, y0 = self.app.center(element)
        w, h = self.app.current_size()
        dx = self.rng.choice([self.rng.randint(-120, 120), self.rng.randint(-w, w)])
        dy = self.rng.choice([self.rng.randint(-80, 80), self.rng.randint(-h, h)]) if element["kind"] == "divider" \
            else self.rng.choice([0, 0, self.rng.randint(-200, 300)])
        self.app.drag(x0, y0, max(1, min(w - 2, x0 + dx)), max(1, min(h - 2, y0 + dy)))
        return f"drag:{element['kind']}"

    def _drag_thumb(self, bar: dict[str, Any]) -> str:
        """A scrollbar's thumb taken and let go somewhere along its track --
        or past either end of it, where the view must stop at its limit."""
        x, y, w, h = bar["thumb"]
        left, top, width, height = bar["rect"]
        x0, y0 = x + w / 2, y + h / 2
        along = self.rng.uniform(-0.2, 1.2)
        if height >= width:
            self.app.drag(x0, y0, x0, max(1.0, top + along * height))
        else:
            self.app.drag(x0, y0, max(1.0, left + along * width), y0)
        return "drag:scrollbar"

    def wheel_action(self) -> str:
        w, h = self.app.current_size()
        modifiers = self.rng.choice([(), (), (), ("shift",), ("ctrl",)])
        self.app.wheel(self.rng.randrange(40, max(41, w - 40)), self.rng.randrange(60, max(61, h - 40)),
                       self.rng.choice([-10, -5, -2, -1, 1, 2, 5, 10]), modifiers)
        return f"wheel:{'+'.join(modifiers)}"

    def point_action(self) -> str:
        w, h = self.app.current_size()
        # Below the menu bar's window controls: a random click there could close
        # the window. And never on a forbidden element (a menu's Quit row, the
        # control channel's setting) -- a random point used to land on them.
        forbidden = self._forbidden_rects(self._ui())
        for _ in range(20):
            x, y = self.rng.randrange(0, max(1, w - 160)), self.rng.randrange(30, max(31, h))
            if not self._inside(forbidden, x, y):
                self.app.click(x, y, button=3 if self.rng.random() < 0.15 else 1)
                return "point"
        return "point"

    def _setting_list(self) -> list[dict[str, Any]]:
        if self._settings is None:
            try:
                rows = self.app.query("settings")
            except q.QaFailure:
                rows = []
            self._settings = [row for row in (rows if isinstance(rows, list) else [])
                              if not str(row.get("id", "")).startswith(FORBIDDEN_SETTING_PREFIXES)]
        return self._settings

    def _setting_value(self, row: dict[str, Any]) -> str:
        kind = row.get("type")
        if row.get("id") == "ui.scale":
            return self.rng.choice(self._scales_that_fit() or ["1"])
        if kind == "bool":
            return self.rng.choice(["true", "false"])
        if kind == "enum" and row.get("enumValues"):
            return self.rng.choice(row["enumValues"])
        if kind == "int":
            low, high = int(row.get("min", 0)), int(row.get("max", 100))
            default = row.get("default")
            return str(self.rng.choice([low, high, self.rng.randint(low, high),
                                        int(default) if str(default).lstrip("-").isdigit() else low]))
        if kind == "float":
            return self.rng.choice(["0", "0.5", "1", "1.5", "2", "-1", "100"])
        return self.rng.choice(STRING_VALUES + [str(row.get("default", ""))])

    def setting_action(self) -> str:
        rows = self._setting_list()
        if not rows:
            return self.chord_action()
        interesting = [row for row in rows if row.get("id") in INTERESTING_SETTINGS]
        pool = interesting if interesting and self.rng.random() < 0.6 else rows
        key, row = self._pick([(f"set:{row['id']}", row) for row in pool])
        value = self._setting_value(row)
        self.coverage.note("settings", f"{row['id']}={value}")
        self.app.send_line(f"set-setting {row['id']} {q.quote_arg(value) if value else chr(34) * 2}")
        return key

    def window_action(self) -> str:
        if self.app.wayland:
            return self.chord_action()
        if self.app.window_manager and self.rng.random() < 0.35:
            return self._window_manager_action()
        if self.rng.random() < 0.3:
            self.app.focus_out()
            return "window:focus-out"
        screen_w, screen_h = self.app.size
        widths = [320, 640, 800, 1024, self.rng.randint(320, screen_w), screen_w]
        heights = [240, 400, 600, self.rng.randint(240, screen_h), screen_h]
        if self.min_logical is not None:
            scale = self._window_scale()
            widths = [w for w in widths if w >= self.min_logical[0] * scale] or [screen_w]
            heights = [h for h in heights if h >= self.min_logical[1] * scale] or [screen_h]
        w = self.rng.choice(widths)
        h = self.rng.choice(heights)
        self.app.resize(min(w, screen_w), min(h, screen_h))
        return "window:resize"

    def _window_manager_action(self) -> str:
        """What only a window manager answers (MQA_WM): the title bar's maximize,
        pressed by name from a fresh layout (it sits beside Close, so the pointer
        source never aims at it), and fullscreen on and off."""
        if self.rng.random() < 0.5:
            try:
                self.app.click_named("button:window/maximize")
            except q.QaFailure:
                return self.chord_action()
            return "window:maximize"
        self.app.send_line("toggle-fullscreen")
        return "window:fullscreen"

    def _window_scale(self) -> float:
        """Window pixels per layout unit, as the last `ui` answer has it."""
        scale = ((self.app.last_ui or {}).get("window") or {}).get("scale") or [1.0]
        try:
            return max(0.1, float(scale[0]))
        except (TypeError, ValueError, IndexError):
            return 1.0

    def _scales_that_fit(self, whole_screen: bool = False) -> list[str]:
        """The SCALE_VALUES at which the window as it is now (or, with
        `whole_screen`, the window resized to the screen) is at least min_logical."""
        if self.min_logical is None:
            return list(SCALE_VALUES)
        width, height = self.app.size
        window = (self.app.last_ui or {}).get("window") or {}
        if not whole_screen and window.get("width") and window.get("height"):
            scale = self._window_scale()
            width, height = window["width"] * scale, window["height"] * scale
        return [v for v in SCALE_VALUES
                if width / float(v) >= self.min_logical[0] and height / float(v) >= self.min_logical[1]]

    def _keep_window_usable(self) -> None:
        """Undoes a step that left the window under min_logical: back to a scale
        that fits, at the screen's size. Recorded like any action, so a replay
        does the same."""
        if self.min_logical is None or self.app.wayland or not self.app.alive():
            return
        window = (self.app.last_ui or {}).get("window") or {}
        width, height = window.get("width"), window.get("height")
        if not width or not height or (width >= self.min_logical[0] and height >= self.min_logical[1]):
            return
        scale = self.rng.choice(self._scales_that_fit(whole_screen=True) or ["1"])
        self.app.send_line(f"set-setting ui.scale {scale}")
        # The app answers a scale change with a resize of its own, a frame or two
        # later: the window keeps its size in layout units. Sent before that
        # lands, the resize below was overridden by it -- a window 400 units high
        # stayed 400 units high at every scale, the next step found it too small
        # again and drew another scale, and so on for the rest of the run: a
        # real-size cell run tiny, its ui.scale re-rolled every step. A replay,
        # which settles after every row, did get the resize: it left the run's
        # path right there.
        self.app.settle_quiet(most=0.3)
        self.app.resize(*self.app.size)
        self._await_usable_window()

    def _await_usable_window(self, seconds: float = 2.0) -> bool:
        """Waits for the window to be at least min_logical again, reading the
        `ui` answer afresh (the resize is the window system's to deliver);
        False when it still is not at the deadline."""
        deadline = time.monotonic() + seconds * q.SLOW_FACTOR
        while True:
            self.app.settle_quiet(most=0.3)
            with contextlib.suppress(q.QaFailure):
                ui = self.app.ui()
                self.app.last_ui, self.app.last_ui_actions = ui, len(self.app.actions)
                window = ui.get("window") or {}
                if (window.get("width") or 0) >= self.min_logical[0] and \
                        (window.get("height") or 0) >= self.min_logical[1]:
                    return True
            if time.monotonic() >= deadline:
                return False

    def terminal_action(self) -> str:
        # A new terminal when none has the keyboard, and now and then anyway. The
        # test was `focus != "terminal"`, a value the ui answer never has (a
        # focused terminal is the panel), so EVERY terminal action opened one:
        # two hundred a run, each typed into once.
        if not terminal_focused(self.app.last_ui) or self.rng.random() < 0.15:
            self.app.send_line("term")
            self.app.settle_quiet(0.3)
        if self.rng.random() < 0.15:
            self.app.key(self.rng.choice(["ctrl+c", "ctrl+d", "ctrl+l", "ctrl+z", "q", "Up", "Prior"]))
            return "terminal:key"
        roll = self.rng.random()
        if roll < 0.1 and not self.app.wayland:
            # The program announces while another application has the focus: the
            # sleep outlasts the focus change, and the wait the announcement.
            # Nothing inside the window reaches a user who is elsewhere -- the
            # window is flagged and the notification posted to the desktop.
            self.app.type(f"sleep 0.3; {self.rng.choice(TERMINAL_ALERTS)}\n")
            self.app.focus_out()
            time.sleep(0.7)
            return "terminal:alert-unfocused"
        if roll < 0.17 and not self.app.wayland:
            # A screenshot on the clipboard and no text: the paste stores the
            # image and types its path (uploading it first to a host's terminal),
            # or pastes nothing when what is labelled image/png is not one.
            self.app.foreign_clipboard_image(self.rng.choice(xc.IMAGE_KINDS))
            self.app.key("ctrl+shift+v")
            return "terminal:paste-image"
        if roll < 0.25:
            return self._terminal_mouse()
        _, line = self._pick([(f"terminal:{line[:12]}", line) for line in TERMINAL_LINES])
        self.app.type(line)
        return "terminal:line"

    def _terminal_mouse(self) -> str:
        """A program holding the mouse (TERMINAL_MOUSE_MODES) while the pointer
        moves, presses, drags and scrolls over the terminal: reports to the
        program, in the encoding it asked for, with the modifiers held."""
        mode = self.rng.choice(TERMINAL_MOUSE_MODES)
        off = "l\\033[?".join(mode.split(";"))
        self.app.type(f"printf '\\033[?{mode}h'; timeout {MOUSE_HOLD_S} cat >/dev/null; printf '\\033[?{off}l'\n")
        panel = (self._ui().get("surfaces") or {}).get("bottomPanel")
        if not panel or panel[2] < 40 or panel[3] < 40:
            return f"terminal:mouse-{mode}"
        forbidden = self._forbidden_rects(self._ui())

        def point() -> tuple[int, int]:
            return (int(panel[0] + self.rng.uniform(0.1, 0.9) * panel[2]),
                    int(panel[1] + self.rng.uniform(0.4, 0.9) * panel[3]))
        for _ in range(self.rng.randint(2, 5)):
            x, y = point()
            if self._inside(forbidden, x, y):
                continue
            kind = self.rng.choice(("move", "click", "right", "wheel", "drag", "shift-wheel"))
            if kind == "move":
                self.app.move(x, y)
            elif kind in ("click", "right"):
                self.app.click(x, y, button=1 if kind == "click" else 3)
            elif kind == "drag":
                self.app.drag(x, y, *point(), steps=3)
            else:
                self.app.wheel(x, y, self.rng.choice([-3, -1, 1, 3]), ("shift",) if kind == "shift-wheel" else ())
        return f"terminal:mouse-{mode}"

    def file_action(self) -> str:
        files = self.weird or self.files
        if not files:
            return self.command_action()
        target = self.rng.choice([name for name in files if name] or ["README.md"])
        if self.rng.random() < 0.25 and self.project is not None:
            w, h = self.app.current_size()
            self.app.drop(self.rng.randrange(300, max(301, w - 100)), self.rng.randrange(100, max(101, h - 100)),
                          str(self.project / target))
            return "file:drop"
        self.app.send_line(f"open {q.quote_arg(target)}")
        return "file:open"

    def external_action(self) -> str:
        if self.project is None:
            return self.chord_action()
        self.counter += 1
        if self.rng.random() < 0.15:
            # Another application's clipboard: the app's paste reads text it never
            # copied (CRLF, an enormous line, wide characters), and its own next
            # copy takes the selection back (App.foreign_clipboard).
            if self.rng.random() < 0.15:
                # ... or an image and no text, which every paste then meets.
                self.app.foreign_clipboard_image(self.rng.choice(xc.IMAGE_KINDS))
                return "ext:foreign-clipboard-image"
            self.app.foreign_clipboard(self.rng.choice(PASTE_TEXTS + FOREIGN_CLIPBOARD_TEXTS))
            return "ext:foreign-clipboard"
        op = self.rng.choice(EXTERNAL_OPS)
        # One change in twelve is made between a marked checkpoint and its review
        # (what an agent did since the user last looked): drawn apart, the two
        # commands rarely meet a change between them.
        reviewed = self.rng.random() < 0.08
        if reviewed:
            self.app.send_line("review-checkpoint-mark")
            self.app.settle_quiet(0.6)
        candidates = [name for name in self.files + self.weird
                      if name and not name.endswith(("loop", "dangling")) and "." in Path(name).name]
        target = self.rng.choice(candidates) if candidates else "README.md"
        self.app.record_external({"external": op, "target": target, "counter": self.counter})
        self._apply_to_world(op, target, self.counter)
        if op.startswith("git-") or op in ("submodule", "long-history"):
            self.app.outside_change_pending = True
        if op == "git-worktree":
            # The pick over the trees as they now are.
            self.app.send_line("git-worktrees")
        elif op == "huge-file" and self.rng.random() < 0.5:
            if self.rng.random() < 0.6:
                # A slow disk under that open: the tab stands in, empty and
                # read-only, while the read is held, and the steps that follow act
                # on a file whose content has not arrived. On a fast disk that
                # window is a step or two wide (soak f04443d283bd: a compare taken
                # in it made the stand-in the file's buffer, and a save then wrote
                # it over 50 MB).
                rule = f"delay={self.rng.choice(SLOW_READ_MS)}:read.opening#1"
                self.app.record_external({"external": "slowread", "target": rule})
                self._hold_next_read(rule)
            self.app.send_line(f"open qa-big/huge{self.counter % 2}.txt")
        elif reviewed:
            self.app.send_line("review-checkpoint")
            return "ext:checkpoint-review"
        return f"ext:{op}"

    def diff_action(self) -> str:
        """Two versions of a generated source in a diff, then the structural
        oracle on what it shows. The editable right side takes the typing that
        follows, which rebuilds the refinement per keystroke."""
        if self.project is None:
            return self.command_action()
        self.counter += 1
        self.app.record_external({"external": "diff-variant", "target": "", "counter": self.counter})
        self._apply_to_world("diff-variant", "", self.counter)
        language, left_text, right_text = dv.variant_pair(self.counter)
        folder = self.project / "qa-diff"
        left, right = (folder / f"v{self.counter % 6}.{side}.{language}" for side in ("left", "right"))
        if self.host is not None:
            self._await_in_mirror({left: left_text, right: right_text})
        self.app.send_line(f"compare-files {q.quote_arg(str(left))} {q.quote_arg(str(right))}")
        # The tab builds its model after the command answers: checked before, the
        # oracle reads the previous tab or a one-row placeholder and checks nothing.
        deadline = time.monotonic() + 3.0 * q.SLOW_FACTOR
        while time.monotonic() < deadline:
            with contextlib.suppress(Exception):
                shown = self.app.query("compare")
                if shown.get("rightPath") == str(right) and len(shown.get("rows") or []) > 1:
                    break
            # The model is built off the main thread, so the app's idle answer does
            # not cover it: poll, but finely (0.1 s cost ~50 ms a diff on average).
            time.sleep(0.02)
        self._check_structural(f"monkey step {self.step_index}")
        return "diff:open"

    def merge_action(self) -> str:
        """A three-way merge (merge_set) opened, then worked through one
        step at a time (MERGE_STEPS) while it is the tab in front. Its buttons
        and scrollbars are the element and drag sources' once it is shown."""
        if self.project is None:
            return self.command_action()
        if "t=merge" not in self.state or self.rng.random() < 0.15:
            self.counter += 1
            self.app.record_external({"external": "merge-set", "target": "", "counter": self.counter})
            self._apply_to_world("merge-set", "", self.counter)
            folder = self.project / MERGE_DIR
            if self.host is not None:
                self._await_in_mirror({folder / name: text for name, text in merge_set(self.counter).items()})
            self.app.send_line("merge " + " ".join(q.quote_arg(str(folder / name)) for name in MERGE_NAMES))
            return "merge:open"
        name, steps = self._pick([(f"merge:{name}", (name, steps)) for name, steps in MERGE_STEPS.items()])[1]
        self._play(steps)
        return f"merge:{name}"

    def _play(self, steps: tuple[str, ...]) -> None:
        """The steps of a table row: `key:<chord>`, `type:<text>`, `line:<command>`."""
        for step in steps:
            how, _, what = step.partition(":")
            if how == "key":
                self.app.key(what)
            elif how == "type":
                self.app.type(what)
            else:
                self.app.send_line(what)

    def find_action(self) -> str:
        """The find widget as a search that finds something: opened on a
        source file (as find, or with its replace field), a needle typed
        that the file holds, then a toggle, a key of the widget, or one of its
        buttons -- Replace All among them, with matches to replace."""
        if self.project is None:
            return self.command_action()
        buttons = [e for e in self._safe_elements()
                   if e["kind"] == "button" and any(name in e.get("name", "") for name in FIND_BUTTONS)]
        if not buttons or self.rng.random() < 0.2:
            if self.files and self.rng.random() < 0.5:
                self.app.send_line(f"open {q.quote_arg(str(self.project / self.rng.choice(self.files)))}")
            replacing = self.rng.random() < 0.5
            self.app.key("ctrl+h" if replacing else "ctrl+f")
            self.app.type(self.rng.choice(FIND_NEEDLES))
            if replacing:
                self.app.key("Tab")
                self.app.type(self.rng.choice(("", "QA", "$0!", "\\n")))
            return "find:replace" if replacing else "find:open"
        roll = self.rng.random()
        if roll < 0.25:
            self.app.key(self.rng.choice(FIND_TOGGLES))
            return "find:toggle"
        if roll < 0.6:
            key = self.rng.choice(FIND_KEYS)
            self.app.key(key)
            return f"find:{key}"
        _, button = self._pick([(f"find:{e.get('name', '')}", e) for e in buttons])
        self.app.click(*self.app.center(button))
        return f"find:{button.get('name', '').rpartition('/')[2]}"

    def complete_action(self) -> str:
        """The command palette's completion: a line typed up to a point
        (PALETTE_PREFIXES), Tab once or a few times -- each press takes the
        next candidate -- and then the line is run or, mostly, left."""
        self.app.send_line("command-palette")
        prefix = self.rng.choice(PALETTE_PREFIXES)
        self.app.type(prefix)
        for _ in range(self.rng.choice((1, 1, 2, 3))):
            self.app.key("Tab")
        self.app.key("Return" if self.rng.random() < 0.25 else "Escape")
        return f"complete:{prefix.split(' ', 1)[0] or 'empty'}"

    def tooling_action(self) -> str:
        """A language-server or debugger action with real arguments on the
        fixture's code. The first one sets up what they need (a compile_flags.txt
        for clangd, the debugger on), as recorded actions a replay repeats."""
        if self.project is None:
            return self.command_action()
        if not self._tooling_ready:
            self._tooling_ready = True
            self.counter += 1
            self.app.record_external({"external": "compile-flags", "target": "", "counter": self.counter})
            apply_external(self.project, "compile-flags", "", self.counter)
            self.app.send_line("set-setting debug.enabled true")
            self.app.send_line("open src/scheduler.cpp")
            return "tooling:setup"
        chaos = self.rng.random()
        if chaos < 0.15:
            return self._chaos_lsp_action()
        if chaos < 0.27:
            return self._chaos_dap_action()
        path, lines = self.rng.choice(TOOLING_FILES)
        line = self.rng.randrange(1, lines + 1)
        roll = self.rng.random()
        if roll < 0.45:
            # At a position in the code, then the request: most land on a symbol.
            self.app.send_line(f"open {path}")
            self.app.send_line(f"goto {line}:{self.rng.randrange(1, 40)}")
            command = self.rng.choice(LSP_COMMANDS)
            if command == "goto-symbol":
                command += " " + self.rng.choice(("Scheduler", "run", "add", "zz"))
            self.app.send_line(command)
            return f"tooling:{command.split()[0]}"
        if roll < 0.55:
            self.app.send_line(f"open {path}")
            self.app.send_line(f"goto {line}:{self.rng.randrange(1, 30)}")
            self.app.send_line(f"rename-symbol {self.rng.choice(('task', 'total', 'renamed', 'queue_'))}")
            return "tooling:rename"
        if roll < 0.70:
            absolute = q.quote_arg(str(self.project / path))
            command = self.rng.choice((
                f"breakpoint-set {absolute} {line}",
                f"breakpoint-set {absolute} {line} total>{self.rng.randrange(10)}",
                f"breakpoint-condition {absolute} {line} task.cost=={self.rng.randrange(5)}",
                f"breakpoint-hit-condition {absolute} {line} {self.rng.randrange(1, 4)}",
                f"breakpoint-logmessage {absolute} {line} \"total is {{total}}\"",
                f"breakpoint-enable {absolute} {line}", f"breakpoint-disable {absolute} {line}",
                f"breakpoint-remove {absolute} {line}", f"breakpoint-clear {absolute}", "breakpoint-clear",
                f"breakpoint-function-add {self.rng.choice(TOOLING_FUNCTIONS)}",
                f"breakpoint-function-toggle {self.rng.choice(TOOLING_FUNCTIONS)}",
                f"breakpoint-function-condition {self.rng.choice(TOOLING_FUNCTIONS)} total>1",
                f"breakpoint-function-remove {self.rng.choice(TOOLING_FUNCTIONS)}",
                f"breakpoint-exception-condition {self.rng.choice(('throw', 'catch', 'all'))} 1",
                "breakpoint-toggle"))
            self.app.send_line(command)
            return f"tooling:{command.split()[0]}"
        if roll < 0.80:
            # The Tests sidebar, through tools/qa/plugins/qa-tests: discovery on a
            # file, a run of everything or of a few ids it reports (and one it never
            # did), then the sidebar is where the monkey's clicks land.
            choice = self.rng.random()
            if choice < 0.4:
                self.app.send_line(f"open {path}")
                command = "tests-discover"
            elif choice < 0.7:
                command = "tests-run"
            else:
                suite = f"qa-tests/{path}"
                ids = self.rng.sample((suite, f"{suite}::wide", f"{suite}::long", f"{suite}::nosuch",
                                       "qa-tests/elsewhere::x"), self.rng.randint(1, 3))
                command = "tests-run " + " ".join(ids)
            self.app.send_line(command)
            return f"tooling:{command.split()[0]}"
        if self.app.recording:
            # No debugger under rr: gdb traces the program it debugs, and rr
            # stops the whole recording -- the app with it -- at a ptrace it
            # cannot record (both recorded tooling runs of the first day lost
            # their recorder that way). The language server instead.
            command = self.rng.choice(LSP_COMMANDS[:9])
            self.app.send_line(command)
            return f"tooling:{command}"
        if roll < 0.87:
            self.app.send_line(f"debug-run --type gdb {q.quote_arg(str(self.project / 'taskflow'))}")
            return "tooling:debug-run"
        command = self.rng.choice(DEBUG_COMMANDS)
        if command == "debug-switch-session":
            command += f" {self.rng.randrange(0, 3)}"
        self.app.send_line(command)
        return f"tooling:{command}"

    def project_action(self) -> str:
        """A second project (SECOND_PROJECT, a clone beside the run's own):
        opened, switched to and from, and closed again while another stays open
        -- never the run's own project, whose close or replacement re-roots the
        session away from its scratch copy (FORBIDDEN_COMMANDS). A remote run's
        is a local clone of the host's repository: switching between a remote
        project and a local one, as replay_external makes it too."""
        if self.world is None:
            return self.command_action()
        second = self.world.parent / SECOND_PROJECT
        if not second.exists():
            self.counter += 1
            self.app.record_external({"external": "second-project", "target": "", "counter": self.counter})
            apply_external(self.world, "second-project", "", self.counter)
        roll = self.rng.random()
        if roll < 0.3:
            self.app.send_line(f"project-open {q.quote_arg(str(second))}")
            return "project:open"
        if roll < 0.8:
            command = self.rng.choice(("project-next", "project-prev"))
            self.app.send_line(command)
            return f"project:{command}"
        try:
            projects = self.app.query("projects")
        except q.QaFailure:
            return "project:busy"
        if second_project_closable(projects, second):
            self.app.send_line("project-close")
            return "project:close"
        return "project:none"

    def _chaos_lsp_action(self) -> str:
        """Requests to tools/qa/plugins/qa-chaos-lsp's server, which answers them
        late, twice, malformed or under the wrong id: a fresh file now and then
        (its didOpen and diagnostics), a position in it, a request, a typed edit
        for a didChange. Sometimes RequestsSettle afterwards: every request ended."""
        self.counter += 1
        name = f"qa-chaos/{chaos_file(self.counter)}"
        if self.rng.random() < 0.3 or not (self.project / name).exists():
            self.app.record_external({"external": "chaos-file", "target": "", "counter": self.counter})
            apply_external(self.project, "chaos-file", "", self.counter)
        self.app.send_line(f"open {name}")
        self.app.send_line(f"goto {self.rng.randrange(1, 25)}:{self.rng.randrange(1, 20)}")
        command = self.rng.choice(LSP_COMMANDS + ("rename-symbol chaos",))
        if command == "goto-symbol":
            command += " chaos"
        self.app.send_line(command)
        if self.rng.random() < 0.3:
            self.app.send_line("type " + q.quote_arg(self.rng.choice(("x", "(", ".", "def "))))
        if self.rng.random() < CHAOS_SETTLE_SHARE:
            self.app.record_external({"oracle": "lsp-settle"})
            self.app.report(f"monkey step {self.step_index}", self.lsp_settle.check())
            return "tooling:chaos-settle"
        return f"tooling:chaos:{command.split()[0]}"

    def _chaos_dap_action(self) -> str:
        """A session of tools/qa/plugins/qa-chaos-dap's adapter, which answers
        late, twice, unsuccessfully or under the wrong seq and stops threads that
        do not exist, then the debugger's commands and breakpoints in its file.
        It is Python, not a ptrace: rr records it. Sometimes RequestsSettle
        afterwards: every request ended."""
        self.counter += 1
        name = f"qa-chaos/{chaos_file(self.counter)}"
        if not (self.project / name).exists():
            self.app.record_external({"external": "chaos-file", "target": "", "counter": self.counter})
            apply_external(self.project, "chaos-file", "", self.counter)
        absolute = q.quote_arg(str(self.project / name))
        line = self.rng.randrange(1, 25)
        roll = self.rng.random()
        if roll < 0.25:
            command = f"debug-run --type qachaos {absolute}"
        elif roll < 0.4:
            command = self.rng.choice((f"breakpoint-set {absolute} {line}", f"breakpoint-remove {absolute} {line}",
                                       f"breakpoint-condition {absolute} {line} v0==1",
                                       f"breakpoint-logmessage {absolute} {line} \"v is {{v0}}\""))
        else:
            command = self.rng.choice(DEBUG_COMMANDS)
            if command == "debug-switch-session":
                command += f" {self.rng.randrange(0, 3)}"
        self.app.send_line(command)
        if self.rng.random() < CHAOS_SETTLE_SHARE:
            self.app.record_external({"oracle": "dap-settle"})
            self.app.report(f"monkey step {self.step_index}", self.dap_settle.check())
            return "tooling:chaos-dap-settle"
        return f"tooling:chaos-dap:{command.split()[0]}"

    def plugin_action(self) -> str:
        """A command a loaded plugin registered (the catalogue's `plugin` rows:
        the other sources leave them out), a reload of the plugin host, or a
        setting that moves plugin content."""
        if self._plugin_commands is None:
            try:
                self._plugin_commands = [c["command"] for c in self.app.query("commands")
                                         if c.get("command") and c.get("plugin")]
            except (q.QaFailure, TypeError):
                self._plugin_commands = []
        if self.project is not None and (not self._plugin_files_ready or self.rng.random() < 0.15):
            # A file one of the QA plugins claims, in front: its providers, save
            # participants and language server answer for that file alone.
            self._seed_plugin_files()
            name = self.rng.choice(sorted(PLUGIN_FILES))
            self.app.send_line(f"open {q.quote_arg(str(self.project / name))}")
            if name.endswith(".qalsp"):
                # On the symbol the scripted server knows, then a request whose
                # answer is a workspace edit: a rename reaching the file that
                # is not open (it asks first; the prompt is the next steps'),
                # a code action that creates and renames files.
                self.app.send_line("goto 2:6")
                request = self.rng.choice((f"rename-symbol qa_name{self.counter % 3}", "code-actions",
                                           "find-references", "goto-definition", "call-hierarchy incoming",
                                           "call-hierarchy outgoing", ""))
                if request:
                    self.app.send_line(request)
                if request == "code-actions":
                    self.app.key("Return")
                return f"plugin:qalsp-{request.split(' ', 1)[0]}"
            return f"plugin:open-{Path(name).suffix}"
        roll = self.rng.random()
        if roll < 0.08 or not self._plugin_commands:
            self.app.send_line("plugins-reload")
            self._plugin_commands = None  # a reload may register a different set
            return "plugin:reload"
        if roll < 0.2:
            setting = self.rng.choice(PLUGIN_SETTINGS)
            self.app.send_line(f"set-setting {setting} {self.rng.choice(('true', 'false'))}")
            return f"plugin:{setting}"
        _, command = self._pick([(f"plugin:{c}", c) for c in self._plugin_commands])
        self.app.send_line(command)
        return f"plugin:{command}"

    def _seed_plugin_files(self) -> None:
        if self._plugin_files_ready or self.project is None:
            return
        self._plugin_files_ready = True
        self._seed("plugin-files")

    def _seed(self, op: str) -> None:
        """A seeding step of the outside world, recorded so a replay makes the same."""
        self.counter += 1
        self.app.record_external({"external": op, "target": "", "counter": self.counter})
        self._apply_to_world(op, "", self.counter)

    def snippet_action(self) -> str:
        """A snippet session (editor/SnippetEngine.cpp; the snippets are
        tools/qa/plugins/qa-snippets'): started by a prefix and Tab or from the
        Insert Snippet list, then walked -- Tab and Shift+Tab between the tab
        stops, typing and erasing in a mirrored one, a choice stepped through,
        the caret taken out of the stop, Escape. A profile without that plugin
        has no snippets, and the same keys are plain editing."""
        if self.project is None:
            return self.command_action()
        if not self._plugin_files_ready or self.rng.random() < 0.3:
            self._seed_plugin_files()
            self.app.send_line(f"open {q.quote_arg(str(self.project / SNIPPET_FILE))}")
            self.app.send_line(f"goto {self.rng.randint(4, 6)}")
            prefix = self.rng.choice(SNIPPET_PREFIXES)
            if self.rng.random() < 0.3:
                self.app.send_line("insert-snippet")
                self.app.type(prefix[:2])
                self.app.key("Return")
                return "snippet:list"
            self.app.type(prefix)
            self.app.key("Tab")
            return f"snippet:expand-{prefix}"
        kind, keys = self._pick([(f"snippet:{name}", (name, keys)) for name, keys in SNIPPET_STEPS.items()])[1]
        for key in keys:
            if key.startswith("type:"):
                self.app.type(key[5:])
            else:
                self.app.key(key)
        return f"snippet:{kind}"

    def content_action(self) -> str:
        """One of the files under qa-content/ in front (seed_content_files): its
        .editorconfig read and applied, a save through what that asks for, the
        markdown file turned to its laid-out view and back, a task ticked. Or one
        of the user's own themes (seed_user_themes)."""
        if self.project is None:
            return self.command_action()
        if not self._content_ready:
            self._content_ready = True
            self._seed("qa-content")
            self._seed("user-themes")
            self.app.send_line("theme-reload")
        if self.rng.random() < 0.12:
            # A theme of the user's own: listed, chosen, refused, reloaded.
            command = self.rng.choice(("theme-reload", "colorscheme list",
                                       *(f"colorscheme {name}" for name in USER_THEMES)))
            self.app.send_line(command)
            return f"content:theme:{command.split()[-1]}"
        name = MARKDOWN_FILE if self.rng.random() < 0.3 else self.rng.choice(CONTENT_OPENABLE)
        self.app.send_line(f"open {q.quote_arg(str(self.project / CONTENT_DIR / name))}")
        if name.endswith(".md"):
            follow = self.rng.choice(("markdown-view-toggle", "toggle-task", f"goto {self.rng.randint(1, 70)}"))
        else:
            follow = self.rng.choice(("save", "type " + q.quote_arg("\tx  "), "format-document", ""))
        if follow:
            self.app.send_line(follow)
        return f"content:{Path(name).suffix or name}:{follow.split(' ', 1)[0]}"

    def remote_action(self) -> str:
        """The connection under a remote project: the link cut or the host's server
        killed (recorded, so a replay cuts it at the same point), or one of the
        remote commands -- conflicts listed and resolved, deletes applied, a
        disconnect and a reconnect, the server stopped."""
        if self.host is None:
            return self.command_action()
        if self.rng.random() < 0.3:
            kind = self.rng.choice(rh.FAULTS + JUDGED_REMOTE_FAULTS)
            self.counter += 1
            target = kind
            if kind in ("refuse", "conflict"):
                name = self.push_refused.candidate(self.files)
                if name is None:
                    return f"remote:fault-{kind}-nothing"
                target = f"refuse:{name}" if kind == "refuse" else \
                    f"conflict:{self.rng.choice(mo.CONFLICT_WAYS)}:{name}"
            elif kind == "mirror":
                target = f"mirror:{self.rng.choice(mo.MIRROR_REMOVALS)}"
            self.app.record_external({"external": "remote-fault", "target": target, "counter": self.counter})
            self._remote_fault(target, self.counter)
            return f"remote:fault-{kind}"
        if self.notes_converge is not None and self.rng.random() < 0.2:
            # The second client of the notes hub changes a note there, and now
            # and then this machine edits one of its own or asks for a sync.
            self.counter += 1
            op = self.rng.choice(mo.NOTES_HUB_OPS)
            self.app.record_external({"external": "notes-hub", "target": op, "counter": self.counter})
            self._note_host_step(mo.apply_to_notes_hub(self.notes_converge.hub, op, self.counter))
            follow = self.rng.choice(("", "", "notes-sync", "quick-note"))
            if follow:
                self.app.send_line(follow)
            if follow == "quick-note":
                self.app.type(self.rng.choice(("# Mine\n", "a line of this machine\n", "- [ ] a task\n")))
            return f"remote:notes-{op}"
        roll = self.rng.random()
        if roll < 0.08:
            # Another machine left its open files on the host; this one connects
            # again and is offered them (recorded, so a replay leaves the same).
            self.counter += 1
            self.app.record_external({"external": "remote-roam", "target": "", "counter": self.counter})
            self.host.leave_session(self.files, self.counter)
            self.app.send_line("remote-disconnect")
            self.app.send_line("remote-reconnect")
            return "remote:roam"
        if roll < 0.14 and not self.app.wayland:
            # The user leaves for another application: this machine's open files
            # and carets are left on the host for the next one.
            self.app.focus_out()
            return "remote:leave"
        named = [name for name in self.files if name]
        if self.rng.random() < 0.15 and self.project is not None:
            # Blocked saves (a dangling link or an unreadable file where the save
            # lands, both of which the outside world makes): every one at once.
            command = f"remote-blocked {q.quote_arg(str(self.project))} {self.rng.choice(('retry', 'replace'))}"
        elif self.rng.random() < 0.2 and named:
            command = (f"remote-resolve {q.quote_arg(self.rng.choice(named))} "
                       f"{self.rng.choice(('local', 'remote', 'compare', 'merge'))}")
        else:
            command = self.rng.choice(REMOTE_COMMANDS)
        self.app.send_line(command)
        return f"remote:{command.split()[0]}"

    def _apply_to_world(self, op: str, target: str, counter: int) -> None:
        """One outside-world step, journalled when the world is a remote
        project's host (rh.HostJournal). A note step changes this machine's
        notes folder, which a remote project's notes live in too."""
        if op in NOTE_EXTERNAL_OPS:
            apply_note_external(self.app.work / "data" / "microide" / "notes", op, counter)
            return
        if op == "user-themes":
            seed_user_themes(self.app.work / "config" / "microide" / "themes")
            return

        def apply() -> None:
            apply_external(self.world, op, target, counter)
        if self.host_journal is None:
            apply()
        else:
            self.host_journal.step(f"#{counter} {op} {target}".rstrip(), apply)

    def _await_in_mirror(self, expected: dict[Path, str], seconds: float = 3.0) -> bool:
        """Until each file of a host-side step reads `expected` in the mirror:
        the editor learns of the host's writes through the connection, and a
        step that acts on them before they land acts on what was there."""
        deadline = time.monotonic() + seconds * q.SLOW_FACTOR
        while True:
            with contextlib.suppress(OSError, UnicodeDecodeError):
                if all(path.read_text() == text for path, text in expected.items()):
                    return True
            if time.monotonic() >= deadline:
                return False
            time.sleep(0.05)

    def _report_converged(self, label: str) -> None:
        """The convergence oracle's verdict, with what each outside-world step
        did to the host beside a finding's two trees."""
        found = self.converge.check()
        evidence = self.converge.evidence
        self.converge.evidence = {}
        if found and self.host_journal is not None:
            evidence = {**evidence, "host-steps.txt": self.host_journal.text().encode()}
        self._report_with_evidence(label, found, evidence)
        if self.notes_converge is not None:
            found = self.notes_converge.check()
            evidence = self.notes_converge.evidence
            self.notes_converge.evidence = {}
            if found:
                evidence = {**evidence, "notes-hub-steps.txt": ("\n".join(self.notes_hub_steps) + "\n").encode()}
            self._report_with_evidence(label, found, evidence)

    def _second_app(self) -> contextlib.AbstractContextManager[q.App]:
        """Another app on the run's host, with homes of its own."""
        return q.App.launch(binary=self.app.binary, size=self.app.size, extra_args=self.host.launch_args(),
                            extra_env={"MICROIDE_SERVER_BINARY": self.app.env["MICROIDE_SERVER_BINARY"]})

    def _note_host_step(self, what: str) -> None:
        """What the second client did to the hub's notes, for a finding's evidence."""
        self.notes_hub_steps.append(f"step {self.step_index}: {what}")

    def _remote_fault(self, target: str, counter: int) -> None:
        """One fault of the connection, as a run makes it and a replay makes it
        again. A cut link and a killed server are only made (the convergence
        oracle judges what followed); a host that stops answering and a save
        it refuses are judged here (mo.HostStall, mo.PushRefused), and the
        trees compared once the fault is over."""
        kind, _, name = target.partition(":")
        if kind == "stall":
            self._report(f"the host stopped answering at step {self.step_index}", self.host_stall.run())
            self._report_converged(f"after the host answered again at step {self.step_index}")
        elif kind == "refuse":
            if name and self._input_reaches_the_window(self.push_refused):
                found = self.push_refused.run(name, f"// refused by the host {counter}")
                self._report_with_evidence(f"the host refused a save at step {self.step_index}", found,
                                           self.push_refused.evidence)
                self.push_refused.evidence = {}
        elif kind == "conflict":
            how, _, name = name.partition(":")
            if name and how in mo.CONFLICT_WAYS and self._input_reaches_the_window(self.conflict_rows):
                self._report(f"a conflict was settled by its rows at step {self.step_index}",
                             self.conflict_rows.run(name, how, f"// changed on both sides {counter}"))
                self._report_converged(f"after a conflict settled by its rows at step {self.step_index}")
        elif kind == "history":
            if self._input_reaches_the_window(self.host_history):
                self._report(f"a host terminal's history was paged back at step {self.step_index}",
                             self.host_history.run(counter))
        elif kind == "mirror":
            if name in mo.MIRROR_REMOVALS:
                self._report(f"a mirror was removed at step {self.step_index}", self.mirror_removal.run(name, counter))
                self._report_converged(f"after a mirror was removed at step {self.step_index}")
        elif kind == "notesclient":
            found = self.second_notes_client.run(counter)
            self._report_with_evidence(f"two machines changed the notes at step {self.step_index}", found,
                                       self.second_notes_client.evidence)
            self._note_host_step(f"a second app shared the notes two-{counter}-*")
            self._report_converged(f"after two machines changed the notes at step {self.step_index}")
        elif kind == "pullcut":
            self._report(f"a pull was cut mid-transfer at step {self.step_index}", self.pull_cut.run(counter))
            self._report_converged(f"after a pull cut mid-transfer at step {self.step_index}")
        else:
            self.host.fault(kind)

    def _input_reaches_the_window(self, oracle: Any) -> bool:
        """Whether a click, a wheel turn or typed text would reach the row, the
        terminal or the editor it is meant for: a question, an overlay or an open
        menu in front takes the first of them, so an oracle that works by the
        pointer or types counts the turn and leaves it. (An open Rename Symbol
        prompt took the line of a refused save, and the save sent an older edit:
        "the text ... is not in the mirror", and nothing was lost.)"""
        shown = self.app.ui()
        menu, overlay = shown.get("menu") or {}, shown.get("overlay") or {}
        if not (shown.get("modal") or overlay.get("visible") or menu.get("open") or menu.get("contextMenu") or
                menu.get("overflow")):
            return True
        oracle.outcomes["something was in front"] += 1
        return False

    def _check_converged(self, label: str) -> None:
        if self.converge is None:
            return
        self.app.record_external({"oracle": "converge"})
        self._report_converged(label)

    def _check_structural(self, label: str) -> None:
        self.app.record_external({"oracle": "structural-diff"})
        self._report_with_evidence(label, self.structural.check(), self.structural.evidence)
        self.structural.evidence = {}

    def scale_action(self) -> str:
        """One probe of the scaling oracle, in turn: an operation timed at N and
        at 2N, reported when it grew clearly faster than linear (scaling.py)."""
        if self.project is None:
            return self.command_action()
        probe = sc.PROBES[self.counter % len(sc.PROBES)]
        self.counter += 1
        self.app.report(f"monkey step {self.step_index}", sc.check(self.app, self.project, probe))
        return f"scale:{probe.name}"

    def kill9_action(self) -> str:
        if self.relaunches >= self.max_relaunches:
            return self.chord_action()
        self.relaunches += 1
        # Half of them at a named durable-write boundary the app has passed
        # (DataOracle.choose_point), the least-tried first: the kill a signal
        # from outside lands on once in a million, on purpose and replayable.
        choose = None
        if self.rng.random() < POINT_KILL_SHARE:
            def choose() -> str | None:
                point = self.data.choose_point(self.rng, lambda key: self.coverage.crashpoints.get(key, 0))
                if point is not None:
                    self.coverage.note("crashpoints", point.split("|", 1)[0].split(":", 1)[-1].split("#", 1)[0])
                return point
        self._report_kill(f"kill -9 at step {self.step_index}", self.data.kill9_and_check(self.rng, choose=choose))
        return "kill9:point" if choose is not None else "kill9"

    def _hold_next_read(self, rule: str) -> None:
        """Arms a delay at the start of the app's next off-thread file read (the
        crash-points query's delay= rule; a binary without it reads at once)."""
        with contextlib.suppress(q.QaFailure):
            self.app.query("crash-points", {"arm": rule})

    def diskfull_action(self) -> str:
        """A full disk at one write step of saving the focused, dirty file (the
        crash-points query's fail=ENOSPC rule, util/CrashPoint.h FaultPoint):
        the file keeps its bytes, the buffer its edit, a row says why, no
        staging file is left. A save refused before it writes (a banner, an
        external change) never meets the rule and is not judged by it.
        Recorded as an external row so a replay fails the same save the same
        way."""
        buffer = self.app.query("buffer")
        if buffer.get("kind") != "editor" or not buffer.get("path") or not buffer.get("dirty") \
                or buffer.get("readOnly"):
            return self.type_action()
        if self.rng.random() < 0.3:
            rule = "fail=ENOSPC:durable.writing@session (staging)#1"
            self.app.record_external({"external": "diskfull", "target": rule})
            self._report(f"disk full at step {self.step_index}", self._fail_session_flush(rule))
            return "diskfull:session"
        name = Path(os.path.realpath(buffer["path"])).name
        site, target = self.rng.choice([("durable.writing", f"{name} (staging)"),
                                        ("durable.fsyncing", f"{name} (staging)"),
                                        ("durable.renaming", name)])
        rule = f"fail=ENOSPC:{site}@{target}#1"
        self.app.record_external({"external": "diskfull", "target": rule})
        self._report(f"disk full at step {self.step_index}", self._fail_save(rule))
        return "diskfull"

    def statefault_action(self) -> str:
        """A state record found damaged, cut short or unreadable at the next
        start (mo.StateLoadFault): the app is quit as a person quits it, the
        record changed while it is down, and the start judged. Only with nothing
        unsaved -- a quit then asks nothing, and no text lives in the session
        alone. Recorded as an external row, so a replay damages the same record
        the same way at the same point."""
        if self.relaunches >= self.max_relaunches:
            return self.type_action()

        if not self._quit_asks_nothing():
            return "statefault:unsaved"
        self.relaunches += 1
        kind = self.rng.choice(mo.STATE_FAULT_KINDS)
        role = self.rng.choice(sorted(mo.STATE_FAULT_RECORDS))
        self.app.record_external({"external": "state-fault", "target": f"{kind}:{role}"})
        self._report(f"state record {kind} at step {self.step_index}", self.state_faults.run(kind, role))
        self.state = "relaunched"
        return f"statefault:{kind}-{role}"

    def refusal_action(self) -> str:
        """The outside world refuses or takes away something the app relies on
        (REFUSALS), judged at once. Recorded, so a replay makes the same."""
        if self.project is None:
            return self.type_action()
        kind = self.rng.choice(REFUSALS)
        self.counter += 1
        self.app.record_external({"external": "refusal", "target": kind, "counter": self.counter})
        self._refusal(kind, self.counter)
        return f"refusal:{kind}"

    def _refusal(self, kind: str, counter: int) -> None:
        if kind == "control-socket":
            self._report(f"the control socket was deleted at step {self.step_index}", self.control_socket_gone.run())
        elif kind == "commit-hook" and self.refused_commit is not None and \
                self._input_reaches_the_window(self.refused_commit):
            self._report(f"a hook refused a commit at step {self.step_index}", self.refused_commit.run(counter))

    def coldstart_action(self) -> str:
        """A cold start from a control spec (mo.ColdStartSpec), with nothing
        unsaved. The spec is in the recorded row, so a replay starts on the
        same one."""
        if self.relaunches >= self.max_relaunches:
            return self.type_action()
        if not self._quit_asks_nothing():
            return "coldstart:unsaved"
        self.relaunches += 1
        spec = mo.cold_start_spec(self.rng, [name for name in self.files
                                             if self.project is not None and (self.project / name).is_file()])
        self.app.record_external({"external": "cold-start", "target": json.dumps(spec, sort_keys=True)})
        self._report(f"a cold start from a control spec at step {self.step_index}", self.cold_start.run(spec))
        self.state = "relaunched"
        return "coldstart:spec"

    def _quit_asks_nothing(self) -> bool:
        """Whether a quit ends the app without a question: nothing unsaved,
        after a save of everything if need be, and no question already open
        (a prompt in front holds the quit until it is answered)."""
        def unsaved() -> bool:
            return any(doc.get("dirty") for doc in self.data.documents(all_projects=True))
        if unsaved():
            self.app.send_line("save-all")
        return not unsaved() and not self.app.ui().get("modal")

    def _state_write_notice(self) -> str | None:
        for row in self.app.query("notifications"):
            message = row.get("message") or ""
            if message.startswith("Could not save the editor's "):
                return message
        return None

    def _fail_session_flush(self, rule: str) -> list[tuple[str, str]]:
        """A full disk under the session writer, where unsaved buffers are staged
        for crash recovery: the app must say the edits are unprotected, and take
        that back once a later flush lands."""
        try:
            self.app.query("crash-points", {"arm": rule})
        except q.QaFailure:
            return []
        fired = False
        try:
            self.app.send_line("type " + q.quote_arg("~"), record=False)
            for _ in q.looks(8.0, 0.1):
                fired = bool(self.app.query("crash-points").get("armedMatches"))
                if fired:
                    break
        finally:
            with contextlib.suppress(q.QaFailure):
                self.app.query("crash-points", {"disarm": True})
        if not fired:
            return []
        found: list[tuple[str, str]] = []
        deadline = time.monotonic() + 5.0 * q.SLOW_FACTOR
        while time.monotonic() < deadline and self._state_write_notice() is None:
            time.sleep(0.05)
        if self._state_write_notice() is None:
            found.append(("data", f"a session flush that failed on a full disk ({rule}) said nothing"))
            return found
        self.app.send_line("type " + q.quote_arg("~"), record=False)
        deadline = time.monotonic() + 10.0 * q.SLOW_FACTOR
        while time.monotonic() < deadline and self._state_write_notice() is not None:
            time.sleep(0.1)
        if self._state_write_notice() is not None:
            found.append(("data", f"after a session flush failed on a full disk ({rule}), the next flush that "
                                  "landed left the warning up"))
        return found

    def _fail_save(self, rule: str) -> list[tuple[str, str]]:
        buffer = self.app.query("buffer")
        path = buffer.get("path")
        if buffer.get("kind") != "editor" or not path or not buffer.get("dirty"):
            return []
        name = Path(path).name
        try:
            before = Path(path).read_bytes()
        except OSError:
            before = None
        try:
            self.app.query("crash-points", {"arm": rule})
        except q.QaFailure:
            return []
        said = False
        try:
            self.app.send_line("save", record=False)
            if not self.app.query("crash-points").get("armedMatches"):
                return []
            for _ in q.looks(5.0, 0.05):
                said = any(f"Failed to save {name}" in (row.get("message") or "")
                           for row in self.app.query("notifications"))
                if said:
                    break
        finally:
            with contextlib.suppress(q.QaFailure):
                self.app.query("crash-points", {"disarm": True})
        found: list[tuple[str, str]] = []
        try:
            after = Path(path).read_bytes()
        except OSError:
            after = None
        if after != before:
            found.append(("data", f"a save of {name} that failed on a full disk ({rule}) changed the file"))
        if not self.app.query("buffer").get("dirty"):
            found.append(("data", f"a save of {name} that failed on a full disk ({rule}) left the buffer clean"))
        if not said:
            found.append(("data", f"a save of {name} that failed on a full disk ({rule}) said nothing"))
        left = self.data.staging_leftovers(self.app.pid)
        if left:
            found.append(("data", f"a save of {name} that failed on a full disk ({rule}) left "
                                  f"{', '.join(p.name for p in left)}"))
        return found

    # ---- replaying the outside world -------------------------------------------

    def replay_churn(self, row: dict[str, Any]) -> None:
        """What q.replay calls for a `churn` row: the rewrite again, recorded
        again (see replay_external)."""
        if self.world is None:
            return
        self.app.record_external({"churn": row["churn"], "counter": row["counter"]})
        apply_churn(self.world, row["churn"], row["counter"])

    def replay_external(self, row: dict[str, Any]) -> None:
        """What q.replay calls for an `external` or `kill9` row.

        The row goes into THIS run's record as well, as the monkey's own
        external_action puts it there. A run that starts from a corpus prefix
        replays it through here, and the prefix's outside-world rows -- the git
        steps, the generated diff sources, clangd's compile flags -- were applied
        and not recorded: half of all runs start from a prefix, and the replay
        of every finding of such a run opened files nothing had created."""
        if "kill9" not in row:
            self.app.record_external({key: row[key] for key in ("external", "target", "counter") if key in row})
        if "kill9" in row:
            # The same kill and the same comparison the run made: a replay that only
            # killed and relaunched could never reproduce a lost buffer, which is why
            # every kill -9 finding measured 0% (soak 48a294e57a19).
            self._report_kill("kill -9 (replayed)",
                              self.data.kill9_and_check(self.rng, waited=bool(row.get("waited")),
                                                        point=row.get("point")))
        elif row.get("external") == "diskfull":
            target = row.get("target", "")
            replayed = self._fail_session_flush(target) if "@session " in target else self._fail_save(target)
            self._report("disk full (replayed)", replayed)
        elif row.get("external") == "state-fault":
            kind, _, role = row.get("target", "").partition(":")
            if kind in mo.STATE_FAULT_KINDS and role in mo.STATE_FAULT_RECORDS:
                self._report("state record fault (replayed)", self.state_faults.run(kind, role))
        elif row.get("external") == "cold-start":
            self._report("a cold start from a control spec (replayed)",
                         self.cold_start.run(json.loads(row.get("target") or "{}")))
        elif row.get("external") == "notes-hub":
            if self.notes_converge is not None:
                self._note_host_step(mo.apply_to_notes_hub(self.notes_converge.hub, row.get("target", ""),
                                                           int(row.get("counter", 0))))
        elif row.get("external") == "note-clock":
            self._report("the note clock moved (replayed)", self.reminder_clock.run())
        elif row.get("external") == "refusal":
            self._refusal(row.get("target", ""), int(row.get("counter", 0)))
        elif row.get("external") == "slowread":
            self._hold_next_read(row.get("target", ""))
        elif row.get("external") == "remote-fault":
            if self.host is not None:
                self._remote_fault(row.get("target", ""), int(row.get("counter", 0)))
        elif row.get("external") == "remote-roam":
            if self.host is not None:
                self.host.leave_session(self.files, int(row.get("counter", 0)))
        elif self.world is not None:
            self._apply_to_world(row["external"], row.get("target", ""), int(row.get("counter", 0)))

    # ---- findings ----------------------------------------------------------------

    def _report_kill(self, label: str, found: list[tuple[str, str]]) -> None:
        """A kill -9 finding, plus what the oracle compared: the documents query
        before the kill and after the relaunch, beside the finding's evidence."""
        before = len(self.app.findings)
        self._report(label, found)
        recorded = self.app.findings[before:]
        shot = next((f.screenshot for f in recorded if f.screenshot), None)
        if shot and getattr(self.data, "last_kill", None) is not None:
            (Path(shot).parent / "kill-documents.json").write_text(json.dumps(self.data.last_kill, indent=1))
        state = getattr(self.data, "last_kill_state", None)
        if shot and state is not None and state.is_dir():
            # The session records the relaunch read, as the killed process left them.
            shutil.make_archive(str(Path(shot).parent / "kill-state"), "gztar", root_dir=state)

    def _report(self, label: str, found: list[tuple[str, str]]) -> None:
        if found:
            before = len(self.app.findings)
            self.app.report(label, found)
            self._dedupe(before)

    def _dedupe(self, since: int) -> None:
        fnd.book(self.app, since, self.signatures, step=self.step_index, state=self.state)

    # ---- driving -------------------------------------------------------------------

    def step(self) -> tuple[str, str]:
        """One action; returns (source, action key)."""
        if self.profile in COMMAND_PROFILES:
            return "command", self.command_action()
        source = self._choose_source()
        return source, self.sources[source]()

    def _observe(self, source: str, key: str) -> None:
        """The state now, its coverage, the corpus, and the source's reward."""
        after = mm.state_signature(self.app.last_ui, self.app.last_buffer, self.app.last_editor)
        new_state, new_transition = self.coverage.record(self.state, key, after)
        self.new_states += new_state
        self.new_transitions += new_transition
        if new_state:
            self.corpus.save(after, self.app.replay_header, self.app.actions)
        reward = 1.0 if new_state else (0.5 if new_transition else 0.0)
        self.reward[source] = 0.9 * self.reward.get(source, 0.5) + 0.1 * reward
        self.state = after
        self.trail.stamp(self.app.actions, after, mm.path_detail(self.app.last_buffer, self.app.last_ui))

    def _start_from_corpus(self, probability: float) -> None:
        if self.corpus.directory is None or self.rng.random() >= probability:
            return
        record = self.corpus.pick(self.rng, self.coverage, self.app.replay_header)
        if record is None:
            return
        self.app.record_external({"corpus": record.get("state", "")})
        actions = [a for a in record.get("actions", []) if "corpus" not in a]
        project = self.project
        # The prefix's lines name files of the run that saved it (q.rebase_action).
        q.replay(self.app, actions, pause=0.12, churn=self.replay_churn if project else None,
                 external=self.replay_external, root=q.recorded_root(record))
        # The counter continues past the prefix's, so new external rows differ.
        self.counter = max([int(a.get("counter", 0)) for a in actions if "external" in a] + [self.counter])

    def _report_data(self, label: str, found: list[tuple[str, str]]) -> None:
        """A data finding, with the oracle's byte evidence beside it."""
        self._report_with_evidence(label, found, self.data.evidence)
        self.data.evidence = {}

    def _report_with_evidence(self, label: str, found: list[tuple[str, str]],
                              evidence: dict[str, bytes]) -> None:
        """A finding, with the files its oracle kept written beside it."""
        before = len(self.app.findings)
        self.app.report(label, found)
        if len(self.app.findings) > before and evidence:
            shot = self.app.findings[-1].screenshot
            if shot:
                folder = Path(shot).parent
                for name, data in evidence.items():
                    with contextlib.suppress(OSError):
                        (folder / name).write_bytes(data)
        if found:
            self._dedupe(before)

    def replay_oracle(self, row: dict[str, Any]) -> None:
        """What q.replay calls for an {"oracle": ...} row: the oracle the run ran
        there, run again. A replay that only re-sent the undo oracle's undos and
        redos never compared the text, so every undo finding measured 0%; a data
        finding compared once, at the end, long after the race it caught."""
        label = "replayed oracle"
        name = row.get("oracle")
        if name == "invariants":
            self._report_with_evidence(label, self.invariants.check(deep=True), self.invariants.evidence)
        elif name == "data-clean":
            self._report_data(label, self.data.check_clean())
        elif name == "structural-diff":
            self._report_with_evidence(label, self.structural.check(), self.structural.evidence)
            self.structural.evidence = {}
        elif name == "lsp-settle":
            self.app.report(label, self.lsp_settle.check())
        elif name == "dap-settle":
            self.app.report(label, self.dap_settle.check())
        elif name == "converge" and self.converge is not None:
            self._report_converged(label)
        elif name == "ime-begin":
            self._ime_begin()
        elif name == "ime-end":
            self._ime_check(label)
        elif name == "undo":
            self.app.in_oracle = True
            try:
                found = self.undo.check(int(row.get("asked", 1)))
            finally:
                self.app.in_oracle = False
            self._report_with_evidence(label, found, self.undo.evidence)

    def _periodic_oracles(self, index: int) -> None:
        label = f"monkey step {index}"
        self.resources.note_step(index)
        # Not under rr: it runs the app's threads one at a time, so how long an
        # answer takes and how often an idle thread wakes are the recorder's.
        timed = not self.app.recording
        if timed:
            self._report_with_evidence(label, self.liveness.check(), self.liveness.evidence)
            self._report_with_evidence(label, self.frames.check(), self.frames.evidence)
        if index % INVARIANT_EVERY == INVARIANT_EVERY - 1:
            # The app's own structural rules, a few actions after whatever broke
            # one; every fourth time with the layout tables against a fresh build.
            self.app.record_external({"oracle": "invariants"})
            self._report_with_evidence(label, self.invariants.check(deep=index % (INVARIANT_EVERY * 4) ==
                                                                    INVARIANT_EVERY - 1),
                                       self.invariants.evidence)
        if index % 20 == 19:
            self.app.record_external({"oracle": "data-clean"})
            self._report_data(label, self.data.check_clean())
        if index % 40 == 39:
            asked = self.undo.pick()
            self.app.record_external({"oracle": "undo", "asked": asked})
            self.app.in_oracle = True
            try:
                found = self.undo.check(asked)
            finally:
                self.app.in_oracle = False
            self._report_with_evidence(label, found, self.undo.evidence)
        if index % 5 == 4 and "t=compare" in self.state:
            self._check_structural(label)
        if index % 60 == 59:
            self._check_converged(label)
        if index % 50 == 0:
            self._report_with_evidence(label, self.resources.check(), self.resources.evidence)
            self.resources.evidence = {}
        if index % 150 == 149 and timed:
            before = len(self.app.findings)
            self._report(label, self.idle.check())
            shot = next((f.screenshot for f in self.app.findings[before:] if f.screenshot), None)
            if shot and self.idle.evidence:
                (Path(shot).parent / "idle-wakes.txt").write_text(self.idle.evidence)

    def _final_oracles(self) -> None:
        if not self.app.alive():
            return
        label = "end of run"
        self._report_with_evidence(label, self.invariants.check(deep=True), self.invariants.evidence)
        self._report_data(label, self.data.check_clean())
        self._report(label, self.self_account.check())
        if self.converge is not None:
            self._report_converged(label)
        self._report_with_evidence(label, self.resources.check(), self.resources.evidence)
        self.resources.evidence = {}
        pid = self.app.pid
        left = self.data.staging_leftovers(pid)
        if left:
            self._report(label, [("data", f"the app left {len(left)} save temporaries of its own "
                                          f"(pid {pid}) behind while idle: {left[0].name}")])

    # What a run needs after its last oracle to write its result and stop the
    # app, before the job's hard timeout (stretched like every wait).
    FINISH_SECONDS = 20.0

    def _budget_inside_the_job(self, time_budget: float | None, now: float) -> float | None:
        """The step budget of a run whose job is killed at `q.JOB_DEADLINE`: the
        steps end early enough for the final oracles to have their whole waits,
        and the convergence oracle's waits end by then whenever it runs. The
        soak's budget was 0.8 of the timeout and the last convergence check's
        window 450 s of an 1800 s job (soak a4d46bd5fdb4)."""
        if q.JOB_DEADLINE is None:
            return time_budget
        finish = self.FINISH_SECONDS * q.SLOW_FACTOR
        reserve = finish
        if self.converge is not None:
            self.converge.end_by = q.JOB_DEADLINE - finish
            if self.notes_converge is not None:
                self.notes_converge.end_by = self.converge.end_by
            reserve += self.converge.window_seconds()
        return step_budget(time_budget, q.JOB_DEADLINE - now, reserve)

    def run(self, steps: int, settle: float = 0.12, corpus_probability: float = 0.5,
            time_budget: float | None = None) -> bool:
        """Runs `steps` actions (or until `time_budget` seconds, or max_findings
        distinct findings). Returns True when clean."""
        started = time.monotonic()
        time_budget = self._budget_inside_the_job(time_budget, started)
        self.app.press_guard = self._press_lands_on_forbidden
        self.app.activation_guard = self._activation_chooses_forbidden
        self.resources.sample()
        try:
            self._start_from_corpus(corpus_probability)
        except q.AppGone:
            # The app died under the corpus prefix that starts the run: a crash like
            # any step's, reported and relaunched as one. Uncaught, it ended the
            # driver with a traceback and no result (soak 63db46df221a).
            self.app.check("the corpus prefix")
            if not self.app.alive() and not self._relaunch_after_crash():
                self._final_oracles()
                return not self.app.findings
        self._keep_window_usable()
        for index in range(steps):
            self.step_index = index
            before = len(self.app.findings)
            source, key = "chord", "other"
            try:
                source, key = self.step()
            except q.AppGone:
                pass  # the app died under the step: the check below reports the crash
            except q.QaFailure as failure:
                self.app.expect(False, f"step {index}: {failure}")
            self.app.settle_quiet(most=settle)
            self.app.check(f"monkey step {index}")
            self._dedupe(before)
            if self.app.alive():
                self._observe(source, key)
                self._periodic_oracles(index)
                self._keep_window_usable()
            if not self.app.alive():
                if not self._relaunch_after_crash():
                    break
            elif self.app.findings and not self.keep_going:
                break
            if len(self.signatures) >= self.max_findings:
                break
            if time_budget is not None and time.monotonic() - started > time_budget:
                break
        self._final_oracles()
        return not self.app.findings

    def _relaunch_after_crash(self) -> bool:
        """Starts the app again after it died, when the run keeps going and has
        relaunches left. False ends the run."""
        if not self.keep_going or self.relaunches >= self.max_relaunches:
            return False
        self.relaunches += 1
        try:
            self.app.crash_and_relaunch()
            self.state = "relaunched"
        except Exception as error:  # noqa: BLE001 - a relaunch that fails ends the run
            self.app.expect(False, f"relaunch after the crash failed: {error}")
            return False
        return True

    def summary(self) -> dict[str, Any]:
        """What the run did and found: the soak runner reads it (findings.json)."""
        commands: dict[str, int] = {}
        try:
            commands = dict(self.app.action_counts().get("commands", {}))
        except Exception:  # noqa: BLE001 - a dead app has no counts to give
            pass
        for name, count in commands.items():
            self.coverage.note("commands", name, count)
        return {"seed": self.seed, "profile": self.profile, "steps": self.step_index + 1,
                "states": len(self.coverage.states), "new_states": self.new_states,
                "new_transitions": self.new_transitions, "relaunches": self.relaunches,
                "commands": commands, "header": self.app.replay_header,
                "findings": list(self.signatures.values()),
                "resources": self.resources.samples[-1] if self.resources.samples else {},
                # What the oracles that can run vacuously did: kills at named
                # boundaries by how they ended, invariant checks answered, and
                # slow answers put down to a starved machine instead of filed.
                "kill_points": dict(self.data.point_outcomes), "invariant_checks": self.invariants.checks,
                "starved": self.liveness.starved, "state_faults": dict(self.state_faults.outcomes),
                "self_account": dict(self.self_account.outcomes),
                "reminder_clock": dict(self.reminder_clock.outcomes),
                "cold_start": dict(self.cold_start.outcomes),
                "control_socket_gone": dict(self.control_socket_gone.outcomes),
                "refused_commit": dict(self.refused_commit.outcomes) if self.refused_commit is not None else {},
                **({"converge": dict(self.converge.outcomes), "host_stall": dict(self.host_stall.outcomes),
                    "push_refused": dict(self.push_refused.outcomes),
                    "pull_cut": dict(self.pull_cut.outcomes),
                    "conflict_rows": dict(self.conflict_rows.outcomes),
                    "host_history": dict(self.host_history.outcomes),
                    "mirror_removal": dict(self.mirror_removal.outcomes),
                    "second_notes_client": dict(self.second_notes_client.outcomes),
                    "notes_converge": dict(self.notes_converge.outcomes)} if self.converge is not None else {})}

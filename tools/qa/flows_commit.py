"""A commit from the git view that does not simply succeed: what the user is asked
first, what refuses it, and that the message survives until it is committed."""

from __future__ import annotations

from pathlib import Path
from typing import Callable

import microide_qa as q
from flows_common import git, messages, read, step, write


def _open_message_panel(app: q.App) -> None:
    app.key("ctrl+shift+g")
    if not app.elements("field", prefix="field:git/subject"):
        app.wait_until(lambda: app.element("button:git/commit").get("enabled", True), 5.0, "Commit to be enabled")
        app.click_named("button:git/commit")
    if app.wait_for("field:git/subject", 3.0) is None:
        raise q.QaFailure("the commit panel did not open")


def _commit(app: q.App, subject: str) -> None:
    """Commits with `subject` in place of whatever the field holds."""
    _open_message_panel(app)
    app.click_named("field:git/subject")
    app.key("ctrl+a")
    app.type(subject)
    app.key("ctrl+Return")


def _subject(app: q.App) -> str:
    return app.field_text("field:git/subject") if app.elements("field", prefix="field:git/subject") else ""


def _prompt_button(app: q.App, label: str) -> None:
    found = app.wait_until(lambda: any(e.get("label", "").startswith(label) for e in app.elements("button", prefix="button:prompt/")),
                           4.0, f"a prompt with {label}")
    if not found:
        raise q.QaFailure(f"no prompt offers {label}")
    app.click(*app.center(next(e for e in app.elements("button", prefix="button:prompt/") if e["label"].startswith(label))))


def _stage(app: q.App, text: str) -> None:
    write(app, "src/main.cpp", read(app, "src/main.cpp") + text)
    git(app, "add", "src/main.cpp")


def _hook(app: q.App, name: str, script: str) -> Path:
    assert app.project is not None
    hook = app.project / ".git/hooks" / name
    hook.parent.mkdir(exist_ok=True)
    hook.write_text("#!/bin/sh\n" + script)
    hook.chmod(0o755)
    return hook


def flow_commit_refused(app: q.App) -> None:
    """A hook that says no, a missing author, a locked index and staged conflict
    markers: each named in a toast, no commit made, the typed subject kept, and the
    same message commits once the cause is gone."""
    assert app.project is not None
    head = git(app, "rev-parse", "HEAD")

    def refused(subject: str, why: str) -> None:
        _commit(app, subject)
        app.wait_until(lambda: any(why in said for said in messages(app)), 10.0, f"a toast: {why}")
        app.expect(git(app, "rev-parse", "HEAD") == head, f"{why}: nothing was committed")
        app.expect(_subject(app) == subject, f"{why}: the subject is kept", _subject(app))
        step(app, why, 0.2)

    _stage(app, "// refused\n")
    hook = _hook(app, "pre-commit", "echo 'pre-commit: line 3 is too long'\nexit 1\n")
    refused("qa: hooked", "Commit hook failed")
    app.click_named("button:notification/Details")
    app.wait_until(lambda: "pre-commit: line 3 is too long" in app.output(), 5.0,
                   "Details to show the hook's own words")
    hook.unlink()

    git(app, "config", "user.useConfigOnly", "true")
    name, mail = git(app, "config", "user.name"), git(app, "config", "user.email")
    git(app, "config", "--unset", "user.name")
    git(app, "config", "--unset", "user.email")
    refused("qa: nobody", "author or signing")
    git(app, "config", "user.name", name)
    git(app, "config", "user.email", mail)

    lock = app.project / ".git/index.lock"
    lock.touch()
    refused("qa: locked", "locked")
    lock.unlink()

    kept = read(app, "src/main.cpp")
    _stage(app, "<<<<<<< ours\nint a;\n=======\nint b;\n>>>>>>> theirs\n")
    refused("qa: markers", "still contain conflict markers")
    write(app, "src/main.cpp", kept)
    git(app, "add", "src/main.cpp")
    _commit(app, "qa: at last")
    app.wait_until(lambda: git(app, "log", "-1", "--format=%s") == "qa: at last", 8.0, "the commit once nothing stands in its way")
    app.expect(git(app, "rev-parse", "HEAD~1") == head, "and it is one commit")
    step(app, "committed", 0.3)


def flow_commit_warnings(app: q.App) -> None:
    """A commit with something to think about asks once, naming all of it: Cancel
    commits nothing and keeps the message, Commit commits only what was staged."""
    head = git(app, "rev-parse", "HEAD")
    _stage(app, "// staged half\n")
    write(app, "src/main.cpp", read(app, "src/main.cpp") + "// unstaged half\n")
    write(app, "loose.txt", "untracked\n")
    long_subject = "qa: " + "a subject that goes on " * 4 + "end"
    _commit(app, long_subject)
    app.wait_until(lambda: app.ui().get("modal") == "prompt", 5.0, "the warnings")
    asked = str(app.ui().get("prompt"))
    for warning in ("exceeds 72 characters", "also have unstaged changes", "Untracked files are not included"):
        app.expect(warning in asked, f"the prompt says: {warning}", asked)
    _prompt_button(app, "Cancel")
    step(app, "cancel", 0.3)
    app.expect(git(app, "rev-parse", "HEAD") == head and _subject(app) == long_subject, "Cancel commits nothing and keeps the message")
    app.click_named("field:git/subject")
    app.key("ctrl+Return")
    _prompt_button(app, "Commit")
    app.wait_until(lambda: git(app, "log", "-1", "--format=%s") == long_subject, 8.0, "the commit after confirming")
    committed = git(app, "show", "HEAD:src/main.cpp")
    app.expect(committed.endswith("// staged half") and git(app, "status", "--porcelain") == " M src/main.cpp\n?? loose.txt",
               "only what was staged is in it", git(app, "status", "--porcelain"))
    step(app, "confirmed", 0.3)


def flow_commit_amend_and_without_hooks(app: q.App) -> None:
    """The two commits that ask first, from the git view's menu: an amend with
    nothing staged rewrites the message alone, a commit without hooks passes the
    hook that refused. Cancel leaves git as it is and keeps the message."""
    def pick(label: str) -> None:
        app.key("ctrl+shift+g")
        app.wait_for("button:toolbar/more", 3.0)
        app.click_named("button:toolbar/more")
        app.wait_for(f"menu-item:More Actions/{label}", 3.0)
        app.click_named(f"menu-item:More Actions/{label}")

    def asked(title: str) -> str:
        app.wait_until(lambda: app.ui().get("modal") == "prompt" and title in str(app.ui().get("prompt")), 5.0,
                       f"the question {title!r}")
        return str(app.ui().get("prompt"))

    before = git(app, "rev-parse", "HEAD")
    pick("Amend Last Commit…")
    if app.wait_for("field:git/subject", 3.0) is None:
        raise q.QaFailure("an amend with nothing staged did not open the message form")
    app.click_named("field:git/subject")
    app.type("qa: a better message")
    pick("Amend Last Commit…")
    app.expect("Nothing is staged" in asked("Amend Commit"), "the question says only the message changes")
    step(app, "asked to amend", 0.2)
    _prompt_button(app, "Cancel")
    step(app, "amend cancelled", 0.2)
    app.expect(git(app, "rev-parse", "HEAD") == before and _subject(app) == "qa: a better message",
               "Cancel rewrites nothing and keeps the message")
    pick("Amend Last Commit…")
    asked("Amend Commit")
    _prompt_button(app, "Amend")
    app.wait_until(lambda: git(app, "log", "-1", "--format=%s") == "qa: a better message", 8.0, "the amend")
    amended = git(app, "rev-parse", "HEAD")
    app.expect(git(app, "rev-parse", "HEAD^{tree}") == git(app, "rev-parse", f"{before}^{{tree}}")
               and git(app, "rev-list", "--count", "HEAD") == git(app, "rev-list", "--count", before),
               "the same files, and no commit more")

    _hook(app, "pre-commit", "echo 'pre-commit: not today'\nexit 1\n")
    _stage(app, "// past the hook\n")
    app.send("git-refresh")
    _commit(app, "qa: past the hook")
    app.wait_until(lambda: any("Commit hook failed" in said for said in messages(app)), 10.0, "the hook to refuse")
    for answer, label in (("cancelled", "Cancel"), ("confirmed", "Commit")):
        app.send("git-commit-without-hooks")
        app.expect("Bypass Git hooks" in asked("Bypass Git hooks"), "the question says that hooks are bypassed")
        _prompt_button(app, label)
        if label == "Cancel":
            step(app, "no-hooks cancelled", 0.2)
            app.expect(git(app, "rev-parse", "HEAD") == amended and _subject(app) == "qa: past the hook",
                       "Cancel commits nothing and keeps the message")
    app.wait_until(lambda: git(app, "log", "-1", "--format=%s") == "qa: past the hook", 8.0, "the commit past the hook")
    app.expect(git(app, "rev-parse", "HEAD~1") == amended, "and it is one commit")
    step(app, "committed without hooks", 0.3)


FLOWS: dict[str, Callable[[q.App], None]] = {
    "commit-refused": flow_commit_refused,
    "commit-warnings": flow_commit_warnings,
    "commit-amend-no-hooks": flow_commit_amend_and_without_hooks,
}

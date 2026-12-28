"""What the host makes of answers clangd never gives and of requests a server
makes itself: hover text with entities and escapes, the parts of the settings a
server asks for, files watched below a folder and no longer, a rename a server
refuses or answers with nothing to do, a server that does not start or ends, a
file with CRLF line ends. The server is `scripted_lsp`'s."""

from __future__ import annotations

from typing import Any, Callable

import microide_qa as q
import scripted_lsp
from flows_common import messages, open_file, step, wait_toasts_clear, write
from flows_lsp_debug import _hover, _run_code_action

PREPARE = {"renameProvider": {"prepareProvider": True}}


def _uri(app: q.App, relative: str) -> str:
    assert app.project is not None
    return (app.project / relative).as_uri()


def _span(line: int, start: int, end: int, last: int | None = None) -> dict[str, Any]:
    return {"start": {"line": line, "character": start},
            "end": {"line": line if last is None else last, "character": end}}


def _ready(app: q.App, relative: str, text: str) -> bool:
    open_file(app, relative, text)
    return app.wait_until(app.lsp_ready, 15.0, "the scripted server to be ready")


HOVER = """A title
=======

A &lt;T&gt; &amp; B, &#233;&#x20AC;&#x1F600; and &quot;q&quot;&nbsp;&apos;s, not &unknown; &#xZZ; &#; or R&D

escaped \\*stars\\*, `` code ` tick ``, ***both***, ~~struck~~, <https://example.com/a> and [text](<https://example.com/b c>)\\
a second line

- item one
  - item two

> quoted

| a | b |
| - | - |
| 1 | 2 |
"""


def flow_lsp_hover_markdown(app: q.App) -> None:
    """A hover's Markdown reads as text: entities by name and by number are the
    characters they stand for, what only looks like one stays, escapes and marks
    are gone, a setext title is a title."""
    server = scripted_lsp.start(app, {"hoverProvider": True}, {
        "textDocument/hover": {"contents": {"kind": "markdown", "value": HOVER}}})
    if not _ready(app, "lsp/hover.qalsp", "name = 1\n"):
        return
    card = _hover(app, 1, 2)
    step(app, "the card", 0.3)
    text = (card or {}).get("text", "")
    for wanted in ('A <T> & B, é€\U0001F600 and "q" \'s', "not &unknown; &#xZZ; &#; or R&D", "escaped *stars*",
                   "code ` tick", "both", "struck", "https://example.com/a", "a second line", "item two", "quoted"):
        app.expect(wanted in text, f"the card reads {wanted!r}", repr(text))
    app.expect("===" not in text and "***" not in text and "~~" not in text and "\\*" not in text,
               "and shows none of the marks", repr(text))

    server.answer("textDocument/hover", {"contents": [{"language": "qalsp", "value": "int name"}, "a string of its own"]})
    card = _hover(app, 1, 3)
    text = (card or {}).get("text", "")
    app.expect("int name" in text and "a string of its own" in text, "a list of marked strings shows each", repr(text))
    step(app, "a list of strings", 0.2)


def flow_lsp_server_requests(app: q.App) -> None:
    """A server asks: for parts of its settings by section, for the workspace's
    folders, for files below a folder to be watched. It gets the part it named,
    hears of a file in the folders it watches and of no other, and of none once
    it takes the watch back."""
    assert app.project is not None
    settings = {"qa": {"deep": {"level": 3}, "list": [1, 2]}, "qa.dotted": {"on": True}}
    for folder in ("watched", "other", "third"):
        (app.project / folder).mkdir()
    server = scripted_lsp.start(app, {}, settings=settings)
    if not _ready(app, "lsp/main.qalsp", "name = 1\n"):
        return
    server.say("workspace/configuration", {"items": [
        {"section": "qa.deep"}, {"section": "qa.dotted.on"}, {"section": "qa.nothing"}, {}, {"section": "qa.list"}]}, 9001)
    got = server.reply_to(9001)
    app.expect(got == [{"level": 3}, True, None, settings, [1, 2]], "each section is what the settings hold", f"{got}")
    server.say("workspace/workspaceFolders", None, 9002)
    folders = server.reply_to(9002) or []
    app.expect([f.get("uri") for f in folders] == [app.project.as_uri()], "the workspace is the project", f"{folders}")

    def watch(pattern: Any, name: str) -> dict[str, Any]:
        return {"id": name, "method": "workspace/didChangeWatchedFiles",
                "registerOptions": {"watchers": [{"globPattern": pattern}]}}
    server.say("client/registerCapability", {"registrations": [
        watch({"baseUri": _uri(app, "watched"), "pattern": "*.{txt,md}"}, "by-uri"),
        watch({"baseUri": {"uri": _uri(app, "third"), "name": "third"}, "pattern": "**/*.txt"}, "by-folder"),
        watch({"pattern": 5}, "of-no-shape"), watch(5, "of-no-kind"),
        {"id": "other", "method": "workspace/didChangeConfiguration"}]}, 9003)
    server.reply_to(9003)

    def heard() -> set[str]:
        return {change["uri"].rsplit("/", 1)[-1] for message in server.received("workspace/didChangeWatchedFiles")
                for change in message["params"]["changes"]}
    for name in ("other/quiet.txt", "watched/quiet.log", "watched/one.txt", "watched/two.md", "third/sub/three.txt"):
        write(app, name, "x\n")
    app.wait_until(lambda: {"one.txt", "two.md", "three.txt"} <= heard(), 8.0, "the server to hear of the watched files")
    app.expect(not {"quiet.txt", "quiet.log"} & heard(), "and of no other", f"{heard()}")
    step(app, "watched files", 0.2)

    server.say("client/unregisterCapability", {"unregisterations": [
        {"id": "by-uri", "method": "workspace/didChangeWatchedFiles"}, {"id": "other", "method": "nothing/known"}]}, 9004)
    server.reply_to(9004)
    write(app, "watched/late.txt", "x\n")
    write(app, "third/later.txt", "x\n")
    app.wait_until(lambda: "later.txt" in heard(), 8.0, "the watch that stays to go on")
    app.expect("late.txt" not in heard(), "and the one taken back to be over", f"{heard()}")

    server.say("qa/unknownRequest", {}, 9005)
    app.wait_until(lambda: any(m.get("id") == 9005 and (m.get("error") or {}).get("code") == -32601
                               for m in server.received()), 5.0, "a request nobody knows to be refused as unknown")
    server.say("window/showMessageRequest", {"type": 3, "message": "QA asks", "actions": [{"title": "Yes"}]}, 9006)
    app.expect(server.reply_to(9006) is None, "a question nobody answers is answered with nothing")


def _rename_prompt(app: q.App) -> bool:
    app.click_text(1, 2)
    app.key("F2")
    return app.wait_until(lambda: (app.ui().get("prompt") or {}).get("kind") == "input", 3.0, "F2's prompt")


def flow_lsp_rename_answers(app: q.App) -> None:
    """What a server may say to a rename: that this cannot be renamed (the prompt
    goes, saying so), what the prompt should offer, an error, no edits, a target
    that is no file, edits of a version that is gone. None of them changes text."""
    text = "name = name\n"
    server = scripted_lsp.start(app, PREPARE)
    if not _ready(app, "lsp/rename.qalsp", text):
        return
    server.answer("textDocument/prepareRename", {"defaultBehavior": False})
    app.click_text(1, 2)
    app.key("F2")
    app.wait_until(lambda: any("cannot rename this element" in said for said in messages(app)), 5.0,
                   "a toast to say this cannot be renamed")
    app.expect(not app.ui().get("prompt"), "and the prompt is gone")
    step(app, "cannot be renamed", 0.2)

    server.answer("textDocument/prepareRename", {"range": _span(0, 0, 4), "placeholder": "offered"})
    if _rename_prompt(app):
        app.wait_until(lambda: (app.ui().get("prompt") or {}).get("input") == "offered", 5.0,
                       "the prompt to offer the server's name")
        app.key("Escape")

    server.answer("textDocument/prepareRename", _span(0, 0, 4))
    gone = {"textDocument": {"uri": _uri(app, "lsp/rename.qalsp"), "version": 900},
            "edits": [{"range": _span(0, 0, 4), "newText": "late"}]}
    for what, answer, logged in (
            ("an error", {"error": {"code": -32803, "message": "not now"}}, "did not rename"),
            ("no edits", {"changes": {}}, "nothing to rename"),
            ("no file", {"changes": {"untitled:nowhere": [{"range": _span(0, 0, 4), "newText": "x"}]}},
             "cannot be changed"),
            ("no file to make", {"documentChanges": [{"kind": "create", "uri": "untitled:nowhere"}]},
             "cannot be changed"),
            ("another version", {"documentChanges": [gone]}, "the document changed while")):
        wait_toasts_clear(app)
        server.answer("textDocument/rename", answer)
        if not _rename_prompt(app):
            return
        app.key("ctrl+a")
        app.type("renamed")
        app.key("Return")
        app.wait_until(lambda logged=logged: any(logged in said for said in messages(app)), 5.0,
                       f"a toast to say of {what}: {logged}")
        app.expect(app.text() == text, f"{what} changes nothing", repr(app.text()))
        step(app, f"a rename answered with {what}", 0.2)


def flow_lsp_server_ends(app: q.App) -> None:
    """A server that does not run is told in the status bar and never in the way of
    typing: a program that is not there, one that refuses to initialize, one that
    ends at once, one that ends later and is started again by the next edit. One
    that ended too often is given a new chance by turning servers off and on."""
    write(app, "lsp/plain.txt", "no server\n")

    def footer() -> str:
        return next((e.get("label", "") for e in app.elements("status", prefix="status:lsp")), "")

    def refused(what: str, relative: str) -> None:
        open_file(app, relative, "name = 1\n")
        app.wait_until(lambda: footer().startswith("LSP: ") and "Starting" not in footer(), 15.0,
                       f"the status bar to say {what} failed ({footer()!r})")
        app.key("ctrl+End")
        app.type("typed")
        app.expect(app.text() == "name = 1\ntyped", f"typing goes on ({what})", repr(app.text()))
        step(app, what, 0.2)
        app.key("ctrl+s")

    scripted_lsp.register(app, ["qa-no-such-language-server"])
    refused("a program that is not there", "lsp/absent.qalsp")
    scripted_lsp.start(app, {}, {"initialize": {"error": {"code": -32603, "message": "the server has no licence"}}})
    refused("a server that refuses", "lsp/refuses.qalsp")
    scripted_lsp.start(app, {}, {"initialize": {"exit": 3}})
    refused("a server that ends at once", "lsp/ends.qalsp")

    for enabled in ("false", "true"):
        app.send("set-setting", "lsp.enabled", enabled)
    server = scripted_lsp.start(app, {"hoverProvider": True}, {"textDocument/hover": {"contents": "back again"}})
    if not _ready(app, "lsp/later.qalsp", "name = 1\n"):
        return
    server.kill()
    app.wait_until(lambda: footer() == "LSP: Failed" or len(server.received("initialize")) > 1, 5.0,
                   "the status bar to say the server has ended, unless a request of the app's own has started it again")
    app.click_text(1, 2)
    app.key("End")
    app.type("0")
    app.wait_until(lambda: "didChange" in str(server.received()[-3:]) and app.lsp_ready(), 15.0, "the server started again to follow the edit")
    starts = len(server.received("initialize"))
    opened = [m["params"]["textDocument"]["uri"] for m in server.received("textDocument/didOpen")]
    app.expect(starts > 1 and opened.count(_uri(app, "lsp/later.qalsp")) == starts, "every start is told of the open file once", f"{starts} {opened}")
    card = _hover(app, 1, 2)
    app.expect("back again" in (card or {}).get("text", ""), "and answers", f"{card}")


def flow_lsp_crlf_sync(app: q.App) -> None:
    """The server's copy of a file with CRLF line ends stays the file: every edit
    is sent as it lands, line ends included, and Format Selection asks for the
    selection only and takes its edits."""
    assert app.project is not None
    path = app.project / "lsp" / "crlf.qalsp"
    path.parent.mkdir(exist_ok=True)
    path.write_bytes("one\r\ntwo é\U0001F600 three\r\nfour\r\n".encode())
    server = scripted_lsp.start(app, {"textDocumentSync": 2, "documentRangeFormattingProvider": True,
                                      "documentFormattingProvider": True})
    open_file(app, "lsp/crlf.qalsp")
    if not app.wait_until(app.lsp_ready, 15.0, "the server to be ready"):
        return

    def copy() -> str:
        """The document as the server has it: the text opened, every edit applied."""
        text = ""
        for message in server.received():
            if message.get("method") == "textDocument/didOpen":
                text = message["params"]["textDocument"]["text"]
            for change in (message["params"]["contentChanges"]
                           if message.get("method") == "textDocument/didChange" else ()):
                text = _applied(text, change)
        return text
    app.click_text(1, 4)
    app.key("Return")
    app.type("new")
    app.click_text(3, 7)
    app.key("BackSpace")
    app.key("Return")
    app.key("ctrl+Home")
    app.key("shift+Down")
    app.key("shift+Down")
    app.key("Delete")
    app.key("ctrl+z")
    step(app, "edited", 0.3)
    app.key("ctrl+s")
    app.wait_until(lambda: not app.buffer().get("dirty"), 5.0, "the save")
    on_disk = path.read_bytes().decode()
    app.expect("\r\n" in on_disk and "\n" not in on_disk.replace("\r\n", ""), "the file keeps CRLF", repr(on_disk))
    app.wait_until(lambda: copy() == on_disk, 5.0, f"the server's copy to be the file ({copy()!r}, {on_disk!r})")

    app.key("ctrl+Home")
    app.key("shift+Down")
    server.answer("textDocument/rangeFormatting", [{"range": _span(0, 0, 3), "newText": "ONE"}])
    app.send("format-document")
    app.wait_until(lambda: app.text().startswith("ONE\n"), 5.0, f"the selection's edit to land ({app.text()[:20]!r})")
    asked = server.received("textDocument/rangeFormatting")
    app.expect(len(asked) == 1 and asked[0]["params"]["range"] == _span(0, 0, 0, 1), "the selection is what is asked for",
               f"{asked}")
    app.expect(not server.received("textDocument/formatting"), "and not the whole file")
    step(app, "format the selection", 0.2)


def _applied(text: str, change: dict[str, Any]) -> str:
    """`text` with one content change applied, positions counted in UTF-16."""
    if "range" not in change:
        return change["text"]
    lines = text.split("\n")

    def offset(position: dict[str, int]) -> int:
        line = lines[position["line"]].encode("utf-16-le")[:2 * position["character"]].decode("utf-16-le")
        return sum(len(row) + 1 for row in lines[:position["line"]]) + len(line)
    return text[:offset(change["range"]["start"])] + change["text"] + text[offset(change["range"]["end"]):]


def flow_lsp_features_off(app: q.App) -> None:
    """Problems, hints and lenses go when their setting is turned off and come
    back with it; so they do when the language servers as a whole are turned
    off, and the status then says so."""
    server = scripted_lsp.start(app, {"inlayHintProvider": True, "codeLensProvider": {"resolveProvider": True}}, {
        "textDocument/inlayHint": [{"position": {"line": 0, "character": 4}, "label": ": qa"}],
        "textDocument/codeLens": [{"range": _span(0, 0, 1), "data": 1}],
        "codeLens/resolve": {"range": _span(0, 0, 1), "command": {"title": "QA resolved", "command": "qa.none"}}})
    if not _ready(app, "lsp/features.qalsp", "name = 1\nbad\n"):
        return

    def publish() -> None:
        server.say("textDocument/publishDiagnostics", {"uri": _uri(app, "lsp/features.qalsp"), "diagnostics": [
            {"range": _span(1, 0, 3), "severity": 1, "message": "QA problem", "source": "qa"}]})

    def problem() -> bool:
        return any(e["name"] == "status:problems" and "1" in e.get("label", "") for e in app.elements("status"))

    def lens() -> bool:
        return bool(app.elements("button", "button:lens/QA resolved"))
    publish()
    app.wait_until(problem, 5.0, "the problem")
    app.wait_until(lens, 8.0, "the lens, resolved")
    step(app, "all of it", 0.3)
    for setting, shown in (("lsp.diagnostics.enabled", problem), ("lsp.code_lens.enabled", lens)):
        app.send("set-setting", setting, "false")
        app.wait_until(lambda shown=shown: not shown(), 5.0, f"{setting} off to take it away")
        publish()
        step(app, f"{setting} off", 0.3)
        app.expect(not shown(), f"and to keep it away ({setting})")
        app.send("set-setting", setting, "true")
        publish()
        app.wait_until(shown, 8.0, f"{setting} on to bring it back")
    app.send("set-setting", "lsp.enabled", "false")
    app.wait_until(lambda: not problem() and not lens(), 5.0, "the servers off to take both away")
    app.expect(app.query("status").get("lspReadiness") != "Ready", "and the status says no server is ready")
    step(app, "servers off", 0.2)
    app.send("set-setting", "lsp.enabled", "true")
    app.wait_until(app.lsp_ready, 15.0, "the server to be back")
    app.wait_until(lens, 8.0, "with its lens")


def flow_lsp_actions_and_edits(app: q.App) -> None:
    """A code action that is a command runs on the server; an edit the server asks
    for outside the project is refused and told to the server; one inside lands."""
    assert app.project is not None
    server = scripted_lsp.start(app, {"codeActionProvider": True, "executeCommandProvider": {"commands": ["qa.run"]}}, {
        "textDocument/codeAction": [
            {"title": "QA: run on the server", "command": "qa.run", "arguments": [{"n": 1}, "two"]},
            {"title": "QA: after an edit", "kind": "quickfix", "command": {"title": "x", "command": "qa.run"},
             "edit": {"changes": {_uri(app, "lsp/act.qalsp"): [{"range": _span(0, 0, 0), "newText": "edited "}]}}}]})
    if not _ready(app, "lsp/act.qalsp", "name = 1\n"):
        return
    if _run_code_action(app, "QA: run on the server"):
        app.wait_until(lambda: [m["params"].get("arguments") for m in server.received("workspace/executeCommand")]
                       == [[{"n": 1}, "two"]], 5.0, "the command to reach the server with its arguments")
    if _run_code_action(app, "QA: after an edit"):
        app.wait_until(lambda: app.text() == "edited name = 1\n", 5.0, "the action's edit")
        app.wait_until(lambda: len(server.received("workspace/executeCommand")) == 2, 5.0, "then its command")
    step(app, "actions", 0.2)
    server.answer("workspace/executeCommand", {"error": {"code": -32803, "message": "not now"}})
    if _run_code_action(app, "QA: run on the server"):
        app.wait_until(lambda: any("QA: run on the server" in said and "failed" in said for said in messages(app)), 5.0,
                       "a toast to name the action the server failed at")
    step(app, "a command that fails", 0.2)
    outside = app.work / "outside.qalsp"
    outside.write_text("untouched\n")
    for request_id, uri, applied in ((9101, outside.as_uri(), False), (9102, _uri(app, "lsp/act.qalsp"), True)):
        server.say("workspace/applyEdit", {"edit": {"changes": {uri: [
            {"range": _span(0, 0, 0), "newText": "asked "}]}}}, request_id)
        reply = server.reply_to(request_id) or {}
        app.expect(reply.get("applied") is applied, f"the server is told whether its edit was made ({applied})", f"{reply}")
    app.expect(outside.read_text() == "untouched\n", "the file outside the project is untouched")
    app.wait_until(lambda: app.text() == "asked edited name = 1\n", 5.0, f"the edit inside to land ({app.text()!r})")


def flow_lsp_hints_in_wrapped_text(app: q.App) -> None:
    """Inline hints in soft-wrapped text: a hint takes its cells on the row it is
    on, so a line can need another row for it; editing, adding and removing lines
    around hinted ones, and hints that go, leave every row where its text is."""
    words = " ".join(f"word{n:02}" for n in range(30))
    lines = [f"{n} = {words}" for n in range(1, 13)]
    hinted = {n: [{"position": {"line": n, "character": 1}, "label": f": qa{n}"},
                  {"position": {"line": n, "character": 40}, "label": ": " + "wide" * 12}] for n in (1, 4, 9)}
    server = scripted_lsp.start(app, {"inlayHintProvider": True},
                                {"textDocument/inlayHint": [hint for hints in hinted.values() for hint in hints]})
    app.send("set-setting", "editor.wrap", "word")
    if not _ready(app, "lsp/wrapped.qalsp", "\n".join(lines) + "\n"):
        return

    def rows() -> list[dict]:
        return app.pane()["rows"]

    def with_hints() -> set[int]:
        return {row["line"] for row in rows() if row.get("hints")}
    app.wait_until(lambda: {2, 5} <= with_hints(), 8.0, "the hints to show")
    step(app, "hinted", 0.3)
    count = {n: sum(row["line"] == n for row in rows()) for n in (1, 2)}
    app.expect(count[2] > count[1], "a hint's cells wrap its line onto another row", f"{count}")

    app.click_text(1, 1)
    asked = len(server.received("textDocument/inlayHint"))
    app.key("Return")
    app.wait_until(lambda: app.text().startswith("\n"), 3.0, "a line to be added above")
    app.check("a line above the hints")
    app.key("ctrl+s")
    app.wait_until(lambda: len(server.received("textDocument/inlayHint")) > asked and {2, 5} <= with_hints(), 8.0,
                   "a save to ask for the hints again")
    app.key("ctrl+z")
    app.wait_until(lambda: app.text().startswith("1 ="), 3.0, "and taken back")
    app.key("ctrl+s")
    app.wait_until(lambda: {2, 5} <= with_hints(), 8.0, "hints after the undo")
    step(app, "undone", 0.4)
    app.click_text(2, 1)
    app.key("End")
    app.type(" and some more words at the end of a hinted line")
    step(app, "typed in a hinted line", 0.4)
    app.click_text(3, 1)
    app.key("ctrl+shift+k")
    app.wait_until(lambda: "\n3 = " not in app.text(), 3.0, "a line between hinted ones to go")
    step(app, "a line gone", 0.4)
    server.answer("textDocument/inlayHint", hinted[1])
    app.key("End")
    app.type("x")
    app.key("ctrl+s")
    app.wait_until(lambda: with_hints() == {2}, 8.0, "the hints the server took back to go")
    step(app, "fewer hints", 0.4)
    app.send("set-setting", "editor.inlay_hints.enabled", "false")
    app.wait_until(lambda: not with_hints(), 5.0, "none with the setting off")
    step(app, "no hints", 0.4)


FLOWS: dict[str, Callable[[q.App], None]] = {
    "lsp-hints-wrapped": flow_lsp_hints_in_wrapped_text,
    "lsp-hover-markdown": flow_lsp_hover_markdown,
    "lsp-server-requests": flow_lsp_server_requests,
    "lsp-rename-answers": flow_lsp_rename_answers,
    "lsp-server-ends": flow_lsp_server_ends,
    "lsp-crlf-sync": flow_lsp_crlf_sync,
    "lsp-features-off": flow_lsp_features_off,
    "lsp-actions-and-edits": flow_lsp_actions_and_edits,
}

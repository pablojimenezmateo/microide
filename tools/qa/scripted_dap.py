"""The scripted peer as a debug adapter of type `qascript` (`scripted_peer`). It
debugs nothing: the flow says when a program stops, and where."""

from __future__ import annotations

import json
from typing import Any

import microide_qa as q
from flows_common import install_plugins
from scripted_peer import ScriptedPeer

ONE_THREAD = {"threads": [{"id": 1, "name": "main"}]}


class ScriptedAdapter(ScriptedPeer):
    PROTOCOL = "dap"

    def say(self, event: str, body: dict[str, Any] | None = None) -> None:
        self._send({"type": "event", "event": event, "body": body or {}})

    def forget(self) -> None:
        """The next `received` starts here: a session begins with an empty log."""
        for name in ("say.jsonl", "received.jsonl"):
            (self.folder / name).write_text("")

    def handshake(self) -> bool:
        """The adapter is initialized and the app has configured it."""
        self.app.wait_until(lambda: bool(self.received("initialize")), 10.0, "the app to initialize the adapter")
        self.say("initialized")
        return self.app.wait_until(lambda: bool(self.received("setExceptionBreakpoints") or
                                                self.received("configurationDone") or
                                                self.received("launch")), 5.0, "the app to configure the adapter")


def install(app: q.App, capabilities: dict[str, Any], answers: dict[str, Any] | None = None) -> ScriptedAdapter:
    """Registers the adapter; `debug-run --type qascript PROGRAM` starts it."""
    adapter = ScriptedAdapter(app, {"initialize": capabilities, "threads": ONE_THREAD, **(answers or {})})
    argv = ", ".join(json.dumps(word) for word in adapter.command())
    install_plugins(app, {"qa-script-dap": f"""local ide = require("microide")
return ide.plugin({{ id = "qa-script-dap", capabilities = {{ process = {{ exec = true }} }}, setup = function(ctx)
  ctx.debug.add({{ id = "qa-script-dap", type = "qascript", command = {{ {argv} }} }})
end }})
"""})
    return adapter

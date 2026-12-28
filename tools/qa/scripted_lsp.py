"""The scripted peer as a language server of `.qalsp` files (`scripted_peer`)."""

from __future__ import annotations

import json
from typing import Any

import microide_qa as q
from flows_common import install_plugins
from scripted_peer import ScriptedPeer


class ScriptedServer(ScriptedPeer):
    PROTOCOL = "lsp"

    def say(self, method: str, params: Any, request_id: int | None = None) -> None:
        """The server sends a notification, or with `request_id` a request."""
        message = {"method": method, "params": params, **({} if request_id is None else {"id": request_id})}
        self._send(message)

    def reply_to(self, request_id: int) -> Any:
        """What the app answered the server's request with, once it has."""
        def reply() -> dict[str, Any] | None:
            return next((m for m in self.received() if m.get("id") == request_id and "method" not in m), None)
        self.app.wait_until(lambda: reply() is not None, 5.0, f"the app's reply to the server's request {request_id}")
        return (reply() or {}).get("result")


def register(app: q.App, command: list[str], *, settings: Any = None, name: str = "qa-scripted") -> None:
    """A plugin that registers `command` as the server of `.qalsp` files."""
    argv = ", ".join(json.dumps(word) for word in command)
    syntax = app.work / "config" / "microide" / "plugins" / name / "syntax"
    syntax.mkdir(parents=True, exist_ok=True)
    (syntax / "qalsp.lua").write_text('return { filetype = "qalsp", files = { "\\\\.qalsp$" }, rules = { { pattern = "use", group = "keyword" } } }\n')
    held = f"settings = [==[{json.dumps(settings)}]==]," if settings is not None else ""
    install_plugins(app, {name: f"""local ide = require("microide")
return ide.plugin({{ id = "{name}", capabilities = {{ process = {{ exec = true }} }}, setup = function(ctx)
  ctx.lsp.add({{ id = "{name}", language_ids = {{ "qalsp" }}, {held} command = {{ {argv} }} }})
end }})
"""})


def start(app: q.App, capabilities: dict[str, Any], answers: dict[str, Any] | None = None, *,
          settings: Any = None) -> ScriptedServer:
    """Registers the server; it starts with the first `.qalsp` file opened."""
    server = ScriptedServer(app, {"initialize": {"capabilities": {"textDocumentSync": 1, **capabilities}},
                                  **(answers or {})})
    register(app, server.command(), settings=settings)
    return server

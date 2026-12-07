"""What the app finds beside its executable, for the driver and the soak runner
alike (the runner does not load microide_qa)."""

from __future__ import annotations

import os
from pathlib import Path


def bundled_assets(binary: Path) -> Path | None:
    """The bundled assets directory (fonts, themes, icons) the app at `binary`
    finds: platform/RuntimePaths.cpp's candidates relative to the executable.
    Its working-directory candidates never match, as the app runs in its own
    work tree. Without one it draws the fallback system font, whose line
    height differs, so a run and its replay must agree on it."""
    base = Path(os.path.realpath(binary)).parent
    for candidate in (base / "assets", base / ".." / "assets", base / ".." / "share" / "microide" / "assets",
                      base / ".." / "Resources" / "assets", base / ".." / ".." / "Resources" / "assets",
                      base / ".." / ".." / "microide" / "assets"):
        if candidate.is_dir():
            return candidate
    return None

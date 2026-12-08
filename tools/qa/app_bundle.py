"""What the app finds beside its executable, for the driver and the soak runner
alike (the runner does not load microide_qa)."""

from __future__ import annotations

import os
import shutil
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


def copy_bundle(binary: Path, target: Path) -> Path:
    """The app at `binary`, the microide-server beside it and its bundled assets,
    copied into `target`; returns the copied app. Whoever keeps a private copy
    of a build (the soak's binary store, a check's pinned binary) keeps all
    three: a remote replay installs the server beside its binary, and an app
    without its assets draws another font than the run it replays."""
    target.mkdir(parents=True, exist_ok=True)
    shutil.copy2(binary, target / "microide")
    server = binary.parent / "microide-server"
    if server.is_file():
        shutil.copy2(server, target / "microide-server")
    if (assets := bundled_assets(binary)) is not None:
        shutil.copytree(assets, target / "assets", dirs_exist_ok=True)
    return target / "microide"

"""Extra folders: configs, test data and modules kept outside this repository, in folders laid out like tools/cs-test.

    <folder>/configs/<name>.toml    configs; what they extend is looked up here first, then beside them
    <folder>/data/<name>/           folders for game.data_files
    <folder>/cstest/extra_*.py      modules that add checks, config keys, recorders or commands when the folder is added
    <folder>/cstest/<module>.py     what those import, as cstest.<module>; a module of the tool itself always wins

A config named by its path adds the folder it is in. CS_TEST_EXTRA (paths separated by ";") or the list "extra" in
<root>/lab/settings.json adds folders for every command, so their configs can be named without a path.

An extra module adds itself to checks.CHECKS, config.FIXED and the lists below as it is imported.
"""

import importlib
import os
from pathlib import Path

import cstest

from .paths import CONFIG_DIR, DATA_DIR, TOOL_DIR, lab_setting

FOLDERS = []
HARNESS = []  # (merged, contract, harness) -> None: reads the module's own keys of a config into the harness part
# (contract, harness, log) -> a recorder for the run, or None. A recorder has poll(status, games), called once a second; stop(),
# before the game is ended; finish(), after it; and result(run_dir, started, cpu) -> (its key in result.json, {"failures",
# "inconclusive", "text", ...} or None).
RECORDERS = []
COMMANDS = {}  # name -> (add(subparsers, common), run(paths, args) -> exit code)


def add(folder):
    folder = Path(folder).resolve()
    if folder == TOOL_DIR or folder in FOLDERS or not folder.is_dir():
        return
    FOLDERS.append(folder)
    package = folder / "cstest"
    if package.is_dir():
        cstest.__path__.append(str(package))
        importlib.invalidate_caches()
        for path in sorted(package.glob("extra_*.py")):
            importlib.import_module(f"cstest.{path.stem}")


def add_for_config(path):
    """The extra folder a config given by its path belongs to."""
    parent = Path(path).resolve().parent
    if parent.name == "configs" and parent != CONFIG_DIR:
        add(parent.parent)


def add_from_settings():
    listed = os.environ.get("CS_TEST_EXTRA")
    for folder in listed.split(";") if listed is not None else lab_setting("extra") or []:
        if folder.strip():
            add(folder.strip())


def find_config(name):
    return next((path for folder in FOLDERS if (path := folder / "configs" / f"{name}.toml").exists()), None)


def data_folder(name):
    """The folder game.data_files names, or None."""
    if Path(name).is_absolute() or ".." in Path(name).parts:
        return None
    return next((path for data in (DATA_DIR, *(folder / "data" for folder in FOLDERS)) if (path := data / name).is_dir()), None)

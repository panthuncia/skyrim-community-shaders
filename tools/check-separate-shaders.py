#!/usr/bin/env python3
"""Checks that no shader needs a file of a feature that is a separate download.

The core download holds package/ and the features with a CORE file. The other features are downloads of their own, and a player may have
any of them or none. An include of such a feature's file from anywhere else must be behind a condition, normally the feature's define.
A file several features need belongs in package/Shaders, under the same path. The complete package has every file, so it never shows this.

Exit code 0 when every include is right.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def shader_files():
    """Every shader by its path in the game's shader folder: (the separate feature it belongs to or None, the file)."""
    files = {}
    owners = [(None, ROOT / "package/Shaders")]
    owners += [(None if (f / "CORE").exists() else f.name, f / "Shaders") for f in sorted((ROOT / "features").iterdir())]
    for owner, folder in owners:
        for path in folder.rglob("*.hlsl*"):
            files[path.relative_to(folder).as_posix().lower()] = (owner, path)
    return files


def unguarded_includes(text):
    """The line number and name of each include outside every #if and #ifdef. An #ifndef is an include guard."""
    conditions = []
    for number, line in enumerate(text.splitlines(), 1):
        directive = re.match(r"\s*#\s*(ifndef|ifdef|if|endif|include)\b(.*)", line)
        if not directive:
            continue
        kind, rest = directive.groups()
        if kind == "endif":
            if conditions:
                conditions.pop()
        elif kind == "include":
            name = re.search(r'["<](.+?)[">]', rest)
            if name and not any(conditions):
                yield number, name[1].replace("\\", "/").lower()
        else:
            conditions.append(kind != "ifndef")


def main():
    files = shader_files()
    errors = []
    for name, (owner, path) in files.items():
        for number, included in unguarded_includes(path.read_text(encoding="utf-8", errors="replace")):
            target = files.get((Path(name).parent / included).as_posix()) or files.get(included)
            if target and target[0] not in (None, owner):
                errors.append(f"{path.relative_to(ROOT).as_posix()}:{number}: includes {included} of the separate feature {target[0]}")
    # A shader that core code names must be in the core download. A separate feature's code names only its own.
    for source in sorted((ROOT / "src").rglob("*.cpp")):
        if "Features" in source.relative_to(ROOT / "src").parts[:1]:
            continue
        for number, line in enumerate(source.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            for shader in re.findall(r'"([\w /.-]+\.hlsl)"', line):
                target = files.get(shader.lower())
                if target and target[0]:
                    errors.append(f"{source.relative_to(ROOT).as_posix()}:{number}: uses {shader} of the separate feature {target[0]}")
    for error in errors:
        print(error)
    print(f"check-separate-shaders: {len(errors)} errors")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())

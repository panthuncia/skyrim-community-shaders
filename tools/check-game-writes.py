#!/usr/bin/env python3
"""
check-game-writes.py: keep CS's engine and game-state writes on GameThread::Write.

CS writes engine and game state only through GameThread::Write (src/Utils/GameThread.h). A direct call to an engine mutator
can run on the render thread, beside the frame's jobs. This check fails on a call to one of the mutators below unless it is:

  1. inside the arguments of a GameThread::Write(...) call (the task's lambda), or
  2. inside a block that calls GameThread::ExpectWritable(...) (a setter that checks its caller at run time), or
  3. on a line marked `// game-write: <reason>` (the engine's own call passing through a CS hook, or an engine event).

Usage:
    python tools/check-game-writes.py          # CI mode: exit 1 on any violation
"""

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cpp_code import block_around, blocks_of, matching, sources, strip_code  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent

# The files that implement the system itself.
SKIPPED = {"src/Utils/GameThread.cpp", "src/Utils/GameThread.h", "src/Utils/GameWrites.h"}

# Extend this list when CS starts writing another kind of engine state.
MUTATORS = [
    (re.compile(r"(?:->|\.)(?:ForceWeather|SetWeather|ResetWeather|ReleaseWeatherOverride)\s*\("), "a Sky weather mutator"),
    (re.compile(r"\bUtil::ForceWeather\s*\("), "Util::ForceWeather"),
    (re.compile(r"\bConsole::ExecuteCommand\s*\("), "a console command"),
    (re.compile(r"\b(?:gameHour|timeScale|daysPassed)->value\s*=(?!=)"), "a calendar global"),
    (re.compile(r"\bGetSoundHandle\s*\("), "an engine sound"),
    (re.compile(r"->ShowMenus\s*\("), "the UI's menu visibility"),
]

WRITE_RE = re.compile(r"\bGameThread::Write\s*\(")
EXPECT_RE = re.compile(r"\bGameThread::ExpectWritable\s*\(")
MARKER = "// game-write:"


def allowed_spans(masked: str):
    pairs = blocks_of(masked)
    spans = [(m.end() - 1, matching(masked, m.end() - 1) - 1) for m in WRITE_RE.finditer(masked)]
    return spans + [block for m in EXPECT_RE.finditer(masked) if (block := block_around(pairs, m.start()))]


def check_file(rel: str, text: str):
    masked = strip_code(text)
    lines = text.split("\n")
    spans = allowed_spans(masked)
    for pattern, what in MUTATORS:
        for m in pattern.finditer(masked):
            line_no = masked.count("\n", 0, m.start()) + 1
            if not any(a <= m.start() <= b for a, b in spans) and MARKER not in lines[line_no - 1]:
                yield f"{rel}:{line_no}: {what} outside GameThread::Write: {lines[line_no - 1].strip()}"


def main() -> int:
    problems = [problem for rel, text in sources(ROOT, "src") if rel not in SKIPPED for problem in check_file(rel, text)]
    if problems:
        print("Engine state written outside GameThread::Write (see src/Utils/GameThread.h):")
        for p in problems:
            print("  " + p)
        print(
            f"{len(problems)} problem(s). Wrap the write in GameThread::Write with a GameWrite from src/Utils/GameWrites.h, call "
            "GameThread::ExpectWritable first in a setter, or mark the engine's own call with `// game-write: <reason>`."
        )
        return 1
    print("Game writes: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())

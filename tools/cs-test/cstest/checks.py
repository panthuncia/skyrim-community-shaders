"""The checks of what a run wrote, one entry per check. Each reads its limits from tables of [expect]."""

from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable

from . import captureengine, capturesections, flicker, flickerscope, holders, shotpairs, streaming
from .paths import LOG_FILE


@dataclass(frozen=True)
class Check:
    name: str  # its key in result.json
    limits: dict  # the [expect] tables it reads, and for each the function that returns what is wrong with a value, or None
    run: Callable  # (contract, harness, run_dir) -> {"failures": [...], ...}
    text: Callable = field(default=lambda found: "")  # its clause of the summary line
    lines: Callable = field(default=lambda found: [])  # its lines for the log
    any_outcome: bool = False  # runs after a failed run too


CHECKS = [
    Check("flicker", {"flicker": flicker.check_expect}, flicker.check_run, flicker.text,
          lambda found: [line for name, burst in found["bursts"].items() for line in flicker.lines(name, burst)]),
    # Whatever the outcome, since an interactive run may end any way.
    Check("flicker_scope", {"flicker_scope": flickerscope.check_expect},
          lambda contract, harness, run_dir: flickerscope.check_run(contract, harness, run_dir, Path(run_dir).parent), flickerscope.text,
          lambda found: [line for name, scope in found["scopes"].items() for line in flickerscope.lines(name, scope)], any_outcome=True),
    Check("capture_sections", {"capture_sections": capturesections.check_expect, "capture_files": capturesections.check_files_expect},
          lambda contract, harness, run_dir: capturesections.check_run(harness, run_dir)),
    Check("capture_engine", {"capture_engine": captureengine.check_expect},
          lambda contract, harness, run_dir: captureengine.check_run(harness, run_dir)),
    Check("holders", {"holders": holders.check_expect}, lambda contract, harness, run_dir: holders.check_run(harness, run_dir), holders.text),
    Check("shot_pairs", {"shot_pairs": shotpairs.check_expect}, lambda contract, harness, run_dir: shotpairs.check_run(harness, run_dir),
          shotpairs.text),
    Check("streaming", {"streaming": streaming.check_expect},
          lambda contract, harness, run_dir: streaming.check_run(harness, run_dir, LOG_FILE), streaming.text),
]


def limits():
    """Every [expect] table of a check: {name: its function}."""
    return {table: wrong for check in CHECKS for table, wrong in check.limits.items()}


def run_all(contract, harness, run_dir, passed, log=print):
    """{check name: what it found} for a run that is over, with each check's lines logged."""
    results = {}
    for check in CHECKS:
        if harness.get("cs_off") or not (passed or check.any_outcome):
            results[check.name] = {"checked": False, "failures": []}
            continue
        results[check.name] = found = check.run(contract, harness, run_dir)
        for line in check.lines(found):
            log(line)
    return results


def texts(results):
    """The checks' clauses of the summary line."""
    return [text for check in CHECKS if (text := check.text(results.get(check.name) or {}))]

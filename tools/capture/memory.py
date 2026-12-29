"""memory: who holds the process's memory in a capture, and how it grew over the session.

It also reads what a test run's memory-json steps leave: CommunityShaders-Memory-<time>.json, .csv and, with CS_MEMORY_PROFILE=1, .tsv.

    python tools/capture/memory.py owners <json> [json]...          the owners side by side, in MB
    python tools/capture/memory.py profile <tsv> [tsv] [--symbols DIR]... [--by function|stack|module] [--owner DLL] [--most N]
                                                                    whose code allocated it. With two files, what the second has more of
"""

import argparse
import collections
import csv
import io
import json
import pathlib
import subprocess
import sys

MB = 1024 * 1024
SHORT_COMMIT_MB = 4096
# Functions that allocate for whoever called them: a row is named by the first one that is none of these.
PLUMBING = ("operator new", "std::", "eastl::", "fmt::", "nlohmann::", "spdlog::", "ankerl::", "boost::", "tbb::", "malloc", "_malloc", "__std", "`std::", "rpmalloc", "RE::malloc", "RE::MemoryManager",
            "RE::BSTArray", "RE::BSTHeap", "rhi::memory", "absl::", "phmap::", "oneapi::", "void std::", "static ", "flecs_", "ecs_")


def table(rows, head):
    rows = [head] + [[str(cell) for cell in row] for row in rows]
    widths = [max(len(row[i]) for row in rows) for i in range(len(head))]
    return ["  ".join(cell.ljust(width) if i == 0 else cell.rjust(width) for i, (cell, width) in enumerate(zip(row, widths))).rstrip() for row in rows]


def owners(files):
    """The owners of several memory-owners.json side by side: private MB, and RAM of the last."""
    names = []
    for file in files:
        names += [o["name"] for o in file["owners"] if o["name"] not in names]
    of = [{o["name"]: o for o in file["owners"]} for file in files]
    names.sort(key=lambda name: -of[-1].get(name, {}).get("privateMB", 0))
    rows = [[name, *(round(each.get(name, {}).get("privateMB", 0)) for each in of), round(of[-1].get(name, {}).get("residentMB", 0))] for name in names]
    rows = [row for row in rows if any(row[1:])]
    # Windows charges some memory to the process that has no address in it, such as page tables and what drivers allocate in the kernel.
    rows.append(["charged, without an address", *(round(f["totals"]["privateBytesMB"] - f["totals"]["walkedPrivateMB"]) for f in files), ""])
    rows.append(["all of it", *(round(f["totals"]["privateBytesMB"]) for f in files), round(files[-1]["totals"]["workingSetMB"])])
    lines = table(rows, ["owner", *("private MB" for _ in files), "in RAM"])
    for name, held in sorted(files[-1].get("countedBySystems", {}).items(), key=lambda item: -item[1]):
        lines.append(f"of it, counted by CS: {held:.0f} MB {name}")
    for heap in files[-1].get("heaps", []):
        if heap["committedMB"] >= 16:
            lines.append(f"{'the process heap' if heap['processHeap'] else 'heap ' + heap['handle']}: {heap['committedMB']:.0f} MB, {heap['freeMB']:.0f} of it freed blocks it keeps")
    return lines


def history(text):
    """history/memory.csv in short: the start, each load's end, and now."""
    rows = list(csv.DictReader(io.StringIO(text)))
    if not rows:
        return []
    picked, loads = [rows[0]], 0
    for row in rows[1:]:
        if int(row["loads"]) > loads:
            loads = int(row["loads"])
            picked.append(row)
    if picked[-1] is not rows[-1]:
        picked.append(rows[-1])
    lines = table([[row["event"] or ("now" if row is rows[-1] else "the first row"), f"{float(row['seconds']):+.0f}", row["loads"], row["private_mb"], row["working_set_mb"], row["vram_mb"], row["shared_gpu_mb"],
                    row["commit_free_mb"]] for row in picked], ["when", "seconds", "loads", "private", "in RAM", "video", "shared", "left to commit"])
    if len(lines) > 41:
        lines = lines[:11] + [f"... {len(lines) - 41} more loads"] + lines[-30:]
    return lines


def summary(capture):
    """The lines of capture.py memory."""
    lines = []
    if "end/memory-owners.json" in capture:
        lines += ["Who holds the memory (end/memory-owners.json):", *("  " + line for line in owners([capture.json("end/memory-owners.json")]))]
    else:
        lines.append("The capture has no end/memory-owners.json: it is from a version without one, or the walk failed (see the manifest).")
    if "history/memory.csv" in capture:
        lines += ["", "Over the session (history/memory.csv, MB; seconds from the window's start):", *("  " + line for line in history(capture.bytes("history/memory.csv").decode("utf-8", "replace")))]
    if "end/memory-profile.tsv" in capture:
        lines += ["", "By module (end/memory-profile.tsv; memory.py profile names the functions):"]
        parsed = parse(capture.bytes("end/memory-profile.tsv").decode("utf-8", "replace"))
        lines += ["  " + line for line in by_module([parsed], 20)]
    return lines


def problems(capture):
    """What summary should warn of."""
    now = capture.json("end/memory.json", {}).get("summary", {})
    left = now.get("commitAvailableMB")
    if left is not None and left < SHORT_COMMIT_MB:
        return [f"Windows has only {left:.0f} MB left to give, page file included; the game holds {now.get('privateMB', 0):.0f} MB. Allocations fail when it runs out."]
    return []


def parse(text):
    """memory-profile.tsv's stack rows: (source, bytes, owner, frames)."""
    rows = []
    for line in text.splitlines():
        cells = line.split("\t")
        if cells[0] == "stack" and len(cells) >= 6:
            rows.append((cells[1], float(cells[2]), cells[4], tuple(cells[5].split(";")) if cells[5] else ()))
    return rows


def differences(files, key):
    sums = [collections.Counter() for _ in files]
    for total, rows in zip(sums, files):
        for row in rows:
            total[key(row)] += row[1]
    names = {name for total in sums for name in total}
    change = (lambda name: sums[-1][name] - sums[0][name]) if len(files) > 1 else (lambda name: sums[0][name])
    return sorted(((name, [total[name] for total in sums], change(name)) for name in names), key=lambda row: -row[2])


def by_module(files, most):
    rows = [[f"{owner} ({source})", *(round(value / MB) for value in values), *([f"{change / MB:+.0f}"] if len(files) > 1 else [])]
            for (owner, source), values, change in differences(files, lambda row: (row[2], row[0]))[:most]]
    return table(rows, ["module", *("MB" for _ in files), *(["change"] if len(files) > 1 else [])])


class Symbols:
    """Names frames of modules whose DLL and PDB lie in one of the folders, with llvm-symbolizer."""

    def __init__(self, folders):
        self.files = {}
        for folder in folders:
            for file in pathlib.Path(folder).iterdir():
                if file.suffix.lower() in (".dll", ".exe") and file.with_suffix(".pdb").exists():
                    self.files.setdefault(file.name.lower(), file)
        self.names = {}

    def load(self, files):
        wanted = collections.defaultdict(set)
        for rows in files:
            for row in rows:
                for frame in row[3]:
                    module, _, offset = frame.rpartition("+")
                    if module.lower() in self.files:
                        wanted[module.lower()].add((frame, int(offset, 16)))
        for module, frames in wanted.items():
            frames = sorted(frames)
            # A return address belongs to the call before it.
            text = "".join(f"{offset - 1:#x}\n" for _, offset in frames)
            run = subprocess.run([SYMBOLIZER, f"--obj={self.files[module]}", "--relative-address", "--output-style=JSON", "--no-inlines"], input=text, capture_output=True, text=True, check=True)
            for (frame, _), line in zip(frames, run.stdout.splitlines()):
                symbol = (json.loads(line).get("Symbol") or [{}])[0]
                if symbol.get("FunctionName"):
                    self.names[frame] = f"{symbol['FunctionName']} [{pathlib.PurePath(symbol.get('FileName', '')).name}:{symbol.get('Line', 0)}]"

    def __call__(self, frame):
        return self.names.get(frame, frame)


SYMBOLIZER = "llvm-symbolizer"


def profile(args):
    files = [parse(pathlib.Path(name).read_text("utf-8")) for name in args.files]
    if args.owner:
        files = [[row for row in rows if row[2].lower() == args.owner.lower()] for rows in files]
    if args.by == "module":
        return by_module(files, args.most)
    symbols = Symbols(args.symbols)
    symbols.load(files)

    def function(row):
        first = ""
        for frame in row[3]:
            if frame.rpartition("+")[0].lower() != row[2].lower():
                continue
            name = symbols(frame)
            first = first or name
            if not name.startswith(PLUMBING):
                return f"{name} ({row[0]})"
        return f"{first or row[2]} ({row[0]})"

    lines = []
    for name, values, change in differences(files, function if args.by == "function" else lambda row: (row[0], row[2], row[3]))[:args.most]:
        numbers = " ".join(f"{value / MB:8.1f}" for value in values) + (f" {change / MB:+8.1f}" if len(files) > 1 else "")
        if args.by == "function":
            lines.append(f"{numbers}  {name}")
        else:
            lines.append(f"{numbers}  {name[1]} ({name[0]})")
            lines += [f"{'':12}{symbols(frame)}" for frame in name[2]]
    return lines


def main(argv=None):
    parser = argparse.ArgumentParser(prog="memory.py", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    sub = commands.add_parser("owners")
    sub.add_argument("files", nargs="+")
    sub = commands.add_parser("profile")
    sub.add_argument("files", nargs="+")
    sub.add_argument("--symbols", action="append", default=[], metavar="DIR", help="a folder with a module's DLL and PDB, such as build/Dev-Fast")
    sub.add_argument("--by", choices=("function", "stack", "module"), default="function")
    sub.add_argument("--owner", metavar="DLL", help="only what this module allocated")
    sub.add_argument("--most", type=int, default=60, metavar="N")
    args = parser.parse_args(argv)
    if args.command == "owners":
        lines = owners([json.loads(pathlib.Path(name).read_text("utf-8")) for name in args.files])
    else:
        lines = profile(args)
    print("\n".join(lines))
    return 0


if __name__ == "__main__":
    sys.exit(main())

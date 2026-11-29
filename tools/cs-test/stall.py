"""Reads the stall probe's tables (CS_STALL_PROBE=1, src/StallProbe.h) from a run folder.

Usage: stall.py <run folder> [--top N] [--json out.json]

Prints, per segment (the run split at each load and at each test mark, so the walk is the segment after "walk-start"):
- update gaps: the time between two Main::Update starts, with p50, p99, p99.9, max and the counts over 50, 100 and 250 ms;
- render gaps: the time between two Presents, the same statistics;
- snapshot age: Present time minus the drawn snapshot's publish time (how stale the drawn camera is);
- the top update gaps with their parts. A gap is the earlier update's duration plus the main loop's time outside Main::Update,
  so it is attributed to the earlier update's parts. Per-cell parts show their call count, and CS's steps of 4 ms or more
  (cs_slow) follow;
- the top render gaps with their render parts (native) and the update that ran meanwhile;
- the mean part times over the updates behind gaps of 50 ms or more, against the median update.
Gaps that span a load (the loading menu open at either update's end), the two updates at each end of a segment, and pauses
are left out. Then each load's length: from the last update before it to the first after it.
"""
import argparse
import bisect
import csv
import json
import statistics
import sys
from pathlib import Path

PARTS_IN_UPDATE = "(in Main::Update)"
FIXED = 8  # end_ns, dur_us, load_epoch, kind, paused, interior, x, y


def percentile(values, p):
    if not values:
        return 0.0
    s = sorted(values)
    rank = max(1, min(len(s), int(-(-p * len(s) // 1))))
    return s[rank - 1]


def summary(gaps):
    return {
        "count": len(gaps),
        "p50": percentile(gaps, 0.5),
        "p99": percentile(gaps, 0.99),
        "p999": percentile(gaps, 0.999),
        "max": max(gaps) if gaps else 0.0,
        "over50": sum(g > 50 for g in gaps),
        "over100": sum(g > 100 for g in gaps),
        "over250": sum(g > 250 for g in gaps),
    }


def line(s):
    return (f"{s['count']:6d} gaps  p50 {s['p50']:6.1f}  p99 {s['p99']:6.1f}  p99.9 {s['p999']:6.1f}  max {s['max']:7.1f} ms"
            f"  >50 {s['over50']:3d}  >100 {s['over100']:3d}  >250 {s['over250']:3d}")


def load(run):
    run = Path(run)
    with open(run / "stall-updates.csv", newline="") as f:
        rows = list(csv.reader(f))
    header, rows = rows[0], rows[1:]
    updates = []
    for r in rows:
        rec = {}
        for k, v in zip(header, r):
            rec[k] = v if k in ("cs_slow", "mark") else (int(v) if k == "end_ns" else float(v))
        rec.setdefault("cs_slow", "")
        rec.setdefault("mark", "")
        rec["start_ns"] = rec["end_ns"] - int(rec["dur_us"]) * 1000
        updates.append(rec)
    renders = []
    with open(run / "stall-renders.csv", newline="") as f:
        for r in csv.DictReader(f):
            renders.append({k: int(v) for k, v in r.items()})
    parts = [h for h in header[FIXED:] if not h.startswith("#") and h not in ("cs_slow", "mark")]
    counted = {h[1:] for h in header[FIXED:] if h.startswith("#")}
    return updates, renders, parts, counted


def segments(updates):
    """Runs of updates with one load epoch, split again at each test mark. Returns (label, updates) pairs; a load is a run of
    short segments (30 updates or fewer) between two long ones."""
    segs, cur, label = [], [], "start"
    for u in updates:
        load = cur and u["load_epoch"] != cur[-1]["load_epoch"]
        if cur and (load or u["mark"]):
            segs.append((label, cur))
            cur = []
        if load:
            label = "after a load"
        if u["mark"]:
            label = u["mark"]
        cur.append(u)
    if cur:
        segs.append((label, cur))
    return segs


def describe(u, parts, counted, limit=10):
    items = sorted(((u[p] / 1000, p) for p in parts if not p.startswith("Main::Update (in ") and u[p] > 500), reverse=True)
    text = []
    for ms, p in items[:limit]:
        n = f" x{int(u['#' + p])}" if p in counted and u.get("#" + p) else ""
        text.append(f"{p} {ms:.1f}{n}")
    return items, ", ".join(text)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("run")
    ap.add_argument("--top", type=int, default=8)
    ap.add_argument("--json")
    a = ap.parse_args()
    updates, renders, parts, counted = load(a.run)
    render_parts = [k for k in (renders[0] if renders else {}) if k.startswith("r.")]
    out = {"segments": [], "loads": []}
    starts = [u["start_ns"] for u in updates]
    segs = segments(updates)
    for n, (label, seg) in enumerate(segs):
        if len(seg) <= 30:
            continue
        t0, t1 = seg[0]["start_ns"], seg[-1]["end_ns"]
        ugaps, gap_recs = [], []
        # The two updates at each end of a segment touch a load (the save load, a coc run from the main tick): left out.
        core = seg[2:-2]
        for prev, cur in zip(core, core[1:]):
            if prev["paused"] or cur["paused"]:
                continue
            g = (cur["start_ns"] - prev["start_ns"]) / 1e6
            ugaps.append(g)
            gap_recs.append((g, prev))
        c0, c1 = core[0]["start_ns"], core[-1]["end_ns"]
        rs = [r for r in renders if c0 <= r["present_ns"] <= c1]
        rgaps = [((b["present_ns"] - a_["present_ns"]) / 1e6, b) for a_, b in zip(rs, rs[1:])]
        ages = [(r["present_ns"] - r["published_ns"]) / 1e6 for r in rs if r["published_ns"]]
        snaps = len({r["snapshot"] for r in rs})
        path = sum(((b["x"] - a_["x"]) ** 2 + (b["y"] - a_["y"]) ** 2) ** 0.5 for a_, b in zip(seg, seg[1:]))
        cells = len({(int(u["x"] // 4096), int(u["y"] // 4096)) for u in seg})
        print(f"== segment {n} ({label}): {len(seg)} updates over {(t1 - t0) / 1e9:.1f} s, {len(rs)} renders of {snaps} snapshots,"
              f" ran {path:.0f} units through {cells} cells, interior={int(seg[-1]['interior'])}")
        us, rsum, asum = summary(ugaps), summary([g for g, _ in rgaps]), summary(ages)
        print(f"  update gaps  {line(us)}")
        print(f"  render gaps  {line(rsum)}")
        if ages:
            print(f"  snapshot age at Present: p50 {asum['p50']:.1f}  p99 {asum['p99']:.1f}  p99.9 {asum['p999']:.1f}  max {asum['max']:.1f} ms")
        durs = [u["dur_us"] / 1000 for u in seg]
        print(f"  update duration: p50 {percentile(durs, 0.5):.1f}  p99 {percentile(durs, 0.99):.1f}  max {max(durs):.1f} ms")
        seg_out = {"label": label, "updates": us, "renders": rsum, "age": asum, "duration_p50": percentile(durs, 0.5), "path": path, "cells": cells,
                   "top": [], "render_top": []}
        gap_recs.sort(key=lambda t: -t[0])
        for g, u in gap_recs[: a.top]:
            items, desc = describe(u, parts, counted)
            direct = sum(u[p] for p in parts if PARTS_IN_UPDATE in p) / 1000
            other = u["dur_us"] / 1000 - direct
            slow = f" | CS: {u['cs_slow']}" if u["cs_slow"] else ""
            print(f"  gap {g:7.1f} ms (update {u['dur_us'] / 1000:.1f}, untimed in Main::Update {other:.1f}) at ({u['x']:.0f}, {u['y']:.0f}): {desc}{slow}")
            seg_out["top"].append({"gap": g, "update": u["dur_us"] / 1000, "untimed": other, "parts": {p: ms for ms, p in items}, "cs_slow": u["cs_slow"]})
        if render_parts and rs:
            rgaps.sort(key=lambda t: -t[0])
            for g, r in rgaps[: a.top]:
                if g < 30:
                    break
                rp = ", ".join(f"{k[2:]} {r[k] / 1000:.1f}" for k in sorted(render_parts, key=lambda k: -r[k]) if r[k] > 500)
                # The update that ran when this render presented.
                i = bisect.bisect_right(starts, r["present_ns"]) - 1
                upd = updates[i] if i >= 0 else None
                ud = ""
                if upd:
                    _, d = describe(upd, parts, counted, 4)
                    ud = f" | update {upd['dur_us'] / 1000:.1f} ms: {d}" + (f" | CS: {upd['cs_slow']}" if upd["cs_slow"] else "")
                print(f"  render gap {g:6.1f} ms (snapshot {r['snapshot']}): {rp}{ud}")
                seg_out["render_top"].append({"gap": g, "parts": {k[2:]: r[k] / 1000 for k in render_parts}})
            means = {k: statistics.mean(r[k] for r in rs) / 1000 for k in render_parts}
            print("  mean render parts (ms): " + ", ".join(f"{k[2:]} {v:.2f}" for k, v in means.items()))
        long_ = [u for g, u in gap_recs if g >= 50]
        if long_:
            print(f"  mean parts over the {len(long_)} updates behind gaps >= 50 ms (ms; median update in brackets):")
            rows = []
            for p in parts:
                if p.startswith("Main::Update (in "):
                    continue
                m = statistics.mean(u[p] for u in long_) / 1000
                med = statistics.median(u[p] for u in seg) / 1000
                if m > 0.3:
                    rows.append((m, med, p))
            for m, med, p in sorted(rows, reverse=True)[:20]:
                print(f"    {m:7.2f} [{med:5.2f}]  {p}")
        out["segments"].append(seg_out)
    # Each load: the last update before the loading menu showed to the first update after it closed.
    long_segs = [seg for _, seg in segs if len(seg) > 30]
    for before, after in zip(long_segs, long_segs[1:]):
        last, first = before[-1], after[0]
        if last["load_epoch"] == first["load_epoch"]:
            continue
        g = (first["start_ns"] - last["end_ns"]) / 1e9
        print(f"== load at ({last['x']:.0f}, {last['y']:.0f}) -> ({first['x']:.0f}, {first['y']:.0f}): {g:.2f} s, interior={int(first['interior'])}")
        out["loads"].append({"seconds": g, "interior": int(first["interior"])})
    if a.json:
        Path(a.json).write_text(json.dumps(out, indent=1))


if __name__ == "__main__":
    sys.exit(main())

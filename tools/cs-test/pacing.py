"""Looks for cycles in frame pacing: which frequencies the present intervals, the limiters' sleeps and the acquire wait repeat at.

    python tools/cs-test/pacing.py <run folder|present-trace.csv>... [--from MARK --to MARK] [--skip S] [--json OUT]
    python tools/cs-test/pacing.py <run folder>... --sweep
    python tools/cs-test/pacing.py --capture <unpacked diagnostic capture>... [--acquire +ADDRESS]

The first form reads present-trace.csv, which the game writes with CS_PRESENT_TRACE=1: one row a present, stamped on the submission thread.
The last reads the acquire waits and the epochs' submissions of a player's capture.

Each series is transformed twice, both with Welch's method (Hann window, half-overlapped segments, each less its mean):
- by frame, where frames that alternate long and short show at 0.5 cycles a frame;
- by time, resampled evenly, where a beat shows in Hz.
A peak counts when it stands PEAK_OVER_FLOOR times over the noise floor, the median power around it. A hitch is one short spike a cycle, so its
energy is spread over many harmonics: the autocorrelation of the time series and the spacing of the outliers show its period better.
"""

import argparse
import csv
import json
import pathlib
import sys

import numpy as np

# How far a peak must stand over the noise floor, by the number of averaged segments: what a hundred bins of white noise reach once in some
# hundred series. Few segments average little, so their noise reaches higher.
PEAK_OVER_FLOOR = {1: 20.0, 2: 12.0, 3: 9.0, 4: 7.5}
PEAK_OVER_FLOOR_MANY = 6.0
MIN_AMPLITUDE_MS = 0.05  # smaller cycles can't be seen or felt
RESAMPLE_HZ = 100.0


def welch(series, rate, segment):
    """Frequencies, and the power per bin of a sine's squared amplitude: a sine of amplitude A reads A*A at its peak."""
    series = np.asarray(series, dtype=float)
    segment = min(segment, len(series))
    window = np.hanning(segment + 1)[:-1]
    scale = 2.0 / window.sum()
    spectra = []
    for start in range(0, len(series) - segment + 1, max(1, segment // 2)):
        part = series[start:start + segment]
        spectra.append((np.abs(np.fft.rfft((part - part.mean()) * window)) * scale) ** 2)
    power = np.mean(spectra, axis=0)
    return np.fft.rfftfreq(segment, 1.0 / rate), power, len(spectra)


def floor_of(power, half=24):
    """The median power around each bin, without the bin's own peak."""
    out = np.empty_like(power)
    for i in range(len(power)):
        low, high = max(1, i - half), min(len(power), i + half + 1)
        near = np.concatenate([power[low:max(low, i - 2)], power[min(high, i + 3):high]])
        out[i] = np.median(near) if len(near) else 0.0
    return out


def peaks(series, rate, segment, most=5):
    """The strongest peaks: frequency, amplitude in the series' unit, and height over the floor in power."""
    if len(series) < 32:
        return []
    freqs, power, segments = welch(series, rate, segment)
    floor = np.maximum(floor_of(power), 1e-12)
    needed = PEAK_OVER_FLOOR.get(segments, PEAK_OVER_FLOOR_MANY)
    found = []
    # The Hann window spreads the mean's remainder over the first two bins.
    for i in range(2, len(power)):
        left = power[i - 1]
        right = power[i + 1] if i + 1 < len(power) else -1.0
        amplitude = float(np.sqrt(power[i]))
        if i + 1 == len(power):
            amplitude /= 2.0  # the last bin, at half the rate, has no mirror half
        if power[i] >= left and power[i] > right and power[i] > needed * floor[i] and amplitude >= MIN_AMPLITUDE_MS:
            found.append({"frequency": float(freqs[i]), "amplitude": amplitude, "over_floor": float(power[i] / floor[i]), "segments": segments})
    return sorted(found, key=lambda p: -p["amplitude"])[:most]


def resample(times_s, values, rate=RESAMPLE_HZ, spikes=False):
    """The series on an even grid. spikes: each value lands in its bin and the largest stays, so a short spike is not lost."""
    times_s, values = np.asarray(times_s, dtype=float), np.asarray(values, dtype=float)
    count = int((times_s[-1] - times_s[0]) * rate)
    grid = times_s[0] + np.arange(count) / rate
    if not spikes:
        return np.interp(grid, times_s, values)
    out = np.zeros(count)
    np.maximum.at(out, np.clip(((times_s - times_s[0]) * rate).astype(int), 0, count - 1), values)
    return out


def envelope(even, rate=RESAMPLE_HZ, width_s=0.2):
    """The series smoothed over width_s: a burst of spikes becomes one bump, whose energy is no longer spread over dozens of harmonics."""
    kernel = np.hanning(int(rate * width_s) + 2)[1:-1]
    x = np.asarray(even, dtype=float)
    return np.convolve(x - x.mean(), kernel / kernel.sum(), "same")


def repeat_period(even, rate=RESAMPLE_HZ, shortest_s=0.2):
    """The lag at which the series is most like itself, and how much: 1 is a perfect repeat, noise stays near 0."""
    # Smoothed, so that bursts still match when one cycle is some hundredths of a second longer than the last.
    x = envelope(even, rate)
    if len(x) < 8 or not np.any(x):
        return None
    n = len(x)
    spectrum = np.fft.rfft(x, 2 * n)
    auto = np.fft.irfft(np.abs(spectrum) ** 2)[:n]
    auto = auto / auto[0] * (n / (n - np.arange(n)))
    first, last = int(shortest_s * rate), n // 3
    if last <= first + 2:
        return None
    lag = first + int(np.argmax(auto[first:last]))
    if lag in (first, last - 1):
        return None
    return {"period_s": lag / rate, "likeness": float(auto[lag])}


def outliers(times_s, values, limit, gap_s=0.15):
    """Bursts of values over limit: their count, and the median and the quartiles of the time from one to the next."""
    hits = [t for t, v in zip(times_s, values) if v > limit]
    bursts = [t for i, t in enumerate(hits) if i == 0 or t - hits[i - 1] > gap_s]
    out = {"limit": float(limit), "frames": len(hits), "bursts": len(bursts)}
    if len(bursts) > 2:
        low, middle, high = np.percentile(np.diff(bursts), [25, 50, 75])
        out["spacing_s"] = {"p25": float(low), "median": float(middle), "p75": float(high)}
    return out


def spread(values):
    v = np.asarray(values, dtype=float)
    p1, p50, p99 = np.percentile(v, [1, 50, 99])
    return {"mean": float(v.mean()), "median": float(p50), "p1": float(p1), "p99": float(p99), "min": float(v.min()), "max": float(v.max()), "sd": float(v.std()),
            "step": float(np.abs(np.diff(v)).mean()) if len(v) > 1 else 0.0}


def analyse(times_s, values, outlier_limit=None, spikes=False):
    """Everything about one series, by frame and by time."""
    times_s, values = np.asarray(times_s, dtype=float), np.asarray(values, dtype=float)
    result = {"frames": len(values), "seconds": float(times_s[-1] - times_s[0]), "spread": spread(values)}
    if not np.ptp(values):
        return result
    even = resample(times_s, values, spikes=spikes)
    # At least five segments, so that a peak is not one lucky spectrum of noise.
    result["by_frame"] = peaks(values, 1.0, max(64, len(values) // 3 // 2 * 2))
    result["by_time"] = peaks(even, RESAMPLE_HZ, max(64, len(even) // 3 // 2 * 2))
    # Slow cycles of hitches: under 5 Hz, in segments of at least 10 s, which resolve 0.1 Hz.
    smooth = envelope(even)[::10]
    slow = peaks(smooth, RESAMPLE_HZ / 10.0, min(len(smooth), max(100, len(smooth) // 2)))
    result["bursts"] = [p for p in slow if p["frequency"] < 5.0]
    result["repeat"] = repeat_period(even)
    if outlier_limit is not None:
        result["outliers"] = outliers(times_s, values, outlier_limit)
    return result


# ---- present-trace.csv -------------------------------------------------------------------------------------------------------------------

SERIES = [("interval_ms", "present to present"), ("acquire_ms", "acquire wait"), ("limiter_sleep_ms", "our limiter's sleep"),
          ("reflex_sleep_ms", "Reflex's sleep"), ("end_wait_ms", "wait inside End"), ("moved_sleep_ms", "moved End wait"),
          ("gpu_wait_ms", "wait for the GPU"), ("delay_ms", "frame start to GPU end")]
SHORT = [("gpu_wait_ms", "gpu"), ("limiter_sleep_ms", "ours"), ("reflex_sleep_ms", "reflex"), ("moved_sleep_ms", "moved"), ("end_wait_ms", "end"), ("delay_ms", "delay")]
PEAKED = [("interval_ms", "interval"), ("limiter_sleep_ms", "ours"), ("reflex_sleep_ms", "reflex")]


def read_trace(path):
    rows, marks = [], {}
    with open(path, encoding="utf-8") as file:
        lines = [line for line in file]
    for line in lines:
        if line.startswith("#mark,"):
            _, name, at = line.strip().split(",")
            marks[name] = float(at)
    for row in csv.DictReader(line for line in lines if not line.startswith("#")):
        rows.append({k: (v if k == "pacer" else float(v or 0.0)) for k, v in row.items() if k})
    return rows, marks


def window(rows, marks, start, end, skip_s):
    """The rows between two marks, or all but the first skip_s seconds and the last one."""
    if start:
        low = marks[start]
        high = marks[end] if end else rows[-1]["t_ms"]
    else:
        low, high = rows[0]["t_ms"] + skip_s * 1000.0, rows[-1]["t_ms"] - 1000.0
    return [r for r in rows if low <= r["t_ms"] <= high]


def analyse_rows(rows):
    # The present's own frame intervals. One over ten times the median is a load or a pause, not pacing.
    median = float(np.median([r["interval_ms"] for r in rows]))
    rows = [r for r in rows if r["interval_ms"] < 10.0 * median]
    times = [r["t_ms"] / 1000.0 for r in rows]
    result = {"pacers": sorted({r["pacer"] for r in rows}), "series": {}}
    for key, _ in SERIES:
        if key in rows[0]:
            limit = 1.5 * median if key == "interval_ms" else 2.0 if key == "acquire_ms" else None
            result["series"][key] = analyse(times, [r[key] for r in rows], limit, spikes=key == "acquire_ms")
    result["late_frames"] = sum(r["interval_ms"] > 1.5 * median for r in rows)
    result["short_frames"] = sum(r["interval_ms"] < 0.5 * median for r in rows)
    return result


# ---- a player's capture ------------------------------------------------------------------------------------------------------------------

LAST_EPOCH = "CS stage: post+UI"


def capture_series(folder, acquire):
    """(times, values, name) of a capture's acquire waits and of the time between its frames' first submissions.

    acquire is part of a stack only that wait has: its return address in the build the capture is from."""
    out = []
    waits = folder / "engine" / "waits.csv"
    if waits.exists() and acquire:
        with open(waits, encoding="utf-8", errors="replace") as file:
            rows = list(csv.DictReader(file))
        end = max(float(r["start_ms"]) for r in rows) / 1000.0
        hits = [(float(r["start_ms"]) / 1000.0, float(r["ms"])) for r in rows if r["role"] == "submit" and acquire in (r["stack"] or "")]
        times = np.arange(0.0, end, 1.0 / RESAMPLE_HZ)
        values = np.zeros(len(times))
        for at, ms in hits:
            i = min(len(times) - 1, int(at * RESAMPLE_HZ))
            values[i] = max(values[i], ms)
        out.append((times, values, "acquire wait"))
    submissions = folder / "history" / "submissions.csv"
    if submissions.exists():
        with open(submissions, encoding="utf-8", errors="replace") as file:
            rows = list(csv.DictReader(line for line in file if not line.startswith("#")))
        # Every frame submits the interface once, as the last thing before its present.
        at = np.unique([float(r["seconds"]) for r in rows if r["name"] == LAST_EPOCH])
        if len(at) > 32:
            out.append((at[1:], np.diff(at) * 1000.0, "frame to frame at the submission"))
    return out


# ---- text --------------------------------------------------------------------------------------------------------------------------------

def describe(name, r):
    s = r["spread"]
    lines = [f"  {name}: {r['frames']} frames, {r['seconds']:.1f} s; mean {s['mean']:.2f}, median {s['median']:.2f}, 1% {s['p1']:.2f}, 99% {s['p99']:.2f}, "
             f"most {s['max']:.2f}, sd {s['sd']:.2f}, frame to frame {s['step']:.2f} ms"]
    for key, unit in (("by_frame", "cycles/frame"), ("by_time", "Hz"), ("bursts", "Hz")):
        if key in r:
            text = "; ".join(f"{p['frequency']:.3f} {unit} {p['amplitude']:.2f} ms x{p['over_floor']:.0f}" for p in r[key])
            lines.append(f"    {key}: {text or 'no peak over the floor'}")
    if r.get("repeat"):
        lines.append(f"    repeats every {r['repeat']['period_s']:.2f} s, likeness {r['repeat']['likeness']:.2f}")
    if r.get("outliers"):
        o = r["outliers"]
        text = f"    over {o['limit']:.2f} ms: {o['frames']} frames in {o['bursts']} bursts"
        if "spacing_s" in o:
            text += f", {o['spacing_s']['median']:.2f} s apart ({o['spacing_s']['p25']:.2f} to {o['spacing_s']['p75']:.2f})"
        lines.append(text)
    return "\n".join(lines)


def sweep_line(name, result):
    """One window's numbers: the present intervals' spread, the longest image wait, the mean waits and the strongest peaks."""
    series = result["series"]
    s = series["interval_ms"]["spread"]
    means = " ".join(f"{label} {series[key]['spread']['mean']:.2f}" for key, label in SHORT if key in series)
    peaks = [f"{label}: " + ", ".join(f"{p['frequency']:.3f}/frame {p['amplitude']:.2f} ms x{p['over_floor']:.0f}" for p in series[key]["by_frame"][:2])
             for key, label in PEAKED if key in series and series[key].get("by_frame")]
    return (f"  {name:<16} {'+'.join(result['pacers'])}: {s['median']:.2f} ms (1% {s['p1']:.2f}, 99% {s['p99']:.2f}, most {s['max']:.2f}, sd {s['sd']:.2f}, step {s['step']:.2f}), "
            f"{result['late_frames']} late {result['short_frames']} short, image wait most {series['acquire_ms']['spread']['max']:.2f} | {means}"
            + (" | " + "; ".join(peaks) if peaks else ""))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("paths", nargs="+", type=pathlib.Path)
    parser.add_argument("--capture", action="store_true")
    parser.add_argument("--acquire", default="", help="with --capture: text of the image wait's stack in waits.csv, such as +<return address>")
    parser.add_argument("--sweep", action="store_true", help="a line for each pair of marks <name> and <name>-end")
    parser.add_argument("--from", dest="start")
    parser.add_argument("--to", dest="end")
    parser.add_argument("--skip", type=float, default=5.0, help="seconds left out at the start, without --from")
    parser.add_argument("--json", type=pathlib.Path)
    args = parser.parse_args(argv)
    results = {}
    for path in args.paths:
        print(path)
        if args.capture:
            for times, values, name in capture_series(path, args.acquire):
                if name != "acquire wait":  # a load or a pause is not pacing
                    keep = values < 10.0 * np.median(values)
                    times, values = times[keep], values[keep]
                limit = 2.0 if name == "acquire wait" else 1.5 * float(np.median(values))
                result = analyse(times, values, limit, spikes=name == "acquire wait")
                results[f"{path}:{name}"] = result
                print(describe(name, result))
            continue
        trace = path / "present-trace.csv" if path.is_dir() else path
        if args.sweep:
            rows, marks = read_trace(trace)
            for name in marks:
                if f"{name}-end" in marks and len(part := window(rows, marks, name, f"{name}-end", 0.0)) >= 100:
                    results[f"{path}:{name}"] = result = analyse_rows(part)
                    print(sweep_line(name, result))
            continue
        rows = window(*read_trace(trace), args.start, args.end, args.skip)
        if len(rows) < 100:
            print(f"  only {len(rows)} presents in the window")
            continue
        result = analyse_rows(rows)
        results[str(path)] = result
        print(f"  paced by {', '.join(result['pacers'])}; {result['late_frames']} late and {result['short_frames']} short frames")
        for key, name in SERIES:
            if key in result["series"] and result["series"][key]["spread"]["max"] > 0.0:
                print(describe(name, result["series"][key]))
    if args.json:
        args.json.write_text(json.dumps(results, indent=1), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())

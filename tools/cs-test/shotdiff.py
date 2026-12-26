"""Pixel difference of two screenshots: python tools/cs-test/shotdiff.py a.png b.png [diff.png]

Prints the share of differing pixels, the mean and max channel difference, and percentiles. With a third path it
writes an amplified grey diff image. Standard library only: it reads 8- and 16-bit non-interlaced PNGs.
"""

import sys
from pathlib import Path

sys.path.append(str(Path(__file__).resolve().parents[1] / "capture"))
from pngio import read_rgb, write_grey  # noqa: E402


def percentile(histogram, total, share):
    """The smallest value v with at least share of the counts at or below v."""
    need = share * total
    seen = 0
    for value, count in enumerate(histogram):
        seen += count
        if seen >= need:
            return value
    return len(histogram) - 1


def main(argv):
    if len(argv) < 2:
        sys.exit(__doc__)
    wa, ha, a = read_rgb(argv[0])
    wb, hb, b = read_rgb(argv[1])
    if (wa, ha) != (wb, hb):
        sys.exit(f"sizes differ: {wa}x{ha} vs {wb}x{hb}")
    histogram = [0] * 256  # per pixel: the largest channel difference
    channel_sum = 0
    channel_max = 0
    box = None  # x0, x1, y0, y1 of pixels differing by more than 8
    amplified = [] if len(argv) > 2 else None
    for y, (ra, rb) in enumerate(zip(a, b)):
        d = [abs(x - z) for x, z in zip(ra, rb)]
        channel_sum += sum(d)
        per = list(map(max, d[0::3], d[1::3], d[2::3]))
        top = max(per)
        channel_max = max(channel_max, top)
        for value in per:
            histogram[value] += 1
        if top > 8:
            xs = [x for x, value in enumerate(per) if value > 8]
            box = (xs[0], xs[-1], y, y) if box is None else (min(box[0], xs[0]), max(box[1], xs[-1]), box[2], y)
        if amplified is not None:
            amplified.append(bytes(min(value * 8, 255) for value in per))
    n = wa * ha
    print(f"{argv[0]} vs {argv[1]}: {wa}x{ha}")
    print(f"  identical pixels: {100.0 * histogram[0] / n:.3f}%")
    for t in (1, 2, 4, 8, 16, 32):
        print(f"  pixels differing by > {t:>2}: {100.0 * sum(histogram[t + 1:]) / n:.3f}%")
    print(f"  mean channel diff {channel_sum / (n * 3):.4f}, max {channel_max}, p99 {percentile(histogram, n, 0.99)}, p99.9 {percentile(histogram, n, 0.999)}")
    if box:
        print(f"  > 8 within x {box[0]}-{box[1]}, y {box[2]}-{box[3]}")
    if amplified is not None:
        write_grey(argv[2], wa, amplified)


if __name__ == "__main__":
    main(sys.argv[1:])

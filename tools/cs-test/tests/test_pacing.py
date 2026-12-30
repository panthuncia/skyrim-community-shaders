"""pacing.py on made-up frame times: it must find the cycles that are there and none in noise."""

import numpy as np
import pytest

import pacing


def frames(seconds, period_ms, noise_ms=0.2, seed=1, shape=lambda t, i: 0.0):
    """(times, intervals) of a run whose intervals are the period, the noise and shape(time, frame)."""
    rng = np.random.default_rng(seed)
    times, values, t, i = [], [], 0.0, 0
    while t < seconds:
        v = period_ms + rng.normal(0.0, noise_ms) + shape(t, i)
        t += v / 1000.0
        times.append(t)
        values.append(v)
        i += 1
    return np.array(times), np.array(values)


def test_noise_has_no_cycle():
    found = 0
    for seed in range(40):
        r = pacing.analyse(*frames(25.0, 16.67, 0.6, seed))
        found += bool(r["by_frame"]) + bool(r["by_time"]) + bool(r["bursts"])
    assert found <= 3


def test_alternating_frames_show_at_half_the_frame_rate():
    r = pacing.analyse(*frames(25.0, 16.67, 0.3, shape=lambda t, i: 0.5 if i % 2 else -0.5))
    top = r["by_frame"][0]
    assert top["frequency"] == pytest.approx(0.5)
    assert top["amplitude"] == pytest.approx(0.5, rel=0.15)


def test_a_slow_wave_shows_in_hertz():
    r = pacing.analyse(*frames(25.0, 16.67, 0.3, shape=lambda t, i: 0.8 * np.sin(2.0 * np.pi * 3.0 * t)))
    top = r["by_time"][0]
    assert top["frequency"] == pytest.approx(3.0, abs=0.15)
    assert top["amplitude"] == pytest.approx(0.8, rel=0.2)


def test_a_hitch_a_second_is_found():
    r = pacing.analyse(*frames(25.0, 8.5, 0.2, shape=lambda t, i: 8.0 if t % 1.03 < 0.009 else 0.0), outlier_limit=12.75)
    assert r["outliers"]["spacing_s"]["median"] == pytest.approx(1.03, abs=0.03)
    assert r["repeat"]["period_s"] % 1.03 == pytest.approx(0.0, abs=0.05) or r["repeat"]["period_s"] % 1.03 > 0.98
    assert any(p["frequency"] == pytest.approx(0.97, abs=0.1) for p in r["bursts"])


def test_an_even_series_has_no_spectrum():
    times = np.arange(200) / 60.0
    assert "by_frame" not in pacing.analyse(times, np.full(200, 16.67))


def test_window_between_marks(tmp_path):
    trace = tmp_path / "present-trace.csv"
    trace.write_text("t_ms,interval_ms,pacer\n" + "".join(f"{i * 10},10,ours\n" for i in range(100)) + "#mark,start,200\n#mark,end,400\n", encoding="utf-8")
    rows = pacing.window(*pacing.read_trace(trace), "start", "end", 0.0)
    assert [rows[0]["t_ms"], rows[-1]["t_ms"]] == [200.0, 400.0]

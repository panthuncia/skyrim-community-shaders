"""run.census and expect.sched (sched.py), and the census report's roles (threads.py)."""

import json

import pytest

from cstest import sched
from cstest.config import resolve
from cstest.schema import ConfigError, Schema

import threads


def segment(over=0.0, p95=8, ready=0.0, wall=30.0, cpus=16):
    return {"wall_s": wall, "game_cores": 2.0, "sched": {
        "cpus": cpus, "i1": {"runnable_mean": 3.0, "runnable_p95": p95, "worst_second_p95": p95, "over_share": over},
        "i2": {"CS native render thread": {"critical": True, "threads": 1, "ready": ready, "running": 0.4, "cores": 0.3},
               "Skyrim JobListManager serving thread": {"critical": False, "threads": 1, "ready": 0.5, "running": 0.1, "cores": 0.01}},
        "top": []}}


def full(unknown=(), **seg):
    return {"segments": {"still": segment(**seg), "end": segment(wall=1.0, over=0.9)},
            "i3": {"min_cores": 0.01, "unknown": [{"label": u, "cores": 0.1} for u in unknown], "unidentified": []}}


QUIET = {"saturated_s": 0.0}
BUSY = {"saturated_s": 12.0}


def test_limits_are_checked():
    assert sched.check_limits({"ready": 0.02, "over_share": 0.01, "p95_over_cpus": 0, "unknown_threads": True}) == ""
    assert "unknown key" in sched.check_limits({"readiness": 1})
    assert "share" in sched.check_limits({"ready": 2})
    assert "true or false" in sched.check_limits({"unknown_threads": 1})


def test_within_limits_passes():
    out = sched.evaluate(full(over=0.005, ready=0.01), {"over_share": 0.01, "ready": 0.02, "p95_over_cpus": 0}, QUIET)
    assert out["failures"] == [] and not out["inconclusive"]
    assert out["worst"] == {"role": "CS native render thread", "ready": 0.01, "segment": "still"}


def test_short_segments_are_not_checked():
    out = sched.evaluate(full(), {"over_share": 0.01}, QUIET)
    assert out["failures"] == []


def test_broken_limits_fail_on_a_quiet_machine():
    out = sched.evaluate(full(over=0.2, p95=20, ready=0.05), {"over_share": 0.01, "ready": 0.02, "p95_over_cpus": 0}, QUIET)
    assert len(out["failures"]) == 3 and not out["inconclusive"]
    assert "I-2 still: CS native render thread ready 5.0%" in out["failures"][2]


def test_broken_load_limits_are_inconclusive_on_a_busy_machine():
    out = sched.evaluate(full(over=0.2), {"over_share": 0.01}, BUSY)
    assert out["failures"] and out["inconclusive"]


def test_an_unknown_thread_fails_even_on_a_busy_machine():
    out = sched.evaluate(full(unknown=["CS thread: Foo"], over=0.2), {"over_share": 0.01, "unknown_threads": True}, BUSY)
    assert not out["inconclusive"]
    assert out["failures"][-1] == "I-3: CS threads outside the inventory: CS thread: Foo"


def test_unknown_threads_only_fail_when_asked():
    assert sched.evaluate(full(unknown=["CS thread: Foo"]), {}, QUIET)["failures"] == []


def test_summary_clause_names_the_worst_thread():
    out = sched.evaluate(full(unknown=["CS thread: Foo"], over=0.1, ready=0.03), {}, BUSY)
    assert sched.text(out) == ("sched: over 16 CPUs in 90.0% (end), worst ready CS native render thread 3.0% (still), "
                               "1 CS threads outside the inventory, machine busy")
    assert sched.text({"error": "no census recorded"}) == "census: no census recorded"


def test_census_config(tmp_path):
    (tmp_path / "base.toml").write_text("[run]\ntimeout_s = 600\n", encoding="utf-8")
    (tmp_path / "c.toml").write_text('extends = ["base"]\n[run]\ncensus = true\naffinity = 4\n[expect.sched]\nready = 0.02\n', encoding="utf-8")
    (tmp_path / "bad.toml").write_text('extends = ["base"]\n[expect.sched]\nready = 0.02\n', encoding="utf-8")
    _, harness = resolve("c", schema=Schema({}), config_dir=tmp_path)
    assert harness["census"] and harness["exclusive"] and harness["affinity"] == 4 and harness["sched"] == {"ready": 0.02}
    with pytest.raises(ConfigError, match="needs the census"):
        resolve("bad", schema=Schema({}), config_dir=tmp_path)
    with pytest.raises(ConfigError, match="expect.sched.ready"):
        resolve("c", ["expect.sched={ready=5}"], schema=Schema({}), config_dir=tmp_path)


def test_roles_match_names_creators_and_skyrim_procedures():
    roles = threads.load_roles()
    named = {1: {"tid": 1, "created": 0, "name": ""}, 2: {"tid": 2, "created": 5, "name": "CS task worker 3"},
             3: {"tid": 3, "created": 6, "name": ""}, 4: {"tid": 4, "created": 7, "name": ""},
             5: {"tid": 5, "created": 8, "name": "", "start": "ucrtbase.dll+0x2cd00"}}
    ident = {3: {"outer": ["ucrtbase!wcsrchr", "CommunityShaders!std::thread::_Invoke<std::tuple<`org::GraphHost::StartAsync'::`2'::<lambda_1>>"]},
             4: {"outer": ["SkyrimSE!+0xcd0dbd", "SkyrimSE!+0x5fc900"]},
             5: {"outer": ["ucrtbase!wcsrchr", "CommunityShaders!std::thread::_Invoke<std::tuple<`Foo::Bar'::`2'::<lambda_1>>"]}}
    role = lambda tid: (threads.role_of(tid, named, ident, 1, roles) or {}).get("role")
    assert [role(t) for t in (1, 2, 3, 4, 5)] == ["Skyrim main thread", "CS task worker", "ORG async-epoch host thread",
                                                  "Skyrim JobListManager serving thread", None]
    assert threads.cs_owned(5, named, ident) and not threads.cs_owned(4, named, ident)
    # A BSThread whose stack walk ended in CS's code is still Skyrim's.
    named[4]["start"] = "SkyrimSE.exe+0xcca100"
    ident[4] = {"outer": ["CommunityShaders!org::runtime::EventQueue<void const *,4096,1>::Push", "?!0x78"]}
    assert not threads.cs_owned(4, named, ident)


def test_report_from_a_census(tmp_path):
    lines = [
        {"kind": "header", "pid": 9, "cpus": 16, "interval_ms": 40, "affinity": 0},
        {"kind": "thread", "tid": 1, "name": "", "start": "SkyrimSE.exe+0x1", "created": 0, "base_priority": 10},
        {"kind": "thread", "tid": 2, "name": "CS native render thread", "start": "ucrtbase.dll+0x2cd00", "created": 5, "base_priority": 11},
        {"kind": "thread", "tid": 3, "name": "", "start": "ucrtbase.dll+0x2cd00", "created": 6, "base_priority": 10},
    ]
    for second in range(6):
        lines.append({"kind": "second", "t_ns": (second + 1) * 10**9, "start_ns": second * 10**9, "samples": 25, "cpus": 4,
                      "hist": {"3": 25}, "hist_hi": {"3": 25}, "game_hist": {"3": 25}, "game_hist_hi": {"2": 20, "6": 5},
                      "others_runnable": 0,
                      "threads": [[1, 5_000_000, 100, 10, 15, 0, 10, 0], [2, 3_000_000, 100, 11, 10, 2, 13, 0],
                                  [3, 1_000_000, 50, 10, 5, 0, 20, 0]]})
    lines.append({"kind": "identify", "tid": 3, "outer": ["CommunityShaders!std::thread::_Invoke<std::tuple<`Foo::Bar'::`2'::<lambda_1>>"], "top": []})
    path = tmp_path / "census.jsonl"
    path.write_text("\n".join(json.dumps(line) for line in lines) + "\n", encoding="utf-8")
    out = threads.build_report(path)
    s = out["segments"]["all"]["sched"]
    assert s["cpus"] == 4
    assert s["i1"]["worst_second_p95"] == 6 and s["i1"]["over_share"] == 0.2
    assert s["i2"]["CS native render thread"]["ready"] == 0.08
    assert [u["label"] for u in out["i3"]["unknown"]] == ["CS thread: Foo::Bar"]

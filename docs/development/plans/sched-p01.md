# sched-p01: CPU scheduling phases 0 and 1 (2026-11-29)

Lead `sched-p01`, branch `sched/p01` (from org_integration bdde22aed), worktree `org-port-worktrees/sched-p01`, stage
`sched-p01`. Plan: [cpu-scheduling.md](cpu-scheduling.md) (decision 283 and its Director's review).

## Commits

CS `sched/p01`: f9d988be3 (census as a run option), ae12f708c (README, deleter role), ed8463297 (CS thread names, render and
serving thread priorities), 6bff63ded (ORG and OMS pointer bump), f8b3fef7d (BSThreads are Skyrim's), plus this notes file.
ORG `sched/p01`: dcc8f41 (ThreadIdentity.h, ORG thread names, submission above normal). OMS `sched/p01`: db807a7 (shader
store saver and service task names).

## Phase 0: the census in cs-test

- `run.census = true` (or `--set run.census=true`) starts `threads.py record --pid <game>` when the watch first sees the game.
  The recorder writes `census.jsonl` into the run folder and ends with the game. A census run is exclusive.
- After the run, `threads.py report` splits the census at the stall probe's marks. `result.json`'s `sched` has, per segment,
  `i1` (the game's runnable threads at its class's normal priority or above, against the CPUs its affinity mask allows: mean,
  p95, the worst second's p95, the share of samples above the CPUs), `i2` (the ready share of each frame-critical role, plus
  the serving thread), and `top`. Over the run it has `i3` (CS, ORG and OMS threads with 0.01 cores or more and no inventory
  row, plus busy threads nothing identified) and `i4` (from `cpu_load`).
- `[expect.sched]`: `over_share`, `p95_over_cpus`, `ready`, `unknown_threads`, `min_segment_s`. A broken I-1 or I-2 limit
  while other processes saturated the CPUs gives the new outcome `inconclusive`. I-3 always fails.
- The summary line gets `sched: over N CPUs in x% (segment), worst ready <thread> y% (segment)[, n CS threads outside the
  inventory][, machine busy]`.
- Roles are data: `tools/cs-test/data/thread-roles.json` (by OS name, by creator frame, by Skyrim thread procedure, the main
  thread). Recorder changes: `--pid`, the process's affinity CPUs per second, a histogram at normal priority or above.
- `run.affinity = N` limits the game to its first N CPUs at the watch's first poll. It works without the census.
- `sched-census` now turns the census and the stall probe on and sets `expect.sched.unknown_threads = true`. A new
  composable `sched-invariant` holds the invariant's I-1 and I-2 limits (1%, p95 within the CPUs, 2%).
- No switch rows: the census and the affinity are harness options, not game switches. Tests: `test_sched.py`, plus one
  runner test (158 pass).

## Phase 1: names and priorities

- Named at their creation sites: ORG `ORG submission`, `ORG async epochs`, `ORG frame placement`, `ORG copy-queue submit`,
  `ORG NvPerf service` (through the new `org::NameCurrentThread`, ORG's `include/OpenRenderGraph/ThreadIdentity.h`); OMS
  `OMS shader store saver` and `OMS service task`; CS `CS shader cache manager`, `CS shader compile N`, `CS shader file
  watcher`, `CS water cache N` and its monitor, the three grass pools, `CS screenshot`, `CS pipeline cache save`, `CS DCLF
  manifest save`, `CS shader store cleanup`, `CS DCLF capture packaging`, `CS DCLF texture import` (it was named only when
  Tracy was on), `CS hang watchdog` and the diagnostic threads. The executor, guest submitters, render thread and texture
  streaming were already named.
- Above normal: the native render thread (`RenderThread.cpp`), ORG's submission thread (`GraphHost::RunSubmitThread`) and
  Skyrim's JobListManager serving thread (`src/Scheduling/EngineThreads.cpp`, at kDataLoaded through
  `ServingThread::GetSingleton()->thread`; BSThread::Create keeps the handle at +0x30: checked in Ghidra on SE 0x140c07de0 and
  AE 0x140cc9f10, and the singleton store on both: SE 0x142f26668, AE 0x1431771d0). The main thread is not raised.
- Not done here (sched-p5, agreed): the cleanup queue and the Runtime deleter merge into one deleter that sched-p5 names
  `ORG deleter` at below normal. The roles table has that row. In `CopyQueueUploadService.cpp` I added only the name line at
  the top of `SubmitterMain` and its include.

## Runs

All /O2 (`opt.cmd`, Dev-Fast preset with `SC_DEVFAST_OPTS=OFF`), staged `--preset Opt`. The census runs used this worktree's
`cs_test.py` (the option is only here) with `CS_TEST_LAB_HELPER` set to the main checkout's helper. Uncapped means
`saved_settings.Advanced={"Update Rate Cap"=0}`. Two runs each. Ranges are over the still, turn and walk segments of both
runs. "busy s" is the seconds `cpu_load` saw other processes saturate the CPUs (other leads' builds) in each run.

| Set | Phase | Game cores | I-1 p95 | over % | main ready % | render % | submit % | dxvk-cs % | serving % | busy s |
|---|---|---|---|---|---|---|---|---|---|---|
| uncapped 16 | before | 5.7-7.7 | 19-23 | 10.0-15.7 | 0.0-2.5 | 0.0-0.9 | 0.0-0.4 | - | 0.8-3.1 | 11, 84 |
| uncapped 16 | after | 6.5-7.5 | 19-21 | 8.4-11.3 | 0.1-1.5 | 0.0-0.8 | 0.0-0.5 | - | 0.0-1.5 | 0, 0 |
| uncapped 6 | before | 2.9-4.7 | 13-14 | 35.1-49.8 | 2.2-5.9 | 4.3-11.7 | 1.8-5.5 | - | 8.6-16.4 | 75, 167 |
| uncapped 6 | after | 4.6-5.3 | 15-16 | 56.1-64.0 | 4.3-11.3 | 0.3-0.9 | 0.0-0.6 | - | 0.3-2.4 | 0, 0 |
| uncapped 4 | before | 2.9-3.8 | 15-20 | 89.2-95.7 | 6.0-15.6 | 7.9-16.8 | 6.0-18.0 | - | 27.8-45.4 | 135, 82 |
| uncapped 4 | after | 3.7-3.8 | 16-17 | 84.4-90.1 | 11.2-15.4 | 0.6-1.2 | 0.0-0.9 | - | 0.0-1.2 | 0, 0 |
| cap 60, 4 CPUs | before | 2.1-2.4 | 13-14 | 43.6-52.6 | 11.6-14.0 | 4.4-5.3 | 3.3-5.1 | - | 10.8-15.0 | 0, 0 |
| cap 60, 4 CPUs | after | 2.2-2.8 | 14-15 | 45.3-55.4 | 13.5-18.4 | 0.2-0.9 | 0.7-2.3 | - | 0.0-0.2 | 0, 0 |
| guest | before | 4.2-4.8 | 14-19 | 4.3-8.7 | 0.0-1.0 | - | 0.6-1.4 | 0.0 | 0.3-1.7 | 0, 0 |
| guest | after | 4.4-5.0 | 17-19 | 5.1-8.5 | 0.0-1.0 | - | 0.0-1.0 | 0.0-0.5 | 0.5-1.0 | 0, 0 |
| d3d11 | before | 2.0-2.1 | 7-8 | 0.6-1.8 | 0.0-2.9 | - | - | - | 0.0-0.5 | 15, 73 |
| d3d11 | after | 2.0-2.1 | 7-8 | 0.9-1.5 | 0.0-0.4 | - | - | - | 0.1-0.2 | 0, 0 |

Updates a second, after: uncapped 16 CPUs 259-350, 6 CPUs 207-309, 4 CPUs 156-223; renders 166-171 in every native run. Before,
the busy uncapped runs fell to 52-212 updates a second at 6 and 4 CPUs. The planning lead's quiet runs (same build line) had
212-306 and 160-232, so updates are about where they were.

What phase 1 did:
- The render and submission threads stopped waiting for a CPU: at 4 CPUs uncapped they went from 8-18% ready to 0-1.2%, and at
  cap 60 on 4 CPUs (both sets quiet, the clean comparison) render went from 4.4-5.3% to 0.2-0.9% and submission from 3.3-5.1%
  to 0.7-2.3%. The serving thread went from 11-45% ready to under 2.5% everywhere.
- I-1 is not better and should not be: priorities do not cut the runnable threads. At 6 CPUs the share of samples above the
  CPUs is higher after (56-64% against 35-50%), because the "before" runs were slowed by other leads' builds (fewer updates,
  fewer bursts). The planning lead's quiet 6-CPU runs had 68-80%.
- The main thread, as the Director's review expected, is unchanged or a little worse at 4 CPUs (11-18% ready): it is the one
  hot thread left at normal priority.
- I-3: every "before" run failed on unnamed CS threads (`BS::thread_pool` workers, `PipelineCache::Tick`). Every "after"
  run passes, once a Skyrim JobThread whose stack walk ended in CS code was taken as Skyrim's (f8b3fef7d; it failed
  p1-guest-1 before the fix, and the report reruns clean).
- Guest and d3d11 are unchanged within the spread.

Failures not caused by this branch: `b-cap60a4-2` timed out on the stall-walk route (`signal:1` after 180 s, baseline
build), so it has no marks.

Product runs (phase 1 build), all passed: `native-vulkan+quick`, `guest+quick`, `d3d11+quick`, `native-d3d12-quick`,
`native-vulkan+cadence-drop-cells`, `native-vulkan+menu-scenes` (labels `sched-p01-<config>`).

## Decisions made by the agent (to confirm)

- **Census runs use the lead's own cs_test.py** until this branch merges, with `CS_TEST_LAB_HELPER` pointing at the main
  checkout's helper. The option exists only here.
- **I-1 counts threads at the game's class's normal priority or above** (base priority at least the process's), so
  below-normal workers are left out, as the invariant's text says. Read it with `game` (all priorities) beside it.
- **`sched-census` fails only on I-3; I-1 and I-2 limits are in `sched-invariant`.** Today's builds break the invariant at 4
  and 6 CPUs, so the regression set would always fail; phase 7 sets the release thresholds.
- **`inconclusive` is a new harness outcome** for broken I-1 or I-2 limits on a saturated machine. I-3 fails regardless.
- **The serving thread is raised at kDataLoaded, not at the first update.** It exists from Main's init and nothing resets
  its priority; kDataLoaded is one call on the main thread with no per-frame check. It is raised in every mode (guest and
  d3d11 too), as S-9 has the scheduler in every mode. VR is skipped.
- **ORG gets a public `ThreadIdentity.h`** (name, priority), which OMS uses too; CS calls `SetThreadDescription` directly as
  it already did.
- **The Runtime deleter's naming and lowering is left to sched-p5**, which replaces it.
- **The cs-test `top` list stays sorted by cores plus ready share**, as the planning lead's report did, so starved idle threads
  can show above busy ones.

## Proposed decision-log entry

**28x. Phases 0 and 1 of the CPU scheduling roadmap** (`sched-p01.md`). cs-test's `run.census` records the thread census beside
a run and writes I-1 to I-4 into `result.json`'s `sched`; `expect.sched` holds the limits (`inconclusive` when only CPU-load
limits break on a saturated machine); roles are data (`tools/cs-test/data/thread-roles.json`); `run.affinity` simulates fewer
CPUs. Every CS, ORG and OMS thread is named at its creation site; the native render thread, ORG's submission thread and
Skyrim's serving thread run above normal; the main thread waits for phase 3. At 4 CPUs the render and submission threads went
from 4-18% ready to under 2.5%, the serving thread from 11-45% to under 2.5%; over-subscription (I-1) and the main thread's
waits are unchanged, as expected before phases 2-3.

## Proposed handoff change

Section 4 gains: "A new CS, ORG or OMS thread gets an OS name at its creation site and a row in
`tools/cs-test/data/thread-roles.json`; `sched-census` fails on one without." Section 5 gains `run.census` and `run.affinity`.

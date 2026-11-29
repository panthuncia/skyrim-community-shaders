# sched-p2: phase 2, the OMS scheduler on oneTBB (2026-11-29)

Lead `sched-p2`, branch `sched/p2` (CS, OMS and ORG), worktree `org-port-worktrees/sched-p2`, from org_integration bdde22aed,
merged with org_integration 9c86d2276 (phases 0 and 1) and 0fecd6aaf (phase 5). Plan: [cpu-scheduling.md](cpu-scheduling.md),
phase 2 (and the director's review, decision 283).

## What was built

`org::async::TbbScheduler` (OMS `include/ORGModuleServices/Async/TbbScheduler.h`, `src/Async/TbbScheduler.cpp`) replaces
`org::async::Executor` behind `GraphScheduler`. CS keeps its names (`RenderGraph::Frame::Executor` is an alias of
`TbbScheduler`, `SharedExecutor()`), so the ~40 DCLF call sites did not change.

- **Workers.** `tbb::global_control::max_allowed_parallelism = W + 1`, W = P - H, P = `tbb::info::default_concurrency()`
  (the process's affinity when oneTBB starts; `run.affinity` is applied before that, so the 6- and 4-CPU runs got W = 4 and
  2), at least 1. H comes from CS at the first `SharedExecutor()`: `RenderGraph::Engine::GraphMode() ? 2 : 1` (native: main
  + render; guest: main + `dxvk-cs`; d3d11: main). The log line `[Scheduler] oneTBB: ...` gives every width.
- **Arenas** (all with oneTBB's `leave_policy::fast`, below). An enqueue into an idle arena calls in as many workers as the
  arena has slots, and each searches for work before it sleeps, so the job arenas are narrow:
  - frame jobs (`DispatchFrameCritical`): high priority, `max(2, W/4)` slots (3 on 16 CPUs);
  - Coordinator and Scene: one strand each, an arena of one slot at high priority, with a FIFO queue: the first push of an
    idle strand enqueues one drain that runs the queued jobs one at a time in push order (today's order exactly);
  - Preparation: normal priority, `max(2, W/2)` slots (7); `Workers(Preparation)` reports it, so `PlanWaitingPool` keeps
    half of it for compiles;
  - Background (new, no users yet: phase 4): two low-priority arenas, `max(1, W/4)` and W slots; a job goes to the wide one
    while `SetBackgroundWide(true)` (Q-2), which `FrameDriver` sets every render frame from the adopted snapshot (main menu,
    loading menu, or no world loaded);
  - ParallelFor: arenas of 1, 3, 7, ... workers and one with all W, at high and at normal priority, each with 4 slots for
    threads that enter. A loop of n chunks enters the narrowest with n - 1 workers, so a 3-chunk loop wakes 3 workers, not 14.
  - Streaming: the blocking lane, 2 threads `CS blocking worker N` at the lowest priority, FIFO, outside W.
  Observers: a worker entering a frame or normal arena runs at normal priority, a background arena below normal, leaving
  restores normal. Each worker is named `CS task worker N` at its first entry (SetThreadDescription in OMS: the CPU-only
  scheduler target does not link ORG, so it cannot call `org::NameCurrentThread`).
- **Jobs** run inside `this_task_arena::isolate`: a job waiting in its own ParallelFor takes only that loop's chunks.
- **ParallelFor** is `tbb::parallel_for(blocked_range(0, chunks, 1), simple_partitioner)`, isolated: one body call per chunk
  `[k*grain, min(count,(k+1)*grain))`, exact as before. The caller enters the ParallelFor arena with `execute` and runs chunks;
  frame work and threads outside every arena use the high-priority set, everything else the normal one. A throwing chunk does
  not cancel the others; the first exception is rethrown (as before).
- **Delayed jobs**: one timer thread (`CS scheduler timer`, above normal; it only hands due jobs on). A cancelled scope's
  timers are dropped at once, as before.
- **External enqueues** (from a thread in no arena) carry a Tracy zone `OMS.Scheduler.ExternalEnqueue` and go into a log2
  histogram in `Statistics::externalEnqueues`; `CS_SCHED_STATS=1` logs p50 / p99 / max every 10 s from a delayed job.
- oneTBB's `this_task_arena::current_thread_index()` cannot tell "outside every arena" (a thread that enqueues gets an implicit
  arena), so the scheduler keeps its own `thread_local` arena record.
- **oneTBB build**: `cmake/ports/tbb`, an overlay of the 2022.3.0 port built with `__TBB_PREVIEW_PARALLEL_PHASE`, for
  `leave_policy::fast`. Without it a worker keeps yielding for 1 ms after its arena runs out of work.

**ORG** (`sched/p2`): `CommandListPool::AcquireBatch`'s 20 ms timed wait is gone. The reset has a state (idle, queued,
running). An acquisition that finds a queued reset takes it over (the queued task then does nothing) and makes the shortfall
itself; one that finds a running reset waits for it. `resetWaitTimeouts` became `resetsTakenOver`.
`ITaskService::RaiseWorkersForWait` is deleted.

**CS**: `Lanes.cpp` makes the scheduler and the statistics report; DCLF's CPU-pipeline culls index their cull arenas by the
frame-job arena's slot (`CurrentArenaSlot()`, `FrameJobs()` arenas) instead of a thread counter; `FrameDriver` sets the
background width; DCLF's scene graph has the fifth domain in its dispatch table; `thread-roles.json` has rows for
`CS task worker *` and `CS scheduler timer` and drops the executor's.

## What was deleted

`Executor.h/.cpp` (21 threads on 16 CPUs: coordinator, 14 preparation, serial lane, 2 blocking, 3 frame-critical),
`WorkerBoost`, `WaitBoost`/`BoostWorkersForWait`, the frame-critical raise, `frameCriticalWorkers` and
`FrameCriticalWorkers()`, the `ThreadPriority`/`ThreadStart` callbacks, `ExecutorTaskService` (now `SchedulerTaskService`),
`ITaskService::RaiseWorkersForWait`, the command-list pool's 20 ms wait. No switch brings the executor back. Threads now:
W TBB workers (made on demand), 2 blocking, 1 timer.

## Census (run.census + sched-invariant, /O2, stall probe on)

Before: sched-p01's phase-1 "after" runs (its notes' table). After: this branch, final build, quiet runs (`cpu_load` 0 s
saturated) unless marked. Ranges over still, turn and walk.

| Set | Phase | I-1 p95 | over % | main ready % | render % | submit % | CS pool cores | updates/s |
|---|---|---|---|---|---|---|---|---|
| uncapped 16 | p1 | 19-21 | 8.4-11.3 | 0.1-1.5 | 0.0-0.8 | 0.0-0.5 | ~1.1 (21 thr) | 259-350 |
| uncapped 16 | p2 | 25-26 | 17-22 | 0.4-2.9 | 0.0-0.6 | 0.0-0.6 | 2.7-2.9 (17 thr) | 271-339 |
| uncapped 6 | p1 | 15-16 | 56-64 | 4.3-11.3 | 0.3-0.9 | 0.0-0.6 | | 207-309 |
| uncapped 6 | p2 | 18 | 71-79 | 1.4-3.6 | 0.0-0.4 | 0.0-0.3 | 1.1-1.2 (7) | 212-305 |
| uncapped 4 | p1 | 16-17 | 84-90 | 11.2-15.4 | 0.6-1.2 | 0.0-0.9 | | 156-223 |
| uncapped 4 | p2 | 15-16 | 91-93 | 2.6-3.7 | 0.0-0.8 | 1.2-2.9 | 0.65 (5) | 187-300 |
| cap 60, 4 CPUs | p1 | 14-15 | 45-55 | 13.5-18.4 | 0.2-0.9 | 0.7-2.3 | | 60 |
| cap 60, 4 CPUs | p2 | 14 | 51 | 6.2-8.6 | 0.1-0.5 | 1.8-2.4 | 0.5 (5) | 60 |
| guest | p1 | 17-19 | 5.1-8.5 | 0.0-1.0 | - | 0.0-1.0 | | 166-171 |
| guest | p2 | 18-20 | 8.2-11.5 | 0.6-1.5 | - | 0.7-1.2 | 1.9-2.1 (17) | 167-171 |
| d3d11 | p1 | 7-8 | 0.9-1.5 | 0.0-0.4 | - | - | | |
| d3d11 | p2 | 7-8 | 0.9-1.5 | 0.0-0.1 | - | - | 0 | |

Renders 166-175 a second in every native run, as before. I-3 fails in these runs only because the main checkout's
`thread-roles.json` does not have this branch's rows yet.

Reading:
- The main thread waits much less for a CPU at 4 and 6 CPUs (cap 60 on 4 CPUs: 6-9% ready, was 13-18%; uncapped 4: 3-4%,
  was 11-15%), and updates at 4 CPUs uncapped rose (187-300 against 156-223).
- I-1 is worse, mostly on 16 CPUs uncapped: oneTBB workers search for work (pauses, then 100 `SwitchToThread` yields) every
  time an enqueue wakes them, and the census sees them runnable. The first build (all arenas W wide, default leave) cost 7.4
  cores of workers uncapped; the fast leave policy took it to 4.0, narrow job arenas and sized loop arenas to 2.7-2.9
  against the executor's 1.1 (whose idle workers block on a semaphore). What wakes them is thousands of small DCLF jobs a
  second.
- Q-4: external enqueues: about 7,000 a second uncapped in the first build, p50 under 1 us, p99 under 8 us, max 1-2 ms once
  in a run; in the final build 31 in 10 s (most enqueues now come from jobs and loops), p99 under 64 us. Under the 0.1 ms
  limit: no launcher thread.

## Runs

All /O2 (Dev-Fast with `SC_DEVFAST_OPTS=OFF`), stage `sched-p2`, final build unless noted.

| Config | Label | Result |
|---|---|---|
| native-vulkan+quick | sched-p2-nvq1 (first build), sched-p2-p-native-vulkan-quick | passed |
| native-d3d12-quick | sched-p2-p-native-d3d12-quick | passed |
| guest+quick | sched-p2-p-guest-quick | passed |
| d3d11+quick | sched-p2-p-d3d11-quick | passed |
| perf-taa (default mode), native-perf-taa, guest-perf-taa, native-d3d12-perf-taa | sched-p2-p-* | passed: 141, 146-148, 143, 84-85 fps |
| native-vulkan+cadence-drop-cells | sched-p2-p-native-vulkan-cadence-drop-cells | passed |
| native-vulkan+menu-scenes | sched-p2-p-native-vulkan-menu-scenes | passed |
| native-vulkan+graph-switches | sched-p2-p-native-vulkan-graph-switches | passed (11 s busy: other games) |
| native-vulkan+land-cocs | sched-p2-p-native-vulkan-land-cocs | passed; shots looked at: no reference |
| census set | sched-p2-c-unc16b, -c-unc6, -c-unc4b, -c-cap60a4, -c-guest, -c-d3d11 | I-1 fails (see above), I-3 on roles |

Perf against org_integration: guest 143 fps (director's base 142.6, sched-p5 144.5), native 146-148 (s7 base 143-144).
Native D3D12 84-85 fps against 88.7 on a build from 2026-11-28; the director's `dir` stage did not reach the measured window
in this config, so there is no same-day base: open item.

Tests: OMS `ORGTbbSchedulerTests` and `ORGSchedulerTaskServiceTests` (standalone `tests/Async` build) pass, ten times in a row,
also with 2 CPUs (`TestParallelFor`'s "several threads" check needs 2). ORG's unit tests were not built: the ORG change is the
command-list pool's acquisition loop (every native run exercises it) and an interface removal the CS build checks.

## The surface phases 3 and 4 use

- Phase 3: `DispatchFrameCritical(scope, name, task)` from the dispatch hook with one process-lifetime scope (a stalled list's
  task dispatches itself again); `Desc::onThreadStart(ThreadRole::Worker, index)` runs once on each worker before its first
  job, for Skyrim's per-thread state; jobs are isolated, so a worker waiting inside a job never picks up another job. The
  frame-job arena is `FrameJobs()` wide; phase 3 may want its own arena of 6 for Skyrim's lists (they ask for 6).
- Phase 4: `Dispatch(scope, Executor::Background, ...)` for long jobs (compiles, saves, encodes), `BackgroundLimit()` at once;
  `ScheduleAfter(scope, delay, ...)` for periodic ticks; `Executor::Streaming` for jobs that block on files or locks.

## Decisions (decided by the agent, to confirm)

- **The mode reaches the scheduler through `Engine::GraphMode()` at first use**, H = 2 in graph mode, else 1.
- **d3d11 counts H = 1** as the plan says, although DXVK's `dxvk-cs` runs there too.
- **Narrow job arenas** (frame `max(2, W/4)`, Preparation `max(2, W/2)`) and **sized ParallelFor arenas**, departing from the
  plan's three W-wide arenas: oneTBB calls in every slot of an idle arena on each enqueue, and the census measured the cost.
- **oneTBB's `leave_policy::fast` through an overlay port** with the parallel-phase preview macro (a preview API).
- **Q-2 by routing**: Background jobs dispatched while wide go to a W-wide arena; jobs already queued keep the narrow one.
- **A blocking-lane thread's ParallelFor runs at normal priority**; a frame or outside thread's at high.
- **The timer thread runs above normal**: it only enqueues.
- **ORG task priorities map as before**: FrameCritical -> frame jobs; Streaming and Background -> Preparation.
- **The command-list pool's acquisition makes its lists itself** when the reset is only queued.
- **Worker names use SetThreadDescription in OMS**, not `org::NameCurrentThread` (the CPU-only target does not link ORG).
- **Pointer bumps**: `9dc79b441` carries an OMS bump with its CS change (the rest are separate).

## Open items

- I-1 on 16 CPUs uncapped (17-22% over P, p95 25-26) and the workers' 2.7-2.9 cores: the remaining cost is oneTBB's search
  on each wake (`stealing_loop_backoff`: 2 x slots pauses, then 100 yields; not configurable). Next steps by evidence:
  coalesce DCLF's per-batch cull and small preparation jobs into fewer enqueues, or narrow the job arenas further.
- Native D3D12 perf-taa against a same-day base.
- The frame values chain's render-side waits do not help yet (target architecture, "a thread that waits helps").

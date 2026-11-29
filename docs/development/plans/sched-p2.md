# sched-p2: phase 2, the OMS scheduler on oneTBB (2026-11-29)

Lead `sched-p2`, branch `sched/p2` (CS, OMS and ORG), worktree `org-port-worktrees/sched-p2`, from org_integration bdde22aed.
Plan: [cpu-scheduling.md](cpu-scheduling.md), phase 2 (and the director's review, decision 283).

## What was built

`org::async::TbbScheduler` (OMS `include/ORGModuleServices/Async/TbbScheduler.h`, `src/Async/TbbScheduler.cpp`) replaces
`org::async::Executor` behind `GraphScheduler`. CS keeps its names (`RenderGraph::Frame::Executor` is now an alias of
`TbbScheduler`, `SharedExecutor()`), so the ~40 DCLF call sites did not change.

- **Workers.** `tbb::global_control::max_allowed_parallelism = W + 1`, W = P - H, P = `tbb::info::default_concurrency()`
  (the process's affinity when oneTBB starts), at least 1. H comes from CS at the scheduler's first use:
  `RenderGraph::Engine::GraphMode() ? 2 : 1` (native: main + render; guest: main + `dxvk-cs`; d3d11: main). GraphMode is
  read from the environment GraphicsAPI sets at plugin load, before the first `SharedExecutor()`. The log line
  `[Scheduler] oneTBB: N workers (H hot threads), ...` shows what was used.
- **Arenas.** frame (`priority::high`, W worker slots + 4 slots reserved for threads that enter it), normal
  (`priority::normal`, W), background (`priority::low`, W slots; an admission queue in OMS lets at most B = max(1, W / 4)
  run, all W while widened). Observers on each arena: a worker entering frame or normal runs at normal priority, entering
  background below normal, leaving restores normal. Each worker is named `CS task worker N` at its first entry.
- **Domains.** Coordinator {0,0} and Scene {0,2}: strands in the frame arena (a FIFO queue per strand; the first push of an
  idle strand enqueues one drain that runs the queued jobs one at a time in push order). Preparation {0,1}: the normal
  arena. Streaming {0,3}: the blocking lane, 2 threads `CS blocking worker N` at the lowest priority, FIFO, outside W.
  Background {0,4}: new, the background arena (no users yet: phase 4). `DispatchFrameCritical`: the frame arena.
- **Jobs** run inside `this_task_arena::isolate`, so a job that waits in its own ParallelFor takes only that loop's chunks,
  never another job (which could be long, or wait on the first).
- **ParallelFor** is `tbb::parallel_for(blocked_range(0, chunks, 1), simple_partitioner)` in the caller's arena, isolated:
  one body call per chunk `[k*grain, min(count,(k+1)*grain))`, exact as before. A thread outside every arena enters the
  frame arena with `execute` (a blocking-lane thread the normal arena); the caller runs chunks. A throwing chunk does not
  cancel the others; the first exception is rethrown (as before).
- **Delayed jobs**: one timer thread (`CS scheduler timer`, above normal; it only hands due jobs on). A cancelled scope's
  timers are dropped at once, as before.
- **External enqueues** (from a thread in no arena: serving, main, render, timer, blocking threads) carry a Tracy zone
  `OMS.Scheduler.ExternalEnqueue` and go into a log2 histogram in `Statistics::externalEnqueues`. `CS_SCHED_STATS=1` logs
  p50 / p99 / max every 10 s from a delayed job (no thread), for Q-4.
- Scopes, cancellation, `Wait` (which includes delayed work), the exception rules and the statistics stay as they were,
  minus the boost fields.
- oneTBB's `this_task_arena::current_thread_index()` cannot tell "outside every arena": a thread that enqueues gets an
  implicit arena of its own. The scheduler keeps its own `thread_local` arena pointer (set by the observers for workers and
  around `execute` for entering threads).

**ORG** (`sched/p2`): `CommandListPool::AcquireBatch`'s 20 ms timed wait for a queued reset is gone. The reset has a state
(idle, queued, running). An acquisition that finds a queued reset takes it over (the queued task then does nothing) and makes
the shortfall itself; one that finds a running reset waits for it (it is making lists now, on a worker). Diagnostic
`resetWaitTimeouts` became `resetsTakenOver`. `ITaskService::RaiseWorkersForWait` is deleted.

**CS**: `Lanes.cpp` makes the scheduler; DCLF's CPU-pipeline culls index their cull arenas by the frame-arena slot
(`TbbScheduler::CurrentArenaSlot()`, `FrameArenaSlots()` arenas) instead of a thread counter; `FrameDriver` widens the
background arena while no world frame renders (main menu, loading menu, no world loaded; Q-2); DCLF's scene graph has the
fifth domain in its dispatch table.

## What was deleted

`Executor.h/.cpp` (21 threads on 16 CPUs: coordinator, 14 preparation, serial lane, 2 blocking, 3 frame-critical),
`WorkerBoost`, `WaitBoost`/`BoostWorkersForWait`, the frame-critical raise, `frameCriticalWorkers` and
`FrameCriticalWorkers()`, `ThreadPriority`/`ThreadStart` callbacks, `ExecutorTaskService` (now `SchedulerTaskService`),
`ITaskService::RaiseWorkersForWait`, the command-list pool's 20 ms wait. No switch brings the executor back.
Threads now (16 CPUs, native): W = 14 TBB workers (created on demand), 2 blocking, 1 timer.

## The surface phases 3 and 4 use

- Phase 3 (Skyrim's job lists): `DispatchFrameCritical(scope, name, task)` from the dispatch hook with one process-lifetime
  scope; a stalled list's task dispatches itself again. Per-thread Skyrim state (scrap heap, Havok memory, TLS tags):
  `Desc::onThreadStart(ThreadRole::Worker, index)` runs once on each worker before its first job (CS passes none today;
  phase 3 adds it in `Lanes.cpp`). The Finish hook helps by running the list's jobs itself; it needs nothing from the
  scheduler. Jobs are isolated, so a worker waiting inside a job never picks up an unrelated job.
- Phase 4 (CS threads as tasks): `Dispatch(scope, Executor::Background, ...)` for long jobs (compiles, saves, encodes),
  bounded by `BackgroundLimit()`; `ScheduleAfter(scope, delay, ...)` for periodic ticks (texture streaming, shader store
  save); `Executor::Streaming` for jobs that block on files or locks. `SetBackgroundWide` is already driven per frame.

## Decisions (decided by the agent, to confirm)

- **The mode reaches the scheduler through `Engine::GraphMode()` at first use**, H = 2 in graph mode, else 1. One line, no
  new state; GraphMode is already fixed at plugin load.
- **d3d11 counts H = 1** as the plan says, although DXVK's `dxvk-cs` also runs there; to revisit with the census.
- **The normal arena gets all W workers** (the plan's table). oneTBB does not preempt: while W long preparation jobs run
  (cold program builds), frame jobs wait for one to end. The census and perf runs decide; capping normal at W - 1 is the
  fallback.
- **Q-2 is an admission limit in OMS, not an arena concurrency**: a task_arena's concurrency cannot change while it has
  work, so the background arena has W slots and OMS admits B or W jobs at once.
- **A blocking-lane thread's ParallelFor enters the normal arena**, not the frame arena: its work is not frame work.
- **Four frame-arena slots are reserved for entering threads** (render, main, submission and one more); a fifth waits for a
  slot (oneTBB runs its loop on another thread meanwhile).
- **The timer thread runs above normal**: it only enqueues, and a late timer delays every delayed job.
- **ORG task priorities map as before**: FrameCritical -> frame arena; Streaming and Background -> Preparation. ORG's
  "Background" (ownership retirement, upload instances) is short and frees memory; the low arena could starve it uncapped.
- **The command-list pool's acquisition makes its lists itself** when the reset is only queued, instead of waiting up to
  20 ms for a worker.
- **Baseline: the plan's census runs** (sched-plan, 2026-11-29, same machine, /O2, org_integration 1ed7dbe07 + census
  config); this branch's first build overlapped the edits, so no fresh baseline was built.

## Runs

(filled below)

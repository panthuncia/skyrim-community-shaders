# sched-p6: one shared budget, prompt sleep, launch-time affinity (2026-11-29)

Lead `sched-p6`, branch `sched/p6` (CS, and OMS `sched/p6`), worktree `org-port-worktrees/sched-p6`, from org_integration
5d3b25bcd (phases 0-5 and phase 3 step two), stage `sched-p6` (/O2: the Dev-Fast preset with `SC_DEVFAST_OPTS=OFF`, in
`build/Opt`). Plan: [cpu-scheduling.md](cpu-scheduling.md); the brief's goals are decision 290's follow-ups (K was a fixed
share), decision 287's open item (idle oneTBB workers searching), decision 289's (one worker), cs-test's late affinity, and
the phase 6 scope.

## Commits

- OMS `sched/p6`: 67b8274 `feat(async): job queues with runners, hosts share`.
- CS `sched/p6`: 37e4f2535 `feat(cs-test): set CPU affinity at launch`; f4046a6ed `feat(sched): hosts share work, workers sleep
  sooner` (OMS bump, the tbb port patch, Lanes.cpp, the switch text); then these notes. Nothing pushed. ORG unchanged.

## What was built

### 1. One budget: host threads take Preparation jobs

Decision 290 left Skyrim's lists on K = clamp(W/2, 2, 6) `CS host worker` threads and CS's tasks on max(2, W - K) oneTBB
workers: a fixed split, so CS work waited while host threads idled between lists. The engine's fixed-size per-thread
tables still forbid oneTBB workers from running Skyrim jobs (sched-p3b.md), so the sharing goes the other way: **the host
threads take CS work when no Skyrim job waits**.

- A host thread runs host jobs first, in push order. While none wait it takes a **Preparation** job when no worker is free
  for it (every worker busy, or its runner not yet started by a worker) or the class is at its limit. One host thread
  (`Desc::hostThreadsKeptFree`) never takes Preparation work, so a Skyrim list always finds one at once.
- Only Preparation: frame-critical jobs index DCLF's cull arenas by their runner slot, and Background jobs (compiles) can run
  for seconds. Preparation jobs ran 9-20 us on average in the world (the census statistics, below), so a host thread
  returns to the lists quickly.
- A Background compile that waits for a Preparation stage build can no longer starve it with every worker held: a host
  thread runs the stage (decision 289's one-worker case; unit test `TestHostsTakePreparation`).

K and the worker count stay as decision 290 sized them (K + workers = W where W allows), with the underflow fixed (below):
the total is the budget, and the host threads' idle time is now CS's.

**The other direction** (Skyrim jobs waiting while a oneTBB worker idles) cannot be served: workers may not run them. The
statistics measure it (below). A larger K at low core counts needs either more threads than CPUs or frame jobs on host
threads; left open.

### 2. Prompt sleep: runners, and 10 yields

oneTBB calls in every slot of an arena that gets work while idle, and each worker called in searches (pauses, then 100
`SwitchToThread` yields) before it sleeps. The census counts a yielding thread as runnable. The statistics found about
10,000 Preparation jobs a second of 18-20 us each at 16 CPUs uncapped, 10,000 frame-critical jobs and 18,000-25,000 strand jobs:
each burst woke a whole arena.

- **Runners** (OMS `TbbScheduler`): each job class (frame-critical, Preparation, Background) has one FIFO queue and as many
  one-slot arenas as jobs it runs at once. A dispatch starts a runner only when the waiting jobs outnumber the runners
  about to take one; a runner runs one job and enqueues itself again while more wait, else ends. A job wakes at most one
  worker. The one FIFO keeps dispatch order, which oneTBB's own queue does not (the frame values chain's jobs wait for the
  one before them; with a FIFO that one has always started). `CurrentArenaSlot()` in a job is its runner's index.
- **10 yields, not 100** (`cmake/ports/tbb/worker-yields.patch`, port-version 2): an idle worker (oneTBB's outermost
  waiter) yields 10 times before it leaves its arena to sleep. Threads waiting inside a loop keep oneTBB's 1,000. The
  scheduler keeps workers on queued work itself, so a worker that finds nothing has nothing coming.

### 3. cs-test: affinity at launch, and the check

`run.affinity` started the game on every CPU and limited it at the first poll; the scheduler sizes itself at Main's init,
sometimes earlier, and the base's 6-CPU run had 8 workers and 6 host threads (`[Scheduler] oneTBB: 8 workers`), its census
not a 6-CPU one. Now the loader starts suspended, is limited, then resumed; the game inherits the mask before any of its code
runs. The `[Scheduler]` line now starts with the CPU count (`oneTBB: 6 CPUs, ...`), and every passed run fails when it
differs from the affinity (or the machine's CPUs). The census also records per thread the samples in which it was runnable
while I-1 was over the CPUs; the report shows it per role ("runnable when over").

### 4. Low core counts

Lanes.cpp sized the workers as `max(2, free - K)` in unsigned arithmetic: at 3 CPUs in graph mode (free 1, K 2) that is 2^32 - 1
workers and a oneTBB limit of 0. Now workers = free - K when that leaves 2, else 2. The one-worker starvation (a compile
holding the only worker while it waits for a Preparation stage) is gone by design (part 1), and the frame values chain no
longer needs two workers to avoid running a later job before an earlier one (part 2's FIFO), though two stay the floor.

### 5. Statistics (`CS_SCHED_STATS=1`)

Every 10 s: worker and host busy time, Preparation jobs on host threads, per class runs, mean run and wait times and runners
started, and from a 1 ms sample on the timer thread how often (a) host jobs waited beside an idle worker, (b) frame-critical
or Preparation jobs waited beside an idle worker, (c) Preparation jobs waited beside an idle host thread that may take them.

## Evidence

All runs AE 1.6.1170, /O2, `native-vulkan+sched-census+sched-invariant`, quiet (`cpu_load` 0 s saturated) unless marked.
"Base" is org_integration 5d3b25bcd built the same way and run the same hour (`base-*`); its 6-CPU run was mis-sized by the
late affinity (8 workers, 6 host threads), so decision 290's 6-CPU numbers (p3b) stand beside it. "After" is the final build
(`f-*`, statistics off). Values are still / turn / walk-start.

### Census, before and after

| Set | Build | updates/s | I-1 p95 | over % | ready % main / render / submit | oneTBB workers cores | host threads cores | game cores |
|---|---|---|---|---|---|---|---|---|
| 16 CPUs uncapped | base | 294 / 273 / 353 | 24 / 24 / 23 | 15.4 / 8.9 / 13.8 | 0 / 0-0.1 / 0-0.6 | 1.94 / 1.80 / 1.98 | 2.27 / 2.23 / 2.28 | 8.22 / 7.88 / 7.76 |
| 16 CPUs uncapped | after | 294 / 266 / 343 | 22 / 20 / 21 | 13.3 / 9.6 / 10.9 | 0-2.4 / 0-0.2 / 0-0.4 | 1.08 / 1.05 / 1.02 | 2.03 / 1.85 / 2.19 | 6.52 / 6.61 / 6.52 |
| 6 CPUs uncapped | p3b (decision 290) | 212 / 210 / 280 | 13 | 31-38 | 0-0.4 / 0-0.7 / 0.8-0.9 | 0.9 | 1.1 | |
| 6 CPUs uncapped | base (mis-sized) | 252 / 230 / 287 | 22 / 19 / 20 | 82.2 / 80.7 / 79.6 | 0.4-1.3 / 0-0.8 / 0.2-1.1 | 1.36 (8 workers) | 1.69 (6) | 5.04 |
| 6 CPUs uncapped | after | 240 / 216 / 273 | 10 / 11 / 11 | 16.9 / 20.0 / 24.3 | 0.3-0.6 / 0.3-1.2 / 0-0.9 | 0.69 / 0.69 / 0.73 | 1.25 / 1.10 / 1.03 | 3.69 / 3.84 / 3.88 |
| 4 CPUs uncapped | base | 208 / 187 / 254 | 12 | 85.9 / 78.9 / 85.5 | 0-1.1 / 0.1-0.5 / 0.8-1.1 | 0.70 / 0.64 / 0.65 | 1.07 / 1.00 / 0.93 | 3.64 / 3.58 / 3.64 |
| 4 CPUs uncapped | after | 193 / 177 / 218 | 12 / 13 / 12 | 74.9 / 74.9 / 73.8 | 0-0.8 / 0-0.3 / 0-1.8 | 0.56 / 0.52 / 0.59 | 1.08 / 1.02 / 0.88 | 3.38 / 3.50 / 3.46 |
| cap 60, 4 CPUs | base | 60 | 11 | 42.6 / 44.9 / 45.5 | 0.6-0.7 / 0-0.2 / 1.1-2.3 | 0.47 | 0.35-0.47 | 2.06-2.14 |
| cap 60, 4 CPUs | after | 60 | 10 / 9 / 10 | 25.0 / 27.6 / 28.9 | 0.1-0.2 / 0.1-0.8 / 0.9-1.3 | 0.33-0.35 | 0.38-0.47 | 1.89-2.10 |

With the statistics on (`fs-*`, the timer thread sampling every millisecond): 16 CPUs 282 / 253 / 329 updates, over 10.3 /
10.9 / 13.6%; 6 CPUs 242 / 229 / 295, 17.3 / 18.3 / 22.6%; 4 CPUs 207 / 188 / 243, 78.8 / 74.4 / 80.1%. Updates at 4 CPUs
uncapped vary by about 10% between single runs of one build (`f-unc4` 193 / 177 / 218, `fs-unc4` 207 / 188 / 243, the
yields-10 experiment 205 / 183 / 241); the walk segment sits 4-14% under the base's 254 in every run of the branch (open item).

Reading:
- **16 CPUs**: the oneTBB workers use 0.9 fewer cores (1.9 to 1.0) and the game 1.3-1.7 fewer, at the same update rates. I-1
  still fails; the attribution (next table) says why: in the samples over 16 CPUs about 15 of CBPC's 18-20 threads are
  runnable, CS's own threads (main, render and submission included) about 6.
- **6 CPUs**: sized right now; the share over 6 CPUs is 17-24% against p3b's 31-38%, with more updates (240 / 216 / 273 against
  212 / 210 / 280).
- **4 CPUs**: 74-75% over (base 79-86%). CS's own runnable threads in over samples are about 4.8 for 4 CPUs: the floors (two
  host threads, two workers) beside the main, render and submission threads; CBPC adds about 3.3.
- **Cap 60 on 4 CPUs**: over-subscription 25-29% against 43-46%; the main thread is ready 0.1-0.2% (base 0.6-0.7).

### Who is runnable when I-1 is over ("runnable when over": mean threads per over sample, still segment)

| Role | 16 CPUs (`f-unc16`) | 4 CPUs (`f-unc4`) |
|---|---|---|
| plugin: cbp (CBPC) | 14.75 | 3.28 |
| CS host worker | 2.65 | 1.44 |
| CS task worker (oneTBB) | 1.10 | 1.55 |
| Skyrim main thread | 0.95 | 0.60 |
| ORG submission thread | 0.80 | 0.67 |
| CS native render thread | 0.40 | 0.38 |
| NVIDIA driver (nvoglv) | 0.35 | 0.14 |
| ORG async-epoch host thread | 0.10 | 0.15 |

At 16 CPUs CS's threads alone stay well under the CPUs; what is left of I-1 there is CBPC (third party: reported, not changed;
it sizes its pool from the CPUs it sees, 18-20 threads on 16, 6-7 on 4).

### Neither side idle while the other has work (`CS_SCHED_STATS`, `fs-*`, 8 ten-second windows in the world)

| | 16 CPUs | 6 CPUs | 4 CPUs |
|---|---|---|---|
| oneTBB workers in jobs, cores (census cores) | 0.87 (1.05-1.21) | 0.65 (0.65-0.74) | 0.71 (0.54-0.57) |
| host threads in Skyrim jobs / in Preparation jobs, cores | 2.39 / 0.04 | 1.41 / 0.03 | 1.50 / 0.05 |
| Preparation jobs on host threads a second | 2,167 | 1,659 | 3,433 |
| Preparation jobs waited beside an idle host thread that may take them (share of samples) | 3.6% | 3.5% | 8.4% |
| Frame-critical or Preparation jobs waited beside an idle worker | 5.3% | 8.3% | 33.6% |
| Skyrim jobs waited beside an idle worker (workers may not take them) | 33.4% | 46.3% | 55.8% |
| mean wait: Preparation / frame-critical / Skyrim job (us) | 10 / 10 / 14 | 46-95 / 41-95 / 74-85 | 200-620 / 270-390 / 112-124 |

- **CS work beside idle host threads**: host threads now run 1,650-3,400 Preparation jobs a second. A Preparation job still
  sees an idle host thread in 3.5-8.4% of samples: a job handed to a free worker waits for its wake (10 us at 16 CPUs), and the
  kept-free host thread does not count. In the base no host thread ever took CS work.
- **CS work beside an idle worker**: wake latency at 16 CPUs (10 us waits); at 4 CPUs the "idle" worker is runnable but waiting
  for a CPU (the census has the workers ready 36% of the time): contention, not idling.
- **Skyrim jobs beside an idle worker**: a worker is often between jobs while a list task waits; the waits are 14 us at 16 CPUs,
  75-120 us at 4-6 CPUs (contention again). Workers cannot take these (the engine's per-thread tables); see the open items.
- The old wake pattern's cost: at 16 CPUs about 9,000 Preparation and 9,000 frame-critical jobs a second, 20 us and 300 us
  long, and 18,000 strand jobs. With runners 77-86% of Preparation jobs start a runner (the jobs are sparse), each waking one
  worker where the arena woke four.

### Yields before sleep (experiment builds, one run each, uncapped)

| Worker yields | 16 CPUs: oneTBB cores | 16 CPUs: updates/s | 4 CPUs: over % | 4 CPUs: submission ready % | 4 CPUs: updates/s |
|---|---|---|---|---|---|
| 100 (oneTBB's; runners only) | 1.59 / 1.79 / 1.73 | 295 / 284 / 357 | 79 / 81 / 81 | 10.9 / 5.3 / 4.6 | 150 / 183 / 220 |
| 10 | 1.03 / 1.06 / 1.22 | 312 / 281 / 364 | 76 / 77 / 78 | 1.2 / 1.3 / 1.5 | 205 / 183 / 241 |
| 0 | 0.99 / 0.96 / 1.10 | 288 / 264 / 339 | 66 / 72 / 71 | 0.4 / 0.8 / 0.7 | 196 / 183 / 237 |

With 100 yields the workers' searching kept ORG's submission thread waiting for a CPU at 4 CPUs (5-11% ready). 10 and 0 are
close; 10 kept the better update rates at 16 CPUs. Host threads taking Preparation jobs ahead of a free worker was also tried
(with 10 yields): no gain at 16 CPUs (over 16.6 / 12.9 / 12.2%) and none clear at 4, so workers come first.

### Runs (final build unless noted)

| Config | Label | Result |
|---|---|---|
| native-vulkan+quick | q-nvk | passed |
| guest+quick | q-guest | passed |
| d3d11+quick | q-d3d11 | passed |
| native-d3d12-quick | q-d3d12 | passed |
| native-vulkan+stall-walk | walk-nvk | passed; 88,222 rounds, 30.6M jobs, every round matched |
| native-vulkan+quick, 3 CPUs | q-nvk-a3, q-nvk-a3b | the first failed its reference shot (the camera stood inside the scene: the view flat grey and tilted); the rerun passed |
| native-vulkan+quick, 2 CPUs | q-nvk-a2 | passed |
| d3d11+quick, 2 CPUs | q-d3d11-a2 | passed |
| SE 1.5.97 d3d11+quick (sched-p3.md's recipe, stage `sched-p6-se`) | se-d3d11-quick | passed; 2,716 rounds, 207,405 jobs, every round matched; 1 JobThread |
| census set, base | base-unc16, -unc6, -unc4, -cap60a4 | I-1 fails (as in decision 290) |
| census set, first build (runners, 100 yields, statistics on) | p6a-* | I-1 fails |
| experiments | e1-*, e2-*, e3-*, e4-* | above; `e2b-unc16` void (my own build ran: 4.2 s saturated) |
| census set, final | f-unc16, -unc6, -unc4, -cap60a4; fs-unc16, -unc6, -unc4 | I-1 fails at every size (limits are phase 7's); I-3 passes |

Every run kept step one's counting: no mismatch, no stale state that ran, no re-enqueue past its bound; the census runs' frame-job
checks (17,097-22,523 a run) all equal. The base was not run at 3 or 2 CPUs: its worker count underflowed there. OMS
`ORGTbbSchedulerTests` (with the new `TestDispatchOrder` and `TestHostsTakePreparation`) and `ORGSchedulerTaskServiceTests` pass
ten times in a row, also on 2 CPUs. cs-test's pytest suite passes (159).

### Phase 6 scope (serving thread, tasklets, Havok)

From the final census (every segment, 16 and 4 CPUs uncapped, cap 60 on 4):

| Thread | cores | ready (max over segments) |
|---|---|---|
| Skyrim JobListManager serving thread | 0.00-0.04 | 0.4-1.8% (4.0% once, 16 CPUs still) |
| Skyrim tasklet workers (6) | 0.00-0.01 | 0.1-0.4% |
| Skyrim IOManager task thread | 0.06-0.09 | up to 2.7% (4 CPUs, turn) |
| Havok worker (`iNumThreads:HAVOK` 1; an unnamed BSThread at the generic entry AE 0x140cca100) | 0.04 | not reported |

None is contended. **Phase 6 is not needed** by this evidence and was not implemented.

## Decisions (decided by the agent, to confirm)

- **Host threads take CS work; oneTBB workers never take Skyrim's** (goal 1). Workers cannot hold the engine's per-thread
  state; host threads can run anything CS runs. They take Preparation jobs only, and only when no worker is free, the class is
  at its limit, or the job's runner has not started; one host thread is kept free for the lists.
- **K and the worker count unchanged** (K = clamp(W/2, 2, 6), workers = W - K, at least 2), the underflow fixed. With sharing
  K no longer idles CPUs; a larger K at low core counts would add threads beyond the CPUs.
- **Workers first, host threads second** for Preparation jobs (host-first gained nothing in the experiment and puts the lists
  behind CS jobs more often).
- **Runners in one-slot arenas, one FIFO per class**, replacing one arena per class (goal 2). The class widths stay (frame
  max(2, W/4), Preparation max(2, W/2), Background W/4 or W). The FIFO also makes dispatch order exact.
- **oneTBB patched: an idle worker yields 10 times, not 100** (`worker-yields.patch`), by the experiment table. Threads waiting
  inside a loop keep oneTBB's 1,000.
- **The census reports who is runnable when I-1 is over**, so the 16-CPU failure is attributed (CBPC), not assumed.
- **cs-test sets affinity at launch** (suspended start, inherited by the game) and fails a passed run whose `[Scheduler]` CPU
  count differs from the affinity or the machine; the post-start limit is gone.
- **The statistics' 1 ms occupancy sample runs on the timer thread**, only with `CS_SCHED_STATS=1`.
- **Phase 6 not implemented**: nothing it covers is contended.
- **The SE profile's `*TerrainHelper.esp`** was added for the SE run and removed after, as sched-p3 did.

## Open items

- **I-1 at 16 CPUs** fails on CBPC alone (14.75 of its threads runnable in over samples). A companion-mod note: CBPC sizes its
  pool from the CPU count and wakes all of it per update.
- **I-1 at 4 CPUs**: CS's own threads reach about 4.8 runnable in over samples because of the floors (two host threads, two
  workers) beside the main, render and submission threads. Going under needs the main thread to help (some jobs branch on it,
  sched-p3b.md) or a floor of one worker (the frame values chain that needed two is now ordered by the FIFO; untested).
- **Skyrim jobs wait beside idle workers** at 4-6 CPUs (46-56% of samples, 75-120 us waits): a larger K there would help the
  lists but adds threads beyond the CPUs. Phase 7's real 4- and 6-core machines should decide.
- **Updates at 4 CPUs uncapped, walk segment**: 218-243 against the base's 254, one sample each; still and turn are within the
  run-to-run spread. Not attributed; more samples, or the kept-free count at K = 2, would settle it.
- The 3-CPU quick run's one failed reference shot (camera inside the scene) did not repeat.
- Phase 4's items (the shader file watcher's loop, BasicRHI's Streamline prewarm `std::async`) are untouched.

## Proposed decision-log line

291. **One budget for Skyrim's lists and CS's tasks; idle workers sleep sooner; cs-test affinity at launch** ([sched-p6.md](sched-p6.md)).
     Host threads take Preparation jobs when no worker is free (one kept free for the lists), so the fixed K no longer idles
     CPUs and a compile waiting for a stage cannot starve it (decision 289's one-worker case). Each job class has one FIFO and
     one-slot runner arenas, so a job wakes at most one oneTBB worker (an idle arena called in all its slots) and dispatch order
     is exact; oneTBB is patched so an idle worker yields 10 times, not 100, before it sleeps. The worker count no longer
     underflows at 3 CPUs or fewer. cs-test starts the game on its affinity and checks the `[Scheduler]` line's CPU count; the
     census attributes over-subscribed samples by role. 16 CPUs uncapped: oneTBB workers 1.9 to 1.0 cores, the game 1.3-1.7
     cores less at the same update rates; I-1 still fails there on CBPC alone (about 15 of its threads runnable in over samples,
     CS's about 6). 6 CPUs: 17-24% over (p3b 31-38%), more updates. 4 CPUs: 74-75% over (base 79-86%); cap 60 on 4 CPUs 25-29%
     (43-46%). Phase 6 not needed: serving thread, tasklets and Havok uncontended.

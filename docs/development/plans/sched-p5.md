# sched-p5: waiting threads that poll or wait on the CPU (cpu-scheduling.md phase 5)

Leads `sched-p5` (the code) and `sched-p5b` (tests, Q-7, notes), branch `sched/p5` (from org_integration bdde22aed, then
org_integration 9c86d2276 merged in), worktree `org-port-worktrees/sched-p5`, stage `sched-p5`. ORG commits on its branch
`sched/p5` (ORG `sched/p01` merged in); OMS at org_integration's pointer (db807a7), unchanged.

## Changes

### 1. The copy-queue uploader's completion poll is a timeline wait

`CopyQueueUploadService::SubmitterMain` slept on a condition variable with a 1 ms timeout while batches were in flight, so it
woke about 1,000 times a second to read the timeline. It now sleeps in an `rhi::CompletionWait` (BasicRHI's wakeable
wait-any, the one the graph host's async thread uses): on the oldest in-flight batch's value, and on a wake that producers
and `Cleanup` give (`Wake()`, which signals only while the thread sleeps). No timeout, no poll.

Functions changed: `Initialize` (the wait is made once, before the thread; kept until the service goes, since a producer that
passed `Initialized()` may still wake it), `SubmitterMain`, `WaitIdle` (its own mutex and condition variable), `Cleanup`, the
producers' wake calls (`QueueBufferUpload`, `QueueBufferUploadRanges`, `QueueBufferCopyRanges`, `QueueTextureZeroFill`,
`QueueTextureFill`, `QueueSignal`, `QueueWait`), new `Wake` and `NotifyIdle`.

Left as it is: the uploader's wait for a wait entry's points before it submits (`RecordAndSubmit`). It is a blocking wait,
not a poll; see open items.

### 2. Guest's copy submitter no longer waits on the CPU

Guest took the uploader's queue as ORG's copy queue when DXVK had no spare transfer queue (this machine: "copy shared with
upload"). On a shared queue a batch waiting on the GPU holds back the uploader's batches behind it, and the stream may wait for
those (the frame values' signal): the GPU deadlocked that way on 2026-11-01. So both the copy submitter and the uploader's
submission hook waited for every point on the CPU (`WaitForPoints`) first.

Timeline waits in the submission cannot replace that on a shared queue without a cycle. What the census shows instead: guest's
"CS ORG copy submit" thread had 0-1 context switches a second over the whole run (it submitted almost nothing), while the compute
submitter had about 190. So the copy queue is no longer shared: without a spare transfer queue the copy kind aliases the graphics
queue (the existing "neither queue" path), and ORG folds copy passes into DXVK's stream, where they wait on the GPU in stream
order. With a spare queue (`info.copyQueue`), the copy submitter submits with the batch's waits, as before.

Deleted: `WaitForPoints`, `DescribeUnsealed`, the submitter's `a_waitOnCpu`, the hook's CPU wait on the uploader's submissions,
the "shared with upload" case. Queue-scoped uploads (off by default) and late-bound versioned buffers go through the uploader,
which this does not change. Functions changed in `RenderGraphRuntime.cpp`: `ComputeSubmitter::Start`, `Impl::Submit` (the queue
hook), the queue adoption in the device-creation callback. render-graph.md's queue section is updated.

### 3. The resource cleanup queue merged into the runtime's deleter

New `org::runtime::Deleter` (`Render/Runtime/Deleter.h/.cpp`): one process-wide thread ("ORG deleter", below normal, both set
through `org::NameCurrentThread` / `org::SetCurrentThreadPriority` from sched-p01; its row in `thread-roles.json` matches by name) that
destroys what it is handed in order, from a lock-free list. The thread owns the state and ends when the last handle is gone and
nothing is left, so no handle drop joins it (the cleanup queue's old rule, needed because a retired owner's last reference can
drop on the thread itself). `Runtime` and every `ResourceCleanupQueue` hold the same one (`Deleter::Shared()`).

- `ResourceCleanupQueue` keeps its API (`Make`, `Drain`, `Pending`); its nodes are `Deleter::Node`s and its own detached thread
  is gone. `Drain` waits for everything the deleter holds; `Pending` counts it.
- `Runtime::Deleter` (class and thread) is gone. `~Runtime` drains the deleter where it used to join its thread.
- The slow-free and stuck-free logs moved with it.

Threads: one fewer per process (the census groups `org::runtime::ResourceCleanupQueue::Create` and `org::Runtime::Deleter::Deleter`
become "ORG deleter").

### 4. DXVK's compiler threads follow the background budget

`DxvkLoader::Load` sets `dxvk.numCompilerThreads` in `DXVK_CONFIG` before DXVK loads (`LimitCompilerThreads`): B = max(1, W / 4),
at most 8, W = P - 2 (guest's hot threads: main and `dxvk-cs`), P = the CPUs in the process's affinity mask. 16 CPUs: 3 threads
(was 16). It appends to whatever `DXVK_CONFIG` holds (the RenderDoc feature sets it earlier at load) and leaves the count alone
when `DXVK_CONFIG` or the dxvk.conf DXVK reads names it.

With 3 threads DXVK's own split gives one thread that takes every priority and two high-priority-only threads.

### 5. Q-7: the NVIDIA driver thread that "grows with the update rate"

It does not grow with the update rate. It is NVIDIA's shader compiler working in bursts, and the census segments of the
uncapped runs sit inside the biggest burst.

Evidence:

- Stacks (perf-tools `sampler.py` on the hot thread, copy then resume, 1,184 samples over 6 s, baseline build): 97.7% under
  the driver's worker entry (`nvoglv64!DrvValidateVersion` -> `vkGetInstanceProcAddr` frames -> `nvoglv64+0x6c54f`), 61% of it
  in a 30-deep recursion in `nvgpucomp64` (the driver's compiler). No submission, present or fence frames, no CS frames. The
  same in the branch's run (1,461 samples).
- Per second (census jsonl): the thread is at 0.00 cores almost all run and at 0.5-1.0 cores in bursts: a first burst 2-4 s
  after world-ready (the scene's time, weather and menu commands) lasting 5 s at cap 60 and 14-17 s uncapped, then 1-2 s
  bursts at the look turn and at cell loads. Total driver-thread CPU per run: cap 60 16.1 s (11 busy seconds); uncapped
  21.9-25.7 s over four runs (baseline 21.9, 23.2, 25.7; branch 23.8). Updates differ 4.6x, compile CPU 1.4x.
- The sched-census segments count updates: uncapped, "still" lasts 8 s and starts 2 s after the mark, all inside the first
  burst (0.86 cores); at cap 60 it lasts 40 s and averages the burst away (0.06). That is the whole 0.06 -> 0.86.
- It is not pipeline creation by CS: every pipeline came from module identifiers ("7393 pipelines made from them, 0 missed
  the cache and were lowered"), DCLF made 3-6 on-demand water pipelines, and the creating threads show no compile time. It
  is not the pipeline cache save either (guest saves the same cache with no burst: 2.7 s driver CPU over its run).
- What the driver compiles is not visible without its symbols. The likely candidate is NVIDIA's draw-time variants
  (pipelines recompiled for state seen at draw), which would explain why the work follows what is drawn (new weather and
  time, a turn, new cells) and why it comes back every run: the driver's disk cache `%LOCALAPPDATA%\NVIDIA\DXCache` is
  4.1 GB and no file in it has been written since 01:46 today (the GLCache folder since 2026-11-28), so it looks full and
  stops keeping new entries. `__GL_SHADER_DISK_CACHE_PATH` does not move it on Windows (a run with it set left the folder
  empty; cs-test also refuses the name in `env.`, so it was set in the launching shell, which cs-test passes on).

Not CS per-update work, so no fix in CS. Plan:
1. The director or the user raises the NVIDIA shader cache size (control panel, "Shader Cache Size") or clears DXCache once,
   then repeats `native-vulkan+sched-census` uncapped twice: if the second run has no burst, the cause is the full cache, and
   it is a lab-machine condition, not a product one. (Not done here: it is a machine setting.)
2. The census should not attribute a post-load burst to a segment: sched-census could start its "still" mark a fixed time
   after world-ready (about 20 s), not a fixed update count. That is phase 0's tool (sched-p01's area), so it is proposed,
   not changed.
3. Phase 2 counts the driver's worker threads (below normal) outside W, like other drivers' threads; at 4 CPUs a burst
   competes with the background arena, not with the hot threads.

## Census before and after (phase 5's threads)

Before: org_integration's product code from the `dir` stage (built 02:11 from the same product code as bdde22aed; only docs
and tools changed between them), run today right before the branch, and the planning lead's runs from 03:20-03:36 today.
After: the branch before the org_integration merge (stage `sched-p5`, /O2). `native-vulkan+sched-census` with
`saved_settings.Advanced={"Update Rate Cap"=0}`, and `guest+sched-census`; 16 CPUs; the machine quiet (no `cpu_load`
saturation reported). Cells: context switches a second / cores.

| Thread | nv-unc before (dir) | nv-unc after | guest before (plan) | guest after |
|---|---|---|---|---|
| Uploader (`CopyQueueUploadService`), still / turn / walk | 857 / 852 / 780; 0.047 / 0.044 / 0.053 | 1,153 / 1,125 / 1,177; 0.064 / 0.067 / 0.066 | 801 / 777 / 874; 0.063 / 0.069 / 0.064 | 921 / 931 / 1,024; 0.079 / 0.066 / 0.072 |
| Cleanup queue + runtime deleter -> ORG deleter | 672 + 21 / 687 + 57 / 659 + 53; 0.00-0.007 | 1,102 / 1,184 / 1,449; 0.006-0.008 | 774 + 5 / 743 + 16; 0.006 | 738 / 780; 0.005 / 0.012 |
| Guest's copy submitter | - | - | 0-1; 0.000 (thread exists) | thread gone |
| Guest's compute submitter | - | - | 185; 0.011 | 195; 0.012 |
| Game CPU, still | 7.60 cores, runnable p95 25 | 7.42, p95 22 | 4.83, p95 19 | 5.11, p95 19 |

What it shows:
- The uploader no longer polls, but it did not get quieter: it now wakes for each submission and each completion (about 7
  per rendered frame uncapped), where the 1 ms poll capped it at about 1,000 a second and slept while nothing was in flight.
  CPU +0.01-0.02 cores. The poll is gone as planned; the wake count is the work's rate.
- The ORG deleter wakes for posts: 1,100-1,450 a second in this run, 650-720 in the post-merge census (below); the cleanup
  queue and the runtime deleter together did about 700-740. 0.003-0.008 cores. One thread fewer.
- Guest: one thread fewer (the copy submitter), nothing else moved.

DXVK compiler threads (item 4), guest census: 3 `dxvk-shader` threads (1 `-l`, 2 `-h`) instead of 16 (4 `-l`, 6 `-n`, 6 `-h`).

## Cold load, 3 against 16 DXVK compiler threads (item 2 of the round)

Not measured cold. The plan was `__GL_SHADER_DISK_CACHE_PATH` at an empty folder; the NVIDIA Windows driver ignores it (see
Q-7), and emptying the shared DXCache would make every lead's next runs cold, so it was not done.

Warm (driver cache as it is), `guest+sched-census`, one run each, `DXVK_CONFIG="dxvk.numCompilerThreads = 0"` for 16:
- world-ready 34.6 s in both, held frame 33.4 s in both;
- DXVK compiler CPU over the run: 4.2 s (3 threads, peak 1.0 cores in a second) against 5.3 s (16 threads, peak 1.9);
- still segment game CPU 5.11 against 4.89 cores, runnable p95 19 in both.

So warm, 3 threads cost nothing. Cold, the compile is CPU-bound and wall time scales with threads up to the work's
parallelism: with C CPU-seconds of DXVK compiles during a load, 3 threads take about C/3 and 16 about C/14 (two CPUs go to
the main thread and `dxvk-cs`). Phase 2's background arena raised to W during loads (14 here) gives the 16-thread wall time
back during loads and screens, while keeping 3 in the world. A cold first launch is when that matters; measuring C needs a
cold driver cache (open item).

## Runs

/O2 build (Dev-Fast preset with `SC_DEVFAST_OPTS=OFF`), stage `sched-p5` unless marked `dir`.

| Label | Config | Result |
|---|---|---|
| sched-p5-nvq (previous lead) | native-vulkan+quick | passed |
| sched-p5-nv-unc (first) | native-vulkan+sched-census uncapped | passed; void (other leads' builds saturated 12 of 16 CPUs) |
| sched-p5-base-nv-unc (`dir`) | native-vulkan+sched-census uncapped | passed; before |
| sched-p5-nv-unc | native-vulkan+sched-census uncapped | passed; after |
| sched-p5-glc1 | the same, `__GL_SHADER_DISK_CACHE_PATH` set | passed; the driver ignored the variable |
| sched-p5-guest | guest+sched-census | passed; after |
| sched-p5-guest-dxvk16 | guest+sched-census, 16 DXVK compiler threads | passed |
| sched-p5-gq | guest+quick | passed |
| sched-p5-d12q | native-d3d12-quick | passed |
| sched-p5-cocs | native-vulkan+land-cocs | passed; 35 shots looked at (no references): normal exterior and interior frames |
| sched-p5-cadence | native-vulkan+cadence-drop-cells | passed |
| sched-p5-menu | native-vulkan+menu-scenes | passed |
| sched-p5-gfg | guest+fg | passed (16 s of the world with other leads' builds saturating the CPUs) |
| sched-p5-gtaa / sched-p5-base-gtaa (`dir`) | guest-perf-taa, one sample each | 146.9 / 147.0 fps: guest did not slow down with copies on the graphics stream |

After merging org_integration 9c86d2276 (sched-p01) and naming the deleter through ThreadIdentity (restaged, CS 24fb33953 +
ORG 66ec75f):

| Label | Config | Result |
|---|---|---|
| sched-p5-m-nvq | native-vulkan+quick | passed |
| sched-p5-m-gq | guest+quick | passed |
| sched-p5-m-d12q | native-d3d12-quick | passed |
| sched-p5-m-census | native-vulkan+sched-census uncapped (`run.census`) | passed; I-3: 0 CS threads outside the inventory; "ORG deleter" matched its row (below normal: base 9, seen at 10 with a boost), 650-720 switches a second, 0.003-0.008 cores; "ORG copy-queue submitter" 1,100-1,145, 0.05-0.08 cores; driver compile burst again in still/turn (0.98 / 0.89 cores) |

Two runs were lost to tooling: the first census recorder attached to another lead's game (it started before this run held
the lab); `census2.sh` now starts the recorder only once the run's active file exists. A census also cannot pass an
unregistered environment variable (`env.__GL_*`).

## Decisions made by the agent (to confirm)

- Q-7 is closed as "not CS": a driver compile burst measured inside a short segment. One line: the stacks are all in
  `nvgpucomp64` and the CPU does not scale with updates.
- The before for the census is the `dir` stage (org_integration's product code), run the same hour, rather than a fresh
  bdde22aed build: no product code differs.
- Cold-load cost of the DXVK thread count left unmeasured rather than emptying the shared driver cache.

## Open items

- The full NVIDIA disk cache on the lab machine (Q-7 plan step 1): a machine setting for the user or the director.
- sched-census "still" should start a fixed time after world-ready (Q-7 plan step 2, phase 0's tool).
- The uploader wakes per submission and completion (about 1,150 a second native uncapped). If that matters, it can complete
  batches when it next wakes for work and wait on the GPU only when it needs a page or a `WaitIdle` waits: about half the
  wakes. Not done: phase 5 removed the poll; this is a separate cost call.
- The deleter frees one post at a time; posting per frame in one batch would cut its wakes to the frame rate.
- Cold DXVK compile cost (C above) on a cold driver cache, when one is available (a fresh machine or after a driver update).

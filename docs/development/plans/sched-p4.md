# sched-p4: phase 4, CS's own threads become scheduler tasks (2026-11-29)

Lead `sched-p4`, CS branch `sched/p4` (worktree `org-port-worktrees/sched-p4`, from org_integration 454145921), ORG and OMS
branches `sched/p4`. Plan: [cpu-scheduling.md](cpu-scheduling.md), phase 4, and phase 5's follow-ups
([sched-p5.md](sched-p5.md)). The scheduler's interface is phase 2's ([sched-p2.md](sched-p2.md)); this phase adds nothing to
it. EngineJobs and TbbScheduler (sched-p3b's) are untouched.

## Commits

- OMS `sched/p4`: ce9bb73 `feat(services): host-scheduled store saves`.
- ORG `sched/p4`: e2a87f7 `perf(runtime): placement on tasks, fewer wakes`, 2ef63de `fix(runtime): complete watched upload
  tickets`.
- CS `sched/p4`: be327ec51 (ORG + OMS bump), 56a94cc20 `feat(sched): CS threads become scheduler tasks`, 17c45a7f7
  `fix(sched): compile jobs leave the normal arena room`, 0b5e26966 (ORG bump), and this note.

## Threads retired and where their work went

Blocking file or lock work runs on the Streaming lane (the two blocking threads); long CPU work in the Background arena.
`RenderGraph::Frame::Detach` / `DetachAfter` (Lanes.h) run a job in a process-lifetime scope that nothing waits for.

| Thread | Now |
|---|---|
| CS texture streaming (250 ms loop) | Streaming; each tick posts the next 250 ms after it ends (`DetachAfter`), so ticks never overlap. Direct builds read files |
| CS DCLF texture import | a process-lifetime lane (`MakeLane`) on Streaming; one drain at a time, wakes coalesce. The fallback path builds a base window (file read), and interop takes DXVK's locks |
| ORG frame placement | steps on the runtime's task service (TaskPriority::Background, which maps to Preparation): a change wakes a step, a settle or trim wait is a delayed step. `~FramePlacement` cancels and waits for a running step (GraphHost is destroyed at DXVK teardown, scheduler alive) |
| OMS shader store saver | `ShaderStoreOptions::scheduleAfter` (new): each save schedules the next; CS passes Streaming. Impl is shared with a running save, so the store's destructor never joins |
| OMS service task (CompletionFlight fallback) | deleted: an empty submitter refuses. CS configures the ORG shader compiler (Background) and the pipeline registry (Preparation) where it makes them; DCLF still re-points the compiler at its build pump |
| CS shader cache manager + 14 `CS shader compile` threads | compile jobs in the Background arena. Each job takes the best queued task when it starts (demanded first, then heavy first, aux last), at most `GetCompilationJobLimit()` at once: the background width (W while no world frame renders, W/4 in the world) less the normal arena's width (see Decisions). DCLF's direct pool submissions (stage precompiles, derived stages, engine draw stages) are compile jobs in the same admission, taken before the matrix. The two thread-count settings and their sliders are gone |
| CS water cache N + monitor | one Streaming job per world space (they seek and read plugin files); the last to finish loads the caches |
| CS grass loader / allocator | process-lifetime JobLanes on Streaming (.nif reads; D3D11 buffer creation stalls), order kept |
| CS grass preparation | a Preparation job, one at a time (the existing `preparing` flag) |
| CS screenshot | a process-lifetime JobLane in the Background arena, order kept; COM per job; aom encodes with one thread |
| CS pipeline cache save, CS DCLF manifest save (2 s delay), CS shader store cleanup, CS DCLF capture packaging, menu `std::async` (store usage) | Streaming jobs |

Not in this round: the shader file watcher's 100 ms loop (dev only) and BasicRHI's Streamline prewarm `std::async` (native
D3D12); both are "becomes a task" rows of the inventory, left because the watcher's listener is deleted while a job could hold
it and BasicRHI has no host scheduler. Open items.

`thread-roles.json` drops the 16 retired rows. The bshoshany thread pool leaves vcpkg.json and CMake.

## Phase 5 follow-ups

- **Uploader**: sleeps on the GPU only when it needs a completion: every batch slot taken while work waits, a producer that
  found no free page while closed pages wait (`m_pageWanted`), `WaitIdle` waiting (`m_idleWaiters`), Cleanup, or a ticket in
  flight with a subscriber. The last one was found the hard way: artifact builds subscribe to their upload tickets
  (`VersionedBufferBuild`'s token) and wait for the completion notice; without it the first frame revision never came and the
  first native run died at the loading screen ("kSHADOW_MASK has no size": no revision adopted). `TrackedUploadTicket` gets
  `onWatched` (set by the uploader at submit, through a weak handle) and `Watched()`; a subscription wakes the submitter.
- **Deleter**: posts no longer wake it. `Runtime::WakeDeleter()` does, once a frame (CS: `RenderGraphRuntime::NoteFrameBegin`);
  Drain wakes it and makes posts during a drain wake it too.
- **sched-census**: `wait = "elapsed"` (Steps.cpp, config.py, README) is a pause of `wait_s` seconds; "still" is marked 20 s
  after the scene is set, past the driver's compile burst. Checked with a dry run of this branch's cs-test; the census runs
  below used the main checkout's config (the old mark), so they compare with phase 2's.

## Census (uncapped, /O2, stall probe on, quiet: cpu_load 0 s saturated)

Before: sched-p2's final runs (`sched-p2-c-unc16b`, `-c-unc4b`, same harness and config). After: `sched-p4-census-16`,
`sched-p4-census-a4`.

| Set | Segment | I-1 p95 / over % before | after | main ready % before / after | submit ready % before / after | updates/s (median) before / after |
|---|---|---|---|---|---|---|
| 16 CPUs | still | 25 / 17.2 | 23 / 19.1 | 2.9 / 1.0 | 0.6 / 1.0 | 282 / 267 |
| 16 CPUs | turn | 26 / 21.3 | 26 / 12.0 | 0.4 / 0.0 | 0.4 / 0.0 | |
| 16 CPUs | walk-start | 26 / 22.3 | 25 / 16.5 | 0.7 / 0.4 | 0.0 / 0.1 | |
| 4 CPUs | still | 15 / 91.3 | 16 / 94.5 | 3.6 / 4.4 | 2.9 / 2.2 | 203 / 201 |
| 4 CPUs | turn | 16 / 91.7 | 15 / 92.0 | 3.7 / 2.4 | 1.6 / 1.6 | |
| 4 CPUs | walk-start | 15 / 92.7 | 15 / 93.8 | 2.6 / 2.4 | 1.2 / 1.2 | |

Render thread ready 0.0-0.5% in all. Thread counts (one mid-run second): 16 CPUs 205 -> 174 threads, named CS/ORG/OMS 56 ->
24; 4 CPUs 175 -> 141, 45 -> 12. Context switches a second over the run, 16 CPUs: ORG deleter 491 -> 173, ORG copy-queue
submitter 698 -> 508, blocking workers 794 -> 1,082 (they now carry the pipeline cache save, the streaming tick and the
imports), CS task workers 269k -> 222k. 4 CPUs: deleter 387 -> 209, uploader 645 -> 476. The pipeline cache save's 0.32
cores in "still" now shows on a blocking worker.

Reading: fewer threads and wakes; I-1 on 16 CPUs uncapped improved in turn and walk (21-22% -> 12-17% over P), unchanged in
still; the invariant still fails there for phase 2's reason (idle oneTBB workers searching). At 4 CPUs nothing moved: the
pools this phase removed were idle in steady state.

## Compile and load times

- Cold shader cache (`native-vulkan+boot --set build.shader_cache=cold`, the slot's copy only; the driver cache untouched),
  quiet: base (`dir` stage, org_integration) "Compilation completed in 6:06", shaders-ready at 415.1 s; branch 6:27, 435.0 s:
  **+5.7%**. 7,389 requests, 2,746 compiled in both. The branch runs at most 7 compile jobs at once at startup (14 workers less
  the normal arena's 7) against 14 pool threads; DCLF's stage builds take the other 7 in the normal arena. Within what the cap
  explains.
- World-ready, warm: native Vulkan 30.2 s (dir 31.9), guest 34.4 s (dir 37.6), d3d11 26.5 s. One sample each.
- Water cache generation (every run in the lab slot): 4.6 s on the blocking lane against 4.8 s on 4 pool threads; Tamriel
  dominates.

## Runs (stage `sched-p4`, /O2: Dev-Fast with `SC_DEVFAST_OPTS=OFF`)

| Label | Config | Result |
|---|---|---|
| sched-p4-nvq | native-vulkan+quick | timeout at compiling: every worker held by compile jobs waiting for DCLF stages (fixed in 17c45a7f7) |
| sched-p4-nvq2, -nvq3 | native-vulkan+quick | hang at the loading screen: no revision adopted (the uploader's completions; fixed in 2ef63de) |
| sched-p4-nvq4 | native-vulkan+quick | passed |
| sched-p4-gq | guest+quick | passed |
| sched-p4-d3d11-quick | d3d11+quick | passed |
| sched-p4-native-d3d12-quick | native-d3d12-quick | passed |
| sched-p4-native-vulkan-shader-reload | native-vulkan+shader-reload | passed (other leads' builds saturated 9 s) |
| sched-p4-native-vulkan-screenshot-clean | native-vulkan+screenshot-clean | passed; every capture saved |
| sched-p4-native-vulkan-vram-loads | native-vulkan+vram-loads | passed; imports pending 0 at the end, released versions as on dir |
| sched-p4-fxc-corpus | fxc-corpus | passed |
| sched-p4-cold-dir, sched-p4-cold-sched-p4 | native-vulkan+boot, cold cache | passed (above) |
| sched-p4-census-16, -census-a4 | native-vulkan+sched-census uncapped, 16 and 4 CPUs | passed, quiet (above) |

OMS tests (standalone): ORGShaderStoreTests and ORGServicesCompletionTests pass. cs-test's pytest suite passes (158; a stale
roles test from phase 2 fixed).

## Decisions (decided by the agent, to confirm)

- **Compile admission = min(background width, W - Preparation width), at least 1.** A DCLF precompile holds its compile job
  while its stages build in the normal arena; at W it took every worker and deadlocked. On 16 CPUs: 7 at startup, 3 in the
  world. With W = 1 (3 CPUs or fewer) a waiting compile job can still starve the normal arena; Skyrim's minimum is 4 cores.
- **The thread-count settings ("Compiler Threads", "Background Compiler Threads") are removed**; old values in settings files
  are ignored. The scheduler's arena widths decide.
- **The scheduler starts background-wide** (`SetBackgroundWide(true)` at creation): the startup compile runs before any frame
  sets it (Q-2).
- **Streaming, not the CPU arenas, for the importer, the streaming tick and the water build**, as the brief says, although the
  plan put them in the normal and background arenas: each can read files or wait on DXVK's or the texture locks. The importer
  drops from normal to lowest OS priority; vram-loads showed no backlog, the 4-CPU census no blocking-lane starvation of note.
- **Screenshot encode and save stay one Background job** (WIC and libavif encode while they write); only the tail writes.
- **Process-lifetime lanes and scopes for objects that live as long as the process** (screenshot, grass, importer, saves):
  nothing waits at DLL detach, where the workers are gone. ShaderCache's destructor cancels without waiting; Reload waits.
- **No submitter means refusal** in OMS's services (CompletionFlight), tests given executors.
- **The deleter is woken from CS's frame begin**, not from ORG: ORG has no single per-frame call in both modes.

## Proposed decision-log entry

Phase 4: CS's threads are scheduler tasks (16 thread kinds, the 14-thread compile pool); blocking work on the Streaming lane,
compiles admitted up to the background width less the normal arena's; OMS services start no threads; the uploader completes
batches only when needed (incl. watched tickets), the deleter wakes once a frame; census "still" 20 s after the scene. Threads
205 -> 174 (CS/ORG/OMS 56 -> 24) uncapped on 16 CPUs; cold compile +5.7%.

## Open items

- The file watcher loop and BasicRHI's Streamline prewarm `std::async` (above).
- I-1 on 16 CPUs uncapped still fails (phase 2's open item).
- The uploader's wake count fell about 27%, less than the hoped half: most tickets in flight are watched during loads.
- The census with the new "still" mark needs the merge (the main checkout's config is the old one).

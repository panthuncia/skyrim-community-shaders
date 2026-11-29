# sched-plan: CPU scheduling research round (2026-11-29)

Lead `sched-plan`, branch `sched/plan` (from org_integration 1ed7dbe07), worktree `org-port-worktrees/sched-plan`, stage
`sched-plan`. The plan is [cpu-scheduling.md](cpu-scheduling.md); these are the round's notes: the tool, the runs and
their numbers, and the Ghidra notes behind the plan's Skyrim section.

## What was built

- `tools/cs-test/threads.py`: the thread census. `record` waits for the game, samples every thread of the machine with
  `NtQuerySystemInformation` (extended process information) about every 40 ms, and writes one line a second: per game
  thread its CPU time, context switches and how many samples found it running, ready (runnable, waiting for a CPU) or
  waiting; the histograms of runnable threads (machine, machine at priority 8 and above, game). Thread names come from
  `GetThreadDescription`, start addresses from `NtQueryInformationThread` (the system call hides them without admin
  rights). At `--identify-at-s` a second process takes one stack of every game thread (suspended only to copy registers
  and stack, as `perf-tools/sampler.py` does) and keeps the outermost symbolized frames: CS's creating lambda
  (`std::thread::_Invoke<...GraphHost::GraphHost...>`), Skyrim's thread procedure under BSThread's entry. `--affinity N`
  limits the game to its first N CPUs when it appears. `report` splits at the test marks (the stall probe's
  `stall-updates.csv`; both use QPC) and prints per segment the machine's and the game's runnable counts against the CPUs,
  CPU and ready shares by role and by thread. Sampling is jittered by up to 2 ms after each sleep: threads that sleep or
  pace wake on timer ticks, and samples taken on the tick saw them "running" (a 0.01-core thread at 70% running).
- `tools/cs-test/configs/sched-census.toml`: the census scenario: pinned scene still (2400 updates), a steady look turn
  (2400 updates), the stall-walk route; `game.uncapped`. README row.
- No product code. No switch was needed: the census runs outside the game.

Sampler cost: 15-25 ms per `NtQuerySystemInformation` call on this machine (about 14,000 threads system-wide), so it samples at about 25 Hz
and uses about half a core (55 s of CPU over a 95 s run). It runs in the high priority class so that it sees states when
the machine is saturated.

## Runs

All /O2 (`opt.cmd`: Dev-Fast preset, `SC_DEVFAST_OPTS=OFF`), staged `--preset Opt` as `sched-plan`, stall probe on.

| Label | Config | CPUs | Result | Run folder (C:/Modding/CS-AB/runs/) |
|---|---|---|---|---|
| sched-plan-nv-cap60 | native-vulkan+sched-census (cap 60) | 16 | passed | 1129-032009-...-nv-cap60 |
| sched-plan-nv-unc | the same, `saved_settings.Advanced={"Update Rate Cap"=0}` | 16 | passed (identify pass missed: the game exited first) | 1129-032510-...-nv-unc |
| sched-plan-nv-unc2 | the same, repeated with identification | 16 | passed | 1129-033256-...-nv-unc2 |
| sched-plan-nv-unc-a6 | uncapped, `threads.py --affinity 6` | 6 | passed | 1129-032849-...-nv-unc-a6 |
| sched-plan-nv-unc-a4 | uncapped, `--affinity 4` | 4 | passed | 1129-033043-...-nv-unc-a4 |
| sched-plan-nv-cap60-a4 | cap 60, `--affinity 4` | 4 | passed | 1129-034013-...-nv-cap60-a4 |
| sched-plan-guest | guest+sched-census | 16 | passed | 1129-033443-...-guest |
| sched-plan-d3d11 | d3d11+sched-census | 16 | passed | 1129-033643-...-d3d11 |

Every run's `cpu_load`: no saturated seconds (others at most 3.2-9 CPUs in a second). The numbers are in the plan's census
table. The two uncapped 16-CPU runs agree within a few percent (game 7.67 / 7.49 cores still, runnable p95 24 / 22).
Skipped: native D3D12 (no product code changed) and repeated samples (one per version is the lab's rule for comparisons).

## Census findings in detail

- Uncapped, per update: the main thread uses about 2 ms of CPU (0.59 cores at 280 updates a second) and runs 52-60% of
  samples, so it is not CPU-bound: it waits on its job lists (`WaitForJobTask`, `WaitForFrameJobs`) and, inside Finish,
  spins with `SwitchToThread`.
- Skyrim's JobThreads: six of the eight carry the frame lists (about 0.37-0.43 cores each uncapped, 8,000-9,000 context
  switches a second each); the other two are almost idle in every mode (0.000-0.001 cores): they serve only "wide" lists
  (7+ threads), and the frame lists ask for 6, as the Ghidra notes predict.
- The tasklet workers (6) and the serving thread use about 0.01 cores. The IOManager thread is busy only in cell loads.
- CS's executor uncapped: 14 preparation workers 0.44-0.65 cores in all, frame workers 0.24-0.34, the serial lane 0.24-0.28,
  coordinator 0.02-0.04: about 1.1 cores, at 1,000-1,400 context switches a second per worker. Their cost is the bursts,
  not the CPU.
- ORG's async-epoch host thread 0.10-0.15 cores; copy-queue submitter 0.04-0.07 cores with 700-1,200 context switches a
  second (its 1 ms poll).
- The pipeline cache save thread (`PipelineCache::Tick`, lowest priority) starts mid-run and is CPU-bound while it lives:
  94% ready at 4 CPUs.
- Plugins: CBPC (`cbp.dll`) 18 threads, devbench 35 threads (idle), RaceMenu (`skee64`) 2, Bethesda.net 4 named BDK threads.
- Census artefacts (jsonl and report JSON per run) are in the scratchpad folder `sched-plan/`; they are not kept.

## Skyrim's threads (Ghidra notes)

Gathered by a research agent with the Ghidra MCP (AE 1.6.1170, cross-checked on SE 1.5.97). One correction checked by
hand: SE's `JobList::Finish` is SE id 67992 (0x140c31ea0, the pair CS already uses in `EngineZones.cpp`), not 0x140c32890.
SE ids for the hook points from `perf-tools/addrid.py`: NotifyJobThreadForBegin 68047, Submit 67991, Begin 68008, JobThread
init 67999, JobThread ThreadProc 68058, worker run loop 68012, WaitForJobTask 68167, ServingThread ThreadProc 34567. Each
needs its decompile checked against AE's before a hook uses it.

Programs: AE 1.6.1170 (`/skyrim/ae/...`), SE 1.5.97 (`/skyrim/se/...`). Addresses are absolute (base 0x140000000).
"id" = AE Address Library id (from perf-tools/addrid.py). SE addresses found through strings/names in the SE program.

The job system is a port of id Tech 5/Doom 3 BFG's `idParallelJobList` (ParallelJobList.cpp): job lists with
signal/sync points, per-thread `threadJobListState_t` arrays, a 256-entry submit ring, and "help while waiting".
CommonLib's `BSJobs.h` field names match it exactly.

### 1. Threads, counts, priorities

#### 1.1 JobThreads (BSJobs::JobThread, the frame-job workers)

| what | AE | id | SE |
|---|---|---|---|
| init (count + create loop) | 0x140cf6a90 | 69362 | 0x140c32050 -> 0x140c33ff0 -> per-thread 0x140c34840 |
| caller (Main init) | 0x140640120 (+0x9b2: `R8D=[0x142012418]`, `call 69362(0,0,iMax)`) | 36547 | 0x1405ae010 (+0x642, `R8D=[0x141deec50]`) |
| cpu info (GetLogicalProcessorInformation) | 0x140cf6f00 | 69372 | 0x140c32300 |
| JobThread::ThreadProc (vtable 0x1419a7280 slot 1, id 236914) | 0x140cf6150 | 69344 | 0x140c34930 (run loop inlined) |
| worker run loop (`Run(thread, list)`) | 0x140cf7af0 | 69380 | 0x140c32cb0 (`BSJobs::JobThread::sub`, used by Finish) |
| thread array (32 x 0xA78) | 0x143258110 | 410367 | 0x142ff77b0 |
| thread count (`lReleaseCount`) | 0x1432580cc | 410356 | 0x142ff7760 |
| per-thread param table {stack, cpu, prio} x 32 | 0x142029a20 (filled by static init 0x1400e3480 from 0x142029a00) | | 0x141e06060 |
| create callback `void(*)(JobThread*, uint idx)` | 0x1432580d0 | 410357 | 0x142ff7770 |
| thread-start callback `void(*)(JobThread*)` (runs on the worker) | 0x1432580d8 | 410358 | 0x142ff7778 |

**Count.** `count = min(clamp(iMaxJobThreads), X)`, where `clamp` maps 0 or >32 to 32, and
- AE: X = **physical core count** (`cpuInfo.processorCoreCount`, RelationProcessorCore entries; asm 0x140cf6b06 reads `[rsp+0x34]`).
- SE: X = **logical processor count** (`cpuInfo.logicalProcessorCount`; asm 0x140c320bd reads `[rsp+0x38]`).
  So an 8C/16T CPU gets 8 JobThreads on AE and 16 on SE.
- `iMaxJobThreads:General` is an INI Setting: AE object 0x142012410 (id 380745; value at +8 = 0x142012418, default 32),
  SE 0x141deec48 (value 0x141deec50, default 32). Read once, at JobThread init.
- GetLogicalProcessorInformation only sees the calling thread's processor group (<=64 logical CPUs). Hard cap 32 (static array).

**Priority / affinity / name.** `BSThread::Create` (AE 0x140cc9f10, id 68261) calls `CreateThread(stack, BSThread entry
0x140cca100 -> 0x140cd0d80)`, sets **THREAD_PRIORITY_BELOW_NORMAL (-1)** for every BSThread, then ResumeThread. JobThread init
then calls `BSThread::SetPriority` (0x140cca0d0, id 68266) with table priority 0 = **NORMAL**. The table's cpu field goes to
0x140cca0b0 / 0x140cca0c0, which are **empty stubs in retail**: no affinity, no ideal processor. Stack (commit) from table:
0x40000 for threads 0-5, 0x8000 for 6+. Name "JobThread%u" is formatted but only passed to Create, which ignores it (no
SetThreadDescription, no 0x406D1388 exception) - the OS sees no name.

**Two worker groups.** Threads 0-5 wait on semaphore A (0x143258108, created 0x1400e3310) and pop ring A (0x14326d010; cursor
+0x2000, committed +0x2008, claimed +0x2010). Threads 6+ wait on semaphore B (0x14326f028, 0x1400e33b0) and ring B (0x14326f030).
SE: sem A 0x142ff77a8, ring A 0x14300c6b0, sem B 0x14300e6c8, ring B 0x14300e6d0.
A list only uses ring B when its flag 0x40 is set: JobListLocal ctor (AE 0x140cf8400, id 69383) sets 0x40 if
`threadCount >= 7 && (forceWide || usedThreads >= 7)`.

#### 1.2 JobListManager::ServingThread

- Created in `SetupJobLists` (AE 0x1405fadd0, id 35402; SE 0x140575210) as a BSThread named "JobListManager" (stack 0x20000),
  singleton at 0x1431771e0 (CommonLib RELOCATION_ID(516848, 403107)). Priority stays **BELOW_NORMAL** (no SetPriority call).
- ThreadProc AE 0x1405fc870 (id 35423; SE 0x140576cd0). Loop: `WaitForSingleObjectEx(newWork +0x58)`, ResetEvent(workDone +0x60);
  state +0x6C == 1: for each list in the serving array (`BSTArray<ManagerJL*>` at 0x1431771b8, 7 lists): `JobList::Begin`, then
  **blocks** on the list's own `jobsDone` event (ManagerJL+8), then calls its `endFunc` (the table's "JobListEnd" row). Then
  `JobList::Finish` on each list. State 2: `RunLoadingScreen` (AE 0x1406d2120, id 39039). SetEvent(workDone).
- `StartFrameJobs` AE 0x1405fc180 (id 35408): clears the 13 dynamic lists, state = 1, SetEvent(newWork).
  `WaitForFrameJobs` AE 0x1405fc210 (id 35409): blocks on workDone, state = 0. Synchronous variants: 0x1405fc2b0 (one list),
  0x1405fc340 (all lists on the caller).
- The serving lists are built by AE 0x1405fc5c0 (id 35419) from the static tables (0x142011920 "Main update cells",
  0x142011980 "Main update player", 0x1420119b0 "Main prepare render", 0x142011af0 "Main render scene", 0x142011c10
  "Main render 1st person", 0x142011cf0 "Main render end", 0x142011d60 "Main post render"). Table markers: 0x1405fadb0 = signal+sync,
  0x1405fad90 = signal, 0x1405fada0 = sync (AddSync AE 0x140cf6760, id 69350). usedThreads for all of them and for the 13 dynamic lists
  = **the constant 6** at 0x142011e48 (id 380613; not a Setting, no writer). Batch sizes come from `ui*Batch:JobList` settings
  (0x142011dd0.. : ActorCombat 1, PreRender 1, PostRender 1, ActorAnim 1, CellNode 4).

#### 1.3 Other job lists (all on the same JobThreads)

| list | creator (AE) | usedThreads |
|---|---|---|
| ActorCombat, DynamicPreRender, DynamicActorUpdate/Movement/Animation, DynamicCellNode, PathRequests, UpdateMorphing, TESAnimations, RagdollsPostPhysics, UpdateNonRenderSafeAI, UpdateParticles, DynamicPostRender | SetupJobLists | 6 |
| TES cell animation / TES update animated refs | 0x1401a4000 | `uiTESCellAnimationUpdateThread:JobList`, `uiTESAnimatedRefsUpdateThread:JobList` (default 6 each) |
| Projectile update | 0x1407e29e0 | `uiProjectileUpdateThread:JobList` (6) |
| Culling geometry list | SetupCullingJobManager 0x1400e6ef0 / 0x140e293d0 | 0x80 -> clamped 32 -> **wide (ring B + A)** when >= 7 threads |
| Scene list accum culling | 0x14063eb50 | runtime count DAT_14338c868 (number of culling processes) |
| Scene list accum register | 0x14063eb50 | 2 |
| Clear lists | Main::Draw 0x1406444b0 | DAT_14338c880 + 1 |

Nested use: frame jobs call `Begin`+`Finish` on sub-lists (e.g. `Job_Actor_update` AE 0x1406d2540, id 39050, runs
GetJobListByIndex(3) then Begin/Finish/Clear then `SetJobTaskEvent(4)` AE 0x140cfd370). Main::Draw, NiCamera::
CalculateAndDrawShadowCasterLights (0x1414cbf3c), 0x14019c0f0, 0x140731a60, 0x140768ed0, 0x1407e31c0, 0x141511f30 call
Begin/Finish from the main thread.

#### 1.4 Other thread pools and threads

| thread(s) | creator (AE, id) | count | priority | notes |
|---|---|---|---|---|
| BSWin32TaskletManager workers | ctor 0x140d00570 (69605) from GetSingleton 0x140cfeeb0 (69554, `mov edx,6` at 0x140cfef04) ; worker 0x140d00ff0 -> loop 0x140d00e10 (69617) | **6** (clamped <=6) | NORMAL (CreateThread default, no SetThreadPriority) | created suspended, resumed by monitor thread (0x140d00fc0 -> 0x140d00f80) when an instance is signalled. 64 priority buckets, one CS lock, counting semaphore +0x4A8. **Sleep(1) after every tasklet.** Start/stop callbacks list at 0x143271b40 (bhkTaskletManagerCallback registers Havok memory). SE ThreadProc 0x140c3b8b0, resume 0x140c3b810 |
| tasklet monitor | same ctor | 1 | NORMAL | waits instanceSemaphore |
| IOManager / BSTaskManager: BSTaskManagerThread | 0x140dfd410 (75630) from 0x140e01330 (75703) with (16, **1**, 24) | **1** | **ABOVE_NORMAL (+1)** | stack 0x8000; "ScrapHeap TaskThread"; affinity stub called with i+5 |
| Havok hkCpuJobThreadPool "HavokWorkerThread" | cinfo 0x140f1eee0 (80677), pool ctor 0x140f1ef10 (80678), created at 0x140edbea0 (79368) / 0x140edc020; worker 0x140f1f530 (80691) | `iNumThreads:HAVOK` (setting 0x140edbcf0 id 79366, **default 1**, max 11) | default (NORMAL) | `SetThreadIdealProcessor((i+1) % n)` where n = FUN_140a99400 (GetSystemInfo, then physical cores via GLPI, max 12). Named by 0x406D1388 exception (debugger only). Thread create via hkThread 0x140a992b0 (57704). SE cinfo 0x140e39dc0, setting 0x140df97a0 |
| JobListManager ServingThread | SetupJobLists | 1 | BELOW_NORMAL | see 1.2 |
| BackgroundProcessThread (queued ref 3D, QueueRef3DAttach) | 0x14018fcd0 (13051) | 1 | BELOW_NORMAL | stack 0x8000 |
| BSAudioManagerThread "LibAudioUpdate" | 0x140cb0780 (67657), 0x140cb5f50 | 1 (+1 variant) | **HIGHEST (+2)** | named via 0x406D1388; sleeps `uAudioThreadSleepTime{Game,Menu}Mode:Audio` |
| SaveLoad thread | 0x14060f140 | 1 | BELOW_NORMAL | |
| VMInitThread / TESInitThread | 0x140641190 | 1 each, init only | BELOW_NORMAL | |
| ProcessImageThread | 0x14058e2b0 | 1 | BELOW_NORMAL | |
| BSResource::CacheDrive thread | 0x140d135d0 | 1 | BELOW_NORMAL | |
| BSLogWriteThread | 0x140e35480 | 1 | LOWEST (-2) | |
| BSSystemMonitor MemOps/Socket | 0x141527b50, 0x141528290 | 2 each | BELOW_NORMAL | debug monitor |
| MoviePlayer / MovieLoader (Bink) | 0x1411961b0 (90266), 0x141196440 | 1 each | `iIntroSequencePriority:General` (3 -> ABOVE_NORMAL) via 0x1411962e0 | CreateThread suspended + name exception |
| NiStream BackgroundLoad (NiThread) | 0x140d23920 (70406) -> NiThread 0x140ceb4f0 / 0x140cea3c0 | 1 | per object, enum 0..6 -> -15..15 (0x140cea430) | **SetThreadAffinityMask(0xC)** (CPUs 2-3) at 0x140cea4e0; Gamebryo legacy, rarely used |
| Scaleform GThread (`_beginthreadex`, the only user) | 0x1410ed8a0 (87942), entry 0x1410ece30 | GFx internal | per object | entry sets affinity mask (if != -1) and priority |
| HID gamepad library (`_beginthread`) | 0x140ce2ec0 (68911) -> 0x140ce5d70, 0x140ce4b40; per-device 0x140ce5300 / 0x140ce3d40 | 2 + per device | **TIME_CRITICAL (15)** | uses HidD_GetAttributes |
| Bethesda.net BDK threads (BDKUserThread/BDKQueueThread/BDKJobThread) | 0x141326450 (449084) | few | set by caller; SetThreadDescription; SetThreadAffinityMask | |
| Main thread | | 1 | unchanged | named "Main" via 0x140cea380 in 0x14063eb50 |

Complete CreateThread xrefs (IAT 0x14174f1f8): 0x140d00570 (x2), 0x140cc9f10 (BSThread::Create), 0x1411961b0, 0x141326450,
0x140a992b0 (hkThread), 0x140cea3c0 (NiThread), 0x141196440. `_beginthreadex` only 0x1410ed8a0; `_beginthread` only the HID code.
BSThread::Create callers (16): e35480, SetupJobLists, 640190 x2, cb0780, cf6a90, 18fcd0, 60f140, dfd410, 58e2b0, d135d0, cb5f50,
1527b50 x2, 1528290 x2.
SetThreadAffinityMask xrefs: 0x141326450 (BDK), 0x140cea4e0 (NiThread), 0x1410ece30 (Scaleform). SetThreadIdealProcessor: only Havok 0x140f1f530.
Unreferenced INI strings (no code reads them in AE): `iHWThread1..6:General`, `bUseThreadedMorpher`, `bUseThreadedTempEffects`,
`bUseThreadedParticleSystem`, `bMultiThreadBoneUpdate:Animation`, `uiCellNodeThread:JobList`. Console `SetJobListThread`
handler (0x140376f00) is a stub returning true.

### 2. Dispatch and waiting

**JobListLocal** (0xD8, CommonLib names): jobArray (fn,data) pairs; signalJobCountArray (+0x18, one count per signal);
stalledJobCountArray (+0x48); currentJob +0x90 (atomic claim); numThreadsSignedUp +0x98; version +0xA0; waitForGuard +0xA8;
eventFlag +0xB0 (ManagerJL jobsDone); usedThreads +0xCC (how many workers to wake); flags +0xD0 (0x2 done, 0x8 end-marker added,
0x10 static signal counts, 0x40 wide); overallPriority +0xD4.
Marker data pointers in jobArray: 0x1432580c0 = signal, 0x1432580c4 = sync, 0x1432580c8 = list end (job fn 0x140cf94e0).

- **Begin** AE 0x140cf67f0 (69352; SE 0x140c32770) -> **Submit** AE 0x140cf7470 (69376; SE 0x140c31e80): appends the end marker
  once, bumps a done guard, then:
  - usedThreads == 0 (or forced): runs the whole list **on the calling thread** (`RunJobsInternal` with a stack state), SetEvent(eventFlag).
  - else **NotifyJobThreadForBegin** AE 0x140cf94f0 (69398; SE 0x140c34210): pushes a SubmitJobDesc {list, version, toConsume=n}
    into ring B (n = min(usedThreads, 26), flag 0x40 only) and ring A (rest), `ReleaseSemaphore` once per thread to wake. Ring push is
    lock-free CAS on `claimed`, then spins `while (committed != myTicket) SwitchToThread()`; ring full -> `ReleaseSemaphore(sem, count)`
    + `SwitchToThread()` and retry.
- **Worker**: ThreadProc waits `WaitForSingleObject(*(this+0xA50), INFINITE)` (AE 0x140cf61bf), then `Run(this, 0)` (0x140cf7af0):
  pops ring descriptors into its 64-entry state array, then picks the active state with the lowest priority value and calls
  **RunJobsInternal** AE 0x140cf77b0 (69378). Jobs are claimed by CAS on currentJob and called as `fn(data)` (one argument; no thread
  index). At a sync point whose signal count is not zero it marks the list stalled and returns 0x10; the worker then **re-pushes the list
  into its ring** (same SwitchToThread spin) and moves on. When numThreadsSignedUp drops to 0, SetEvent(threadSignOffEvent +0x68).
- **Finish** AE 0x140cf6810 (69353; SE 0x140c32890) = Wait AE 0x140cf76b0 (69377): `while (lastSignalCount > 0)`:
  - caller is a JobThread (lookup by thread id, 0x140cf6da0) and `bJoblistActiveWait:General` (setting 0x142029a08, value
    0x142029a10, default **true**; SE value 0x141e06050) -> **helps**: `Run(thisThread, list)` runs jobs of **that list only**
    (0x140cf9480 picks the state for it).
  - otherwise (main thread, serving thread, any non-JobThread) -> **`SwitchToThread()` spin**, no sleep, no kernel wait.
  Then ++version, waits `numThreadsSignedUp == 0` on threadSignOffEvent with WaitForSingleObjectEx (kernel block), Clear (0x140cf9b30).
- **WaitForJobTask** AE 0x140cfd410 (69516; SE 0x140c38130 = id 68167): `WaitForSingleObject(stageSet[set].events[idx], INFINITE)`
  on BSThreadStagesManager manual-reset events (set 0: 26 events, set 1: 10; created in SetupJobLists via 0x140cfd180).
  `SetJobTaskEvent` (AE 0x140cfd370, 69514) sets them from jobs. Pure kernel block.
- **WaitForFrameJobs** (1.2): kernel block on the serving thread's workDone.
- Other spins: JobList registry lock in ctor 0x140cf6240 (`Sleep(0)` spin), ServingThread shutdown (`Sleep(0)`), Havok sink lock
  (`Sleep(0)`), tasklets `Sleep(1)` per task. No `pause` loops seen in the job code.

So: waiting JobThreads help (bounded to the awaited list), non-workers spin with SwitchToThread on the signal count and then block
on sign-off; the serving thread and main thread mostly block on events (jobsDone, workDone, stage events) except inside Finish.

### 3. Per-thread state that jobs rely on

- Scrap heap: `MemoryManager::GetThreadScrapHeap` at worker start (TLS).
- TLS slot +0x768 (memory context tag set/restored around calls), +0x880 (set to 1 for the main thread in SetupJobLists, 0x140cfd450).
- **Havok thread memory**: every BSThread's entry (0x140cd0d80, id 68445) fires a BSThreadEvent (start/stop) through 0x1431cc318;
  `HavokThreadMemorySink::ProcessEvent` AE 0x140ecf200 (79103) creates a per-thread hkMemoryRouter/hkThreadMemory. Threads not made
  by BSThread (an external pool) get none unless they set it up themselves. Tasklet threads get theirs from bhkTaskletManagerCallback.
- Worker identity: only Finish uses it (thread id -> index); job functions do not receive an index. JobThread state arrays (64 states,
  link list) are per worker object.
- Stage events and list versions are global; jobs call Begin/Finish on nested lists and set stage events.

### 4. Hook points

#### (a) Cap Skyrim's worker count
- Simplest: INI `[General] iMaxJobThreads=N` (Setting 0x142012410 / SE 0x141deec48), or write 0x142012418 before Main init
  (AE 36547) runs; SKSE plugin load is early enough. Alternatives: hook cpu info AE 69372 / SE 0x140c32300, or patch the arg at
  0x140640ac7.
- N <= 6 removes group B (no wide lists; culling lists then wake 32 tokens on ring A, harmless extra wakes). Frame lists already use
  only 6 (constant 0x142011e48) - raising worker count above 6 only helps the wide culling/accumulation lists.
- Tasklets: patch `mov edx,6` at AE 0x140cfef04 (0..6). Havok: `iNumThreads:HAVOK` (default 1). IOManager: 1 thread already.
- Breaks: nothing structural; fewer workers means frame lists (usedThreads 6) queue behind each other, and non-worker waiters spin
  longer in SwitchToThread.

#### (b) Route Skyrim's dispatch into an external scheduler
- Entry: NotifyJobThreadForBegin AE 0x140cf94f0 (69398; SE 0x140c34210) - the only place a submitted list is pushed and workers woken.
  Replace it with: post `usedThreads` tasks, each doing what Submit's synchronous path does: `++list->numThreadsSignedUp`;
  `status = RunJobsInternal(list, 0, &state, 0)` (AE 69378) with a fresh ThreadJobListState {list, version = list->version (+0xA0),
  signal 0, last/next = currentJob}; `--numThreadsSignedUp`, SetEvent(+0x68) when it reaches 0.
- Must also handle: status 0x10 (stalled at a sync point) -> requeue a continuation (Skyrim's own requeue is inlined in Run 69380 and
  would push to its ring); status 0x20 (version changed) -> drop.
- Must hook Finish/Wait (69353/69377): external threads are not "JobThreads", so a nested Finish from inside a job would
  SwitchToThread-spin. If the external pool's threads all sit in nested Finish while the sub-list's tasks are queued behind them, the
  pool **deadlocks** (Skyrim avoids this by helping). The hook must run the awaited list's tasks (help) or the scheduler must support
  wait-with-work.
- External threads need a scrap heap and Havok thread memory (section 3) before running Skyrim jobs (Ragdoll post physics, Havok
  queries, animation). The serving-thread order (list -> jobsDone -> endFunc -> next) and stage events must stay intact; Main::Update
  waits on them (WaitForJobTask #1/#2, WaitForFrameJobs).
- Do not cap Skyrim's JobThreads to 0 without this hook: Submit only runs a list inline when the list's usedThreads is 0, so with
  0 threads and usedThreads 6 nothing pops the ring and Finish spins forever (inferred from the code, not run).

#### (c) Make Skyrim's workers run another scheduler's tasks when idle
- Idle point: the only blocking wait, `WaitForSingleObject(sem, INFINITE)` at AE 0x140cf61bf (inside ThreadProc 69344, 6-byte
  `call [IAT]`), or replace JobThread vtable slot 1 (AE 0x1419a7288, vtable id 236914) with an own ThreadProc before the threads
  start: `loop { WaitForMultipleObjects({skyrimSem, externalSem}); if skyrim -> Run(this, 0) (69380); else run one external task }`.
  The thread-start callback 0x1432580d8 (id 410358, SE 0x142ff7778, null in retail) runs on each worker before its loop - a clean
  place to register the thread with an external scheduler (and name it / set affinity). The create callback 0x1432580d0 runs before
  the thread exists.
- Breaks / risks: an external task on a JobThread delays Skyrim jobs on that ring (frame lists only have 6 workers; a long external task
  removes 1/6 of frame-job capacity - keep external tasks short or only take them when the ring is empty). External tasks must not block
  on Skyrim lists or the main thread (deadlock with the serving pattern). Semaphore tokens: a wake consumed for external work must not
  eat a Skyrim token (use separate handles in WaitForMultipleObjects, not a shared one). Priority: workers are NORMAL; CS workers
  mostly below normal - running CS tasks there raises them. Non-worker Finish waiters spin with SwitchToThread, which only yields to
  same-or-higher priority ready threads, so a preempted Skyrim worker can starve the spinning main thread's progress
  (same shape as snap3-spin).

## Decisions made by the agent (to confirm)

See the plan's "Decisions" section; the same list.

## Proposed decision-log entry

**28x. One scheduler for the game's jobs, CS's tasks and CS's threads** (`cpu-scheduling.md`, `sched-plan.md`). The census
(`tools/cs-test/threads.py`, `sched-census`; /O2 native) finds the game over-subscribing the CPUs in bursts: at cap 60 on
16 CPUs only 2-3% of samples, but uncapped 14-17% (6.5-7.5 cores, p95 21-22 runnable), at 6 CPUs 68-80% and at 4 CPUs
95-97%, where Skyrim's JobThreads and CS's workers wait for a CPU as long as they run and the main thread waits 8-17% (even
at cap 60). Every pool is sized from the CPU count as if it owned the machine. The plan: one oneTBB scheduler with W = P -
H workers (H = the main and render threads), three arenas (frame, normal, background), Skyrim's job lists routed into the
frame arena through `NotifyJobThreadForBegin` with helping waits in `JobList::Finish`, the OMS executor replaced behind
`GraphScheduler`, CS's threads made tasks; ORG's submission thread stays dedicated (it blocks in the driver). Phases 0-7;
an invariant (I-1 to I-4) checked by cs-test from the census. Decisions S-1 to S-11 to confirm; questions Q-1 to Q-9.

## Proposed handoff change

Section 4 (rules) gains: "A new CS, ORG or OMS thread needs a row in cpu-scheduling.md's inventory and a census role; CPU
work runs as a task on the shared scheduler." Section 5 (testing) gains the census: `threads.py record` beside a run,
`threads.py report --run`.

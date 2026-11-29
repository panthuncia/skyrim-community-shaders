# Engine threading map: the main loop and the task systems

Mapper `map-mainloop`, 2026-11-29, for lead `re-readwindow`. Runtimes: SE 1.5.97 and AE 1.6.1170. Ids are Address Library ids,
written `SE id / AE id`. Addresses are AE unless marked SE. Each claim is marked **[V-ghidra]** (read in Ghidra this round),
**[V-doc]** (verified by an earlier lead, cited), **[V-code]** (read in CS's code), **[V-meas]** (measured), or **[I]** (inferred).

Status: in progress. Sections are filled as findings land.

## Summary

(written last)

## 1. Findings log (appended as verified)

### 1.1 CS's reshaping of the loop (from CS code)

- **The snapshot hook** [V-code]: `MainUpdate_DrawFrame` (`src/Snapshot/Publication.cpp`) replaces Main::Update's call of
  Main::DrawFrame at SE 35565 +0x5D2 / AE 36564 +0xA97. Order inside it: `Build()` (capture, under a `PublishClaim` and
  `EngineReads::CaptureScope`), `Testing::OnGameUpdate`, `SideEffects::AfterCapture`, then routed or unrouted.
  - Routed (`RoutedUpdate`): `RenderThread::GameFrame` (CS's game frame: menus' PreDisplay, DCLF `GameFrameStart`, shadow/light
    capture, frame jobs and UI jobs' wait, `ProduceUi`), `DCLF::EngineReadWindow::Close()`, `SideEffects::AfterRenderHalf`,
    update-end callbacks, `Testing::OnGamePresent`, `Publish` (latest-wins slot; an unadopted snapshot is superseded and
    retired), `OnPublished` (wakes the render thread). Then `EndUpdate(true)`: `PaceGameUpdate()` (the update-rate cap's
    wait) and a second `EngineReadWindow::Close()`.
  - Unrouted: `Publish`, then Main::DrawFrame 0..N times (cadence) under `RenderHalfScope`, `EngineReadWindow::Close`,
    `AfterRenderHalf`, park when nothing rendered, update ends, `EndUpdate(false)` (no pacing).
- **Retire engine lane** [V-code]: drains at `MainTick` (the frame-job wait right after Main::DrawFrame), not at the capture,
  because the capture runs beside the update's frame jobs (cell animations, Havok) and a release there corrupted the cell
  animation list (decision 139).
- **Camera Latency Fix's chain** [V-code]: `UpdateChain.cpp` hooks PlayerCharacter::Update (vtable slot 0xAD) to poll input
  early (`PollInputDevices`, SE 67315 / AE 68617, delta SE 523661 / AE 410200) when `numPausesGame == 0 && !freezeTime`, and
  the serving thread's "Poll controls" job (SE 35575 / AE 36578, tail jump at +0x23, checked 0xE9) skips its poll for that
  update via an atomic `polledEarly`. Correctness relies on Main::Update joining the frame jobs before the next update.

### 1.2 Stage events: the main thread / job handshake [V-ghidra]

- `BSThreadStagesManager` holds two sets of **manual-reset** Win32 events. Main::Update's first call, AE 69510 (0x140cfd280;
  SE 68163, 0x140c37fa0), `ResetEvent`s every event of every set.
- `SetJobTaskEvent(i)` (SE 68165 / AE 69514, AE 0x140cfd370) sets event `i` **of the caller's own set**: the set index is the
  caller thread's TLS dword at +0x880. SetupJobLists writes 1 there for the main thread (sched-plan section 3, AE 0x140cfd450);
  every other thread has 0. So the main thread always signals set 1 and job threads always signal set 0.
  ```c
  // AE 0x140cfd370
  set = stages->sets[TLS(+0x880)];  SetEvent(set->events[i]);
  ```
- `WaitForJobTask(set, i)` (SE 68167 / AE 69516, AE 0x140cfd410) is `WaitForSingleObject(stages->sets[set]->events[i], INFINITE)`.
  A pure kernel block, no timeout, no helping.
- So **set 1 = "the main thread reached point i" (jobs wait on it); set 0 = "a job reached point i" (the main thread or other
  jobs wait on it).** Every ordering between the main thread and the frame jobs inside one update goes through these two
  arrays, the serving thread's `newWork`/`workDone` events and the job lists' own done and sign-off events.
- **Consequence for decoupling** [I, from the reset at entry and the waits below]: the events are reset once per Main::Update
  and are not counted. A second update cannot start while a job still waits on a set-1 event of the first (the reset would
  strand it, or a late set would release the wrong update's waiter). The main thread's update and the serving thread's seven
  lists are one lock-stepped unit per update today.

Call sites with their arguments (capstone over `read_memory` at every xref of the two functions; AE):

| Event | Set by (thread) | Waited by |
|---|---|---|
| 1:0 | StartFrameJobs' prelude AE 0x1406d2110 (`SetJobTaskEvent(0)`, main) | no direct waiter found |
| 1:1 | Main::Update +0x82F (main), after the TES grid update; also AE 0x140647780 +0x3A | list 1's end function AE 0x1406d24a0 (SE 38091 / AE 39046): `SetJobTaskEvent(1)` then `WaitForJobTask(1,1)` |
| 1:2 | Main::Update +0x839; and the player camera helper AE 0x140733d10 (SE 39377 / AE 40449) +0x89, at the end of `PlayerCharacter::Update` | "Wait Player Update 1" AE 0x1406d2510: `WaitForJobTask(0,3)` then `WaitForJobTask(1,2)` |
| 1:3 | Main::Update +0x843 | list 2's end AE 0x1406d25e0: `WaitForJobTask(1,3)` |
| 1:4 | Main::Update +0x859, after the `BGSDecalManager` update (SE 15033 / AE 15220) | list 3's end AE 0x1406d29b0: `WaitForJobTask(1,4)` |
| 1:5 | `NiCamera::CalculateAndDrawShadowCasterLights` AE 0x1414cbb90 +0x144 (render, main) | "Wait For Shadow Culling" AE 0x1406d2800: `WaitForJobTask(1,5)` |
| 1:6 | Main::Draw (SE 35560 / AE 36559) +0x8A7, after RenderWorld; Main::DrawFrame +0x2E0 when no world is drawn | list 4's end AE 0x1406d2e80: `WaitForJobTask(1, freezeMenu ? 8 : 6)` (the freeze test is AE 82076) |
| 1:7 | Main::Draw +0x2A2, +0x9CC, +0xA1E (first-person view done, or at once); DrawFrame +0x2EA | list 5's end AE 0x1406d3640: `WaitForJobTask(1,7)`; the player part of "Non render-safe AI", AE 0x1407394b0 +0xA1 |
| 1:8 | Main::DrawFrame +0x5E4, after DrawInterface | list 6's end AE 0x1406d3660: `WaitForJobTask(1,8)` then `WaitForJobTask(1,9)` |
| 1:9 | Main::DrawFrame +0x659, after `Renderer::End` (Present) and `Renderer::Unlock` | list 6's end (above) |
| 0:1 | list 1's end function (cells done) | **Main::Update +0x8B3**: `if (serving state == 1) WaitForJobTask(0,1)` |
| 0:2 | "UI" job AE 0x1406d2380 (list 4), after the UI message pump | **Main::DrawFrame +0x343**: `if (serving state == 1) WaitForJobTask(0,2)`, before DrawInterface |
| 0:3 | "Combat manager" (list 1) | "Wait Player Update 1" |
| 0:4 | "Actor update" (list 2), after its nested actor list | no direct waiter found |
| 0:7, 0:9, 0:A, 0:B, 0:E, 0:F, 0:10, 0:12 | Actor animation, Ragdoll animation, Combat and magic (A, B), Cell animations, Ragdoll post physics, Garbage, Havok reset | 0:D is waited by Ragdoll post physics (its setter is not a direct call) |
| 0:13, 0:17, 0:14 | "Non render-safe AI" (list 6) at +0x128, +0x1C6, +0x1E7 | 0:14 by "Post process" (its first call); 0:17 by `BSTaskPool_HandleTask` AE 0x140656f30 +0xBCE |
| 0:16 | "Post process" at its end | none found |
| 0:18 | "TES animation" (list 1) | **Main::Update +0x2E7**: `if (unpaused) WaitForJobTask(0,0x18)`, right after Main::UpdatePlayer and BSTreeManager |

SE has the same calls in Main::Update (SE 0x1405b2ff0): `WaitForJobTask(0,0x18)` after UpdatePlayer (SE 35578), set 1..4
around the decal manager, `WaitForJobTask(0,1)` when the serving state is 1 (SE 34551). The per-job SE addresses were not mapped.

### 1.3 The serving thread's seven lists [V-ghidra]

`JobListManager::ServingThread` ThreadProc (SE 34567 / AE 35423, AE 0x1405fc870). Below normal in vanilla; CS's sched phase 1
raised it to above normal. One loop per update:

```c
for (;;) {
  WaitForSingleObjectEx(this->newWork /*+0x58*/, INFINITE); ResetEvent(this->workDone /*+0x60*/);
  if (this->state /*+0x6C*/ == 1) {                        // frame jobs
    this->running /*+0x71*/ = 1;
    for (list : servingLists /*BSTArray, AE 0x1431771b8, SE 0x142f26648*/) {
      JobList::Begin(list, 0);
      WaitForSingleObjectEx(list->jobsDone /*ManagerJL+8*/, INFINITE);
      if (list->endEntry /*+0x10*/) list->endEntry->fn(0);  // the table's "JobListEnd" row: a stage wait
    }
    this->running = 0;
    for (list : servingLists) if (needsFinish(list)) JobList::Finish(list);
  } else if (this->state == 2) RunLoadingScreen();           // AE 39039
  SetEvent(this->workDone);
}
```

- `StartFrameJobs` (SE 34553 / AE 35408; AE 0x1405fc180, SE 0x140576540): `SetJobTaskEvent(0)`, `CallClear` on the 13 dynamic
  lists, then if state == 0: `+0x68 = 1`, state = 1, `SetEvent(newWork)`. The clear-only twin is SE 34555 / AE 35410; Main::Update
  calls it first. **Correction** to decoupled-input-streaming.md 2.1: StartFrameJobs is SE 34553; SE 34555 is the clear.
- `WaitForFrameJobs` (SE 34554 / AE 35409, AE 0x1405fc210): if state == 1: `+0x68 = 0`, block on `workDone`, state = 0.
- AE 35406 / SE 34551 (0x1405fc020) answers "state == n" (n = 0 means "state != 0").

The lists are built at init by AE 35419 (0x1405fc5c0) from static `(fn, name)` tables. Markers: 0x1405fadb0 signal+sync,
0x1405fad90 signal, 0x1405fada0 sync (AddSync AE 69350). A row named "JobListEnd" ends the list and becomes its end function.
Tables dumped with `read_memory` (AE):

| # | Table (AE), name | Jobs in order (`|` = signal+sync) | End function (serving thread, after the list's jobs) |
|---|---|---|---|
| 1 | 0x142011920 "Main update cells" | TES animation (sets 0:18), Water audio, Texture update, Combat manager (sets 0:3), Partial Terrain Manager Update | 0x1406d24a0: set 0:1, wait 1:1 |
| 2 | 0x142011980 "Main update player" | Actor update (nested list 3, sets 0:4), Wait Player Update 1 (waits 0:3, 1:2) | 0x1406d25e0: wait 1:3 |
| 3 | 0x1420119b0 "Main prepare render" | Actor update end, Actor movement, `|`, Player animation, signal, Animation files, Movement avoid box, Detection, Pick reference, Auto aim, sync, Actor animation, `|`, Ragdoll animation, **VM update**, `|`, ClonePools Update, Combat and magic, Destructible | 0x1406d29b0: wait 1:4 |
| 4 | 0x142011af0 "Main render scene" | Quest for events, sync, **UI** (sets 0:2), Process lists, Update low list helper 1-3, Script clear, **Wait For Shadow Culling** (waits 1:5), sync, **Cell animations**, Ragdoll post physics, sync, Reset Low list helper, Low messages, **VM render-safe**, **IO** | 0x1406d2e80: wait 1:6 (1:8 in freeze menus) |
| 5 | 0x142011c10 "Main render 1st person" | Garbage, sync, Ref movement, Path update, Bounds manager, Avoidance manager, Sleep manager, sync, Havok reset, sync, Post swap, Particles, Pathing and nav-mesh | 0x1406d3640: wait 1:7 |
| 6 | 0x142011cf0 "Main render end" | **Non render-safe AI**, sync, Animated cell object update, sync, **Post process** (waits 0:14), **Poll controls** | 0x1406d3660: wait 1:8, wait 1:9 |
| 7 | 0x142011d60 "Main post render" | Face morphing, Sky, Shared particles, Update grass, sync, Post reset | none (the table ends with a null row) |

Read with the stage events: lists 1-3 run beside the main thread's own game logic (player, ProcessLists, grid), and their
ends wait for events 1:1-1:4, which the main thread raises before its scene cull. Lists 4-6 run beside **Main::DrawFrame**:
their scene-graph writers wait for the render's progress (1:5 shadow casters chosen, 1:6 world drawn, 1:7 first person
drawn, 1:8 interface drawn, 1:9 presented). List 7 runs after the present. So in vanilla the next state's mutation (cell
animations, ragdolls, Havok, IO completions, Papyrus, task queues, input) overlaps the current frame's draw. The stage events
are the "render-safe" points that keep each writer behind the reader of what it writes. "Wait Player Update 1" (list 2) is the
only job that waits for the main thread's game logic itself (the player update), not for rendering.

Small job bodies (AE, disassembly):

- "Wait For Shadow Culling" 0x1406d2800: `WaitForJobTask(1,5)` (tail jump).
- "Process lists" 0x1406d2bd0: tail jump to AE 0x140647470 (Main's ProcessLists step).
- "VM render-safe" 0x1406d2c90: tail jump to AE 0x1409c0af0 with 0.0 (SkyrimVM).
- "Low messages" 0x1406d2c30: unless a flag, `Main+0x16` (freezeTime) or a counter is set, AE 0x140768cc0 (ProcessLists).
- "Poll controls" 0x1406d3490: tail jump to AE 0x140647410 (SE 35575 / AE 36578), the input poll.
- "Post swap" 0x1406d3160: tail jump to AE 0x140644270.
- "Havok reset" 0x1406d3130: clears two globals, `SetJobTaskEvent(0x12)`.
- "Actor update end" 0x1406d25c0: AE 0x140770670 when ProcessLists+0x1E4 is set.
- "UI" 0x1406d2380: unless AE 0x1420f6a46, AE 82082 (0x140fa3fa0) and AE 82083 (0x140fa4c90) on the UI singleton, then
  AE 52950 -> AE 52952; `SetJobTaskEvent(2)`.
- "VM update" 0x1406d2cd0: `SkyrimVM::ProcessRegisteredUpdates` (SE 53115 / AE 53926), then the VM's object at +0x200 fills
  dynamic list 0 (vfunc +0x90), Begin, Finish, Clear.
- "Quest for events" 0x1406d2820: BGSStoryTeller (AE 0x140532610) fills dynamic list 0, Begin, Finish, Clear.
- "Actor update" 0x1406d2540: ProcessLists (AE 0x140770410) fills dynamic list 3, Begin, Finish, Clear, `SetJobTaskEvent(4)`.
- "Garbage" 0x1406d2ec0: GarbageCollector (AE 0x14063bf10), AE 0x140d27bf0, `SetJobTaskEvent(0x10)`.
- "Animated cell object update" 0x1406d3770: fills dynamic list 6, Begin/Finish/Clear, then TES AE 0x14019c490.
- "Post reset" 0x1406d3750: AE 0x1402c74e0, ProcessLists AE 0x1407711e0.

### 1.4 The render-unsafe thread mask: the engine's "non-render-safe" rule [V-ghidra]

This is the mechanism behind the job name "Non render-safe AI".

- Mask: a 32-bit global, SE 517486 / AE 404075 (AE 0x14319aec0, SE 0x142f3a2c0). Each thread gets one bit on first use: TLS
  dword +0x688 = `1 << ((counter + 1) & 31)`, counter AE 0x142013ae0 / SE 0x141df02b8, incremented and **never given back**.
  The 33rd thread that touches the mask reuses a bit (bit 1 again after 31 threads, bit 0 is never used). sched-p3b already met
  the same counter as "Job_IO hands each thread one bit of a 32-bit mask". Host-thread counts must stay well under 31 threads that
  ever run such jobs.
- Set or clear the caller's bit: SE 38080 / AE 39034 (AE 0x1406d1f90), `fn(bool set)`, atomic or/and-not.
- Scoped claim: SE 38082 / AE 39036 (ctor: remembers whether the bit was already set, sets it) and SE 38083 / AE 39037 (dtor:
  restores). The jobs inline the same pattern: Actor animation, Cell animations, Ragdoll post physics, IO, Non render-safe AI,
  Post process; also Main::Update's paused branch and the TaskQueueInterface pump.
- The test, `TaskQueueInterface::ShouldUseTaskQueue` (SE 38079 / AE 39033, AE 0x1406d1ee0):
  ```c
  bool ShouldUseTaskQueue() {
    if (!ServingStateIs(1)) return false;                  // AE 35406: frame jobs not running -> do it now
    return (mask & ~myBit) != 0;                           // another thread holds the mask -> defer to the task queue
  }
  ```
- Who holds it in vanilla: the **main thread from Main::Update's start** (AE 39034(1) at AE Main::Update +0xC4, 0x140645f64; SE 38080 in SE Main::Update) **until Main::Draw has drawn the world** (AE 39034(0), RenderPlayerView, SE 35560 +0xA01 / AE 36559 +0xA0F per
  `EngineZones.cpp:139`); and each of the jobs above while it runs.
- Callers of the test: **131 call sites** in AE (xrefs of 0x1406d1ee0). Scene-graph and 3D changes: `TESObjectCELL` attach
  reference 3D and attach to multibound/portal graph, `TESObjectREFR::MoveRefToNewSpace` (6), `BipedAnim` (3),
  `Explosion::Set3D`, `AIProcess::Update3DModel_Impl`, `Actor::SetLifeState`, `Actor::RemoveWeapon`, `PlayerCharacter::PickUpObject`,
  the ragdoll and flight animation-event handlers (`RagdollStartHandler`, `GetUpStartHandler`, `Flight*Handler`), magic effects
  (`SummonCreatureEffect::Finish`, `SpawnHazardEffect::Start`, `ParalysisEffect::Start`, `ShaderReferenceEffect::DetachImpl`),
  and Papyrus natives (`papyrus::WEAPON::Fire`, `papyrus::ObjectReference::Delete`, `SkyrimScript::DamageObjectFunctor`).
  Each one, when the test says so, posts its work to the TaskQueueInterface instead of doing it.
- Meaning: the mask is the set of threads that are "inside a render-unsafe phase" (reading or writing the live scene graph
  under the engine's own ordering). Code on any other thread that wants to change 3D while the mask is held queues the change.
  The queue is drained by a mask holder later in the same update (the "Post process" job, below). So in vanilla a 3D change
  made by game logic during the frame lands **within the same update, after the world draw**.
- CS today [V-code]: native skips Main::Draw's clear (`SkipRenderUnsafeClear`, `SideEffects.cpp:161`) and clears the main
  thread's bit in `SideEffects::AfterRenderHalf` (`SideEffects.cpp:610-615`), after CS's game frame (routed) or after
  Main::DrawFrame (unrouted). Decision 14: once every render input comes from snapshots the mask only guards the capture.

### 1.5 Papyrus in the update [V-ghidra]

Papyrus is not on the main thread in unpaused play. It runs in three places inside the serving thread's lists:

1. **"VM update"** (list 3, AE 0x1406d2cd0): `SkyrimVM::ProcessRegisteredUpdates` (SE 53115 / AE 53926; RegisterForUpdate
   timers, budget `fUpdateBudgetMS:Papyrus`, Setting AE 0x142019478, value 0x142019480, default 1.2), then the VM's
   `IVirtualMachine` (SkyrimVM +0x200) fills **dynamic job list 0** through vfunc +0x90, and the job runs Begin/Finish/Clear on it.
   So script stacks run as parallel jobs [I: vfunc +0x90 named from its use, not from a symbol].
2. **"VM render-safe"** (list 4, AE 0x1406d2c90 -> AE 53928, 0x1409c0af0, budget argument 0.0): swaps and pumps the VM's
   double-buffered queue at SkyrimVM +0x88C8 (lock) / +0x88D0 / +0x88D8 under a `BSSpinLock`, through AE 0x1409d0180. A budget of
   0 or less becomes `fUpdateBudgetMS * 0.05` (AE 0x1417743ec).
3. **"Post process"** (list 6): AE 53929 (0x1409c0bd0) pumps the second queue at +0x88E0 / +0x88E8 / +0x88F0 with budget 0.5
   (AE 0x141ad285c), then the VM fills **dynamic job list 1** (vfunc +0x90) and runs it.

Paused or frozen updates run the same pieces inline on the main thread (AE Main::Update +0x533: `BGSStoryTeller`,
`ProcessRegisteredUpdates`, `SkyrimVM::ProcessExtraTasklet`; +0xB75: AE 53929 with 0, then the task queues at +0xB90..+0xBA8). SE: SE 53118 (0x140922ba0) with 0, SE 53115 / 53116 in the paused branch.

What Papyrus needs: a game state that does not move under it while a stack runs (it reads and writes forms, references and 3D
through natives). The natives that touch 3D use ShouldUseTaskQueue (1.4). Latent natives (Wait, animation events, OnUpdate)
are timed by game time and the registered-update timers, which step once per Main::Update.

### 1.6 Task queues: TaskQueueInterface and BSTaskPool [V-ghidra]

- Singleton AE 0x1431993a0 (`TaskQueueInterface`, CommonLib's `BSTaskPool`). Its +8 object has a semaphore at +0x28 and a
  count at +0x30, used as an owner lock:
  - AE 36889 (0x140654710; SE 35914): `WaitForSingleObject(sem, INFINITE)`, count -1. Take.
  - AE 36891 (0x140654880; SE 35916): the pump. Claims the render-unsafe mask (AE 39036 scope), then a spin lock with owner
    thread id (AE 0x1431993d8 / 0x1431993dc, `Sleep(0)` then `Sleep(1)` after 10,000 tries), then runs the queued tasks.
  - AE 36887 (0x1406546b0; SE 35912): `ReleaseSemaphore(sem, 1)`, count +1. Give back.
  - `BSTaskPool_HandleTask` (SE 36016 / AE 36991, AE 0x140656f30) is the per-task switch; at +0xBCE it waits
    `WaitForJobTask(0,0x17)` (an event "Non render-safe AI" raises) for one task kind.
- Only two places run the pump in AE (xrefs of 36889, 36891, 36887): **AE 36588 (0x1406479e0), called only from the "Post
  process" job**, and Main::Update's paused branch (+0xB90..+0xBA8). AE 36588 also runs AE 21919 (0x14033fa30; SE 21434):
  queued reference enables and 3D completions under a critical section.
- So in unpaused play **every queued 3D task and every task posted by SKSE's `AddTask` runs on a job thread** (whichever
  thread runs "Post process": a JobThread in vanilla, a CS host worker after sched phase 3), while that thread holds the mask,
  between event 0:14 (Non render-safe AI's signal) and 0:16. Not on the main thread. [V-ghidra for the engine side; SKSE below]
- SKSE64 (`external_refs/skse64/skse64/Hooks_Threads.cpp`, a 1.7.x checkout, offsets not valid for 1.6.1170): `AddTask` pushes
  into SKSE's own `std::queue` under a critical section; SKSE replaces two calls of `ProcessTaskQueue_HookTarget` inside BSTaskPool's
  processing with `BSTaskPool::ProcessTasks`, which calls the original and then drains SKSE's queue. So SKSE tasks run where the
  engine pumps its task queue (above). [V-code for SKSE's mechanism; the hooked call inside AE 36891 is I]
- `AddUITask` (`Hooks_UI.cpp`): queued into `UIManager`'s command queue, drained by a hook in the UI's message processing
  (`ProcessEventQueue_HookTarget`). That is AE 82082 (below), which runs in the "UI" job in unpaused play and on the main thread
  otherwise. [V-code for SKSE; the hook site's AE address I]

### 1.7 The UI message queue [V-ghidra]

- AE 82082 (0x140fa3fa0; SE 79945, 0x140ebe630) is the UI's message pump (menu open/close messages, Scaleform callbacks; SKSE's UI
  tasks follow it). AE 82083 (0x140fa4c90; SE 79946) follows it, then AE 52950 -> 52952 (SE 52063 -> 52065).
- Unpaused: the "UI" job (list 4) runs 82082, 82083, 52950/52952, then raises 0:2. **Main::DrawFrame waits for 0:2** before
  DrawInterface (AE 82084, 0x140fa4f00) when the serving state is 1.
- Main::Update also calls 82082 directly at +0xA8A (0x14064692a), right before Main::DrawFrame, when the serving thread is
  idle (state 0: paused, frozen or no frame jobs), and 82083 + 52950/52952 in its paused branch.
- So menu state changes reach the frame through a job that runs beside the render, and the interface draw is the one render-side
  wait on game logic in vanilla. CS's routed game frame keeps that wait ("the frame jobs and the UI jobs' wait",
  render-thread-handoff.md section 3 step 4).

### 1.8 Where SKSE's AddTask runs: the hook sites match [V-ghidra + V-code]

SKSE64 replaces two calls of the engine's task-queue processor (`ProcessTaskQueue_HookTarget`). In the 1.7.x checkout they are
"function +0xBAE" and "function +0x1C". AE 1.6.1170 has exactly two callers of the processor AE 36891: **Main::Update +0xB9C**
(0x140646a3c, the paused branch; that SKSE's first site is Main::Update is inferred from the shape, the offset differs by 0x12) and **AE 36588 +0x1C** (0x1406479fc, the "Post
process" job's body). The second offset is identical. So:

- **Unpaused play: `AddTask` delegates run inside the "Post process" job**, on whichever thread runs that job (a JobThread in
  vanilla, a `CS host worker` with CS's sched phase 3), holding the render-unsafe mask, after "Non render-safe AI" (0:14).
- **Paused or frozen updates: they run on the main thread** at Main::Update's end.
- Plugins that treat `AddTask` as "run on the main thread" are already wrong in vanilla during play; what they actually get is
  "run once per update at the engine's 3D-safe point". That point is the contract a decoupled loop must keep.
- Remaining check [open]: a runtime thread-id log inside an `AddTask` delegate with SKSE loaded (static reading cannot see
  SKSE's patch).

### 1.9 SE 1.5.97 parity [V-ghidra]

- SE's serving tables are byte-for-byte the same order (SE 0x141dee210 .. 0x141dee6a0, 76 rows; dumped with `read_memory`).
  SE job addresses: TES animation 0x14063fd50, Actor update 0x14063fe70, Wait Player Update 1 0x14063fe40, UI 0x14063fcb0,
  Wait For Shadow Culling 0x140640130, Cell animations 0x140640300, VM update 0x140640600, VM render-safe 0x1406405c0,
  IO 0x140640970, Non render-safe AI 0x140640b20, Animated cell object update 0x140640fc0, Post process 0x140640db0,
  Poll controls 0x140640d90. Markers SE 0x140575190 (signal+sync), 0x140575170 (signal), 0x140575180 (sync).
- SE end functions wait for the same events: list 1 0x14063fdd0 (set 0:1, wait 1:1), list 2 0x14063ff10 (1:3), list 3
  0x1406402e0 (1:4), list 4 0x1406407a0 (1:6 or 1:8 by SE's freeze test 0x140ebe310), list 5 0x140640e90 (1:7), list 6
  0x140640eb0 (1:8, 1:9). "Wait Player Update 1" waits 0:3 then 1:2; "UI" sets 0:2; "Post process" waits 0:14 and sets 0:16.
- SE Main::Update (SE 35565, 0x1405b2ff0) has the same order. It factors parts into helpers the AE build inlines: SE 35569 /
  35568 (the ProcessLists group and the housekeeping), SE 35571 (the cull, AE 13409/13408 inline), SE 35572, SE 35566 (paused
  IO step). UpdatePlayer is SE 35578, DrawFrame SE 35556, UpdateTimeManager SE 35574, the UI pump SE 79945 / 79946.
- SE differences that matter here: 16 JobThreads on 16 logical CPUs (AE: physical cores), not relevant once CS's host threads run
  the lists; the mask and its bit counter are SE 0x142f3a2c0 / 0x141df02b8.

## 2. One update: the timeline with every wait

(pending)

## 3. Sync points and queues

(pending)

## 4. Decoupling options

(pending)

## 5. Open questions

(pending)

## Appendix A: raw notes

- Docs read: render-thread-handoff.md, cpu-scheduling.md, sched-p3b.md, rel-playeranim.md, decision log 14, 17, 33-40,
  139-140, 218, 272-282, 292.

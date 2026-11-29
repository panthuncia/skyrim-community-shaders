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

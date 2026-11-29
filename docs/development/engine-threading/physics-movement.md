# Engine threading map: physics, movement and actor processing

Status: working map, 2026-11-29, by mapper `map-physics` for lead `re-readwindow`. Written as it is found.
Runtimes: Skyrim SE 1.5.97 and AE 1.6.1170. "AE n" / "SE n" are Address Library ids. `0x14...` addresses are image
addresses (base 0x140000000) in the Ghidra programs `/skyrim/ae/...` and `/skyrim/se/...`. Marks: **[V]** verified in
Ghidra (decompile or disassembly), **[M]** measured, **[I]** inferred (reasoning or community knowledge, not checked here).

## 1. The frame-job table (both runtimes) [V]

The serving thread (JobListManager, AE 35423 / SE 34567) runs seven static lists every unpaused update. Each row is a
`(function, name)` pair. AE table 0x142011920..0x142011dc0, SE table 0x141dee210..0x141dee6a0. Order and names are identical
on SE and AE (dumped with `read_memory`, appendix A). Rows named `... signal/sync`, `... sync`, `... signal` are the list
markers (AE 0x1405fadb0 signal+sync, 0x1405fad90 signal, 0x1405fada0 sync; SE 0x140575190 / 0x140575170 / 0x140575180).

| List (name in sched-plan.md) | Rows, in order (physics/movement rows in bold) |
|---|---|
| 1 "Main update cells" | TES animation, Water audio, Texture update, Combat manager, Partial Terrain Manager Update, JobListEnd |
| 2 "Main update player" | **Actor update**, **Wait Player Update 1**, JobListEnd |
| 3 "Main prepare render" | Actor update end, **Actor movement**, signal/sync, **Player animation**, signal, Animation files, **Movement avoid box**, Detection, Pick reference, Auto aim, sync, **Actor animation**, signal/sync, **Ragdoll animation**, VM update, signal/sync, ClonePools Update, Combat and magic, Destructible, JobListEnd |
| 4 "Main render scene" | Quest for events, sync, UI, **Process lists**, Update low list helper 1-3, Script clear, **Wait For Shadow Culling**, sync, **Cell animations** (the Havok step), **Ragdoll post physics**, "World update sync", Reset Low list helper, Low messages, VM render-safe, IO, JobListEnd |
| 5 "Main render 1st person" | Garbage, signal/sync, **Ref movement**, **Path update**, Bounds manager, **Avoidance manager**, Sleep manager, "AI signal/sync", **Havok reset**, "Havok signal/sync", Post swap, Particles, **Pathing and nav-mesh**, JobListEnd |
| 6 "Main render end" | **Non render-safe AI**, "Anim SG signal/sync", Animated cell object update, signal/sync, Post process (task queues), Poll controls, JobListEnd |
| 7 "Main post render" | Face morphing, Sky, Shared particles, Update grass, signal/sync, Post reset |

Job functions with ids (AE / SE): Actor update AE 39050 0x1406d2540 / SE 38094 0x14063fe70; Actor movement AE 39053
0x1406d2600 / SE 38097 0x14063ff30; Actor animation AE 39054 0x1406d2670 / SE 38098 0x14063ffa0; Player animation AE 39055
0x1406d2780 / SE 38099 0x1406400b0; Ragdoll animation AE 39064 0x1406d28f0 / SE 38108 0x140640220; Cell animations AE 39067
0x1406d29d0 / SE 38111 0x140640300; Ragdoll post physics AE 39068 0x1406d2aa0 / SE 38112 0x1406403d0. Havok reset AE
0x1406d3130 / SE 0x140640a40 (no function object in Ghidra; a thunk).

## 2. Where the Havok world is stepped [V]

**The step is not on the main thread and not in a job named "Havok".** It runs inside the "Cell animations" frame job.

Call chain (AE, SE in brackets):

1. `Job_Cell_animations` AE 39067 (SE 38111) -> `TES cell/world update` **AE 13291 0x14019c0f0** (SE 13151 0x140152c90) with
   `Main::QFrameAnimTime` (the update's frame delta), then `SetJobTaskEvent(0xE)`.
2. AE 13291, exterior branch (`TES+0xC0` interior cell == null): builds the TES "CellAnimations" job list
   (`_gJobList_TES_CellAnimations`): **job 0 = `UpdateExteriorWorldJob` AE 18870 0x1402b1d30 (SE 18440 0x14025f110)**, then sync
   point 1, then the sky cell's `PrepareUpdateAnimatedRefsJob` (AE 0x1402b1f50), sync point 2, then `UpdateManagedNodesJob`
   (AE 18871 0x1402b1d70 / SE 18441 0x14025f150) for the sky cell, then the grid's cells (AE 0x140221e60). It runs the list with
   `JobList::Begin` + `Finish` (the calling JobThread helps), then the "UpdateAnimatedRefs" list.
3. Interior branch: `AE 18889 0x1402b3ae0` (SE 18458 0x1402609d0) runs **inline on the Cell animations job's thread**: the
   cell's `ExtraHavok` world (`ExtraDataList::GetHavokWorld`, cell+0x48) is stepped, then event 0xD, then the cell's animated
   references.
4. `UpdateExteriorWorldJob`: `(*bhkWorld_global)->vtbl[0x32](world, 0)` (the global is **AE 400440 0x1420f8928 / SE 514280
   0x141ec0a48**, a pointer to the exterior `bhkWorld*`), then `SetJobTaskEvent(0xD)` only when the calling thread's event set (TLS +0x880) is 0, i.e. on a JobThread
   (the interior path AE 18889 does the same).
5. `bhkWorld` vtable slot 0x32 (CommonLib `Unk_32`): **the step, AE 77851 0x140e85310 / SE 76018 0x140da64e0**. Same slot in
   `bhkWorld` (AE vtbl 0x1419e1990, SE 0x141798a28) and `bhkWorldM` (AE 0x1419e7d58, SE 0x14179eef8).

Pseudocode of the step (AE 77851, verified by decompile + disassembly at 0x140e85644..):

```c
void bhkWorld::Step(bhkWorld* w, uint flags /* 1 = warm-start/forced pass */) {
  tls->memContext = 0x30;                              // memory context tag
  if (w->pendingAdds /*+0xC5EC*/) { flushAdds(); flushRemoves(); flushConstraints(); }   // AE 77917/77920/77919
  if (w->toggleCollision /*+0xC5F9*/ && havokFrameDelta > 0 && stepSize > 0) {
    if (bUseWorldLock:HAVOK) worldLockOf(w)->LockForWrite();           // bhkWorld+0xC598, the whole step
    if (hkWorld->simType /*+0x178*/ == 3) ensureHavokThreadPool();    // AE 79368 0x140edbea0
    for child world in w->+0xC548: child->vtbl[0x32](child)            // nested worlds
    solver tuning from QGlobalTimeMultiplier (hkWorld +0x3D4/+0x3E0/+0x2C4/+0x310/+0x314)
    t0 = sim->currentTime;                       // hkpSimulation +0x24
    sim->frameMarker = t0 + havokFrameDelta;     // +0x30 = +0x24 + delta  (setFrameTimeMarker)
    advanceTime();
    while (!(sim->frameMarker == sim->currentTime)) {          // isSimulationAtMarker
      alpha = clamp((sim->psiTime + stepSize - t0) / havokFrameDelta, 0, 1);
      w->+0xC5A0.LockForRead();  for l in stepListeners(+0xC530): l->preStep(alpha, stepSize);  Unlock
      if (simType == 3) hkpWorld::stepMultithreaded(jobQueue, threadPool, stepSize);  // AE 0x140b3e560
      else { hkpWorld::stepDeltaTime(stepSize) /*AE 61410*/; process <=128 queued island events }
      flush deferred body removals (+0xC578)
    }
    reactivate keyframed bodies whose velocity is non-zero
    for l in stepListeners: l->postStep();       // vtbl +0x10, under +0xC5A0 read lock
    if (!(flags & 1)) for p in w->+0xC560 (phantoms/actions): if |havokFrameDelta| > eps p->vtbl[6]()
    if (bUseWorldLock) worldLock->UnlockForWrite();
  }
  w->+0xC5A0.LockForWrite(); stepListeners.count = 0; Unlock;          // listeners are per step
  if (w->+0xC5E8) flushDeferred();                                      // AE 0x140e88ac0
}
```

So the engine already uses **Havok's asynchronous (fixed step + frame marker) stepping**: the simulation advances in fixed
psi steps of `stepSize` and `currentTime` is moved to the frame marker between psi steps. [V for the loop shape; I for
Havok's internal `advanceTime` semantics, from Havok 2010 SDK behaviour.]

### 2.1 The step's time inputs [V]

Written once per update by **`UpdateTimeManager` AE 36577 0x140647330 / SE 35574 0x1405b3e40**, called at Main::Update +0xAA8
(after `Main::DrawFrame`, before `WaitForFrameJobs`), and by the paused path of Main::Update. It calls the setter **AE 77850
0x140e85250 / SE 76017 0x140da6440** with `(frameDelta, gSceneComplexCounter != 0, VATS mode == 4)`:

```c
void bhkWorld::SetFrameDelta(float frameDelta, bool complex) {
  g_lastFrameDelta /*AE 0x14202c68c*/ = frameDelta;
  stepSize /*AE 0x14202c690 id 389091*/ = (complex ? fMaxTimeComplex : fMaxTime) * BSTimer::QGlobalTimeMultiplier;
  cap = (complex ? uMaxNumPhysicsStepsPerUpdateComplex : uMaxNumPhysicsStepsPerUpdate) * stepSize;
  want = carry /*AE 0x14328cd88 id 411517*/ + frameDelta;
  d = min(want, cap);
  if (d < tiny /*AE 0x141ad280c*/) { havokFrameDelta = 0; carry += d; return; }
  havokFrameDelta /*AE 0x14202c688 id 389089*/ = d;
  carry = carry + frameDelta - d;            // time over the cap is carried, not dropped
}
```

Settings (AE value address / SE value address, binary defaults):

| Setting | AE | SE | Default |
|---|---|---|---|
| `fMaxTime:HAVOK` | 0x14202c6c0 | 0x141e083d0 (SE id 512270) | 0.016667 (1/60) |
| `fMaxTimeComplex:HAVOK` | 0x14202c858 | (not looked up) | 0.033333 |
| `uMaxNumPhysicsStepsPerUpdate:HAVOK` | 0x14202c828 | 0x141e08538 (SE id 512291) | 3 |
| `uMaxNumPhysicsStepsPerUpdateComplex:HAVOK` | 0x14202c840 | | 1 |
| `fWarmStartMaxTime:HAVOK` | 0x14202c6d8 | | 4 (seconds) |
| `bAllowDeactivationWhileWarmStarting:HAVOK` | 0x14202c6f0 | | 0 |
| `bUseWorldLock:HAVOK` | 0x14202c810 | 0x141e08520 (SE id 512289) | 1 |
| `iSimType:HAVOK` | 0x141ffaef8 | 0x141dd7c90 | 1 |

`iSimType` is mapped at init (AE 0x1403f6690 -> AE 77829 0x140e831b0): 0 -> 1 (discrete), 4 -> 3 (multithreaded), anything
else -> 2 (continuous); stored at AE 0x14202c6ac, which the world cinfo (AE 0x140e83130) copies. [V for the mapping; which
`simType` the running world actually has is open, section 9.]

Consequences:

- **The physics delta is the delta measured at the end of the previous update.** `UpdateTimeManager` runs after DrawFrame, and
  the next update's Cell animations job reads it. [V order; the race-free reading follows from the job joins.]
- **Physics time is a fixed-step simulation already.** At 60 updates/s one psi step of 1/60 s per update. At 144/s a psi step
  happens about every 2.4 updates and the in-between updates only move `currentTime`. Below 20/s (3 x 1/60 = 50 ms per update)
  the cap holds and the rest is carried into later updates: physics runs slow and catches up. [V arithmetic from the setter]
- **The time multiplier scales the step size**, so slow time (`QGlobalTimeMultiplier`, VATS, Slow Time shout) shortens the
  step and the solver tuning follows it. [V]

### 2.2 The "Havok reset" job is not a step [V]

`Havok reset` (AE 0x1406d3130) clears two flags (AE 0x14328cd99 id 411522, AE 0x14328dfc0 id 411566) and sets event 0x12.
Main::Update's paused path writes the same two flags. 0x14328cd99 is read by AE 77917 (the add flush); 0x14328dfc0 by AE
0x140eaa5f0 (a ragdoll/character routine). Neither steps physics.

### 2.3 Other steps [V]

- After a teleport, `PlayerCharacter` move-to-queued-position (**AE 40438 0x1407304f0**, the first call of Main::Update) calls
  AE 13291 directly with `fMaxTime` as the delta, on the **main thread**, once (when the player's +0xBE4 bit 7 is set).
- Warm start on cell attach: **AE 77921 0x140e89930** (from `TESObjectCELL::sub` AE 0x1401b06e5) sets both deltas to
  `fMaxTime` and calls the step `(world, 1)` repeatedly until `fWarmStartMaxTime` (4 s of simulated time) is reached or the
  world has no active islands (+0x48 == 0), under the world write lock. This runs on the thread that attaches the cell
  (main thread during a grid shift; loader paths open). It is the "settling" cost on cell load.

## 3. When the step runs relative to Main::Update [V]

Stage events (`SetJobTaskEvent` AE 69514 / SE 68165, `WaitForJobTask` AE 69516 / SE 68167), mapped from every call site
(script `evmap.py`, appendix B):

`SetJobTaskEvent(e)` signals event `e` in the event set of the **calling thread's stage** (`BSThreadStagesManager`, the
stage index is TLS +0x880); `WaitForJobTask(stage, e)` waits on stage `stage`'s event `e` with `WaitForSingleObject(INFINITE)`.
Stage 0 is the update (main thread in Main::Update, JobThreads); stage 1 is the engine render (main thread inside
DrawFrame/Draw). [V, decompile of AE 69514 / 69516]

| Stage, event | Set by | Waited by |
|---|---|---|
| 0, 0x18 | TES animation job (list 1) | Main::Update +0x2E7 |
| 0, 1 | JobListEnd of list 1 (AE 0x1406d24a9); Main::Update +0x82F | Main::Update +0x8B3 (`WaitForJobTask #2`) |
| 0, 2 | Main::Update +0x839; the camera helper after `PlayerCharacter::Update` (AE 40449 0x140733d10, +0x89) | `Main::DrawFrame` (AE 36555 +0x343) |
| 0, 3 | Main::Update +0x843; Combat manager job | Wait Player Update 1 (list 2) |
| 0, 4 | Main::Update +0x859; Actor update job | Actor update end (list 3) |
| 0, 7 / 9 / 0xA / 0xB | Actor animation / Ragdoll animation / Combat and magic | (list markers) |
| 1, 5 | `NiCamera::CalculateAndDrawShadowCasterLights` (+0x144, inside DrawFrame) | **Wait For Shadow Culling** (list 4), which gates the Havok step |
| 1, 6 | Main::DrawFrame (AE 0x140643ee0), Main::Draw | list 4's JobListEnd (AE 0x1406d2e80) |
| 1, 7 | Main::DrawFrame (0x140643eea), Main::Draw | list 5's JobListEnd (0x1406d3640); the player part of Non render-safe AI (AE 0x1407394b0 +0xA1) |
| 1, 8 then 9 | Main::DrawFrame (0x1406441e4) | list 6's JobListEnd (0x1406d3660) |
| 0, 0xD | the step's callers (AE 18870 / 18897 / 18889) | **Ragdoll post physics** |
| 0, 0xE | Cell animations job | |
| 0, 0xF | Ragdoll post physics | |
| 0, 0x10 | Garbage | |
| 0, 0x12 | Havok reset | |
| 0, 0x13 / 0x14 / 0x17 | Non render-safe AI | 0x14: Post process (task queues); 0x17: `BSTaskPool_HandleTask` (AE 0x140657afe) |

So in one unpaused update:

1. Main::Update starts the frame jobs (+0x29A). List 1 and the player's update (+0x2A7, main thread) run in parallel.
2. List 2 ("Actor update", waits for the player's update through event 3) and list 3 (movement, animation, ragdoll
   animation) run on JobThreads while the main thread does Projectile manager, ProcessLists (+0x741), the grid, the cull.
3. Main::DrawFrame (+0xA97) starts the engine's render. **In `CalculateAndDrawShadowCasterLights` the engine sets group-1
   event 5. Only then does list 4 pass "Wait For Shadow Culling" and run "Cell animations": the Havok step, the cell's
   animated references and the managed nodes.** Ragdoll post physics follows (event 0xD), then list 5 (movement bookkeeping,
   pathing) and list 6 ("Non render-safe AI", which waits for render event 7 before moving the player's third-person 3D).
4. Main::Update joins everything at `WaitForFrameJobs` (+0xAAD). `UpdateTimeManager` (+0xAA8) has just set the next step's
   delta.

**This is the engine's render-safe contract for physics:** the step and the node writes it causes are held back until the
engine renderer has finished the shadow-caster culls of this frame, and every other "non render-safe" job is held back
until later render events. The main thread does not run the step but waits for it at `WaitForFrameJobs`, every update.


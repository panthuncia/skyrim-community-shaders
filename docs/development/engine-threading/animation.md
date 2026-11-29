# Engine threading map: animation and skinning

Mapper `map-animation`, 2026-11-29. Skyrim SE 1.5.97 and AE 1.6.1170. Ghidra (AE database, read-only) and the docs named below.
"id" is an Address Library id, written SE / AE. Each claim is marked **[V]** verified (Ghidra, disassembly or measurement) or
**[I]** inferred. Findings were appended while working; the summary at the top was written last.

## 0. Sources already in the tree

- `docs/development/skyrim-engine-notes.md`: "Which frame's bit each reader sees" (the stage order in Main::Update),
  "The actors' animation stamp", "Cell animations", "Animated cell object update".
- `docs/development/plans/render-side-effects.md` S1 (stage events 5-9), S2 (frame counter), S4 (render-unsafe mask), S6, S9.
- `docs/development/plans/rel-playeranim.md` (decision 292): the engine runs "Player animation" every update; the pose watch.
- `docs/development/plans/cpu-scheduling.md` "Skyrim's job system": rings, 6-worker lists, `Finish` spins on `SwitchToThread`.
- `docs/development/plans/decoupled-input-streaming.md` 2.1-2.3: Main::Update's call order, the serving thread's job table.

## Findings log (appended as found)

### F1. The serving thread's job table (AE 0x142011920, 16-byte `{fn, name}` entries) [V]

Read with Ghidra `read_memory` (AE 1.6.1170). Each `JobListEnd` closes one serving list. The serving thread (JobListManager,
AE id 35423, SE id 34567, below normal priority) runs the lists in order; inside a list the entries run in order on the serving
thread, and an entry that builds a job list (`GetJobListByIndex(n)`, `QueueJob`, `Begin`, `Finish`) fans out to the JobThreads and
waits for them. The list names (`Main update cells`, `update player`, `prepare render`, `render scene`, `render 1st person`,
`render end`, `post render`) are from skyrim-engine-notes.md.

| Serving list | Entries (function, AE address) |
| --- | --- |
| 1 Main update cells | TES animation 0x1406d2420, Water audio, Texture update, Combat manager 0x1406d23f0, Partial Terrain Manager Update 0x1406d3880 |
| 2 update player | Actor update 0x1406d2540, Wait Player Update 1 0x1406d2510 |
| 3 prepare render | Actor update end, **Actor movement** 0x1406d2600, Actor movement signal/sync, **Player animation** 0x1406d2780, Player Anim signal, Animation files 0x1406d2890, Movement avoid box, Detection, Pick reference, Auto aim, Player Anim sync, **Actor animation** 0x1406d2670, Actors Update SigSync, **Ragdoll animation** 0x1406d28f0, VM update, Ragdoll signal/sync, ClonePools Update, Combat and magic, Destructible |
| 4 render scene | Quest for events, Quests/Scenes update sync, UI, Process lists, Update low list helper 1-3, Script clear, Wait For Shadow Culling 0x1406d2800, Shadow Culling sync, **Cell animations** 0x1406d29d0, **Ragdoll post physics** 0x1406d2aa0, World update sync, Reset Low list helper, Low messages, VM render-safe, IO 0x1406d3060 |
| 5 render 1st person | Garbage, Garbage signal/sync, Ref movement, Path update, Bounds manager, Avoidance manager, Sleep manager, AI signal/sync, Havok reset, Havok signal/sync, Post swap, Particles, Pathing and nav-mesh |
| 6 render end | **Non render-safe AI** 0x1406d3210, Anim SG signal/sync, **Animated cell object update** 0x1406d3770, Cell update signal/sync, Post process, Poll controls |
| 7 post render | **Face morphing** 0x1406d36b0, Sky, Shared particles, Update grass, End signal/sync, Post reset |

After the table (0x142011df0..) come the dynamic list descriptors `uiDynamicPreRenderBatch:JobList` and
`uiDynamicActorAnimBatch:JobList` (AE 0x142011e20; the 6-thread request at 0x142011e48 that cpu-scheduling.md names is this
descriptor's thread count) [V for the strings, I for which list each sizes].

### F2. The animation jobs, decompiled (AE) [V]

| Job | Body |
| --- | --- |
| `Job_Actor_update` 0x1406d2540 | job list 3: `ProcessLists` 0x140770410 queues per-actor updates, Begin, Finish, then `SetJobTaskEvent(4)` |
| `Job_Wait_Player_Update_1` 0x1406d2510 | `WaitForJobTask(0, 3)` then `WaitForJobTask(1, ...)`: waits for the main thread's stage events (the player update) |
| `Job_Actor_movement` 0x1406d2600 | job list 4: `ProcessLists` 0x140769c60 queues movement per actor, Begin, Finish |
| `Job_Player_animation` 0x1406d2780 | `BGSFootIkRaycastInterfaceDB::sub(db)` (foot IK raycast DB reset/flip), then 0x140770ca0: `player->vtbl[1000/8 = 0x3E8 UpdateAnimation](player, VATS time multiplier * frame delta)`. **Runs inline on the serving thread, not fanned out.** |
| `Job_Actor_animation` 0x1406d2670 | sets its thread's bit in the 3D-work mask (F3), job list 5: 0x1407709c0 queues `RunOneActorAnimationUpdateJob` 0x140776a90 per actor handle (a scrap array built by 0x140777480 from `ProcessLists +0x30`) and `RunOneActorUpdateSkyCellSkinJob` for a second array; Begin, Finish, Clear; `SetJobTaskEvent(7)`; restores the mask bit |
| `Job_Ragdoll_animation` 0x1406d28f0 | 0x140770dc0: for each high actor handle (`ProcessLists +0x30`, count `+0x40`), skipping actors with flag bit 21 at `+0x10`, gets the ragdoll/`bhkCharRigidBodyController`-like object (0x140662910) and drives it (0x140e98d40 with the collision filter, 0x140e999e0); serial on the serving thread, TLS memory context 0x3A; `SetJobTaskEvent(9)` |
| `Job_Ragdoll_post_physics` 0x1406d2aa0 | `WaitForJobTask(0, 0xD)`, sets its mask bit, job list 8: 0x140770f40 queues `UpdateRagdollPostPhysics` per high actor; Begin, Finish; 0x1407c72a0; restores the bit; `SetJobTaskEvent(0xF)` |
| `Job_Non_render_safe_AI` 0x1406d3210 | sets its bit twice (nested), `SetJobTaskEvent(0x13)`, `ProcessLists` 0x140771200(1), job list 9: 0x140771220 queues per-actor work; Begin, Finish; 0x140771a50; **`0x1407394b0(player)`** (the player's 3D update, AE id 40522, rel-judder.md); 0x14070e250(player +0xF8); 0x140771200(0); `SetJobTaskEvent(0x17)`; restores one bit; `Main::PostAIJobUpdate`; `SetJobTaskEvent(0x14)`; restores the other |
| `Job_Face_morphing` 0x1406d36b0 | job list 12: `impl_Job_Face_morphing` 0x140432f90 queues the facegen morph jobs; Begin, Finish |

`ProcessLists +0x1e6` is the "run actor updates" gate both 0x1407709c0 and 0x140770ca0 check [V]. `ProcessLists +0x30/+0x40` is
the high-process actor handle array [V by use; matches CommonLib `highActorHandles`].

### F3. The "render-unsafe" 3D-work mask (AE 0x14319aec0, AE id 404075) [V]

This is the restriction the effort wants removed. Mechanics, from the decompiles:

- Each thread gets one bit, lazily assigned in TLS `+0x688` from the counter `0x142013ae0` (`1 << (n + 1)`) [V].
- A job that may edit the scene graph ORs its own bit in at its start and restores the old state at its end (`FUN_1406d1f90(wasSet)`:
  set or clear with `lock or`/`lock and`) [V]. Jobs that do this: Actor animation, Ragdoll post physics, Non render-safe AI (twice) [V].
  The main thread's bit is set by Main::Update (AE 39034 with 1) and cleared by RenderPlayerView after the world draw
  (AE 39034 with 0; SE 38080) [V, render-side-effects.md S4].
- `TaskQueueInterface::ShouldUseTaskQueue` (AE 0x1406d1f00):

  ```c
  bool ShouldUseTaskQueue() {
      if (!FUN_1405fc020(1)) return false;          // the frame's job cycle is active
      uint me = tls->threadBit;                        // TLS +0x688
      return (g_3dMask /*0x14319aec0*/ & ~me) != 0;    // some OTHER thread holds the scene graph
  }
  ```

  So "a thread other than me is inside a scene-graph-editing phase" makes the caller defer its 3D edit (attach, detach, model
  swap in `AIProcess::Update3DModel`) to the task queue, which the main thread drains later (Main::Update +0xB1C.., "task
  queues", decoupled-input-streaming.md 2.1) [V for the test; I for every caller].
- Meaning: the bit is a **cooperative scene-graph write claim**, not a lock. While the main thread renders (bit set from the
  update start to the world draw's end), job threads that want structural 3D changes queue them. Actor animation sets its own
  bit, so while it runs any other thread's 3D change also queues [V]. The name "Non render-safe AI" is the AI work that may only
  run after the world was drawn: its list ("render end") starts after stage event 6, and it waits on 7 before the first-person
  update [V via rel-judder.md; I for the full list of what it does].
- CS native: decision 14/34: `SideEffects::AfterRenderHalf` clears the main thread's bit (the engine's clear in Main::Draw,
  AE 36559 +0xA0F / SE 35560 +0xA01, is thunked out), and phase 7 put it right after the capture.

### F4. One actor's animation update, top to bottom (AE) [V unless marked]

Per NPC, on a JobThread (job list 5, from `Job_Actor_animation`):

```c
// RunOneActorAnimationUpdateJob 0x140776a90 (data = the actor's handle)
actor = handle.GetSmartPointer();
dt = VATS::GetGlobalTimeMultiplier() * g_frameDelta;     // the update's delta (INISettingCollection singleton slot = the frame time)
FUN_14066afa0(actor);        // push the 3D root's world transform into each behavior graph's character (under the manager lock)
FUN_1402f75f0(actor);        // pending biped/armor 3D attach work for the reference (attach, Update(0,0), FUN_1402d94a0, FUN_1401d42f0)
FUN_1402f7730(actor);        // tick and expire timed entries at refr +0x68 (decrement by the frame delta, free at <= 0)
FUN_1402f78b0(actor, dt);    // the animation proper (below)
FUN_140711020(actor->currentProcess, actor);
FUN_14066ae70(actor, dt);    // character controller follow-up: vfuncs 0x910/0x918 when the controller's +0x29C is in range
```

`FUN_1402f78b0` (TESObjectREFR's animation update; the player's own is `PlayerCharacter::UpdateAnimation` 0x1407393a0, which does
the same for the first- and third-person 3D):

```c
tls->memContext = 0x3A;                       // TLS +0x768: the animation memory context
BSAnimationUpdateData d = { .deltaTime = dt, ... .forceUpdate(+0x2A) = FUN_1402e8570(refr) };
refr->vtbl[0x3C8](refr, &d);                  // ModifyAnimationUpdateData: Actor 0x1406a3750, Player 0x14074e7a0
IAnimationGraphManagerHolder::UpdateAnimationGraphManager(refr + 0x38, &d);   // 0x14054c1f0 -> BSAnimationGraphManager update 0x140ba3c50
biped = refr->vtbl[0x3F8](refr);              // the BipedAnim (42 slots of 0x78 bytes)
for each of 42 biped slots: FUN_140212310(ctx, slot)   // update each worn item's own animation/3D (I: per-slot item controllers)
```

`Actor::ModifyAnimationUpdateData` 0x1406a3750 fills the update data. Fields as used:

| Offset | Value | Source |
| --- | --- | --- |
| +0x00 | delta time | caller |
| +0x08 / +0x10 | callback 0x14069f770 and its argument (the actor): runs after the behavior graph's `update`, before `generate` (the root motion / character controller hand-off, I) | |
| +0x18 | `&Main::WorldRootCamera()->world.translate` (+0xA0): the **camera position** the LOD uses | the live world camera node |
| +0x20 | actor +0xE0 | |
| +0x28 (u16) | bones-to-generate limit: 0xFFFF in ragdoll; `iMinBonesToGenerateWhileSitting:Animation` (5) when sitting (`+0xC8 & 0x3C000 == 0xC000`); 3 with actor `+0x204` bit 23 | |
| +0x2A | forceUpdate: `FUN_1402e8570` (refr vfunc 0x100, or a door), or the actor is a teammate/combat-relevant (vfunc 0x240 with a default object, `+0xC8` state 9) or `+0x204` bits 17/29 | |
| +0x2B | `FUN_14069e840`: graph variables (three `FixedStrings` +0x578/+0x580/+0x588 bools) all false: interpolation allowed | the graph, under its lock |
| +0x2C | **isVisible**: 3D present and not `kNotVisible` (3D `+0xF4` bit 20) unless race flag `+0x108` bit 7; else `gFrameCounter - skinShader->lastAccumulatedFrameCount (+0x80) < fMaxFrameCounterDifferenceToConsiderVisible` (0.0667: the same frame only) | **render-side state** (the pre-cull and the accumulators' stamps, render-side-effects.md S6/S9) |
| +0x2D | `bUseSPUGenerate:Animation` (default 0) and not in ragdoll | PS3 leftover; selects the deferred generate path below |
| +0x2E | not in a "sync" set (FUN_140548620 on 0x143137780) and not mounted | |

`BSAnimationGraphManager` update 0x140ba3c50 (the manager as `param_1`; Ghidra's decompile drops `this` at the call):

1. Takes the manager's lock (`Mutex::Lock1` on manager +0xA0; a recursive owner-thread-id lock that spins) [V].
2. Sync of graph variables and bound channels (`+0x10` array, `FUN_140ba57b0`), then each graph's pre-step (`FUN_140bb2b30`).
3. Each graph: `BShkbAnimationGraph` update `FUN_140bb2370(graph, &d, events)`: the **behavior graph update** (`graph +0x208`
   is the `hkbBehaviorGraph`, its vfunc +0x28 is `update(context, dt)`, `graph +0xC0` the `hkbCharacter`), then the callback
   (+0x08), then `FUN_140bb0460` (up to 5 rounds of event dispatch: annotations and behavior events copied out to the
   manager's event array). Then foot IK (`FUN_140ab9eb0` on `graph +0x100`) when `bFootIK:Animation` (1) and the character
   has a foot IK driver (`+0x110 +0x40 +0x88`).
4. Releases the lock. Events out (`FUN_140bb2920`) for graphs with pending events.
5. **Generate**: unless the deferred-update object exists and is enabled (`DAT_1431be0d0`, created by 0x140ba4f20 with a
   128-count semaphore; `DeferredUpdate`), retakes the lock and runs `FUN_140bb2a40(graph, &useSpu)` per graph: the pose
   generate (`FUN_140bafda0(graph, bonesToGenerate +0x240)`) and **the write of the generated pose into the skeleton's
   NiNode local transforms** (`FUN_140bc2fe0(skeletonMapper, bones +0x160, count)`) [V for the calls; the write's target is
   I from the argument shapes, the bone array at graph +0x160 with 0x80-byte entries whose +0x70 is the NiNode].
   Otherwise the manager is pushed to the deferred queue (spin with `Sleep(0)` until accepted) and its semaphore released:
   generate runs on a consumer thread. With `bUseSPUGenerate=0` the queue path is not used [I: the flag only matters with the
   queue present].

**Animation LOD by distance ("anim interp")** in `FUN_140bb2370` [V]:

- Two countdown timers per graph (+0x1E8, +0x1EC) and two pose buffers (+0x220, +0x228, swapped each real update).
- Unless forceUpdate (+0x2A), and when interpolation is allowed (+0x2B) and the actor is visible (+0x2C, or the buffers hold a
  valid pose): the squared distance from the camera (+0x18) to the graph's root node (`graph +0x218`, world translate +0xA0),
  scaled by the root node's `+0xF0` (I: the camera FOV factor via `DAT_141ad2930 / x`), picks an update interval:
  `fAnimInterpNearDist` 400 -> `fAnimInterpMinTime` 0.08 s, lerped to `fAnimInterpFarDist` 800 -> `fAnimInterpMaxTime` 0.25 s.
  An invisible actor gets FLT_MAX distance, so the maximum interval. `fAnimInterpSlop` 0.25 lets the interval stretch.
- While the timer has not run out the behavior graph is **not** updated: `FUN_140baf880` picks the bone count and
  `FUN_140bafda0` **interpolates** between the two stored poses (`+0x230` blend weight `1 - t/(t - t')`) and writes that.
- `FUN_140baf880` is a second LOD: the number of bones to generate from a per-graph distance table (`graph +0x190`, count
  `+0x1A0`, 8-byte entries `{float distSq, u16 bones, u8 flag}`), scaled by `0x1420224a0 / rootNode +0x78` (scale), capped by the
  skeleton's bone count (+0x170) and the update data's limit (+0x28).

So far NPCs already run their behavior graphs at 4-12 Hz and interpolate in between, but the **interpolation, generate and
pose write still run every update for every high-process actor**, and the distance is to the **live camera node**.

Settings (AE value addresses; `Setting {vtbl, value +8, name +0x10}`): `fAnimInterpNearDist` 0x1420224e8, `fAnimInterpFarDist`
0x142022500, `fAnimInterpMinTime` 0x1420224b8, `fAnimInterpMaxTime` 0x1420224d0, `fAnimInterpSlop` 0x142022518, `bFootIK`
0x142022530, `iMinBonesToGenerateWhileSitting` 0x142013848, `bUseSPUGenerate` 0x142013830,
`fMaxFrameCounterDifferenceToConsiderVisible` 0x142013818 [V].

